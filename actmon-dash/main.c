#include "pico/stdlib.h"
#include "pico/time.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/watchdog.h"
#include "tusb.h"

#include "DEV_Config.h"
#include "qspi_pio.h"
#include "AMOLED_1in75.h"
#include "lvgl.h"

#include "touch_input.h"
#include "serial_link.h"
#include "ui_dashboard.h"
#include "msc_disk.h"

#define DISP_HOR_RES AMOLED_1IN75_WIDTH
#define DISP_VER_RES AMOLED_1IN75_HEIGHT

// Partial draw buffer, not a full 466x466 frame -- same tradeoff as the
// sibling cyberdeck project (see its main.c for the full rationale):
// this board's PSRAM isn't initialized here, and a full frame at
// LV_COLOR_DEPTH=16 would eat ~434KB of the RP2350's 520KB of SRAM.
// LVGL transparently splits any larger invalidated area across multiple
// flush_cb calls, so this is a size tradeoff, not a functional one.
#define DRAW_BUF_ROWS 60

static lv_disp_drv_t s_disp_drv;
static lv_disp_draw_buf_t s_disp_buf;
static lv_indev_drv_t s_indev_drv;
static struct repeating_timer s_lvgl_tick_timer;

static void dma_handler(void)
{
    if (dma_channel_get_irq0_status(dma_tx)) {
        dma_channel_acknowledge_irq0(dma_tx);
        QSPI_Deselect(qspi);
        lv_disp_flush_ready(&s_disp_drv);
    }
}

static void disp_flush_cb(lv_disp_drv_t *disp, const lv_area_t *area, lv_color_t *color_p)
{
    (void)disp;
    AMOLED_1IN75_SetWindows(area->x1, area->y1, area->x2 + 1, area->y2 + 1);
    QSPI_Select(qspi);
    QSPI_Pixel_Write(qspi, 0x2c);

    // Pin the shared DMA config's direction explicitly before every
    // flush rather than relying on some earlier call having last left it
    // in TX mode -- same defensive move the vendored AMOLED driver's own
    // Clear/Display functions make.
    channel_config_set_dreq(&c, pio_get_dreq(qspi.pio, qspi.sm, true));
    dma_channel_configure(dma_tx, &c,
                           &qspi.pio->txf[qspi.sm],
                           color_p,
                           ((area->x2 + 1 - area->x1) * (area->y2 + 1 - area->y1)) * 2,
                           true);
}

static bool lvgl_tick_timer_cb(struct repeating_timer *t)
{
    (void)t;
    lv_tick_inc(5);
    return true;
}

static void lvgl_display_init(void)
{
    lv_init();

    lv_color_t *buf0 = (lv_color_t *)malloc(DISP_HOR_RES * DRAW_BUF_ROWS * sizeof(lv_color_t));
    if (!buf0) {
        panic("actmon-dash: failed to allocate %d-byte LVGL draw buffer",
              (int)(DISP_HOR_RES * DRAW_BUF_ROWS * sizeof(lv_color_t)));
    }
    lv_disp_draw_buf_init(&s_disp_buf, buf0, NULL, DISP_HOR_RES * DRAW_BUF_ROWS);

    lv_disp_drv_init(&s_disp_drv);
    s_disp_drv.flush_cb = disp_flush_cb;
    s_disp_drv.draw_buf = &s_disp_buf;
    s_disp_drv.hor_res = DISP_HOR_RES;
    s_disp_drv.ver_res = DISP_VER_RES;
    lv_disp_drv_register(&s_disp_drv);

    lv_indev_drv_init(&s_indev_drv);
    s_indev_drv.type = LV_INDEV_TYPE_POINTER;
    s_indev_drv.read_cb = touch_input_read_cb;
    lv_indev_drv_register(&s_indev_drv);

    // AMOLED_1IN75_Clear(), called earlier in main() while DMA_IRQ_0 was
    // still disabled, already ran DMA transfers on this same channel --
    // the raw completion bit latches independent of whether the IRQ was
    // enabled, so it must be cleared here or enabling the IRQ below would
    // immediately fire dma_handler() for a transfer that isn't a real
    // LVGL flush.
    dma_channel_acknowledge_irq0(dma_tx);
    dma_channel_set_irq0_enabled(dma_tx, true);
    irq_set_exclusive_handler(DMA_IRQ_0, dma_handler);
    irq_set_enabled(DMA_IRQ_0, true);

    add_repeating_timer_ms(5, lvgl_tick_timer_cb, NULL, &s_lvgl_tick_timer);
}

// If the host never configures this device, nothing upstream (the Mac
// companion daemon, tud_cdc_connected(), any of it) can ever come to life
// -- macOS won't even offer a serial port to open. Observed in practice:
// this board staying bus-powered and its firmware never actually
// restarting (the display keeps running) across the Mac's own
// shutdown/restart, yet the USB link comes back wedged and unconfigured
// -- something about the port's power/signaling during that transition
// leaves the RP2350's USB peripheral in a state the host never finishes
// enumerating, and normally only a physical unplug/replug clears it.
// This self-heals it in two stages instead: first a soft USB
// disconnect/reconnect (invisible to the display -- just toggles the
// host-facing pull-up so the host notices a fresh attach and
// re-enumerates), and if the host still hasn't configured the device
// after a further grace period, a full reboot as a last resort, which
// -- unlike the soft reset -- is guaranteed to reset the USB peripheral
// hardware itself to a clean slate, exactly as a physical replug would.
#define USB_SOFT_RESET_MS   30000
#define USB_HARD_REBOOT_MS  90000

static void usb_health_task(void)
{
    static bool unmounted_since_valid = false;
    static uint32_t unmounted_since_ms = 0;
    static bool soft_reset_tried = false;

    if (tud_mounted()) {
        unmounted_since_valid = false;
        soft_reset_tried = false;
        return;
    }

    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (!unmounted_since_valid) {
        unmounted_since_ms = now;
        unmounted_since_valid = true;
        return;
    }

    uint32_t down_for_ms = now - unmounted_since_ms;

    if (!soft_reset_tried && down_for_ms >= USB_SOFT_RESET_MS) {
        soft_reset_tried = true;
        tud_disconnect();
        sleep_ms(250); // give the host time to register the drop before re-asserting
        tud_connect();
        return;
    }

    if (down_for_ms >= USB_HARD_REBOOT_MS) {
        watchdog_reboot(0, 0, 0);
    }
}

int main(void)
{
    // Must run before msc_disk_init(): DEV_Module_Init() raises clk_peri
    // from its 150MHz boot default to 200MHz. spi_set_baudrate() (called
    // inside the SD card bring-up below) computes its clock dividers from
    // clk_peri's frequency at call time and never recomputes them --
    // running the SD init first meant its dividers were chosen for
    // 150MHz and then silently rode the clock change up to a faster,
    // out-of-margin SPI rate once DEV_Module_Init() ran afterward.
    DEV_Module_Init();

    // Composite CDC+MSC device (see usb/usb_descriptors.c) -- unlike the
    // original CDC-only version of this project, this now needs a
    // second USB class (Mass Storage, for the SD card) that
    // pico_enable_stdio_usb() can't provide, so USB is brought up by
    // hand instead: msc_disk_init() first (the SD card should be ready
    // before a host can possibly ask to read it), then tusb_init(), then
    // an explicit tud_task() in the main loop below -- the SDK's
    // stdio_usb backend used to service that on its own low-priority
    // IRQ, which hand-rolled TinyUSB doesn't do for you.
    msc_disk_init();
    tusb_init();

    QSPI_GPIO_Init(qspi);
    QSPI_PIO_Init(qspi);
    QSPI_4Wrie_Mode(&qspi);

    AMOLED_1IN75_Init();
    AMOLED_1IN75_SetBrightness(60);
    AMOLED_1IN75_Clear(BLACK);

    touch_input_init();
    serial_link_init();

    lvgl_display_init();
    ui_dashboard_init();

    sys_stats_t stats;
    while (1) {
        tud_task();
        usb_health_task();
        lv_timer_handler();
        if (serial_link_poll(&stats)) {
            ui_dashboard_update(&stats);
        }
        ui_dashboard_task();
    }

    return 0;
}
