/*
* Copyright 2026 NXP
* NXP Confidential and Proprietary. This software is owned or controlled by NXP and may only be used strictly in
* accordance with the applicable license terms. By expressly accepting such terms or by downloading, installing,
* activating and/or otherwise using the software, you are agreeing that you have read, and that you agree to
* comply with and are bound by, such license terms.  If you do not agree to be bound by the applicable license
* terms, then you may not retain, install, activate or otherwise use the software.
*/

#include "lvgl.h"
#include <stdio.h>
#include "gui_guider.h"
#include "events_init.h"
#include "widgets_init.h"
#include "custom.h"


void setup_scr_screen(lv_ui *ui)
{
	//Write codes screen
	ui->screen = lv_obj_create(NULL);
	lv_obj_set_size(ui->screen, 296, 240);

	//Write style for screen, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen, lv_color_hex(0x202634), LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key11
	ui->screen_btn_key11 = lv_btn_create(ui->screen);
	ui->screen_btn_key11_label = lv_label_create(ui->screen_btn_key11);
	lv_label_set_text(ui->screen_btn_key11_label, "退格");
	lv_label_set_long_mode(ui->screen_btn_key11_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key11_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key11, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key11, 183, 194);
	lv_obj_set_size(ui->screen_btn_key11, 64, 30);

	//Write style for screen_btn_key11, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key11, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key11, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key11, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key11, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key11, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key11, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key11, &lv_font_simsun_12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key11, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key10
	ui->screen_btn_key10 = lv_btn_create(ui->screen);
	ui->screen_btn_key10_label = lv_label_create(ui->screen_btn_key10);
	lv_label_set_text(ui->screen_btn_key10_label, "0");
	lv_label_set_long_mode(ui->screen_btn_key10_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key10_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key10, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key10, 116, 194);
	lv_obj_set_size(ui->screen_btn_key10, 64, 30);

	//Write style for screen_btn_key10, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key10, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key10, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key10, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key10, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key10, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key10, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key10, &lv_font_simsun_14, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key10, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key9
	ui->screen_btn_key9 = lv_btn_create(ui->screen);
	ui->screen_btn_key9_label = lv_label_create(ui->screen_btn_key9);
	lv_label_set_text(ui->screen_btn_key9_label, "123");
	lv_label_set_long_mode(ui->screen_btn_key9_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key9_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key9, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key9, 49, 194);
	lv_obj_set_size(ui->screen_btn_key9, 64, 30);

	//Write style for screen_btn_key9, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key9, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key9, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key9, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key9, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key9, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key9, lv_color_hex(0x4C8DFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key9, &lv_font_simsun_12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key9, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key8
	ui->screen_btn_key8 = lv_btn_create(ui->screen);
	ui->screen_btn_key8_label = lv_label_create(ui->screen_btn_key8);
	lv_label_set_text(ui->screen_btn_key8_label, "9");
	lv_label_set_long_mode(ui->screen_btn_key8_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key8_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key8, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key8, 183, 161);
	lv_obj_set_size(ui->screen_btn_key8, 64, 30);

	//Write style for screen_btn_key8, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key8, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key8, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key8, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key8, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key8, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key8, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key8, &lv_font_simsun_14, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key8, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key7
	ui->screen_btn_key7 = lv_btn_create(ui->screen);
	ui->screen_btn_key7_label = lv_label_create(ui->screen_btn_key7);
	lv_label_set_text(ui->screen_btn_key7_label, "8");
	lv_label_set_long_mode(ui->screen_btn_key7_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key7_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key7, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key7, 116, 161);
	lv_obj_set_size(ui->screen_btn_key7, 64, 30);

	//Write style for screen_btn_key7, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key7, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key7, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key7, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key7, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key7, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key7, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key7, &lv_font_simsun_14, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key7, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key6
	ui->screen_btn_key6 = lv_btn_create(ui->screen);
	ui->screen_btn_key6_label = lv_label_create(ui->screen_btn_key6);
	lv_label_set_text(ui->screen_btn_key6_label, "7");
	lv_label_set_long_mode(ui->screen_btn_key6_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key6_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key6, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key6, 49, 161);
	lv_obj_set_size(ui->screen_btn_key6, 64, 30);

	//Write style for screen_btn_key6, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key6, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key6, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key6, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key6, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key6, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key6, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key6, &lv_font_simsun_14, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key6, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key5
	ui->screen_btn_key5 = lv_btn_create(ui->screen);
	ui->screen_btn_key5_label = lv_label_create(ui->screen_btn_key5);
	lv_label_set_text(ui->screen_btn_key5_label, "6");
	lv_label_set_long_mode(ui->screen_btn_key5_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key5_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key5, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key5, 183, 128);
	lv_obj_set_size(ui->screen_btn_key5, 64, 30);

	//Write style for screen_btn_key5, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key5, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key5, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key5, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key5, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key5, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key5, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key5, &lv_font_simsun_14, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key5, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key4
	ui->screen_btn_key4 = lv_btn_create(ui->screen);
	ui->screen_btn_key4_label = lv_label_create(ui->screen_btn_key4);
	lv_label_set_text(ui->screen_btn_key4_label, "5");
	lv_label_set_long_mode(ui->screen_btn_key4_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key4_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key4, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key4, 116, 128);
	lv_obj_set_size(ui->screen_btn_key4, 64, 30);

	//Write style for screen_btn_key4, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key4, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key4, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key4, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key4, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key4, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key4, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key4, &lv_font_simsun_14, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key4, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key3
	ui->screen_btn_key3 = lv_btn_create(ui->screen);
	ui->screen_btn_key3_label = lv_label_create(ui->screen_btn_key3);
	lv_label_set_text(ui->screen_btn_key3_label, "4");
	lv_label_set_long_mode(ui->screen_btn_key3_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key3_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key3, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key3, 49, 128);
	lv_obj_set_size(ui->screen_btn_key3, 64, 30);

	//Write style for screen_btn_key3, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key3, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key3, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key3, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key3, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key3, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key3, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key3, &lv_font_simsun_14, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key3, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key2
	ui->screen_btn_key2 = lv_btn_create(ui->screen);
	ui->screen_btn_key2_label = lv_label_create(ui->screen_btn_key2);
	lv_label_set_text(ui->screen_btn_key2_label, "3");
	lv_label_set_long_mode(ui->screen_btn_key2_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key2_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key2, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key2, 183, 95);
	lv_obj_set_size(ui->screen_btn_key2, 64, 30);

	//Write style for screen_btn_key2, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key2, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key2, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key2, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key2, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key2, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key2, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key2, &lv_font_simsun_14, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key2, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key1
	ui->screen_btn_key1 = lv_btn_create(ui->screen);
	ui->screen_btn_key1_label = lv_label_create(ui->screen_btn_key1);
	lv_label_set_text(ui->screen_btn_key1_label, "2");
	lv_label_set_long_mode(ui->screen_btn_key1_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key1_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key1, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key1, 116, 95);
	lv_obj_set_size(ui->screen_btn_key1, 64, 30);

	//Write style for screen_btn_key1, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key1, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key1, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key1, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key1, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key1, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key1, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key1, &lv_font_simsun_14, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key1, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_key0
	ui->screen_btn_key0 = lv_btn_create(ui->screen);
	ui->screen_btn_key0_label = lv_label_create(ui->screen_btn_key0);
	lv_label_set_text(ui->screen_btn_key0_label, "1");
	lv_label_set_long_mode(ui->screen_btn_key0_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_key0_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_key0, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_key0, 49, 95);
	lv_obj_set_size(ui->screen_btn_key0, 64, 30);

	//Write style for screen_btn_key0, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_key0, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_key0, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_key0, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_key0, 12, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_key0, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_key0, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_key0, &lv_font_simsun_14, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_key0, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_btn_conn
	ui->screen_btn_conn = lv_btn_create(ui->screen);
	ui->screen_btn_conn_label = lv_label_create(ui->screen_btn_conn);
	lv_label_set_text(ui->screen_btn_conn_label, "连接");
	lv_label_set_long_mode(ui->screen_btn_conn_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_conn_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_conn, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_conn, 216, 60);
	lv_obj_set_size(ui->screen_btn_conn, 64, 26);

	//Write style for screen_btn_conn, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_conn, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_btn_conn, lv_color_hex(0x4C8DFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_conn, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_conn, 10, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_conn, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_conn, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_conn, &lv_font_simsun_16, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_conn, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_ta_pwd
	ui->screen_ta_pwd = lv_textarea_create(ui->screen);
	lv_textarea_set_text(ui->screen_ta_pwd, "");
	lv_textarea_set_password_bullet(ui->screen_ta_pwd, "*");
	lv_textarea_set_password_mode(ui->screen_ta_pwd, true);
	lv_textarea_set_one_line(ui->screen_ta_pwd, true);
	lv_obj_set_pos(ui->screen_ta_pwd, 16, 60);
	lv_obj_set_size(ui->screen_ta_pwd, 196, 26);

	//Write style for screen_ta_pwd, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_text_color(ui->screen_ta_pwd, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_ta_pwd, &lv_font_simsun_16, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_letter_space(ui->screen_ta_pwd, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_ta_pwd, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_opa(ui->screen_ta_pwd, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_ta_pwd, lv_color_hex(0x2E3748), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_ta_pwd, 1, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_opa(ui->screen_ta_pwd, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_color(ui->screen_ta_pwd, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_side(ui->screen_ta_pwd, LV_BORDER_SIDE_FULL, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_ta_pwd, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_pad_top(ui->screen_ta_pwd, 3, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_pad_right(ui->screen_ta_pwd, 8, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_pad_left(ui->screen_ta_pwd, 8, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_ta_pwd, 10, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write style for screen_ta_pwd, Part: LV_PART_SCROLLBAR, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_ta_pwd, 255, LV_PART_SCROLLBAR|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_ta_pwd, lv_color_hex(0x2195f6), LV_PART_SCROLLBAR|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_ta_pwd, 0, LV_PART_SCROLLBAR|LV_STATE_DEFAULT);

	//Write codes screen_ddlist_ssid
	ui->screen_ddlist_ssid = lv_dropdown_create(ui->screen);
	lv_dropdown_set_options(ui->screen_ddlist_ssid, "Home-5G\nHome-2.4G\nGuest_Office\nvivo-AP\nXiaomi_2026\nTP-LINK_8821\nChinaNet-7X2K\nOPPO-WIFI\nRouter_New\nAirPort\nNetgear_4F\nHUAWEI-5G\nasus_2.4\nZTE_1001\nTenda_66\nD-Link_B8\nMobileHotspot\nLenovo_PC\nWiFi_Open\noffice_bb");
	lv_obj_set_pos(ui->screen_ddlist_ssid, 16, 30);
	lv_obj_set_size(ui->screen_ddlist_ssid, 264, 26);

	//Write style for screen_ddlist_ssid, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_text_color(ui->screen_ddlist_ssid, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_ddlist_ssid, &lv_font_simsun_16, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_ddlist_ssid, 1, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_opa(ui->screen_ddlist_ssid, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_color(ui->screen_ddlist_ssid, lv_color_hex(0x3A4354), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_side(ui->screen_ddlist_ssid, LV_BORDER_SIDE_FULL, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_pad_top(ui->screen_ddlist_ssid, 4, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_pad_left(ui->screen_ddlist_ssid, 8, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_pad_right(ui->screen_ddlist_ssid, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_ddlist_ssid, 10, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_opa(ui->screen_ddlist_ssid, 255, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_color(ui->screen_ddlist_ssid, lv_color_hex(0x2E3748), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_ddlist_ssid, 0, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write style state: LV_STATE_CHECKED for &style_screen_ddlist_ssid_extra_list_selected_checked
	static lv_style_t style_screen_ddlist_ssid_extra_list_selected_checked;
	ui_init_style(&style_screen_ddlist_ssid_extra_list_selected_checked);
	
	lv_style_set_text_color(&style_screen_ddlist_ssid_extra_list_selected_checked, lv_color_hex(0xFFFFFF));
	lv_style_set_text_font(&style_screen_ddlist_ssid_extra_list_selected_checked, &lv_font_simsun_16);
	lv_style_set_border_width(&style_screen_ddlist_ssid_extra_list_selected_checked, 0);
	lv_style_set_radius(&style_screen_ddlist_ssid_extra_list_selected_checked, 0);
	lv_style_set_bg_opa(&style_screen_ddlist_ssid_extra_list_selected_checked, 255);
	lv_style_set_bg_color(&style_screen_ddlist_ssid_extra_list_selected_checked, lv_color_hex(0x4C8DFF));
	lv_obj_add_style(lv_dropdown_get_list(ui->screen_ddlist_ssid), &style_screen_ddlist_ssid_extra_list_selected_checked, LV_PART_SELECTED|LV_STATE_CHECKED);

	//Write style state: LV_STATE_DEFAULT for &style_screen_ddlist_ssid_extra_list_main_default
	static lv_style_t style_screen_ddlist_ssid_extra_list_main_default;
	ui_init_style(&style_screen_ddlist_ssid_extra_list_main_default);
	
	lv_style_set_max_height(&style_screen_ddlist_ssid_extra_list_main_default, 120);
	lv_style_set_text_color(&style_screen_ddlist_ssid_extra_list_main_default, lv_color_hex(0xFFFFFF));
	lv_style_set_text_font(&style_screen_ddlist_ssid_extra_list_main_default, &lv_font_simsun_16);
	lv_style_set_border_width(&style_screen_ddlist_ssid_extra_list_main_default, 1);
	lv_style_set_border_opa(&style_screen_ddlist_ssid_extra_list_main_default, 255);
	lv_style_set_border_color(&style_screen_ddlist_ssid_extra_list_main_default, lv_color_hex(0x3A4354));
	lv_style_set_border_side(&style_screen_ddlist_ssid_extra_list_main_default, LV_BORDER_SIDE_FULL);
	lv_style_set_radius(&style_screen_ddlist_ssid_extra_list_main_default, 10);
	lv_style_set_bg_opa(&style_screen_ddlist_ssid_extra_list_main_default, 255);
	lv_style_set_bg_color(&style_screen_ddlist_ssid_extra_list_main_default, lv_color_hex(0x2E3748));
	lv_obj_add_style(lv_dropdown_get_list(ui->screen_ddlist_ssid), &style_screen_ddlist_ssid_extra_list_main_default, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write style state: LV_STATE_DEFAULT for &style_screen_ddlist_ssid_extra_list_scrollbar_default
	static lv_style_t style_screen_ddlist_ssid_extra_list_scrollbar_default;
	ui_init_style(&style_screen_ddlist_ssid_extra_list_scrollbar_default);
	
	lv_style_set_radius(&style_screen_ddlist_ssid_extra_list_scrollbar_default, 3);
	lv_style_set_bg_opa(&style_screen_ddlist_ssid_extra_list_scrollbar_default, 255);
	lv_style_set_bg_color(&style_screen_ddlist_ssid_extra_list_scrollbar_default, lv_color_hex(0x00ff00));
	lv_obj_add_style(lv_dropdown_get_list(ui->screen_ddlist_ssid), &style_screen_ddlist_ssid_extra_list_scrollbar_default, LV_PART_SCROLLBAR|LV_STATE_DEFAULT);

	//Write codes screen_btn_skip
	ui->screen_btn_skip = lv_btn_create(ui->screen);
	ui->screen_btn_skip_label = lv_label_create(ui->screen_btn_skip);
	lv_label_set_text(ui->screen_btn_skip_label, "跳过");
	lv_label_set_long_mode(ui->screen_btn_skip_label, LV_LABEL_LONG_WRAP);
	lv_obj_align(ui->screen_btn_skip_label, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_pad_all(ui->screen_btn_skip, 0, LV_STATE_DEFAULT);
	lv_obj_set_pos(ui->screen_btn_skip, 234, 6);
	lv_obj_set_size(ui->screen_btn_skip, 44, 22);

	//Write style for screen_btn_skip, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_bg_opa(ui->screen_btn_skip, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_border_width(ui->screen_btn_skip, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_btn_skip, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_btn_skip, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_btn_skip, lv_color_hex(0x9AA4B2), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_btn_skip, &lv_font_simsun_16, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_btn_skip, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Write codes screen_label_title
	ui->screen_label_title = lv_label_create(ui->screen);
	lv_label_set_text(ui->screen_label_title, "连接网络");
	lv_label_set_long_mode(ui->screen_label_title, LV_LABEL_LONG_WRAP);
	lv_obj_set_pos(ui->screen_label_title, 116, 6);
	lv_obj_set_size(ui->screen_label_title, 64, 20);

	//Write style for screen_label_title, Part: LV_PART_MAIN, State: LV_STATE_DEFAULT.
	lv_obj_set_style_border_width(ui->screen_label_title, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_radius(ui->screen_label_title, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_color(ui->screen_label_title, lv_color_hex(0xFFFFFF), LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_font(ui->screen_label_title, &lv_font_simsun_16, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_letter_space(ui->screen_label_title, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_line_space(ui->screen_label_title, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_text_align(ui->screen_label_title, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_bg_opa(ui->screen_label_title, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_pad_top(ui->screen_label_title, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_pad_right(ui->screen_label_title, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_pad_bottom(ui->screen_label_title, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_pad_left(ui->screen_label_title, 0, LV_PART_MAIN|LV_STATE_DEFAULT);
	lv_obj_set_style_shadow_width(ui->screen_label_title, 0, LV_PART_MAIN|LV_STATE_DEFAULT);

	//Update current screen layout.
	lv_obj_update_layout(ui->screen);

	
}
