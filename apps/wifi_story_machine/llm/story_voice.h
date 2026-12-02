#ifndef __STORY_VOICE_H__
#define __STORY_VOICE_H__

/* 语音 agent 二选一：豆包(火山 realtime) / 京东(JoyInside)。
 * 在 app_config.h 里只能打开一个，两个同时打开会直接报错。 */
#if (CONFIG_STORY_VOLC_RT_ENABLE && CONFIG_STORY_JD_VOICE_ENABLE)
#error "CONFIG_STORY_VOLC_RT_ENABLE and CONFIG_STORY_JD_VOICE_ENABLE are mutually exclusive"
#endif
#if (!CONFIG_STORY_VOLC_RT_ENABLE && !CONFIG_STORY_JD_VOICE_ENABLE)
#error "Select one voice agent: CONFIG_STORY_VOLC_RT_ENABLE or CONFIG_STORY_JD_VOICE_ENABLE"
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

#if CONFIG_STORY_JD_VOICE_ENABLE
#include "jd_voice.h"
#define story_voice_init        jd_voice_init
#define story_voice_start_talk  jd_voice_start_talk
#define story_voice_stop_talk   jd_voice_stop_talk
#define story_voice_get_state   jd_voice_get_state
#define story_voice_is_playing  jd_voice_is_playing
#define story_voice_state_str   jd_voice_state_str
#define STORY_VOICE_NAME        "京东"
#else
#include "volc_rt.h"
#define story_voice_init        volc_rt_init
#define story_voice_start_talk  volc_rt_start_talk
#define story_voice_stop_talk   volc_rt_stop_talk
#define story_voice_get_state   volc_rt_get_state
#define story_voice_is_playing  volc_rt_is_playing
#define story_voice_state_str   volc_rt_state_str
#define STORY_VOICE_NAME        "豆包"
#endif

#endif /* __STORY_VOICE_H__ */
