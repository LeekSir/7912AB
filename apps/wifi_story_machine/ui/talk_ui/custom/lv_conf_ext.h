// SPDX-License-Identifier: MIT
// Copyright 2023 NXP
/*
 * lv_conf_ext.h for custom lvconf file.
 * Created on: Feb 8, 2023
 * example : 
 *	#undef LV_FONT_FMT_TXT_LARGE
 *  #define LV_FONT_FMT_TXT_LARGE 1
 */
 
#ifndef LV_CONF_EXT_H
#define LV_CONF_EXT_H


/* common code  begin  */

/* 以下开关在 IDE 重新 Generate Code 时可能被 lv_conf.h 重置，
 * 在此（custom 保留区，不被覆盖）统一重新打开。 */
#undef  LV_USE_KEYBOARD
#define LV_USE_KEYBOARD 1

#undef  LV_USE_DROPDOWN
#define LV_USE_DROPDOWN 1

#undef  LV_USE_TEXTAREA
#define LV_USE_TEXTAREA 1

#undef  LV_USE_BTNMATRIX
#define LV_USE_BTNMATRIX 1

/* 调试用：LVGL 自身屏幕快照（custom.c 里 SHOT_DEBUG 打开时导出 BMP 校验界面） */
#undef  LV_USE_SNAPSHOT
#define LV_USE_SNAPSHOT 1

/* 缩放/透明度（transform_zoom / opa）走 layer 渲染，必须打开透明屏支持，
 * 否则 lv_draw_sw_layer.c 里的判断会直接返回 NULL，控件完全不显示。 */
#undef  LV_COLOR_SCREEN_TRANSP
#define LV_COLOR_SCREEN_TRANSP 1

/* 内置 montserrat：自带 FontAwesome 图标字形（LV_SYMBOL_xxx）+ ASCII，
 * 表盘/设置页的图标与小号数值用它，中文仍用 lv_font_watch_20。 */
#undef  LV_FONT_MONTSERRAT_14
#define LV_FONT_MONTSERRAT_14 1

#undef  LV_FONT_MONTSERRAT_24
#define LV_FONT_MONTSERRAT_24 1

/* 轮盘条目左侧 34px 小圆里用 */
#undef  LV_FONT_MONTSERRAT_20
#define LV_FONT_MONTSERRAT_20 1

/* 蜂窝图标里的实心符号用 28px，圆底 60px 才收得住 */
#undef  LV_FONT_MONTSERRAT_28
#define LV_FONT_MONTSERRAT_28 1

#undef  LV_FONT_MONTSERRAT_32
#define LV_FONT_MONTSERRAT_32 1

/* 时钟表盘的大号数字用 */
#undef  LV_FONT_MONTSERRAT_48
#define LV_FONT_MONTSERRAT_48 1

/* common code end */

/* 画布（GUI Guider）里控件使用 simsun 字体族，Generate Code 后会生成
 * 对 lv_font_simsun_12/14/16 的引用，但 generated/guider_fonts 下没有对应字体，
 * 会导致链接 undefined reference。这里统一映射到自建中文字体 lv_font_cn_16。 */
struct _lv_font_t;
extern const struct _lv_font_t lv_font_cn_16;

#define lv_font_simsun_12 lv_font_cn_16
#define lv_font_simsun_14 lv_font_cn_16
#define lv_font_simsun_16 lv_font_cn_16
#define lv_font_simsun_18 lv_font_cn_16
#define lv_font_simsun_20 lv_font_cn_16


#if LV_USE_GUIDER_SIMULATOR
/* code for simulator begin  */


/* code for simulator end */
#else
/* code for board begin */


/* code for board end */	
#endif



#endif  /* LV_CONF_EXT_H */	