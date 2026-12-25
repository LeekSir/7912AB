// SPDX-License-Identifier: MIT
/**
 * 音频焦点仲裁（业务层优先级）：
 *   CALL > ALARM > AI > MUSIC > UI_PROMPT > NONE
 * 底层 audio_server 允许叠音，但业务层通过本模块决定谁可以占用 DAC：
 *   - 高优先级抢占时回调通知应用层暂停/停止低优先级音源；
 *   - 高优先级释放后回到剩余最高优先级（如 AI 结束回到 MUSIC）。
 * 音乐源（蓝牙 / 在线 / 后续 SD）共用 AUDIO_FOCUS_MUSIC，互斥由播放器保证。
 */
#ifndef AUDIO_FOCUS_H
#define AUDIO_FOCUS_H

#include <stdint.h>

typedef enum {
    AUDIO_FOCUS_NONE = 0,
    AUDIO_FOCUS_UI_PROMPT,
    AUDIO_FOCUS_MUSIC,
    AUDIO_FOCUS_AI,
    AUDIO_FOCUS_CALL,
    AUDIO_FOCUS_ALARM,
    AUDIO_FOCUS_OWNER_NUM
} audio_focus_owner_t;

/* top 变化时回调：new_top/old_top 为变化前后的最高优先级 owner */
typedef void (*audio_focus_cb_t)(audio_focus_owner_t new_top,
                                 audio_focus_owner_t old_top, void *priv);

void audio_focus_init(audio_focus_cb_t cb, void *priv);
/* 请求/释放焦点；request 返回 1 表示请求后当前最高焦点就是 owner */
int  audio_focus_request(audio_focus_owner_t owner);
void audio_focus_release(audio_focus_owner_t owner);
audio_focus_owner_t audio_focus_top(void);
int  audio_focus_has(audio_focus_owner_t owner);

#endif /* AUDIO_FOCUS_H */
