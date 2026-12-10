#ifndef __STORY_VOICE_H__
#define __STORY_VOICE_H__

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
/* 挂起/恢复当前平台：挂起会停掉本轮对话并断开云端 WebSocket，
   配网等场景使用；再次进入豆包页时自动恢复 */
int story_voice_suspend(void);
int story_voice_resume(void);
int story_voice_get_state(void);
int story_voice_is_playing(void);
const char *story_voice_state_str(void);

#endif /* __STORY_VOICE_H__ */
