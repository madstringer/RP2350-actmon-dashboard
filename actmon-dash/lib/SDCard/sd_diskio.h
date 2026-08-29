#ifndef _SD_DISKIO_H_
#define _SD_DISKIO_H_

// Minimal FatFs diskio backend for a microSD card in SPI mode, on SPI0 using
// this board's TF card slot pins (verified against Waveshare's own official
// MicroPython driver for this board, examples/MicroPython/01_SD/boot.py):
//   SCK = GPIO18, MOSI = GPIO19, MISO = GPIO20, CS = GPIO21 (manual GPIO)
// Ports that same command sequence (CMD0/CMD8/ACMD41/CMD58/CMD16/CMD17) to C,
// rather than pulling in a generic multi-board SD/FatFs library that was
// never configured for this board's pins.

#include <stdbool.h>
#include <stdint.h>

// The only block size this card is ever set up for (CMD16 in sd_card_init())
// or read in (sd_receive_data_block() in sd_diskio.c) -- shared with
// msc_disk.c so both files name the same constant instead of each
// carrying their own copy of the literal 512.
#define SD_SECTOR_SIZE 512

// Sets up the SPI0 peripheral and CS pin. Must be called once before any
// FatFs call (f_mount, f_open, ...) touches this volume. The actual SD card
// power-up/reset sequence runs lazily on FatFs's first disk access.
void sd_diskio_hw_init(void);

// Total card capacity in 512-byte sectors, read from the card's CSD
// register (CMD9) -- added for USB Mass Storage's tud_msc_capacity_cb(),
// which needs the real size of the underlying block device (FatFs itself
// never needed this, since a mounted volume's size comes from its own
// boot sector). disk_initialize() must have already been called
// successfully at least once.
uint32_t sd_diskio_get_sector_count(void);

#endif // !_SD_DISKIO_H_
