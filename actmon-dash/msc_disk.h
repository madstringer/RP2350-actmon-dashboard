#ifndef _MSC_DISK_H_
#define _MSC_DISK_H_

// Brings up the SD card so it's ready by the time the USB host (a Mac)
// sends its first SCSI command. Call once at startup, before tusb_init().
void msc_disk_init(void);

#endif
