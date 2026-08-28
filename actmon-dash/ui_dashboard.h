#ifndef _UI_DASHBOARD_H_
#define _UI_DASHBOARD_H_

#include "serial_link.h"

// Builds the seven-wedge cyberpunk stats dial plus the status ring on
// the active LVGL screen. Call once after lv_init() and the display
// driver are registered.
void ui_dashboard_init(void);

// Pushes a freshly parsed stats line into the tile labels and marks the
// link fresh. Call whenever serial_link_poll() returns true.
void ui_dashboard_update(const sys_stats_t *stats);

// Call every main-loop iteration: once no stats line has arrived for
// DASH_STALE_MS, turns the status ring red so a dropped/unplugged Mac
// connection reads as "stale," not as silently-frozen live numbers.
void ui_dashboard_task(void);

#endif
