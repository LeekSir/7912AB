// SPDX-License-Identifier: MIT
/**
 * @file ui_theme.h
 * AI 音箱 UI 统一主题：配色 / 圆角 / 尺寸 / 字体。
 * 与 watch_ui.c 里的旧宏并存（旧宏只在该文件内使用）。
 */
#ifndef UI_THEME_H
#define UI_THEME_H

#include "lvgl.h"

/*********************
 *      配色
 *********************/
#define UI_BG       lv_color_hex(0x000000)   /* 深色基底 */
#define UI_TEXT     lv_color_hex(0xFFFFFF)   /* 主文字 */
#define UI_SUB      lv_color_hex(0x8E8E93)   /* 辅助文字 */
#define UI_CARD     lv_color_hex(0x1C1C1E)   /* 浅灰卡片 */
#define UI_HL       lv_color_hex(0x3A3A3C)   /* 卡片内高亮 / 分隔 */
#define UI_ACCENT   lv_color_hex(0x0A84FF)   /* 强调色 */
#define UI_ORANGE   lv_color_hex(0xFF9F0A)   /* Mic 静音 / 提醒 */
#define UI_GREEN    lv_color_hex(0x30D158)   /* 已连接 / 充满 */
#define UI_RED      lv_color_hex(0xFF453A)   /* 危险 / 低电量 */
#define UI_BLUE     lv_color_hex(0x5AC8FA)   /* 蓝牙浅蓝 */

/*********************
 *      圆角 / 尺寸
 *********************/
#define UI_W        296
#define UI_H        240

#define UI_R_CARD   14
#define UI_R_BTN    18
#define UI_R_DLG    20

/*********************
 *      圆角屏安全区
 *  物理屏四角是圆弧（半径约 UI_CORNER_R），圆弧外的区域被裁掉，
 *  放在那里的控件既看不见也点不到。所有贴角控件必须内缩：
 *    距左右边 >= UI_SAFE_LR，距上下边 >= UI_SAFE_TB。
 *********************/
#define UI_CORNER_R   44
#define UI_SAFE_LR    36
#define UI_SAFE_TB    14

/*********************
 *      字体
 *********************/
extern const lv_font_t lv_font_watch_20;   /* 中文 + ASCII 20px */
extern const lv_font_t lv_font_watch_14;   /* 中文 + ASCII 14px */
extern const lv_font_t lv_font_cn_16;      /* 中文 + ASCII 16px */

#endif /* UI_THEME_H */
