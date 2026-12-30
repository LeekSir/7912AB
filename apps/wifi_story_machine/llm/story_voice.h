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
/* 当前回答的语音播放进度 0..1000（未在播放/已播完返回 1000；思考中尚未出声返回 0），
   供字幕按语音节奏逐步显示 */
int story_voice_play_progress(void);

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

/* ---- agent 共用工具（豆包/千问 WS 事件解析与播放中打断检测） ---- */
/* 从 JSON 中提取字符串字段（支持 \" \\ \/ \n \r \t \uXXXX 反转义）；
   key_quoted 形如 "\"delta\""。成功返回 0。 */
int  story_voice_json_get_str(const char *json, const char *key_quoted,
                              char *out, int out_size);
/* 云端转写事件 -> 字幕；返回 1 表示本事件已消费 */
int  story_voice_handle_text_event(const char *text, int ignore_reply);

/* 播放中打断（barge-in）自适应检测：回声基底平滑 + 连续帧确认 */
#define SV_BARGE_FLOOR          900     /* 绝对门限：近场说话峰值 */
#define SV_BARGE_ECHO_RATIO     190     /* 相对回声基底 1.9x */
#define SV_BARGE_FRAMES         6       /* 连续 6 帧（20ms/帧 ≈ 120ms） */
#define SV_BARGE_CALIB_MS       350     /* 开始监听后先校准回声基底 */

typedef struct {
    const char *tag;
    uint32_t start_ms;
    uint32_t base;
    uint32_t zero_ms;
    uint8_t  cnt;
    uint8_t  zero_logged;
    uint8_t  dbg_logged;
} sv_barge_mon_t;

void sv_barge_mon_reset(sv_barge_mon_t *m);
/* 喂一帧麦克风峰值；active=1 表示处于思考/回答（允许触发打断）；
   返回 1 表示判定用户说话（打断）。 */
int  sv_barge_mon_feed(sv_barge_mon_t *m, uint32_t peak, uint32_t play_peak,
                       int active, uint32_t frame_ms);

#endif /* __STORY_VOICE_H__ */
