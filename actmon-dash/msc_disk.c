#include <string.h>

#include "tusb.h"

#include "ff.h"
#include "diskio.h"
#include "sd_diskio.h"

#include "msc_disk.h"

// SD_SECTOR_SIZE comes from sd_diskio.h -- shared with sd_diskio.c so both
// files name the same constant instead of each carrying their own copy.

void msc_disk_init(void)
{
    sd_diskio_hw_init();
    disk_initialize(0); // brings the card up now, rather than waiting for the host's first SCSI command
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8], uint8_t product_id[16], uint8_t product_rev[4])
{
    (void)lun;
    // Padded with spaces (not NUL), matching the SCSI INQUIRY response
    // format every reference implementation/example uses -- these three
    // fields are fixed-width and space-padded, not C strings.
    memcpy(vendor_id, "ActMon  ", 8);
    memcpy(product_id, "SD Installer    ", 16);
    memcpy(product_rev, "1.0 ", 4);
}

// Reports the card's *already known* state and nothing more. This runs
// inside tud_task(), so it must never block: it previously called
// disk_initialize(), which re-runs sd_card_init() when the card isn't up,
// and that can spin for ~5s in its ACMD41 retry loop.
//
// The cost of that was not a slow mount, it was a dead board. With no
// host attached nothing calls this and the firmware runs fine, but the
// moment a Mac boots and starts issuing TEST UNIT READY the superloop
// spends most of its time inside this callback -- so lv_timer_handler()
// and touch stop running, and tud_task() itself is starved badly enough
// that enumeration never completes. The symptom is a hub port stuck at
// "connect" without "enable" and a frozen, unresponsive display.
//
// Bringing the card up (and retrying if it failed) is msc_disk_task()'s
// job, on the main loop where a long stall costs a dropped frame instead
// of the USB link.
bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    (void)lun;
    return disk_status(0) == 0; // cached flag only; FatFs convention: 0 means ready
}

// Retries card bring-up from the main loop. Rate limiting lives in
// disk_initialize() (SD_REINIT_COOLDOWN_MS), which is deliberately long
// enough that a card that never initializes leaves the loop mostly free
// rather than stalling it every cycle.
void msc_disk_task(void)
{
    if (disk_status(0) != 0) {
        disk_initialize(0);
    }
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size)
{
    (void)lun;
    *block_size = SD_SECTOR_SIZE;
    *block_count = sd_diskio_get_sector_count();
}

// Read-only volume (see tud_msc_is_writable_cb()) -- the installer only
// needs to be read off the card, never written back to, so this project
// never implements SD write support at all (sd_diskio.c's disk_write()
// already returns RES_WRPRT unconditionally, ported unchanged from the
// sibling scrolling_message project, which had the same read-only need).
bool tud_msc_is_writable_cb(uint8_t lun)
{
    (void)lun;
    return false;
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize)
{
    (void)lun;
    (void)offset; // always 0: CFG_TUD_MSC_EP_BUFSIZE equals the sector size, so a transfer is always sector-aligned
    // bufsize comes from the host's own CBW (dCBWDataTransferLength), which
    // TinyUSB doesn't validate as a multiple of the sector size -- a
    // non-aligned or out-of-range request must be rejected rather than
    // reporting success without actually filling `buffer`, or claiming
    // sectors past the end of the card.
    if (bufsize == 0 || bufsize % SD_SECTOR_SIZE != 0) {
        return -1;
    }
    uint32_t sector_count = bufsize / SD_SECTOR_SIZE;
    if ((uint64_t)lba + sector_count > sd_diskio_get_sector_count()) {
        return -1;
    }
    if (disk_read(0, (BYTE *)buffer, lba, sector_count) != RES_OK) {
        return -1;
    }
    return (int32_t)bufsize;
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize)
{
    (void)lun;
    (void)lba;
    (void)offset;
    (void)buffer;
    (void)bufsize;
    return -1; // never called in practice -- tud_msc_is_writable_cb() tells the host this LUN is read-only
}

// Catch-all for any SCSI command besides the ones with their own callback
// above (INQUIRY, TEST UNIT READY, READ CAPACITY, READ10, WRITE10) --
// msc_device.c's mscd_xfer_cb() calls this for everything else and links
// against it unconditionally, so it must exist even though this read-only
// disk has nothing useful to do for most of them (e.g. macOS's
// PREVENT_ALLOW_MEDIUM_REMOVAL before ejecting). Mirrors the minimal
// handler from TinyUSB's own msc_disk example.
int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const scsi_cmd[16], void *buffer, uint16_t bufsize)
{
    (void)lun;
    (void)buffer;
    (void)bufsize;

    switch (scsi_cmd[0]) {
        case SCSI_CMD_PREVENT_ALLOW_MEDIUM_REMOVAL:
            return 0;
        default:
            tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
            return -1;
    }
}
