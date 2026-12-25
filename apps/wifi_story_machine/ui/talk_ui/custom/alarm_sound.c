// SPDX-License-Identifier: MIT
/**
 * 闹钟内置铃声：程序实时合成 PCM，经 audio_server 解码器循环输出到 DAC。
 * 不占 flash 音频资源，也不依赖文件系统；每首由“频率/时长”音符表循环播放。
 */
#include "system/includes.h"
#include <string.h>
#include "app_config.h"
#include "server/audio_server.h"
#include "server/server_core.h"
#include "os/os_api.h"
#include "alarm_sound.h"

#define AS_SR               16000       /* 输出采样率 */
#define AS_FRAMES_PER_MS    (AS_SR / 1000)
#define AS_RING_CNT         5           /* 4 首闹钟 + 1 首来电铃声 */
#define AS_OUT_BUF_LEN      4096

/* 64 点正弦表（32767 * sin(2*pi*i/64)） */
static const s16 as_sin_tab[64] = {
        0,  3212,  6393,  9512, 12539, 15446, 18204, 20787,
    23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329,
    23170, 20787, 18204, 15446, 12539,  9512,  6393,  3212,
        0, -3212, -6393, -9512,-12539,-15446,-18204,-20787,
   -23170,-25329,-27245,-28898,-30273,-31356,-32137,-32609,
   -32767,-32609,-32137,-31356,-30273,-28898,-27245,-25329,
   -23170,-20787,-18204,-15446,-12539, -9512, -6393, -3212,
};

typedef struct {
    u16 f0;         /* 起始频率(Hz)，0=休止 */
    u16 f1;         /* 结束频率(Hz)，与 f0 不同则为滑音（鸟鸣） */
    u16 ms;         /* 持续时间 */
} as_note_t;

/* 经典：四声急促“嘀”+ 停顿 */
static const as_note_t seq_classic[] = {
    { 880,  880, 120 }, { 0,    0,  55 },
    { 880,  880, 120 }, { 0,    0,  55 },
    { 880,  880, 120 }, { 0,    0,  55 },
    { 880,  880, 120 }, { 0,    0, 620 },
};

/* 轻柔：慢速上行分解和弦，钟琴衰减 */
static const as_note_t seq_gentle[] = {
    { 523,  523, 220 }, { 659,  659, 220 },
    { 784,  784, 220 }, { 1047, 1047, 420 },
    { 0,    0,   520 },
};

/* 清晨：清脆上行/下行旋律 */
static const as_note_t seq_morning[] = {
    { 659,  659, 170 }, { 784,  784, 170 },
    { 988,  988, 170 }, { 784,  784, 170 },
    { 659,  659, 170 }, { 784,  784, 170 },
    { 1047, 1047, 330 }, { 0,    0,   520 },
};

/* 鸟鸣：几声短促滑音啾啾 */
static const as_note_t seq_bird[] = {
    { 2200, 3200,  80 }, { 0,    0,  70 },
    { 3000, 2000,  95 }, { 0,    0,  70 },
    { 2400, 3600,  75 }, { 0,    0,  60 },
    { 3400, 2600, 100 }, { 0,    0, 520 },
};

/* 来电铃声：传统双音“叮铃铃”节奏（1.3kHz/1.7kHz 快速交替，响 2 组停一拍） */
static const as_note_t seq_call[] = {
    { 1300, 1300, 45 }, { 1700, 1700, 45 },
    { 1300, 1300, 45 }, { 1700, 1700, 45 },
    { 1300, 1300, 45 }, { 1700, 1700, 45 },
    { 1300, 1300, 45 }, { 1700, 1700, 45 },
    { 0,       0, 180 },
    { 1300, 1300, 45 }, { 1700, 1700, 45 },
    { 1300, 1300, 45 }, { 1700, 1700, 45 },
    { 1300, 1300, 45 }, { 1700, 1700, 45 },
    { 1300, 1300, 45 }, { 1700, 1700, 45 },
    { 0,       0, 1200 },
};

static const as_note_t * const as_seqs[AS_RING_CNT] = {
    seq_classic, seq_gentle, seq_morning, seq_bird, seq_call,
};
static const u16 as_seq_lens[AS_RING_CNT] = {
    sizeof(seq_classic) / sizeof(seq_classic[0]),
    sizeof(seq_gentle)  / sizeof(seq_gentle[0]),
    sizeof(seq_morning) / sizeof(seq_morning[0]),
    sizeof(seq_bird)    / sizeof(seq_bird[0]),
    sizeof(seq_call)    / sizeof(seq_call[0]),
};

typedef struct {
    void *dec_server;
    volatile u8 run;
    u8 ring;
    u8 volume;
    const as_note_t *seq;
    u16 seq_cnt;
    u16 note_idx;
    u32 note_frames;
    u32 note_frame;
    u32 phase;          /* 16bit 小数：65536 = 一个周期 */
} alarm_sound_ctx_t;

static alarm_sound_ctx_t as_ctx;

static void as_set_note(u16 idx)
{
    const as_note_t *n = &as_ctx.seq[idx];
    as_ctx.note_idx = idx;
    as_ctx.note_frames = n->ms ? (u32)n->ms * AS_FRAMES_PER_MS : 1;
    as_ctx.note_frame = 0;
    as_ctx.phase = 0;
}

/* 生成 1 帧立体声 PCM（左右声道相同） */
static s16 as_next_sample(void)
{
    const as_note_t *n = &as_ctx.seq[as_ctx.note_idx];

    if (as_ctx.note_frame >= as_ctx.note_frames) {
        u16 next = as_ctx.note_idx + 1;
        if (next >= as_ctx.seq_cnt) {
            next = 0;
        }
        as_set_note(next);
        n = &as_ctx.seq[as_ctx.note_idx];
    }

    u32 pos = as_ctx.note_frame++;
    u32 frames = as_ctx.note_frames;
    s32 sample = 0;

    if (n->f0) {
        u32 freq = n->f0;
        if (n->f1 && n->f1 != n->f0) {
            s32 df = (s32)n->f1 - (s32)n->f0;
            freq = (u32)((s32)n->f0 + df * (s32)pos / (s32)frames);
        }

        as_ctx.phase += (freq * 65536u) / AS_SR;
        s32 raw = as_sin_tab[(as_ctx.phase >> 10) & 63];

        if (as_ctx.ring == 1 || as_ctx.ring == 2) {
            /* 钟琴/清晨加二次、三次谐波，声音更圆润 */
            u32 idx = (as_ctx.phase >> 10) & 63;
            raw += as_sin_tab[(idx * 2) & 63] / 3;
            raw += as_sin_tab[(idx * 3) & 63] / 6;
        }

        u32 env;
        if (as_ctx.ring == 0 || as_ctx.ring == 3 || as_ctx.ring == 4) {
            /* 蜂鸣/鸟鸣/来电铃：4ms 淡入，10ms 淡出，中间保持 */
            const u32 fade_in = 4 * AS_FRAMES_PER_MS;
            const u32 fade_out = 10 * AS_FRAMES_PER_MS;
            if (pos < fade_in) {
                env = 460u * pos / fade_in;
            } else if (frames - pos < fade_out) {
                env = 460u * (frames - pos) / fade_out;
            } else {
                env = 460;
            }
        } else {
            /* 钟琴类：快速起音后线性衰减 */
            const u32 attack = 5 * AS_FRAMES_PER_MS;
            if (pos < attack) {
                env = 440u * pos / attack;
            } else {
                env = 440u - 400u * pos / frames;
            }
        }

        sample = (raw * (s32)env) >> 10;
        if (sample > 30000) sample = 30000;
        if (sample < -30000) sample = -30000;
    }

    return (s16)sample;
}

static int as_vfs_fread(void *priv, void *data, u32 len)
{
    alarm_sound_ctx_t *h = (alarm_sound_ctx_t *)priv;
    s16 *out = (s16 *)data;
    u32 frames = len / 4;       /* 16bit × 双声道 */
    u32 i;

    if (!h || !h->run || frames == 0) {
        return 0;
    }

    for (i = 0; i < frames; i++) {
        s16 s = as_next_sample();
        out[i * 2] = s;
        out[i * 2 + 1] = s;
    }

    return (int)(frames * 4);
}

static const struct audio_vfs_ops as_vfs_ops = {
    .fread = as_vfs_fread,
};

int alarm_sound_play(uint8_t ring_id, uint8_t volume)
{
    union audio_req req = {0};

    if (ring_id >= AS_RING_CNT) {
        ring_id = 0;
    }
    /* 来电铃声 4 的谐波/包络与闹钟一致，按 ring 值分派即可 */
    alarm_sound_stop();

    memset(&as_ctx, 0, sizeof(as_ctx));
    as_ctx.ring = ring_id;
    as_ctx.volume = volume;
    as_ctx.seq = as_seqs[ring_id];
    as_ctx.seq_cnt = as_seq_lens[ring_id];
    as_set_note(0);
    as_ctx.run = 1;

    as_ctx.dec_server = server_open("audio_server", "dec");
    if (!as_ctx.dec_server) {
        as_ctx.run = 0;
        printf("[ALARM] sound open dec fail\n");
        return -1;
    }

    req.dec.cmd            = AUDIO_DEC_OPEN;
    req.dec.volume         = volume;
    req.dec.output_buf_len = AS_OUT_BUF_LEN;
    req.dec.channel        = 2;
    req.dec.sample_rate    = AS_SR;
    req.dec.dec_type       = "pcm";
    req.dec.vfs_ops        = &as_vfs_ops;
    req.dec.sample_source  = CONFIG_AUDIO_DEC_PLAY_SOURCE;
    req.dec.file           = (FILE *)&as_ctx;

    if (server_request(as_ctx.dec_server, AUDIO_REQ_DEC, &req)) {
        as_ctx.run = 0;
        server_close(as_ctx.dec_server);
        as_ctx.dec_server = NULL;
        printf("[ALARM] sound dec open fail\n");
        return -1;
    }

    req.dec.cmd = AUDIO_DEC_START;
    if (server_request(as_ctx.dec_server, AUDIO_REQ_DEC, &req)) {
        req.dec.cmd = AUDIO_DEC_STOP;
        server_request(as_ctx.dec_server, AUDIO_REQ_DEC, &req);
        as_ctx.run = 0;
        server_close(as_ctx.dec_server);
        as_ctx.dec_server = NULL;
        printf("[ALARM] sound dec start fail\n");
        return -1;
    }

    printf("[ALARM] sound play ring=%u vol=%u\n", ring_id, volume);
    return 0;
}

void alarm_sound_stop(void)
{
    union audio_req req = {0};

    as_ctx.run = 0;
    if (!as_ctx.dec_server) {
        return;
    }

    req.dec.cmd = AUDIO_DEC_STOP;
    server_request(as_ctx.dec_server, AUDIO_REQ_DEC, &req);
    server_close(as_ctx.dec_server);
    as_ctx.dec_server = NULL;
    printf("[ALARM] sound stop\n");
}

int alarm_sound_is_playing(void)
{
    return as_ctx.dec_server && as_ctx.run;
}
