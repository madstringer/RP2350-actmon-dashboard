/*****************************************************************************
* Minimal SD-over-SPI FatFs diskio backend for the RP2350-Touch-AMOLED-1.75's
* TF card slot.
*
* Waveshare ships a generic multi-board FatFs library in their 03_FatFs
* example that was never configured for this board's actual SD pins. Rather
* than adapt that ~30-file library, this ports the exact command sequence
* from Waveshare's own official MicroPython driver for this board
* (examples/MicroPython/01_SD/{boot.py,sdcard.py} in
* github.com/waveshareteam/RP2350-Touch-AMOLED-1.75) to C against the
* ChaN FatFs diskio.h interface -- same pins, same commands, same CRC
* constants, same v1/v2 card negotiation and addressing-mode logic.
*
* Reads use CMD18 (multi-block) so a multi-sector request is one command
* handshake instead of one per 512-byte block; there is no write support
* (FF_FS_READONLY=1 in ffconf.h, so ff.c never calls disk_write).
******************************************************************************/

#include <string.h>
#include "pico/stdlib.h"
#include "hardware/spi.h"
#include "hardware/gpio.h"
#include "ff.h"
#include "diskio.h"
#include "sd_diskio.h"

// Verified against examples/MicroPython/01_SD/boot.py for this board:
// SPI(id=0, sck=18, mosi=19, miso=20), CS on GPIO21.
#define SD_SPI_PORT   spi0
#define SD_PIN_SCK    18
#define SD_PIN_MOSI   19
#define SD_PIN_MISO   20
#define SD_PIN_CS     21

#define SD_CMD_TIMEOUT       100

#define R1_IDLE_STATE        (1u << 0)
#define R1_ILLEGAL_COMMAND   (1u << 2)

#define TOKEN_DATA           0xFE

static bool s_card_initialized = false;
// Address multiplier for CMD17/24: 512 for byte-addressed (SDSC/v1) cards,
// 1 for block-addressed (SDHC/SDXC/v2) cards -- mirrors sdcard.py's `cdv`.
static uint32_t s_cdv = 512;

static inline void sd_cs_low(void)  { gpio_put(SD_PIN_CS, 0); }
static inline void sd_cs_high(void) { gpio_put(SD_PIN_CS, 1); }

static inline uint8_t sd_spi_xfer(uint8_t out)
{
    uint8_t in = 0xFF;
    spi_write_read_blocking(SD_SPI_PORT, &out, &in, 1);
    return in;
}

// Sends an SD command frame and returns the R1 response byte. `final` extra
// 0xFF clock bytes are sent afterward (used by CMD8/CMD58 to clock out their
// R7/OCR trailing bytes, which -- matching the reference driver -- are
// discarded rather than parsed; see sd_card_init()). When `release` is
// false, CS is left asserted for a following data transfer (CMD17/18).
// `skip1` reads one throwaway byte right after the command frame, before
// polling for R1 -- needed only for CMD12 (STOP_TRANSMISSION), whose R1
// arrives one stuff byte later than usual while the card finishes flushing
// the last block of a multi-block read.
static uint8_t sd_cmd_ex(uint8_t cmd, uint32_t arg, uint8_t crc, int final, bool release, bool skip1)
{
    sd_cs_low();

    uint8_t frame[6] = {
        (uint8_t)(0x40 | cmd),
        (uint8_t)(arg >> 24), (uint8_t)(arg >> 16), (uint8_t)(arg >> 8), (uint8_t)arg,
        crc
    };
    spi_write_blocking(SD_SPI_PORT, frame, sizeof(frame));

    if (skip1) {
        sd_spi_xfer(0xFF);
    }

    uint8_t response = 0xFF;
    for (int i = 0; i < SD_CMD_TIMEOUT; i++) {
        response = sd_spi_xfer(0xFF);
        if ((response & 0x80) == 0) break;
    }

    for (int j = 0; j < final; j++) sd_spi_xfer(0xFF);

    if (release) {
        sd_cs_high();
        sd_spi_xfer(0xFF);
    }
    return response;
}

static inline uint8_t sd_cmd(uint8_t cmd, uint32_t arg, uint8_t crc, int final, bool release)
{
    return sd_cmd_ex(cmd, arg, crc, final, release, false);
}

static bool sd_card_init(void)
{
    spi_set_baudrate(SD_SPI_PORT, 400 * 1000);

    sd_cs_high();
    for (int i = 0; i < 16; i++) {
        uint8_t ff = 0xFF;
        spi_write_blocking(SD_SPI_PORT, &ff, 1);
    }

    uint8_t r1 = 0xFF;
    for (int i = 0; i < 5; i++) {
        r1 = sd_cmd(0, 0, 0x95, 0, true);
        if (r1 == R1_IDLE_STATE) break;
    }
    if (r1 != R1_IDLE_STATE) return false;

    r1 = sd_cmd(8, 0x01AA, 0x87, 4, true);
    if (r1 == R1_IDLE_STATE) {
        // Card supports CMD8 -> v2 (SDHC/SDXC) -> block addressing.
        bool ok = false;
        for (int i = 0; i < SD_CMD_TIMEOUT; i++) {
            sd_cmd(58, 0, 0, 4, true);
            sd_cmd(55, 0, 0, 0, true);
            r1 = sd_cmd(41, 0x40000000, 0, 0, true);
            if (r1 == 0) { ok = true; break; }
            sleep_ms(50);
        }
        if (!ok) return false;
        sd_cmd(58, 0, 0, 4, true);
        s_cdv = 1;
    } else if (r1 == (R1_IDLE_STATE | R1_ILLEGAL_COMMAND)) {
        // No CMD8 -> v1 (older SDSC, <=2GB) -> byte addressing.
        bool ok = false;
        for (int i = 0; i < SD_CMD_TIMEOUT; i++) {
            sd_cmd(55, 0, 0, 0, true);
            r1 = sd_cmd(41, 0, 0, 0, true);
            if (r1 == 0) { ok = true; break; }
            sleep_ms(50); // same per-retry budget as the v2 branch above -- real
                          // SDSC cards can need close to a second to leave idle
        }
        if (!ok) return false;
        s_cdv = 512;
    } else {
        return false;
    }

    if (sd_cmd(16, SD_SECTOR_SIZE, 0, 0, true) != 0) return false;

    // 12MHz was conservative; the mp3 player's periodic multi-sector
    // refills need to complete quickly to avoid audible dropouts, so push
    // this to a still-safe-for-generic-cards rate.
    spi_set_baudrate(SD_SPI_PORT, 20 * 1000 * 1000);
    return true;
}

// Waits for and consumes one data block (start token + `len` bytes + 2 CRC
// bytes) into buf. Does not touch CS. Shared by the CSD read (16 bytes)
// and the sector read paths (SD_SECTOR_SIZE bytes each).
static bool sd_receive_data_block(uint8_t *buf, size_t len)
{
    // Waiting a full sleep_ms(1) between polls (~1ms of dead time on every
    // iteration this token isn't ready yet) was adding up: a 20KB refill is
    // 40 of these waits, and console timing showed ~166ms for what a 20MHz
    // SPI bus should clock in a low-single-digit ms -- most of the gap was
    // this loop's own polling granularity, not the card's real per-block
    // prep time. Poll as fast as the SPI byte-exchange itself allows
    // instead, over the same real-time budget (SD_CMD_TIMEOUT ms) so a
    // genuinely slower card still gets the same grace period it always did.
    uint8_t token = 0xFF;
    absolute_time_t deadline = make_timeout_time_ms(SD_CMD_TIMEOUT);
    do {
        token = sd_spi_xfer(0xFF);
        if (token == TOKEN_DATA) break;
    } while (!time_reached(deadline));
    if (token != TOKEN_DATA) {
        return false;
    }

    spi_read_blocking(SD_SPI_PORT, 0xFF, buf, len);
    sd_spi_xfer(0xFF); // CRC lo, discarded (CRC checking not enabled)
    sd_spi_xfer(0xFF); // CRC hi, discarded
    return true;
}

// SEND_CSD (CMD9) -- reads the 16-byte Card-Specific Data register.
// FatFs itself never needed this (a mounted filesystem's own size comes
// from its boot sector, not the raw card capacity), but USB Mass Storage
// does: the host needs to know the true size of the block device before
// it can safely read the partition table/filesystem sitting on it.
static bool sd_read_csd(uint8_t csd[16])
{
    if (sd_cmd(9, 0, 0, 0, false) != 0) {
        sd_cs_high();
        return false;
    }
    bool ok = sd_receive_data_block(csd, 16);
    sd_cs_high();
    sd_spi_xfer(0xFF);
    return ok;
}

// Returns the card's total capacity in 512-byte sectors, for
// tud_msc_capacity_cb() (see msc_disk.c). Falls back to a small, known-
// safe size if the CSD can't be read or is a structure version this
// doesn't parse: an undersized answer just hides part of the card from
// the USB host, while an oversized one would let the host address
// sectors that don't exist -- the fallback deliberately errs toward the
// failure mode that's merely incomplete rather than the one that's wrong.
#define SD_CSD_FALLBACK_SECTORS 65536 // 32MB -- comfortably covers this project's own installer content

// A card's capacity can't change while it stays initialized, but re-reading
// the CSD register is a full SPI command + polling wait -- and this gets
// called on every USB READ CAPACITY the host issues (macOS re-queries this
// on mount/remount/periodic revalidation), on the same superloop as
// lv_timer_handler()/serial_link_poll() (see main.c). Cache it once
// computed; sd_diskio_invalidate_sector_count_cache() below clears it
// whenever the card is no longer known-good, so a later re-init (possibly
// with a different card) reads fresh.
static uint32_t s_cached_sector_count;
static bool s_sector_count_cached = false;

static void sd_diskio_invalidate_sector_count_cache(void)
{
    s_sector_count_cached = false;
}

uint32_t sd_diskio_get_sector_count(void)
{
    if (s_sector_count_cached) {
        return s_cached_sector_count;
    }

    uint8_t csd[16];
    if (!s_card_initialized || !sd_read_csd(csd)) {
        return SD_CSD_FALLBACK_SECTORS; // not cached -- worth retrying once the card's actually ready
    }

    uint32_t sectors;
    uint8_t csd_structure = (uint8_t)(csd[0] >> 6);
    if (csd_structure == 1) {
        // CSD version 2.0 (SDHC/SDXC): capacity = (C_SIZE + 1) * 512KB.
        uint32_t c_size = ((uint32_t)(csd[7] & 0x3F) << 16) | ((uint32_t)csd[8] << 8) | csd[9];
        sectors = (c_size + 1) * 1024u; // *512KB, in 512B sectors, == *1024
    } else if (csd_structure == 0) {
        // CSD version 1.0 (older byte-addressed SDSC cards): capacity =
        // (C_SIZE+1) * 2^(C_SIZE_MULT+2) * 2^READ_BL_LEN bytes.
        uint32_t c_size = (((uint32_t)csd[6] & 0x03) << 10) | ((uint32_t)csd[7] << 2) | (csd[8] >> 6);
        uint32_t c_size_mult = (uint32_t)((csd[9] & 0x03) << 1) | (csd[10] >> 7);
        uint32_t read_bl_len = (uint32_t)(csd[5] & 0x0F);
        uint64_t total_bytes = (uint64_t)(c_size + 1) << (c_size_mult + 2 + read_bl_len);
        sectors = (uint32_t)(total_bytes / SD_SECTOR_SIZE);
    } else {
        return SD_CSD_FALLBACK_SECTORS; // unparsed CSD version -- not cached, same reasoning as above
    }

    s_cached_sector_count = sectors;
    s_sector_count_cached = true;
    return sectors;
}

// Multi-block read (CMD18 ... CMD12): one command handshake for the whole
// transfer instead of one per 512-byte block, which matters a lot here --
// minimp3's periodic buffer refill reads tens of sectors at once, and
// FatFs itself may also request several contiguous sectors per f_read().
// Falls back to being called with count==1 from disk_read() for the last
// partial chunk, which still works correctly (CMD18 followed immediately
// by CMD12 after just one block).
static bool sd_read_multi_block(uint32_t block_num, uint8_t *buf, UINT count)
{
    uint32_t addr = block_num * s_cdv;
    if (sd_cmd(18, addr, 0, 0, false) != 0) {
        sd_cs_high();
        return false;
    }
    sd_cs_low();

    bool ok = true;
    for (UINT i = 0; i < count; i++) {
        if (!sd_receive_data_block(buf + (size_t)i * SD_SECTOR_SIZE, SD_SECTOR_SIZE)) {
            ok = false;
            break;
        }
    }

    sd_cmd_ex(12, 0, 0xFF, 0, true, true); // CMD12 (STOP_TRANSMISSION)

    return ok;
}

void sd_diskio_hw_init(void)
{
    spi_init(SD_SPI_PORT, 400 * 1000);
    gpio_set_function(SD_PIN_SCK, GPIO_FUNC_SPI);
    gpio_set_function(SD_PIN_MOSI, GPIO_FUNC_SPI);
    gpio_set_function(SD_PIN_MISO, GPIO_FUNC_SPI);

    gpio_init(SD_PIN_CS);
    gpio_set_dir(SD_PIN_CS, GPIO_OUT);
    gpio_put(SD_PIN_CS, 1);
}

DSTATUS disk_status(BYTE pdrv)
{
    (void)pdrv;
    return s_card_initialized ? 0 : STA_NOINIT;
}

// disk_initialize() runs on tud_msc_test_unit_ready_cb()'s call stack, on
// the same core and superloop as lv_timer_handler()/serial_link_poll()
// (see main.c) -- a full sd_card_init() attempt can block for several
// seconds (its ACMD41 retry loops sleep between tries), and a host like
// macOS re-polls TEST UNIT READY frequently. Without this cooldown, a
// missing/slow-to-init card would re-pay that multi-second cost on every
// single poll, freezing the display and starving the serial link.
#define SD_REINIT_COOLDOWN_MS 30000
static absolute_time_t s_last_init_attempt;
static bool s_init_attempted = false;

DSTATUS disk_initialize(BYTE pdrv)
{
    (void)pdrv;
    if (!s_card_initialized) {
        if (s_init_attempted &&
            absolute_time_diff_us(s_last_init_attempt, get_absolute_time()) < SD_REINIT_COOLDOWN_MS * 1000) {
            return STA_NOINIT; // too soon since the last attempt -- don't re-pay the multi-second init cost yet
        }
        s_last_init_attempt = get_absolute_time();
        s_init_attempted = true;
        s_card_initialized = sd_card_init();
    }
    return s_card_initialized ? 0 : STA_NOINIT;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    (void)pdrv;
    if (!s_card_initialized) return RES_NOTRDY;
    if (count == 0) return RES_OK;
    // One CMD18...CMD12 transaction for the whole request instead of one
    // CMD17 per 512-byte block -- this is the read path minimp3's periodic
    // multi-KB buffer refills go through, where per-block command overhead
    // was a meaningful chunk of the stall that caused choppy playback.
    if (!sd_read_multi_block((uint32_t)sector, buff, count)) {
        // A failed transfer can leave the SPI bus mid-transaction (the
        // card still streaming while a command frame gets clocked in
        // over it) with no way to resync short of a full re-init --
        // clearing this forces the next disk_initialize() to run
        // sd_card_init() again, whose leading 16 dummy 0xFF bytes + CMD0
        // reset re-establishes a clean SPI/card state instead of leaving
        // every subsequent read silently corrupted until a power cycle.
        s_card_initialized = false;
        sd_diskio_invalidate_sector_count_cache();
        return RES_ERROR;
    }
    return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    (void)pdrv; (void)buff; (void)sector; (void)count;
    return RES_WRPRT; // read-only volume (FF_FS_READONLY=1); never called by ff.c
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    (void)pdrv;
    switch (cmd) {
        case CTRL_SYNC:
            return RES_OK;
        case GET_SECTOR_SIZE:
            *(WORD *)buff = SD_SECTOR_SIZE;
            return RES_OK;
        default:
            return RES_PARERR;
    }
}
