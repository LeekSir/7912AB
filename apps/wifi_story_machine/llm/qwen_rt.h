#ifndef __QWEN_RT_H__
#define __QWEN_RT_H__

/* 千问 Qwen-Omni-Realtime 语音 agent（按住说话）
 * 状态值与豆包/京东保持一致，UI 通过 story_voice.h 统一调用。 */
enum {
    QWEN_RT_STATE_IDLE = 0,
    QWEN_RT_STATE_CONNECTING,
    QWEN_RT_STATE_READY,
    QWEN_RT_STATE_LISTEN,
    QWEN_RT_STATE_THINKING,
    QWEN_RT_STATE_SPEAKING,
    QWEN_RT_STATE_ERROR,
};

int qwen_rt_init(void);
void qwen_rt_set_active(int on);
int qwen_rt_is_quiesced(void);
int qwen_rt_start_talk(void);
/* 唤醒用：先播一声本地提示音，再开麦收音 */
int qwen_rt_start_talk_beep(void);
int qwen_rt_stop_talk(void);
/* 打断当前回答：停本地播放并发送 response.cancel，回到 READY（随后可 start_talk） */
int qwen_rt_interrupt(void);
int qwen_rt_get_state(void);
int qwen_rt_is_playing(void);
int qwen_rt_play_progress(void);   /* 回答语音播放进度 0..1000 */
const char *qwen_rt_state_str(void);

#endif /* __QWEN_RT_H__ */
