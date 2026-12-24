// SPDX-License-Identifier: MIT
// Copyright 2020 NXP

/*
 * custom.h
 *
 *  Created on: July 29, 2020
 *      Author: nxf53801
 */

#ifndef __CUSTOM_H_
#define __CUSTOM_H_
#ifdef __cplusplus
extern "C" {
#endif

#include "gui_guider.h"

void custom_init(lv_ui *ui);

/* Apple Watch 风格表盘首页 + 设置页（custom/watch_ui.c），在 custom_init 末尾调用 */
void watch_ui_init(lv_ui *ui);

/* 从画布页面（配网 / 豆包）切回表盘的应用轮盘 */
void watch_ui_show_apps(void);

/* 外部事件注入（供上层业务调用）：唤醒 AI / 蓝牙状态 / 切在线音源 / AI 压低音乐 */
void watch_ui_ai_open(void);
void watch_ui_wake_word_detected(void);   /* KWS 回调（任务上下文）置位，UI 轮询触发对话 */
/* 息屏省电：3 分钟无操作关背光并暂停画面刷新；双击触摸/唤醒词点亮 */
uint8_t watch_ui_screen_is_off(void);
uint8_t watch_ui_screen_wake_pending(void);  /* 1=已唤醒，等首帧推完再开背光 */
void watch_ui_screen_wake(void);
void watch_ui_screen_wake_done(void);
/* 息屏/唤醒阶段触摸过滤：返回 1=吞掉本次采样；息屏下检测到双击自动唤醒 */
uint8_t watch_ui_wake_touch_filter(uint8_t down, int x, int y);
void watch_ui_bt_state(bool connected);
void watch_ui_play_online(void);
void watch_ui_music_duck(bool on);

#ifdef __cplusplus
}
#endif
#endif /* EVENT_CB_H_ */
