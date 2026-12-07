#ifndef __JD_VOICE_H__
#define __JD_VOICE_H__

/* 京东 JoyInside 语音 agent（按住说话）
 * 状态值与 volc_rt 保持一致，UI 通过 story_voice.h 统一调用。 */
enum {
    JD_VOICE_STATE_IDLE = 0,
    JD_VOICE_STATE_CONNECTING,
    JD_VOICE_STATE_READY,
    JD_VOICE_STATE_LISTEN,
    JD_VOICE_STATE_THINKING,
    JD_VOICE_STATE_SPEAKING,
    JD_VOICE_STATE_ERROR,
};

int jd_voice_init(void);
void jd_voice_set_active(int on);
int jd_voice_is_quiesced(void);
int jd_voice_start_talk(void);
/* 唤醒用：先播一声本地提示音，再开麦收音 */
int jd_voice_start_talk_beep(void);
int jd_voice_stop_talk(void);
int jd_voice_get_state(void);
int jd_voice_is_playing(void);
const char *jd_voice_state_str(void);

#endif /* __JD_VOICE_H__ */
