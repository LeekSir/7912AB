// SPDX-License-Identifier: MIT
/**
 * @file ui_speaker.c
 * AI 音箱全局 UI 组件实现。
 *
 *   speaker_statusbar()        顶部状态栏（WiFi / 蓝牙 / Mic / 电量）
 *   speaker_toast()            非阻断轻浮条，2.5s 自动消失
 *   speaker_volume_overlay()   音量浮层，2.5s 自动消失
 *   speaker_confirm()          阻断式确认弹窗（遮罩 + 卡片 + 取消/确认）
 *
 * 说明：
 *   - 图标只用 montserrat_14（自带 FontAwesome）；中文文案用 watch_14 / watch_20。
 *   - 浮层全部挂在 lv_layer_top()，不占页面；弹窗遮罩自身可点击，从而吞掉下层事件。
 *   - 系统字库没有麦克风图标，这里用「胶囊 + 半圆弧 + 支杆」自绘，静音时加橙色斜杠。
 */
#include <string.h>
#include <stdio.h>
#include "ui_theme.h"
#include "ui_speaker.h"

/**********************
 *      全局状态
 **********************/
ui_state_t ui_st = {
    .vol       = 62,
    .mic_muted = false,
    .wifi_ok   = true,
    .bt_ok     = true,
    .batt_pct  = 62,
    .charging  = false,
    .src       = UI_SRC_BT,
    .alarm_on  = true,
};

/**********************
 *      状态栏
 **********************/
#define SB_MAX 16

typedef struct {
    lv_obj_t * wifi;
    lv_obj_t * bt;
    lv_obj_t * batt;
    lv_obj_t * mic_box;
    lv_obj_t * mic_cap;
    lv_obj_t * mic_arc;
    lv_obj_t * mic_stem;
    lv_obj_t * mic_slash;
} sb_widgets_t;

static sb_widgets_t sb_list[SB_MAX];
static uint8_t      sb_cnt;

/* 没有麦克风字形，自绘一个 16x16 的麦克风 */
static void mic_icon_make(lv_obj_t * parent, sb_widgets_t * w)
{
    lv_obj_t * box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 16, 16);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_pad_all(box, 0, 0);

    /* 胶囊（话筒头） */
    lv_obj_t * cap = lv_obj_create(box);
    lv_obj_remove_style_all(cap);
    lv_obj_set_size(cap, 6, 9);
    lv_obj_set_pos(cap, 5, 0);
    lv_obj_set_style_radius(cap, 3, 0);
    lv_obj_set_style_bg_opa(cap, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(cap, UI_TEXT, 0);

    /* 下半圆弧（支架） */
    lv_obj_t * arc = lv_arc_create(box);
    lv_obj_set_size(arc, 12, 12);
    lv_obj_set_pos(arc, 2, 3);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_set_style_arc_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_arc_width(arc, 2, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 0, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, UI_TEXT, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(arc, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_arc_set_bg_angles(arc, 0, 180);
    lv_arc_set_angles(arc, 0, 180);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);

    /* 支杆 */
    lv_obj_t * stem = lv_obj_create(box);
    lv_obj_remove_style_all(stem);
    lv_obj_set_size(stem, 2, 2);
    lv_obj_set_pos(stem, 7, 14);
    lv_obj_set_style_bg_opa(stem, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(stem, UI_TEXT, 0);

    /* 静音斜杠（默认隐藏） */
    lv_obj_t * slash = lv_obj_create(box);
    lv_obj_remove_style_all(slash);
    lv_obj_set_size(slash, 16, 2);
    lv_obj_align(slash, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(slash, 1, 0);
    lv_obj_set_style_bg_opa(slash, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(slash, UI_ORANGE, 0);
    lv_obj_set_style_transform_angle(slash, 450, 0);
    lv_obj_add_flag(slash, LV_OBJ_FLAG_HIDDEN);

    w->mic_box   = box;
    w->mic_cap   = cap;
    w->mic_arc   = arc;
    w->mic_stem  = stem;
    w->mic_slash = slash;
}

lv_obj_t * speaker_statusbar(lv_obj_t * parent)
{
    if(parent == NULL || sb_cnt >= SB_MAX) return NULL;

    lv_obj_t * bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, UI_W, 18);
    /* 圆角屏：状态栏不能贴顶，否则右上角电量会被弧角裁掉 */
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_pad_all(bar, 0, 0);

    sb_widgets_t * w = &sb_list[sb_cnt++];
    memset(w, 0, sizeof(*w));

    w->wifi = lv_label_create(bar);
    lv_obj_set_style_text_font(w->wifi, &lv_font_montserrat_14, 0);
    lv_label_set_text(w->wifi, LV_SYMBOL_WIFI);
    lv_obj_align(w->wifi, LV_ALIGN_RIGHT_MID, -92, 0);

    w->bt = lv_label_create(bar);
    lv_obj_set_style_text_font(w->bt, &lv_font_montserrat_14, 0);
    lv_label_set_text(w->bt, LV_SYMBOL_BLUETOOTH);
    lv_obj_align(w->bt, LV_ALIGN_RIGHT_MID, -72, 0);

    mic_icon_make(bar, w);
    lv_obj_align(w->mic_box, LV_ALIGN_RIGHT_MID, -50, 0);

    w->batt = lv_label_create(bar);
    lv_obj_set_style_text_font(w->batt, &lv_font_montserrat_14, 0);
    lv_label_set_text(w->batt, LV_SYMBOL_BATTERY_3);
    lv_obj_align(w->batt, LV_ALIGN_RIGHT_MID, -26, 0);

    speaker_statusbar_refresh();
    return bar;
}

void speaker_statusbar_refresh(void)
{
    const char * bsym;
    lv_color_t  bcol;

    if(ui_st.batt_pct <= 8)       bsym = LV_SYMBOL_BATTERY_EMPTY;
    else if(ui_st.batt_pct <= 25) bsym = LV_SYMBOL_BATTERY_1;
    else if(ui_st.batt_pct <= 45) bsym = LV_SYMBOL_BATTERY_2;
    else if(ui_st.batt_pct <= 70) bsym = LV_SYMBOL_BATTERY_3;
    else                          bsym = LV_SYMBOL_BATTERY_FULL;

    if(ui_st.charging)              bcol = UI_GREEN;
    else if(ui_st.batt_pct <= 20)   bcol = UI_RED;
    else                            bcol = UI_TEXT;

    for(uint8_t i = 0; i < sb_cnt; i++) {
        sb_widgets_t * w = &sb_list[i];
        if(w->wifi == NULL) continue;

        lv_obj_set_style_text_color(w->wifi, ui_st.wifi_ok ? UI_ACCENT : UI_SUB, 0);
        lv_obj_set_style_opa(w->wifi, ui_st.wifi_ok ? LV_OPA_COVER : LV_OPA_50, 0);

        lv_obj_set_style_text_color(w->bt, ui_st.bt_ok ? UI_BLUE : UI_SUB, 0);
        lv_obj_set_style_opa(w->bt, ui_st.bt_ok ? LV_OPA_COVER : LV_OPA_50, 0);

        lv_color_t mc = ui_st.mic_muted ? UI_ORANGE : UI_TEXT;
        lv_obj_set_style_bg_color(w->mic_cap, mc, 0);
        lv_obj_set_style_arc_color(w->mic_arc, mc, LV_PART_MAIN);
        lv_obj_set_style_bg_color(w->mic_stem, mc, 0);
        if(ui_st.mic_muted) lv_obj_clear_flag(w->mic_slash, LV_OBJ_FLAG_HIDDEN);
        else                lv_obj_add_flag(w->mic_slash, LV_OBJ_FLAG_HIDDEN);

        lv_label_set_text(w->batt, bsym);
        lv_obj_set_style_text_color(w->batt, bcol, 0);
    }
}

/**********************
 *      轻浮条
 **********************/
static lv_obj_t *  sp_toast;
static lv_timer_t * sp_toast_tmr;

static void sp_toast_hide_cb(lv_timer_t * t)
{
    lv_timer_del(t);
    sp_toast_tmr = NULL;
    if(sp_toast) lv_obj_add_flag(sp_toast, LV_OBJ_FLAG_HIDDEN);
}

void speaker_toast(const char * txt)
{
    if(txt == NULL) return;

    if(sp_toast == NULL) {
        sp_toast = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(sp_toast);
        lv_obj_set_style_bg_color(sp_toast, UI_CARD, 0);
        lv_obj_set_style_bg_opa(sp_toast, LV_OPA_90, 0);
        lv_obj_set_style_radius(sp_toast, 12, 0);
        lv_obj_set_style_pad_hor(sp_toast, 14, 0);
        lv_obj_set_style_pad_ver(sp_toast, 6, 0);
        lv_obj_clear_flag(sp_toast, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(sp_toast, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(sp_toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_align(sp_toast, LV_ALIGN_TOP_MID, 0, 8);

        lv_obj_t * l = lv_label_create(sp_toast);
        lv_obj_set_style_text_font(l, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(l, UI_TEXT, 0);
        lv_label_set_text(l, txt);
        lv_obj_center(l);
        lv_obj_add_flag(sp_toast, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_t * l = lv_obj_get_child(sp_toast, 0);
        if(l) {
            lv_label_set_text(l, txt);
            lv_obj_center(l);
        }
        lv_obj_set_size(sp_toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    }

    lv_obj_clear_flag(sp_toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(sp_toast);

    if(sp_toast_tmr) lv_timer_del(sp_toast_tmr);
    sp_toast_tmr = lv_timer_create(sp_toast_hide_cb, 2500, NULL);
}

/**********************
 *      音量浮层
 **********************/
static lv_obj_t *  sp_vol;
static lv_obj_t *  sp_vol_bar;
static lv_obj_t *  sp_vol_icon;
static lv_timer_t *sp_vol_tmr;

static void sp_vol_hide_cb(lv_timer_t * t)
{
    lv_timer_del(t);
    sp_vol_tmr = NULL;
    if(sp_vol) lv_obj_add_flag(sp_vol, LV_OBJ_FLAG_HIDDEN);
}

void speaker_volume_overlay(void)
{
    if(sp_vol == NULL) {
        sp_vol = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(sp_vol);
        lv_obj_set_size(sp_vol, 152, 40);
        lv_obj_align(sp_vol, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_bg_color(sp_vol, UI_CARD, 0);
        lv_obj_set_style_bg_opa(sp_vol, LV_OPA_80, 0);
        lv_obj_set_style_radius(sp_vol, 20, 0);
        lv_obj_clear_flag(sp_vol, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(sp_vol, LV_OBJ_FLAG_CLICKABLE);

        sp_vol_icon = lv_label_create(sp_vol);
        lv_obj_set_style_text_font(sp_vol_icon, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(sp_vol_icon, UI_TEXT, 0);
        lv_label_set_text(sp_vol_icon, LV_SYMBOL_VOLUME_MID);
        lv_obj_align(sp_vol_icon, LV_ALIGN_LEFT_MID, 14, 0);

        sp_vol_bar = lv_bar_create(sp_vol);
        lv_obj_set_size(sp_vol_bar, 84, 4);
        lv_obj_align(sp_vol_bar, LV_ALIGN_RIGHT_MID, -14, 0);
        lv_bar_set_range(sp_vol_bar, 0, 100);
        lv_obj_set_style_bg_color(sp_vol_bar, UI_HL, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(sp_vol_bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(sp_vol_bar, 2, LV_PART_MAIN);
        lv_obj_set_style_bg_color(sp_vol_bar, UI_TEXT, LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(sp_vol_bar, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_radius(sp_vol_bar, 2, LV_PART_INDICATOR);
        lv_obj_clear_flag(sp_vol_bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(sp_vol, LV_OBJ_FLAG_HIDDEN);
    }

    if(ui_st.vol <= 0)       lv_label_set_text(sp_vol_icon, LV_SYMBOL_MUTE);
    else if(ui_st.vol < 50)  lv_label_set_text(sp_vol_icon, LV_SYMBOL_VOLUME_MID);
    else                     lv_label_set_text(sp_vol_icon, LV_SYMBOL_VOLUME_MAX);

    lv_bar_set_value(sp_vol_bar, ui_st.vol, LV_ANIM_ON);

    lv_obj_clear_flag(sp_vol, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(sp_vol);

    if(sp_vol_tmr) lv_timer_del(sp_vol_tmr);
    sp_vol_tmr = lv_timer_create(sp_vol_hide_cb, 2500, NULL);
}

void speaker_volume_step(int delta)
{
    int32_t v = (int32_t)ui_st.vol + delta;
    if(v < 0)   v = 0;
    if(v > 100) v = 100;
    ui_st.vol = (uint8_t)v;
    speaker_volume_overlay();
}

/**********************
 *      确认弹窗
 **********************/
static lv_obj_t * sp_dlg;

static void sp_dlg_close(void)
{
    if(sp_dlg) {
        lv_obj_del(sp_dlg);
        sp_dlg = NULL;
    }
}

void speaker_dialog_close(void)
{
    sp_dlg_close();
}

static void sp_dlg_cancel_cb(lv_event_t * e)
{
    (void)e;
    sp_dlg_close();
}

static void sp_dlg_ok_cb(lv_event_t * e)
{
    void (*fn)(void) = (void (*)(void))lv_event_get_user_data(e);
    sp_dlg_close();
    if(fn) fn();
}

static lv_obj_t * dlg_btn_make(lv_obj_t * parent, const char * txt, uint32_t color,
                               lv_align_t align, lv_coord_t x,
                               lv_event_cb_t cb, void * user)
{
    lv_obj_t * b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 118, 34);
    lv_obj_align(b, align, x, 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(b, UI_HL, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, txt);
    lv_obj_center(l);

    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    return b;
}

void speaker_confirm(const char * title, const char * desc, void (*on_ok)(void))
{
    sp_dlg_close();

    /* 全屏遮罩：自身可点击，吞掉下层事件 */
    sp_dlg = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(sp_dlg);
    lv_obj_set_size(sp_dlg, UI_W, UI_H);
    lv_obj_set_pos(sp_dlg, 0, 0);
    lv_obj_set_style_bg_color(sp_dlg, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(sp_dlg, LV_OPA_60, 0);
    lv_obj_clear_flag(sp_dlg, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sp_dlg, LV_OBJ_FLAG_CLICKABLE);

    /* 卡片 */
    lv_obj_t * card = lv_obj_create(sp_dlg);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 244, 148);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(card, UI_CARD, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, UI_R_DLG, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * t = lv_label_create(card);
    lv_obj_set_style_text_font(t, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(t, UI_TEXT, 0);
    lv_label_set_text(t, title ? title : "");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 22);

    lv_obj_t * d = lv_label_create(card);
    lv_obj_set_style_text_font(d, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(d, UI_SUB, 0);
    lv_obj_set_style_text_align(d, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(d, 210);
    lv_label_set_text(d, desc ? desc : "");
    lv_obj_align(d, LV_ALIGN_TOP_MID, 0, 54);

    /* 分隔线 */
    lv_obj_t * line = lv_obj_create(card);
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, 244, 1);
    lv_obj_align(line, LV_ALIGN_BOTTOM_MID, 0, -44);
    lv_obj_set_style_bg_color(line, UI_HL, 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * btn_cancel = dlg_btn_make(card, "取消", 0x0A84FF,
                                         LV_ALIGN_BOTTOM_LEFT, 4,
                                         sp_dlg_cancel_cb, NULL);
    lv_obj_align(btn_cancel, LV_ALIGN_BOTTOM_LEFT, 4, -4);

    lv_obj_t * btn_ok = dlg_btn_make(card, "确认", 0xFF453A,
                                     LV_ALIGN_BOTTOM_RIGHT, -4,
                                     sp_dlg_ok_cb, (void *)on_ok);
    lv_obj_align(btn_ok, LV_ALIGN_BOTTOM_RIGHT, -4, -4);

    lv_obj_move_foreground(sp_dlg);
}

/**********************
 *      初始化
 **********************/
void speaker_ui_init(void)
{
    speaker_statusbar_refresh();
}
