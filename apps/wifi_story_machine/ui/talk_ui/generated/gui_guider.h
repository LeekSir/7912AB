/*
* Copyright 2026 NXP
* NXP Confidential and Proprietary. This software is owned or controlled by NXP and may only be used strictly in
* accordance with the applicable license terms. By expressly accepting such terms or by downloading, installing,
* activating and/or otherwise using the software, you are agreeing that you have read, and that you agree to
* comply with and are bound by, such license terms.  If you do not agree to be bound by the applicable license
* terms, then you may not retain, install, activate or otherwise use the software.
*/

#ifndef GUI_GUIDER_H
#define GUI_GUIDER_H
#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"

typedef struct
{
  
	lv_obj_t *screen;
	bool screen_del;
	lv_obj_t *screen_btn_key11;
	lv_obj_t *screen_btn_key11_label;
	lv_obj_t *screen_btn_key10;
	lv_obj_t *screen_btn_key10_label;
	lv_obj_t *screen_btn_key9;
	lv_obj_t *screen_btn_key9_label;
	lv_obj_t *screen_btn_key8;
	lv_obj_t *screen_btn_key8_label;
	lv_obj_t *screen_btn_key7;
	lv_obj_t *screen_btn_key7_label;
	lv_obj_t *screen_btn_key6;
	lv_obj_t *screen_btn_key6_label;
	lv_obj_t *screen_btn_key5;
	lv_obj_t *screen_btn_key5_label;
	lv_obj_t *screen_btn_key4;
	lv_obj_t *screen_btn_key4_label;
	lv_obj_t *screen_btn_key3;
	lv_obj_t *screen_btn_key3_label;
	lv_obj_t *screen_btn_key2;
	lv_obj_t *screen_btn_key2_label;
	lv_obj_t *screen_btn_key1;
	lv_obj_t *screen_btn_key1_label;
	lv_obj_t *screen_btn_key0;
	lv_obj_t *screen_btn_key0_label;
	lv_obj_t *screen_btn_conn;
	lv_obj_t *screen_btn_conn_label;
	lv_obj_t *screen_ta_pwd;
	lv_obj_t *screen_ddlist_ssid;
	lv_obj_t *screen_btn_skip;
	lv_obj_t *screen_btn_skip_label;
	lv_obj_t *screen_label_title;
	lv_obj_t *screen_2;
	bool screen_2_del;
	lv_obj_t *screen_2_btn_bubble;
	lv_obj_t *screen_2_btn_bubble_label;
	lv_obj_t *screen_2_label_state;
	lv_obj_t *screen_2_label_name;
	lv_obj_t *screen_2_btn_avatar;
	lv_obj_t *screen_2_btn_avatar_label;
	lv_obj_t *screen_2_btn_ring;
	lv_obj_t *screen_2_btn_ring_label;
	lv_obj_t *screen_2_btn_exit;
	lv_obj_t *screen_2_btn_exit_label;
}lv_ui;

void ui_init_style(lv_style_t * style);
void init_scr_del_flag(lv_ui *ui);
void setup_ui(lv_ui *ui);
extern lv_ui guider_ui;

void setup_scr_screen(lv_ui *ui);
void setup_scr_screen_2(lv_ui *ui);

LV_FONT_DECLARE(lv_font_simsun_12)
LV_FONT_DECLARE(lv_font_montserratMedium_16)
LV_FONT_DECLARE(lv_font_montserratMedium_12)
LV_FONT_DECLARE(lv_font_simsun_14)
LV_FONT_DECLARE(lv_font_simsun_16)


#ifdef __cplusplus
}
#endif
#endif
