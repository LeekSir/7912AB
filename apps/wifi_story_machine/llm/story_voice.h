#ifndef __STORY_VOICE_H__
#define __STORY_VOICE_H__

/* 语音 agent 三选一：豆包(火山) / 京东(JoyInside) / 千问(Qwen Omni Realtime)。
 * 在 app_config.h 里只能打开一个，同时打开/都不打开会直接报错。 */
#if ((CONFIG_STORY_VOLC_RT_ENABLE != 0) + (CONFIG_STORY_JD_VOICE_ENABLE != 0) + (CONFIG_STORY_QWEN_RT_ENABLE != 0)) != 1
#error "Select exactly one voice agent: CONFIG_STORY_VOLC_RT_ENABLE / CONFIG_STORY_JD_VOICE_ENABLE / CONFIG_STORY_QWEN_RT_ENABLE"
#endif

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

#if CONFIG_STORY_QWEN_RT_ENABLE
#include "qwen_rt.h"
#define story_voice_init        qwen_rt_init
#define story_voice_start_talk  qwen_rt_start_talk
#define story_voice_start_talk_beep qwen_rt_start_talk_beep
#define story_voice_stop_talk   qwen_rt_stop_talk
#define story_voice_get_state   qwen_rt_get_state
#define story_voice_is_playing  qwen_rt_is_playing
#define story_voice_state_str   qwen_rt_state_str
#define STORY_VOICE_NAME        "千问"
#elif CONFIG_STORY_JD_VOICE_ENABLE
#include "jd_voice.h"
#define story_voice_init        jd_voice_init
#define story_voice_start_talk  jd_voice_start_talk
#define story_voice_start_talk_beep jd_voice_start_talk_beep
#define story_voice_stop_talk   jd_voice_stop_talk
#define story_voice_get_state   jd_voice_get_state
#define story_voice_is_playing  jd_voice_is_playing
#define story_voice_state_str   jd_voice_state_str
#define STORY_VOICE_NAME        "京东"
#else
#include "volc_rt.h"
#define story_voice_init        volc_rt_init
#define story_voice_start_talk  volc_rt_start_talk
#define story_voice_start_talk_beep volc_rt_start_talk_beep
#define story_voice_stop_talk   volc_rt_stop_talk
#define story_voice_get_state   volc_rt_get_state
#define story_voice_is_playing  volc_rt_is_playing
#define story_voice_state_str   volc_rt_state_str
#define STORY_VOICE_NAME        "豆包"
#endif

#endif /* __STORY_VOICE_H__ */
