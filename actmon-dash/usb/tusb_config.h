#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

#ifdef __cplusplus
extern "C" {
#endif

// The RP2350 shares the same USB peripheral (and TinyUSB portable driver)
// as the RP2040, so this MCU id is correct on both (same reasoning as
// the sibling cyberdeck project's tusb_config.h).
#define CFG_TUSB_MCU              OPT_MCU_RP2040
#define CFG_TUSB_OS               OPT_OS_PICO
#define CFG_TUSB_RHPORT0_MODE     OPT_MODE_DEVICE

#ifndef CFG_TUSB_DEBUG
#define CFG_TUSB_DEBUG            0
#endif

#define CFG_TUD_ENDPOINT0_SIZE    64

// Device classes: CDC (the stats/button-press link to the Mac companion,
// unchanged in function from before) + MSC (exposes the microSD card's
// installer files as a mountable drive on any Mac -- see msc_disk.c).
// pico_enable_stdio_usb() can't be used alongside a second class, since
// it vendors its own fixed CDC-only descriptor set -- the same
// limitation the sibling cyberdeck project's tusb_config.h documents for
// its own CDC+HID combination. Hand-rolled instead, here for CDC+MSC.
#define CFG_TUD_CDC               1
#define CFG_TUD_MSC               1
#define CFG_TUD_HID               0
#define CFG_TUD_MIDI              0
#define CFG_TUD_VENDOR            0

#define CFG_TUD_CDC_RX_BUFSIZE    256
#define CFG_TUD_CDC_TX_BUFSIZE    256

// Matches the SD card's 512-byte sector size (see msc_disk.c) -- one
// sector moves per USB bulk transaction at this size.
#define CFG_TUD_MSC_EP_BUFSIZE    512

#ifdef __cplusplus
}
#endif

#endif
