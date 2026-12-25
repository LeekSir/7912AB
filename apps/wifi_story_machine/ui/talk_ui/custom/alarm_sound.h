// SPDX-License-Identifier: MIT
/**
 * 闹钟铃声播放：当前使用内置合成音色（经典/轻柔/清晨/鸟鸣），
 * 通过 audio_server PCM 流循环播放，直到用户停止或稍后再响。
 * 后期支持 SD 卡铃声时在 alarm_sound_play() 里按来源分派即可。
 */
#ifndef ALARM_SOUND_H
#define ALARM_SOUND_H

#include <stdint.h>

/* ring_id: 0=经典 1=轻柔 2=清晨 3=鸟鸣 4=来电铃声；volume: 0..100 */
#define ALARM_SOUND_RING_CALL   4
int  alarm_sound_play(uint8_t ring_id, uint8_t volume);
void alarm_sound_stop(void);
int  alarm_sound_is_playing(void);

#endif /* ALARM_SOUND_H */
