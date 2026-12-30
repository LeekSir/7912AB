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
    .vol       = 45,
    .mic_muted = false,
    .wifi_ok   = false,     /* 由 wifi_status_poll_cb 同步真实状态 */
    .bt_ok     = false,     /* 蓝牙功能尚未接入 */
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

/* 刷新缓存：状态栏的样式/文本没变就不碰控件。
 * clock_tick_cb 每秒都会调 speaker_statusbar_refresh()，
 * 而无条件 set_style / lv_label_set_text 每次都会 invalidate 整条状态栏。 */
static uint8_t sb_last_valid;
static uint8_t sb_last_wifi, sb_last_bt, sb_last_mic, sb_last_batt, sb_last_chg;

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

    /* 四个图标等距排成一行：整体比原来右移 6px（右侧仍留 20px），
       避免 4 字页面标题（无线网络/闹钟铃声）右边缘碰到 WiFi 图标 */
    w->wifi = lv_label_create(bar);
    lv_obj_set_style_text_font(w->wifi, &lv_font_montserrat_14, 0);
    lv_label_set_text(w->wifi, LV_SYMBOL_WIFI);
    lv_obj_align(w->wifi, LV_ALIGN_RIGHT_MID, -86, 0);

    w->bt = lv_label_create(bar);
    lv_obj_set_style_text_font(w->bt, &lv_font_montserrat_14, 0);
    lv_label_set_text(w->bt, LV_SYMBOL_BLUETOOTH);
    lv_obj_align(w->bt, LV_ALIGN_RIGHT_MID, -66, 0);

    mic_icon_make(bar, w);
    lv_obj_align(w->mic_box, LV_ALIGN_RIGHT_MID, -44, 0);

    w->batt = lv_label_create(bar);
    lv_obj_set_style_text_font(w->batt, &lv_font_montserrat_14, 0);
    lv_label_set_text(w->batt, LV_SYMBOL_BATTERY_3);
    lv_obj_align(w->batt, LV_ALIGN_RIGHT_MID, -20, 0);

    sb_last_valid = 0;          /* 新增了一条状态栏，必须整体重刷一次 */
    speaker_statusbar_refresh();
    return bar;
}

void speaker_statusbar_refresh(void)
{
    if(sb_last_valid &&
       sb_last_wifi == (uint8_t)ui_st.wifi_ok &&
       sb_last_bt   == (uint8_t)ui_st.bt_ok &&
       sb_last_mic  == (uint8_t)ui_st.mic_muted &&
       sb_last_batt == ui_st.batt_pct &&
       sb_last_chg  == (uint8_t)ui_st.charging) {
        return;
    }
    sb_last_valid = 1;
    sb_last_wifi  = (uint8_t)ui_st.wifi_ok;
    sb_last_bt    = (uint8_t)ui_st.bt_ok;
    sb_last_mic   = (uint8_t)ui_st.mic_muted;
    sb_last_batt  = ui_st.batt_pct;
    sb_last_chg   = (uint8_t)ui_st.charging;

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
 *      音量浮层（可调：− / 拖动滑条 / +）
 **********************/
static lv_obj_t *  sp_vol;
static lv_obj_t *  sp_vol_slider;
static lv_timer_t *sp_vol_tmr;
static uint8_t     sp_vol_syncing;
static uint8_t     sp_vol_pressing;

extern void bt_music_set_volume(int volume);
extern void sd_music_set_volume(int vol);
/* bt_music.c：蓝牙通话音量独立于音乐音量 */
extern int  bt_call_active(void);
extern int  bt_call_get_volume(void);
extern void bt_call_set_volume(int volume);
/* watch_ui.c：把音量同步到设置页右侧取值 */
extern void watch_ui_volume_changed(void);

static void sp_vol_hide_cb(lv_timer_t * t)
{
    lv_timer_del(t);
    sp_vol_tmr = NULL;
    if(sp_vol && !sp_vol_pressing) {
        lv_obj_add_flag(sp_vol, LV_OBJ_FLAG_HIDDEN);
    }
}

static void sp_vol_restart_hide_timer(void)
{
    if(sp_vol_tmr) lv_timer_del(sp_vol_tmr);
    sp_vol_tmr = lv_timer_create(sp_vol_hide_cb, 2500, NULL);
}

/* 最大音量再次下调：满音量破音，上限收到 80%，按 5% 步进 */
#define SPK_VOL_MAX 80

static void sp_vol_set(uint8_t v)
{
    /* 通话中音量浮层只调通话音量，不改音乐音量 ui_st.vol，挂断后自动回到原音乐音量 */
    if(bt_call_active()) {
        if(v > 100) v = 100;
        bt_call_set_volume((int)v);
        return;
    }
    if(v > SPK_VOL_MAX) v = SPK_VOL_MAX;
    ui_st.vol = v;
    bt_music_set_volume(v);     /* 同步 DAC 音量并 AVRCP 通知手机 */
    sd_music_set_volume(v);     /* SD 本地播放器同步解码音量 */
    watch_ui_volume_changed();  /* 设置页「音量」行同步刷新 */
}

static void sp_vol_slider_cb(lv_event_t * e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if(code == LV_EVENT_PRESSED) {
        sp_vol_pressing = 1;
        if(sp_vol_tmr) { lv_timer_del(sp_vol_tmr); sp_vol_tmr = NULL; }
        return;
    }
    if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        sp_vol_pressing = 0;
        sp_vol_restart_hide_timer();
        return;
    }
    if(code == LV_EVENT_VALUE_CHANGED) {
        if(sp_vol_syncing) return;
        sp_vol_set((uint8_t)lv_slider_get_value(sp_vol_slider));
        sp_vol_restart_hide_timer();
    }
}

static void sp_vol_btn_cb(lv_event_t * e)
{
    int delta = (int)(intptr_t)lv_event_get_user_data(e);

    speaker_volume_step(delta);
}

static lv_obj_t * sp_vol_btn_create(lv_obj_t * parent, lv_coord_t x, const char * sym, int delta)
{
    lv_obj_t * b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 28, 28);
    lv_obj_set_pos(b, x, 8);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, UI_HL, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, UI_ACCENT, LV_STATE_PRESSED);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 6);
    lv_obj_add_event_cb(b, sp_vol_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)delta);

    lv_obj_t * l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l, UI_TEXT, 0);
    lv_label_set_text(l, sym);
    lv_obj_center(l);
    return b;
}

void speaker_volume_overlay(void)
{
    if(sp_vol == NULL) {
        sp_vol = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(sp_vol);
        lv_obj_set_size(sp_vol, 208, 44);
        lv_obj_align(sp_vol, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_bg_color(sp_vol, UI_CARD, 0);
        lv_obj_set_style_bg_opa(sp_vol, LV_OPA_80, 0);
        lv_obj_set_style_radius(sp_vol, 22, 0);
        lv_obj_set_style_border_width(sp_vol, 1, 0);
        lv_obj_set_style_border_color(sp_vol, UI_HL, 0);
        lv_obj_set_style_border_opa(sp_vol, 255, 0);
        lv_obj_clear_flag(sp_vol, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(sp_vol, LV_OBJ_FLAG_CLICKABLE);

        sp_vol_btn_create(sp_vol, 8, LV_SYMBOL_MINUS, -5);

        sp_vol_slider = lv_slider_create(sp_vol);
        lv_obj_set_size(sp_vol_slider, 120, 12);
        lv_obj_set_pos(sp_vol_slider, 44, 16);
        lv_slider_set_range(sp_vol_slider, 0, SPK_VOL_MAX);
        lv_obj_set_style_bg_color(sp_vol_slider, UI_HL, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(sp_vol_slider, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(sp_vol_slider, 6, LV_PART_MAIN);
        lv_obj_set_style_bg_color(sp_vol_slider, UI_TEXT, LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(sp_vol_slider, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_radius(sp_vol_slider, 6, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(sp_vol_slider, UI_TEXT, LV_PART_KNOB);
        lv_obj_set_style_bg_opa(sp_vol_slider, LV_OPA_COVER, LV_PART_KNOB);
        lv_obj_set_style_pad_all(sp_vol_slider, 0, LV_PART_KNOB);
        lv_obj_set_ext_click_area(sp_vol_slider, 10);
        lv_obj_add_event_cb(sp_vol_slider, sp_vol_slider_cb, LV_EVENT_ALL, NULL);

        sp_vol_btn_create(sp_vol, 172, LV_SYMBOL_PLUS, 5);
        lv_obj_add_flag(sp_vol, LV_OBJ_FLAG_HIDDEN);
    }

    int cur_vol = ui_st.vol;
    int max_vol = SPK_VOL_MAX;
    if(bt_call_active()) {
        cur_vol = bt_call_get_volume();
        max_vol = 100;
    }
    sp_vol_syncing = 1;
    lv_slider_set_range(sp_vol_slider, 0, max_vol);
    lv_slider_set_value(sp_vol_slider, cur_vol, LV_ANIM_OFF);
    sp_vol_syncing = 0;

    lv_obj_clear_flag(sp_vol, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(sp_vol);

    if(!sp_vol_pressing) {
        sp_vol_restart_hide_timer();
    }
}

void speaker_volume_step(int delta)
{
    if(bt_call_active()) {
        int32_t v = (int32_t)bt_call_get_volume() + delta;
        if(v < 0)   v = 0;
        if(v > 100) v = 100;
        bt_call_set_volume((int)v);
        speaker_volume_overlay();
        return;
    }
    int32_t v = (int32_t)ui_st.vol + delta;
    if(v < 0)   v = 0;
    if(v > SPK_VOL_MAX) v = SPK_VOL_MAX;
    sp_vol_set((uint8_t)v);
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
