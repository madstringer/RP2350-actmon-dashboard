#ifndef _MSC_DISK_H_
#define _MSC_DISK_H_

// Brings up the SD card so it's ready by the time the USB host (a Mac)
// sends its first SCSI command. Call once at startup, before tusb_init().
void msc_disk_init(void);

// Retries SD bring-up if it hasn't succeeded yet. Call from the main
// loop -- never from a USB callback, see msc_disk.c.
void msc_disk_task(void);

#endif
