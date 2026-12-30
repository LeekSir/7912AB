#ifndef __VOLC_RT_H__
#define __VOLC_RT_H__

/* 火山引擎 realtime 语音 agent（移植自 WS63 aitoy cloud_voice）
 *
 * 用法：
 *   volc_rt_init()       联网后在进入豆包页时调用一次
 *   volc_rt_start_talk() 按住说话：开始 mic 采集并上传
 *   volc_rt_stop_talk()  松开：commit + response.create，等待回答并播放
 *   volc_rt_get_state()  查询状态（UI 显示用）
 */

enum {
    VOLC_RT_STATE_IDLE = 0,     /* 未初始化 / 网络未就绪 */
    VOLC_RT_STATE_CONNECTING,   /* 正在连接云端 */
    VOLC_RT_STATE_READY,        /* 已连接，可按住说话 */
    VOLC_RT_STATE_LISTEN,       /* 正在采集上传 */
    VOLC_RT_STATE_THINKING,     /* 等待回答 */
    VOLC_RT_STATE_SPEAKING,     /* 正在播放回答 */
    VOLC_RT_STATE_ERROR,        /* 连接/会话失败 */
};

int volc_rt_init(void);
void volc_rt_set_active(int on);
int volc_rt_is_quiesced(void);
int volc_rt_start_talk(void);
/* 唤醒用：先播一声本地提示音，再开麦收音 */
int volc_rt_start_talk_beep(void);
int volc_rt_stop_talk(void);
/* 打断当前回答：停本地播放并发送 response.cancel，回到 READY（随后可 start_talk） */
int volc_rt_interrupt(void);
int volc_rt_get_state(void);
int volc_rt_is_playing(void);
int volc_rt_play_progress(void);   /* 回答语音播放进度 0..1000 */
const char *volc_rt_state_str(void);

#endif /* __VOLC_RT_H__ */
