#ifndef __STORY_VOICE_H__
#define __STORY_VOICE_H__

#include <stdint.h>

/* 语音 agent 运行时三选一：豆包(火山) / 千问(Qwen) / 京东(JoyInside)
 * 三个实现都编译，UI 通过 story_voice_select() 切换云平台。 */
#define STORY_VOICE_ENABLE 1

enum {
    STORY_VOICE_STATE_IDLE = 0,
    STORY_VOICE_STATE_CONNECTING,
    STORY_VOICE_STATE_READY,
    STORY_VOICE_STATE_LISTEN,
    STORY_VOICE_STATE_THINKING,
    STORY_VOICE_STATE_SPEAKING,
    STORY_VOICE_STATE_ERROR,
};

enum {
    STORY_VOICE_PLATFORM_VOLC = 0,  /* 豆包/火山 */
    STORY_VOICE_PLATFORM_QWEN,      /* 千问 */
    STORY_VOICE_PLATFORM_JD,        /* 京东 */
    STORY_VOICE_PLATFORM_NUM,
};

#define STORY_VOICE_PLATFORM_DEFAULT    STORY_VOICE_PLATFORM_VOLC

int story_voice_init(void);
/* 切换云平台：异步执行，切换期间 get_state() 返回 CONNECTING */
int story_voice_select(int platform);
int story_voice_get_platform(void);
const char *story_voice_platform_name(int platform);

int story_voice_start_talk(void);
int story_voice_start_talk_beep(void);
int story_voice_stop_talk(void);
/* 打断当前回答：停止本地播放并取消云端正在生成的响应（回答中/思考中调用） */
int story_voice_interrupt(void);
/* 挂起/恢复当前平台：挂起会停掉本轮对话并断开云端 WebSocket，
   配网等场景使用；再次进入豆包页时自动恢复 */
int story_voice_suspend(void);
int story_voice_resume(void);
int story_voice_get_state(void);
int story_voice_is_playing(void);
const char *story_voice_state_str(void);

/* ---- 对话字幕：实时转写文本（AI 页底部实时显示） ----
 * agent 在云端事件回调里写入（websocket recv 线程），UI 在 LVGL 线程轮询读取；
 * 用 seqlock 保证读写不撕裂。 */
#define STORY_VOICE_SUB_USER_MAX    256
#define STORY_VOICE_SUB_REPLY_MAX   1024

void story_voice_subtitle_user_append(const char *delta);
void story_voice_subtitle_user_set(const char *text);
void story_voice_subtitle_reply_clear(void);
void story_voice_subtitle_reply_append(const char *delta);
void story_voice_subtitle_reply_set(const char *text);
void story_voice_subtitle_clear(void);
uint32_t story_voice_subtitle_version(void);
/* 复制当前用户/回答文本（user/reply 可为 NULL）；返回 0 成功 */
int  story_voice_subtitle_snapshot(char *user, int user_size,
                                   char *reply, int reply_size);

#endif /* __STORY_VOICE_H__ */
