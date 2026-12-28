// SPDX-License-Identifier: MIT
/**
 * @file ui_speaker.h
 * AI 音箱全局 UI 组件：状态栏 / 轻浮条 / 音量浮层 / 阻断确认弹窗。
 */
#ifndef UI_SPEAKER_H
#define UI_SPEAKER_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

/* 当前音源：蓝牙 A2DP / WiFi 在线点播 / SD 卡本地 mp3 */
typedef enum {
    UI_SRC_BT = 0,
    UI_SRC_ONLINE,
    UI_SRC_SD
} ui_src_t;

/* 全局设备状态（UI 侧唯一真值源，后续阶段直接改字段再刷新） */
typedef struct {
    uint8_t  vol;         /* 0..100 */
    bool     mic_muted;   /* Mic 静音 */
    bool     wifi_ok;     /* WiFi 已连接 */
    bool     bt_ok;       /* 蓝牙 A2DP 已连接 */
    uint8_t  batt_pct;    /* 0..100 */
    bool     charging;    /* 充电中 */
    ui_src_t src;         /* 当前音源 */
    bool     alarm_on;    /* 已有开启的闹钟 */
} ui_state_t;

extern ui_state_t ui_st;

void speaker_ui_init(void);

/* 状态栏：WiFi / 蓝牙 / Mic / 电量，返回容器句柄 */
lv_obj_t * speaker_statusbar(lv_obj_t * parent);
void      speaker_statusbar_refresh(void);

/* 非阻断轻浮条，2.5s 自动消失 */
void speaker_toast(const char * txt);

/* 音量浮层：触摸调音量时唤出，2.5s 自动消失 */
void speaker_volume_overlay(void);
void speaker_volume_step(int delta);

/* 阻断式确认弹窗；on_ok 可为 NULL */
void speaker_confirm(const char * title, const char * desc, void (*on_ok)(void));

/* 关闭确认弹窗（取消/确认之外的程序化关闭） */
void speaker_dialog_close(void);

#endif /* UI_SPEAKER_H */
