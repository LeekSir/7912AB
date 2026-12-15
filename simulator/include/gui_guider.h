#ifndef GUI_GUIDER_H
#define GUI_GUIDER_H

#include <stdbool.h>
#include "lvgl.h"

/* 实机上由 GUI Guider 生成；watch_ui.c 只用到这个类型本身 */
typedef struct {
    lv_obj_t *screen;
    bool screen_del;
} lv_ui;

#endif /* GUI_GUIDER_H */
