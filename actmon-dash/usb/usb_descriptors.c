#include <string.h>
#include "tusb.h"
#include "pico/unique_id.h"
#include "pico/usb_reset.h"

// This device exposes two interfaces over one USB-C connection: a CDC
// ACM port (the stats/button-press link to the Mac companion daemon --
// see serial_link.c) and an MSC (Mass Storage) interface that presents
// the board's microSD card as a mountable drive, so the companion
// installer travels with the board itself onto any Mac. Same reason as
// the sibling cyberdeck project's usb/usb_descriptors.c gives for its
// own CDC+HID combination: pico_enable_stdio_usb() vendors a fixed
// CDC-only descriptor set that can't coexist with a second class.

enum {
    ITF_NUM_CDC = 0,
    ITF_NUM_CDC_DATA,
    ITF_NUM_MSC,
    // Vendor-specific, endpoint-less interface that lets picotool (or a
    // plain 1200-baud open/close on the CDC port) reboot the board into
    // BOOTSEL mode over USB -- pico_enable_stdio_usb() includes this for
    // free; hand-rolled descriptors need it added explicitly (see
    // pico_usb_reset's own usb_reset.h for the integration steps this
    // follows). Without it, flashing new firmware requires physically
    // holding the BOOTSEL button.
    ITF_NUM_RESET,
    ITF_NUM_TOTAL
};

#define EPNUM_CDC_NOTIF 0x81
#define EPNUM_CDC_OUT   0x02
#define EPNUM_CDC_IN    0x82
#define EPNUM_MSC_OUT   0x03
#define EPNUM_MSC_IN    0x83

//--------------------------------------------------------------------+
// Device Descriptor
//--------------------------------------------------------------------+

static tusb_desc_device_t const desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,

    // Use Interface Association Descriptor (IAD) for the CDC interfaces;
    // required for composite devices with more than one CDC-adjacent function.
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,

    // Same VID/PID the Pico SDK's default pico_enable_stdio_usb()
    // descriptors produced -- kept identical, along with the serial
    // number below, so the Mac companion's existing board-matching
    // (activity_bridge.py's BOARD_VID/BOARD_PID/BOARD_SERIAL) doesn't
    // need to change just because this project switched to hand-rolled
    // descriptors to add the MSC class stdio_usb can't support.
    .idVendor           = 0x2E8A,
    .idProduct          = 0x0009,
    .bcdDevice          = 0x0100,

    .iManufacturer      = 0x01,
    .iProduct           = 0x02,
    .iSerialNumber      = 0x03,

    .bNumConfigurations = 0x01
};

uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *)&desc_device;
}

//--------------------------------------------------------------------+
// Configuration Descriptor
//--------------------------------------------------------------------+

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MSC_DESC_LEN + TUD_RPI_RESET_DESC_LEN)

static uint8_t const desc_configuration[] = {
    // bMaxPower: 500mA, the standard ceiling for a bus-powered USB 2.0
    // device that doesn't negotiate more -- see the sibling cyberdeck
    // project's usb_descriptors.c for why under-declaring this caused
    // real port-compatibility problems there.
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0x00, 500),

    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, 4, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, 64),
    // The descriptor's wMaxPacketSize must be the actual USB-full-speed
    // bulk-endpoint limit (64 bytes) -- NOT CFG_TUD_MSC_EP_BUFSIZE (512),
    // which only sizes TinyUSB's internal transfer buffer in tusb_config.h.
    // The RP2350's USB peripheral is full-speed only (no high-speed PHY),
    // so a 512-byte bulk endpoint is an invalid descriptor; macOS enforces
    // this strictly enough that it silently refused the whole composite
    // config (both interfaces, not just MSC) rather than only rejecting MSC.
    TUD_MSC_DESCRIPTOR(ITF_NUM_MSC, 5, EPNUM_MSC_OUT, EPNUM_MSC_IN, 64),

    TUD_RPI_RESET_DESCRIPTOR(ITF_NUM_RESET, 6),
};

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return desc_configuration;
}

//--------------------------------------------------------------------+
// String Descriptors
//--------------------------------------------------------------------+

static char const *string_desc_arr[] = {
    (const char[]){0x09, 0x04},     // 0: supported language = English (0x0409)
    "Raspberry Pi",                 // 1: Manufacturer
    "Activity Monitor Dashboard",   // 2: Product
    NULL,                           // 3: Serial -- filled in dynamically below, not a literal
    "Stats Link",                   // 4: CDC interface
    "Installer Drive",              // 5: MSC interface
    "Reset",                        // 6: vendor reset interface
};

// Same 16-hex-char unique-chip-ID format pico_enable_stdio_usb() used to
// generate this device's serial number automatically -- reproduced by
// hand here since hand-rolled descriptors don't get that for free.
// Fetched lazily (once) rather than at static-init time, since
// pico_get_unique_board_id_string() reads OTP and there's no strict
// requirement it be called before main() the way pico_unique_id's own
// static initializer runs.
static char s_serial_str[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
static uint16_t desc_str[32];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    size_t chr_count;

    if (index == 0) {
        memcpy(&desc_str[1], string_desc_arr[0], 2);
        chr_count = 1;
    } else {
        const char *str;
        if (index == 3) {
            if (s_serial_str[0] == '\0') {
                pico_get_unique_board_id_string(s_serial_str, sizeof(s_serial_str));
            }
            str = s_serial_str;
        } else {
            if (index >= sizeof(string_desc_arr) / sizeof(string_desc_arr[0])) {
                return NULL;
            }
            str = string_desc_arr[index];
        }

        chr_count = strlen(str);
        size_t const max_count = sizeof(desc_str) / sizeof(desc_str[0]) - 1;
        if (chr_count > max_count) {
            chr_count = max_count;
        }

        for (size_t i = 0; i < chr_count; i++) {
            desc_str[1 + i] = str[i];
        }
    }

    desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));

    return desc_str;
}
