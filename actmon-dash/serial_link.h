#ifndef _SERIAL_LINK_H_
#define _SERIAL_LINK_H_

#include <stdbool.h>
#include <stdint.h>

// Fixed-size text fields, not raw numbers: the Mac companion pre-formats
// everything (rounded percentages, human-readable byte rates like
// "12.3MB/s", a truncated app name) so this board never has to link
// float-formatting printf or guess unit thresholds -- it only ever
// composes these strings into label text. See the top of serial_link.c
// for the exact line grammar.
#define SL_FIELD_MAX   20
#define SL_APPNAME_MAX 24

typedef struct {
    char cpu_pct[SL_FIELD_MAX];    // e.g. "42"
    char ram_pct[SL_FIELD_MAX];    // e.g. "61"
    char disk_pct[SL_FIELD_MAX];   // e.g. "55"
    char disk_read[SL_FIELD_MAX];  // e.g. "12.3MB/s"
    char disk_write[SL_FIELD_MAX]; // e.g. "3.1MB/s"
    char net_read[SL_FIELD_MAX];   // e.g. "850KB/s"
    char net_write[SL_FIELD_MAX];  // e.g. "120KB/s"
    char energy_app[SL_APPNAME_MAX]; // e.g. "Google Chrome"
    char energy_val[SL_FIELD_MAX]; // e.g. "8.4"
    char mem_pressure[SL_FIELD_MAX]; // e.g. "8"
    // Bit i set = the wedge at ui_dashboard.c's W_* enum value i is over
    // its threshold -- NOT this file's sl_button_t order below, which
    // differs (MEMPRESSURE was appended there, not inserted after RAM).
    // The Mac companion's ALERT_BIT_* constants are hand-kept in sync
    // with ui_dashboard.c's enum; there's no name-based lookup on either
    // end.
    uint8_t alert_bits;
} sys_stats_t;

// One-line codes sent back to the Mac on a tile tap -- see README for the
// full protocol and how the companion daemon maps each to an Activity
// Monitor tab.
typedef enum {
    SL_BTN_CPU,
    SL_BTN_RAM,
    SL_BTN_DISK,
    SL_BTN_DISKIO,
    SL_BTN_NET,
    SL_BTN_ENERGY,
    SL_BTN_MEMPRESSURE,
} sl_button_t;

// Call once at startup, after stdio_init_all().
void serial_link_init(void);

// True exactly once after the Mac sends the "R|RESTART" command line --
// a manual, on-demand trigger for the PMIC hardware restart (see
// pmic_hard_restart()), so the restart path can be exercised and
// observed deliberately rather than only firing from automatic recovery
// logic. Cleared by reading it.
bool serial_link_take_restart_request(void);

// Non-blocking: drains whatever bytes are currently available from the
// Mac over USB CDC, assembling them into lines. Call every main-loop
// iteration. Returns true (and fills *out) exactly on the iteration a
// complete, valid "S|..." stats line finished parsing -- most calls
// return false with *out untouched.
bool serial_link_poll(sys_stats_t *out);

// Fire-and-forget: sends "B|<CODE>\n" for the given button. There's no
// ack -- the Mac daemon either sees it and switches Activity Monitor's
// tab, or (companion not running / not connected) it's simply lost, same
// as a keypress typed into an unplugged keyboard.
void serial_link_send_button(sl_button_t btn);

#endif
