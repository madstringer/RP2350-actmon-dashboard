#include "pico/time.h"
#include "hardware/sync.h"
#include "DEV_Config.h"
#include "CST9217.h"
#include "AMOLED_1in75.h"
#include "touch_input.h"

// Ported from scrolling_message/touch_input.c on this same board, which
// went through four designs before landing here (see that file's header
// for the full history) -- the short version: this controller's INT line
// means "new data is ready," not "poll me whenever," and it doesn't
// reliably send an explicit "released" report, so both press *and*
// release need to be decided synchronously inside the interrupt itself.
// Polling on our own schedule, or deferring the I2C read to the main loop,
// each missed a real fraction of taps under fast repeated presses.
//
// Adapted here for LVGL's indev model: instead of that version's one-shot
// "did a new press happen since last poll" API, this reports a live
// pressed/released *level* every time LVGL's indev timer calls
// touch_input_read_cb -- LVGL's own click/press-lost logic handles the
// rest (including drags, via the coordinate updates while still held).
// A separate one-shot "a press started" latch (s_press_event_pending)
// guarantees LVGL sees at least one PRESSED sample per physical tap even
// if the finger already lifted before the next ~30ms LVGL poll -- without
// it, a full press-release cycle landing entirely inside one poll gap is
// invisible to a pure level read, silently dropping fast taps.
//
// The blocking I2C read inside the ISR is safe on this specific board
// because it's short (~400us) and this project is single-core (core1 is
// never launched) -- unlike the sibling scrolling_message project, which
// runs this same pattern safely by construction because its I2C read and
// its other interrupt sources (audio/DMA) are pinned to different cores.
// Here, that same ~400us can delay the DMA flush-ready and USB interrupts
// by up to that long per touch event; judged an acceptable tradeoff given
// how infrequent touch events are relative to those other interrupts'
// tolerances, but worth this explicit note rather than an unexamined
// carry-over of the original two-core justification.
#define BOUNCE_GUARD_US    (40 * 1000)
#define RELEASE_TIMEOUT_US (90 * 1000)

static volatile bool s_finger_down = false;
static volatile bool s_press_event_pending = false;
static volatile int s_tx = 0;
static volatile int s_ty = 0;
static volatile absolute_time_t s_last_state_change_time;

static void touch_irq_callback(uint gpio, uint32_t events)
{
    (void)events;
    if (gpio != TOUCH_INT_PIN) {
        return;
    }

    bool touched = CST9217_Read_Data() && CST9217.points > 0;
    absolute_time_t now = get_absolute_time();

    if (touched && !s_finger_down) {
        if (absolute_time_diff_us(s_last_state_change_time, now) > BOUNCE_GUARD_US) {
            uint32_t save = save_and_disable_interrupts();
            s_finger_down = true;
            s_press_event_pending = true;
            s_tx = CST9217.data[0].x;
            s_ty = CST9217.data[0].y;
            s_last_state_change_time = now;
            restore_interrupts(save);
        }
    } else if (touched && s_finger_down) {
        // Finger still down -- keep coordinates fresh so a drag tracks,
        // and refresh the timestamp so the release-timeout safety net
        // (below) measures time since the finger was last seen down, not
        // time since the original press started.
        uint32_t save = save_and_disable_interrupts();
        s_tx = CST9217.data[0].x;
        s_ty = CST9217.data[0].y;
        s_last_state_change_time = now;
        restore_interrupts(save);
    } else if (!touched && s_finger_down) {
        uint32_t save = save_and_disable_interrupts();
        s_finger_down = false;
        s_last_state_change_time = now;
        restore_interrupts(save);
    }
}

void touch_input_init(void)
{
    DEV_KEY_Config(TOUCH_INT_PIN);
    CST9217_Init();
    DEV_IRQ_SET(TOUCH_INT_PIN, GPIO_IRQ_EDGE_FALL, &touch_irq_callback);
}

void touch_input_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;

    uint32_t save = save_and_disable_interrupts();

    // Safety net: if this chip ever fails to send an explicit "released"
    // report, don't stay stuck thinking a finger is still down forever.
    if (s_finger_down &&
        absolute_time_diff_us(s_last_state_change_time, get_absolute_time()) > RELEASE_TIMEOUT_US) {
        s_finger_down = false;
    }

    int tx = s_tx;
    int ty = s_ty;
    bool pressed = s_finger_down;
    bool press_pending = s_press_event_pending;
    s_press_event_pending = false;

    restore_interrupts(save);

    // CST9217's mirror transform (466 - raw) can yield exactly 466 for an
    // extreme-edge touch -- one past the last valid pixel index.
    if (tx > AMOLED_1IN75_WIDTH - 1) {
        tx = AMOLED_1IN75_WIDTH - 1;
    }
    if (ty > AMOLED_1IN75_HEIGHT - 1) {
        ty = AMOLED_1IN75_HEIGHT - 1;
    }

    data->point.x = tx;
    data->point.y = ty;
    // A pending press latch always reports PRESSED at least once, even if
    // the finger already lifted before this poll -- guarantees LVGL sees
    // a press/release transition for every tap regardless of poll timing.
    data->state = (pressed || press_pending) ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
