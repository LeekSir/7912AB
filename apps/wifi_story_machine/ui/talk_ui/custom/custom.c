// SPDX-License-Identifier: MIT
// Copyright 2020 NXP

/**
 * @file custom.c
 *  过渡层：GUI Guider 画布（generated/）不再作为本机主界面。
 *  AI 音箱的全部页面（待机 / 播放 / AI 对话 / 闹钟 / 设置 / 配网 / OTA）
 *  都由 custom/watch_ui.c 在运行期构建，这里只负责把控制权交过去。
 */

/*********************
 *      INCLUDES
 *********************/
#include "lvgl.h"
#include "gui_guider.h"
#include "custom.h"

/**********************
 *   ENTRY
 **********************/
void custom_init(lv_ui *ui)
{
    /* 内部会建好所有屏并 lv_scr_load(scr_boot) 接管启动屏 */
    watch_ui_init(ui);
}
