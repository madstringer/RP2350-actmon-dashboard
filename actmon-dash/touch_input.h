#ifndef _TOUCH_INPUT_H_
#define _TOUCH_INPUT_H_

#include "lvgl.h"

// Sets up the CST9217 touch controller and its interrupt. Call once at
// startup, after DEV_Module_Init().
void touch_input_init(void);

// LVGL indev read callback: reports the current press state and last
// touched coordinates. Register with lv_indev_drv_t.read_cb.
void touch_input_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data);

#endif
