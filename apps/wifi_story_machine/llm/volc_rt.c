/* 火山引擎 realtime 语音 agent（移植自 WS63 aitoy cloud_voice）
 *
 * 链路：
 *   触摸屏按住 -> MIC PCM16/16k 采集 -> WebSocket input_audio_buffer.append
 *   松开 -> input_audio_buffer.commit + response.create
 *        -> response.audio.delta（base64 PCM16/16k）-> DAC 播放
 *
 * WebSocket 使用 SDK 自带客户端（web_socket/websocket_api.h），
 * Authorization 头通过 user_agent_str 原样注入（与 ASR agent 相同的技巧）。
 *
 * 说明：
 *   WS63 原实现依赖 CI1302 语音芯片做唤醒/VAD；本板没有 CI1302，
 *   第一阶段用触摸屏"按住说话"代替唤醒词，协议层保持不变。
 */

#include "system/includes.h"
#include "app_config.h"
#include "wifi/wifi_connect.h"
#include "web_socket/websocket_api.h"
#include "server/audio_server.h"
#include "server/server_core.h"
#include "generic/circular_buf.h"
#include "os/os_api.h"
#include "asm/ladc.h"

#include "volc_rt.h"
#include "volc_rt_config.h"
#include "story_voice.h"

#if CONFIG_STORY_VOLC_RT_ENABLE

#define VR_TAG                      "[VOLC_RT]"

#define VR_SAMPLE_RATE              16000
#define VR_CHANNELS                 1
#define VR_BITS                     16

#define VR_MIC_ADC_CH               0       /* MIC0 -> ADC 逻辑通道 0（PA2/PA1 差分） */
#define VR_MIC_GAIN                 70      /* 与 MIC 自测一致，100 容易削顶 */
#define VR_MIC_FRAME_MS             20
#define VR_MIC_FRAME_BYTES          (VR_SAMPLE_RATE / 1000 * VR_MIC_FRAME_MS * (VR_BITS / 8) * VR_CHANNELS)
#define VR_SEND_FRAME_MS            60
#define VR_SEND_FRAME_BYTES         (VR_SAMPLE_RATE / 1000 * VR_SEND_FRAME_MS * (VR_BITS / 8) * VR_CHANNELS)

#define VR_MIC_CBUF_SIZE            (16 * 1024)
#define VR_WS_RECV_BUF_SIZE         (8 * 1024)
#define VR_RX_TEXT_MAX              (16 * 1024)
#define VR_B64_BUF_SIZE             (VR_SEND_FRAME_BYTES * 4 / 3 + 8)
#define VR_TX_BUF_SIZE              (VR_B64_BUF_SIZE + 128)
#define VR_PCM_CACHE_SIZE           (VR_SAMPLE_RATE * 2)    /* 0.5s mono PCM16 */
#define VR_DAC_VOLUME               70
#define VR_RESPONSE_TIMEOUT_MS      20000

/* ---------------- 状态 ---------------- */

static volatile int vr_state = VOLC_RT_STATE_IDLE;
static volatile int vr_active;
static volatile int vr_quiesced = 1;
static volatile int vr_inited;
static volatile int vr_talk_req;        /* 1=开始说话,-1=结束说话,-2=静音超时取消,3=打断回答 */
static volatile int vr_session_ok;
static volatile int vr_resp_started;    /* 本轮已收到 response.created / audio.delta */
static volatile int vr_beeping;         /* 正在播唤醒提示音 */
static volatile int vr_ignore_audio;    /* 1=刚 response.cancel，忽略旧响应残余 audio.delta */
static volatile int vr_monitor;         /* 1=思考/回答期间麦克风做打断监听 */
static volatile int vr_barge;           /* 1=监听检测到用户说话，run loop 处理打断 */
static volatile u32 vr_play_peak;       /* 最近一帧播放 PCM 峰值（回声门限参考） */
static u8  vr_mon_cnt;
static u32 vr_mon_start_ms;
static u32 vr_mon_base;                 /* 回声基底（麦克风峰值平滑） */
static u32 vr_mon_zero_ms;              /* 监听中连续全零时长（诊断） */
static u8  vr_mon_zero_logged;
static u8  vr_mon_dbg_logged;
static u32 vr_idle_pcm_ms;              /* 空闲关解码器前的尾音等待起点 */
static int vr_rx_audio_pkts;
static int vr_tx_frames;
static int vr_tx_bytes;
static int vr_tx_fail;

/* ---------------- WebSocket ---------------- */

static struct websocket_struct *vr_ws;
static volatile int vr_ws_recv_exited = 1;
static char vr_auth[160];
static char vr_rx_text[VR_RX_TEXT_MAX + 1];
static char vr_tx_buf[VR_TX_BUF_SIZE];
static char vr_b64_buf[VR_B64_BUF_SIZE];

/* ---------------- 麦克风采集 ---------------- */

static void *vr_enc_server;
static u8 vr_enc_opened;
static u8 *vr_mic_pool;
static cbuffer_t vr_mic_cbuf;
static u8 vr_mic_frame[VR_SEND_FRAME_BYTES];
static int vr_mic_frame_len;
static u32 vr_mic_last_send;

/* ---------------- PCM 播放 ---------------- */

typedef struct {
    void *dec_server;
    u8 *cache;
    u32 cache_size;
    cbuffer_t cbuf;
    OS_SEM w_sem;
    OS_SEM r_sem;
    volatile u8 run;
} vr_pcm_t;

static vr_pcm_t *vr_pcm;
static vr_pcm_t *vr_pcm_reap;           /* 打断后延迟回收的播放器（避开 recv 线程正在写） */
static u32 vr_pcm_reap_ms;

/* ---------------- base64 ---------------- */

static const char vr_b64_tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int vr_b64_encode(const u8 *src, int len, char *out, int out_size)
{
    int o = 0;

    for (int i = 0; i < len; i += 3) {
        u32 v = (u32)src[i] << 16;
        int remain = len - i;

        if (remain > 1) {
            v |= (u32)src[i + 1] << 8;
        }
        if (remain > 2) {
            v |= src[i + 2];
        }
        if (o + 4 >= out_size) {
            return -1;
        }
        out[o++] = vr_b64_tab[(v >> 18) & 0x3f];
        out[o++] = vr_b64_tab[(v >> 12) & 0x3f];
        out[o++] = (remain > 1) ? vr_b64_tab[(v >> 6) & 0x3f] : '=';
        out[o++] = (remain > 2) ? vr_b64_tab[v & 0x3f] : '=';
    }
    out[o] = 0;
    return o;
}

static int vr_b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

static int vr_b64_decode(const char *src, int len, u8 *out, int out_size)
{
    u32 v = 0;
    int bits = 0;
    int o = 0;

    for (int i = 0; i < len; i++) {
        int d;

        if (src[i] == '=') {
            break;
        }
        d = vr_b64_val(src[i]);
        if (d < 0) {
            continue;
        }
        v = (v << 6) | (u32)d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= out_size) {
                return -1;
            }
            out[o++] = (v >> bits) & 0xff;
        }
    }
    return o;
}

/* ---------------- PCM 播放（参考 tts_agent） ---------------- */

static void vr_pcm_mono_to_stereo(s16 *data, int mono_bytes)
{
    s16 *start = (s16 *)((u8 *)data + mono_bytes);
    s16 *end = (s16 *)((u8 *)data + mono_bytes * 2);

    for (int i = 0; i < mono_bytes / 2; i++) {
        *--end = *--start;
        *--end = *start;
    }
}

static int vr_pcm_fread(void *priv, void *data, u32 len)
{
    vr_pcm_t *h = (vr_pcm_t *)priv;
    u32 rlen = 0;
    u32 mono_len = len >> 1;

    while (h->run) {
        rlen = cbuf_get_data_size(&h->cbuf);
        rlen = rlen > mono_len ? mono_len : rlen;
        if (rlen > 0) {
            cbuf_read(&h->cbuf, data, rlen);
            os_sem_set(&h->w_sem, 0);
            os_sem_post(&h->w_sem);
            break;
        }
        os_sem_pend(&h->r_sem, 0);
    }

    if (!h->run) {
        return 0;
    }

    rlen &= ~1u;
    /* 记录本帧播放峰值：打断监听用它估计当前回声强度 */
    {
        const s16 *pm = (const s16 *)data;
        u32 pk = 0;

        for (u32 i = 0; i < rlen / 2; i++) {
            s32 v = pm[i];
            if (v < 0) {
                v = -v;
            }
            if ((u32)v > pk) {
                pk = (u32)v;
            }
        }
        vr_play_peak = pk;
    }
    vr_pcm_mono_to_stereo((s16 *)data, (int)rlen);
    return (int)(rlen << 1);
}

static const struct audio_vfs_ops vr_pcm_vfs_ops = {
    .fread = vr_pcm_fread,
};

static void vr_pcm_close(vr_pcm_t *h)
{
    union audio_req req = {0};

    if (!h) {
        return;
    }

    h->run = 0;
    os_sem_post(&h->w_sem);
    os_sem_post(&h->r_sem);

    if (h->dec_server) {
        req.dec.cmd = AUDIO_DEC_STOP;
        server_request(h->dec_server, AUDIO_REQ_DEC, &req);
        server_close(h->dec_server);
        h->dec_server = NULL;
    }

    os_sem_del(&h->w_sem, OS_DEL_ALWAYS);
    os_sem_del(&h->r_sem, OS_DEL_ALWAYS);

    if (h->cache) {
        free(h->cache);
    }
    free(h);
}

static void vr_pcm_abort(vr_pcm_t *h)
{
    if (!h) {
        return;
    }
    /* 只唤醒并标记停止，不释放句柄：先让 recv 线程退出，再 ws_close/close */
    h->run = 0;
    os_sem_set(&h->w_sem, 0);
    os_sem_post(&h->w_sem);
    os_sem_set(&h->r_sem, 0);
    os_sem_post(&h->r_sem);
}

static vr_pcm_t *vr_pcm_open(void)
{
    union audio_req req = {0};
    vr_pcm_t *h = zalloc(sizeof(*h));

    if (!h) {
        return NULL;
    }

    os_sem_create(&h->w_sem, 0);
    os_sem_create(&h->r_sem, 0);

    h->cache_size = VR_PCM_CACHE_SIZE;
    h->cache = malloc(h->cache_size);
    if (!h->cache) {
        goto err;
    }
    cbuf_init(&h->cbuf, h->cache, h->cache_size);
    h->run = 1;

    h->dec_server = server_open("audio_server", "dec");
    if (!h->dec_server) {
        goto err;
    }

    req.dec.cmd             = AUDIO_DEC_OPEN;
    req.dec.volume          = VR_DAC_VOLUME;
    req.dec.sample_rate     = VR_SAMPLE_RATE;
    req.dec.channel         = 2;    /* 混音器/DAC 只接受双声道，fread 里做单声道展开 */
    req.dec.output_buf_len  = h->cache_size;
    req.dec.vfs_ops         = &vr_pcm_vfs_ops;
    req.dec.dec_type        = "pcm";
    req.dec.sample_source   = "dac";
    req.dec.file            = (FILE *)h;

    if (server_request(h->dec_server, AUDIO_REQ_DEC, &req)) {
        goto err;
    }

    req.dec.cmd = AUDIO_DEC_START;
    if (server_request(h->dec_server, AUDIO_REQ_DEC, &req)) {
        goto err;
    }

    printf("%s pcm out open\n", VR_TAG);
    return h;

err:
    vr_pcm_close(h);
    return NULL;
}

static int vr_pcm_write(vr_pcm_t *h, const u8 *data, u32 size)
{
    const u8 *p = data;

    if (!h) {
        return -1;
    }

    while (size > 0) {
        u32 wlen;

        if (!h->run) {
            return -1;
        }
        wlen = cbuf_write(&h->cbuf, (void *)p, size);
        if (wlen > 0) {
            os_sem_set(&h->r_sem, 0);
            os_sem_post(&h->r_sem);
            p += wlen;
            size -= wlen;
            continue;
        }
        os_sem_pend(&h->w_sem, 0);
    }
    return 0;
}

/* ---------------- 唤醒提示音 ----------------
 * 唤醒后先播一声本地合成的“叮咚”，再开麦收音（播放器必须先关掉，
 * 否则 MIC ADC 会采到全零）。不依赖任何音频资源文件。 */

#define VR_BEEP_MS                  120
static s16 vr_beep_buf[VR_SAMPLE_RATE / 1000 * VR_BEEP_MS];

static void vr_beep_gen(void)
{
    int n = (int)(sizeof(vr_beep_buf) / sizeof(vr_beep_buf[0]));

    /* 前 60ms 880Hz、后 60ms 1320Hz 的三角波，线性淡出 */
    for (int i = 0; i < n; i++) {
        int period = (i < n / 2) ? (VR_SAMPLE_RATE / 880) : (VR_SAMPLE_RATE / 1320);
        int ph = i % period;
        int tri = (ph < period / 2) ? ph * 2 : (period - ph) * 2;
        int env = (n - i) * 64 / n;

        vr_beep_buf[i] = (s16)((tri - period / 2) * 16000 / period * env / 64);
    }
}

static void vr_play_beep(void)
{
    if (!vr_pcm) {
        return;
    }
    vr_beep_gen();
    vr_pcm_write(vr_pcm, (const u8 *)vr_beep_buf, sizeof(vr_beep_buf));
    /* 解码器会先把 PCM 取进内部缓冲，cbuf 很快就空；
       按提示音时长等够，确保完整播完再关播放器开麦 */
    msleep(VR_BEEP_MS + 80);
}

/* ---------------- 麦克风采集 ---------------- */

static u32 vr_mic_bytes;
static u32 vr_mic_cb_cnt;
static u32 vr_mic_peak;

/* 静音自动收麦：说话后 1s 静音上传；唤醒后 5s 没说话结束；单次最长 10s */
#define VR_VAD_PEAK                 800
#define VR_VAD_SILENCE_MS           1000
#define VR_VAD_NO_SPEECH_MS         5000
#define VR_VAD_MAX_MS               10000
static u32 vr_talk_start_ms;
static u32 vr_last_voice_ms;
static u8 vr_voice_seen;

/* 播放中打断（barge-in）门限：
   回答播放时麦克风也能听到 AI 自己的声音（回声），所以不能只用一个固定峰值门限。
   vr_mon_base 跟踪回声基底（慢升慢降），要求麦克风峰值连续多帧明显超过基底
   （或绝对门限，思考阶段无播放时生效）才判定用户说话了。 */
#define VR_BARGE_FLOOR              900
#define VR_BARGE_ECHO_RATIO         190     /* 相对回声基底 1.9x */
#define VR_BARGE_FRAMES             6       /* 连续 6 帧（20ms/帧 ≈ 120ms） */
#define VR_BARGE_CALIB_MS           350     /* 开始监听后先校准回声基底 */

static void vr_mon_reset(void)
{
    vr_mon_cnt = 0;
    vr_mon_start_ms = 0;
    vr_mon_base = 0;
    vr_mon_zero_ms = 0;
    vr_mon_zero_logged = 0;
    vr_mon_dbg_logged = 0;
    vr_barge = 0;
    vr_play_peak = 0;
}

static void vr_mon_handle(u32 peak)
{
    u32 now = timer_get_ms();
    u32 thr;

    if (!vr_mon_start_ms) {
        vr_mon_start_ms = now;
    }
    if (!vr_mon_base) {
        vr_mon_base = peak;
    }
    thr = vr_mon_base * VR_BARGE_ECHO_RATIO / 100;
    if (thr < VR_BARGE_FLOOR) {
        thr = VR_BARGE_FLOOR;
    }

    /* 诊断：播放中麦克风连续全零（DAC 解码器把 MIC 压静音时会这样） */
    if (vr_play_peak > 0 && peak == 0) {
        vr_mon_zero_ms += VR_MIC_FRAME_MS;
        if (!vr_mon_zero_logged && vr_mon_zero_ms >= 600) {
            vr_mon_zero_logged = 1;
            printf("%s warn: mic silent during playback\n", VR_TAG);
        }
    } else {
        vr_mon_zero_ms = 0;
    }

    /* 开始阶段先校准回声基底，不判定打断 */
    if (now - vr_mon_start_ms < VR_BARGE_CALIB_MS) {
        if (peak > vr_mon_base) {
            vr_mon_base += (peak - vr_mon_base) / 16;
        } else {
            vr_mon_base -= (vr_mon_base - peak) / 32;
        }
        vr_mon_cnt = 0;
        return;
    }
    if (!vr_mon_dbg_logged && now - vr_mon_start_ms >= 1000) {
        vr_mon_dbg_logged = 1;
        printf("%s mon: peak=%u base=%u play=%u\n", VR_TAG,
               (unsigned)peak, (unsigned)vr_mon_base, (unsigned)vr_play_peak);
    }

    if (peak > thr) {
        /* 打断候选：期间不抬高基底，避免阈值被用户语音带高 */
        if (++vr_mon_cnt >= VR_BARGE_FRAMES) {
            vr_mon_cnt = 0;
            if (vr_state == VOLC_RT_STATE_THINKING ||
                vr_state == VOLC_RT_STATE_SPEAKING) {
                vr_barge = 1;
                printf("%s barge-in: peak=%u base=%u thr=%u\n", VR_TAG,
                       (unsigned)peak, (unsigned)vr_mon_base, (unsigned)thr);
            }
        }
        return;
    }
    vr_mon_cnt = 0;
    if (peak > vr_mon_base) {
        vr_mon_base += (peak - vr_mon_base) / 16;   /* 慢升 */
    } else {
        vr_mon_base -= (vr_mon_base - peak) / 32;   /* 慢降 */
    }
}

static int vr_mic_fwrite(void *file, void *data, u32 len)
{
    cbuffer_t *cbuf = (cbuffer_t *)file;
    s16 *pcm = (s16 *)data;
    u32 peak = 0;

    for (u32 i = 0; i < len / 2; i++) {
        s32 v = pcm[i];     /* s32：避免 -32768 取负溢出 */
        if (v < 0) {
            v = -v;
        }
        if (v > peak) {
            peak = v;
        }
    }

    if (vr_monitor) {
        vr_mon_handle(peak);
        return len;
    }

    if (vr_state == VOLC_RT_STATE_LISTEN) {
        u32 now = timer_get_ms();

        if (peak > vr_mic_peak) {
            vr_mic_peak = peak;
        }
        if (peak > VR_VAD_PEAK) {
            vr_voice_seen = 1;
            vr_last_voice_ms = now;
        }
        if (vr_voice_seen && now - vr_last_voice_ms > VR_VAD_SILENCE_MS) {
            vr_talk_req = -1;
        } else if (!vr_voice_seen && now - vr_talk_start_ms > VR_VAD_NO_SPEECH_MS) {
            vr_talk_req = -2;   /* 一直没人说话：取消本轮，不提交 */
        } else if (now - vr_talk_start_ms > VR_VAD_MAX_MS) {
            vr_talk_req = -1;
        }

        vr_mic_cb_cnt++;
        vr_mic_bytes += len;
        if (vr_mic_cb_cnt == 1) {
            printf("%s mic first frame: %u bytes, peak %u\n", VR_TAG, len, peak);
        } else if ((vr_mic_cb_cnt % 50) == 0) {
            printf("%s mic %u frames, %u bytes, peak %u\n",
                   VR_TAG, vr_mic_cb_cnt, vr_mic_bytes, vr_mic_peak);
            vr_mic_peak = 0;
        }

        if (cbuf_write(cbuf, data, len) == 0) {
            /* 缓冲满：只丢掉最旧的 len 字节再写入本帧，避免整段语音被清空 */
            u8 drop[128];
            u32 need = len;
            while (need > 0) {
                u32 chunk = need > sizeof(drop) ? sizeof(drop) : need;
                u32 n = cbuf_read(cbuf, drop, chunk);
                if (n == 0) {
                    break;
                }
                need -= n;
            }
            cbuf_write(cbuf, data, len);
        }
        return len;
    }

    return len;
}

static const struct audio_vfs_ops vr_mic_vfs_ops = {
    .fwrite = vr_mic_fwrite,
};

/* 停编码器（保留 cbuffer，先把剩余音频 flush 出去再释放） */
static void vr_mic_stop(void)
{
    union audio_req req = {0};

    if (vr_enc_server) {
        if (vr_enc_opened) {
            req.enc.cmd = AUDIO_ENC_CLOSE;
            server_request(vr_enc_server, AUDIO_REQ_ENC, &req);
            vr_enc_opened = 0;
        }
        server_close(vr_enc_server);
        vr_enc_server = NULL;
    }
}

static void vr_mic_free(void)
{
    if (vr_mic_pool) {
        free(vr_mic_pool);
        vr_mic_pool = NULL;
    }
}

static void vr_mic_close(void)
{
    vr_mic_stop();
    vr_mic_free();
}

static int vr_mic_open(void)
{
    union audio_req req;

    if (vr_enc_server) {
        return 0;
    }

    vr_enc_server = server_open("audio_server", "enc");
    if (!vr_enc_server) {
        printf("%s open enc fail\n", VR_TAG);
        return -1;
    }

    vr_mic_pool = malloc(VR_MIC_CBUF_SIZE);
    if (!vr_mic_pool) {
        printf("%s no mem for mic cbuf\n", VR_TAG);
        vr_mic_close();
        return -1;
    }
    cbuf_init(&vr_mic_cbuf, vr_mic_pool, VR_MIC_CBUF_SIZE);
    vr_mic_frame_len = 0;

    memset(&req, 0, sizeof(req));
    req.enc.cmd = AUDIO_ENC_OPEN;
    req.enc.channel = VR_CHANNELS;
    req.enc.channel_bit_map = BIT(VR_MIC_ADC_CH);
    req.enc.volume = VR_MIC_GAIN;
    req.enc.sample_rate = VR_SAMPLE_RATE;
    req.enc.frame_size = VR_MIC_FRAME_BYTES;
    req.enc.output_buf_len = req.enc.frame_size * 3;
    req.enc.format = "pcm";
    req.enc.sample_source = "mic";
    req.enc.dns_enable = 1;
    req.enc.vfs_ops = &vr_mic_vfs_ops;
    req.enc.file = (FILE *)&vr_mic_cbuf;

#ifdef CONFIG_ALL_ADC_CHANNEL_OPEN_ENABLE
    /* 四路 ADC 全开时，原厂 ASR/DUI 路径都会先显式设置 MIC 通道模拟增益，
       不设置时 ADC 可能采到全零（自测固件无此问题是因为初始化顺序不同） */
    extern void adc_multiplex_set_gain(const char *source, u8 channel_bit_map, u8 gain);
    adc_multiplex_set_gain("mic", BIT(VR_MIC_ADC_CH), VR_MIC_GAIN);
    const int all_adc_open = 1;
#else
    const int all_adc_open = 0;
#endif

    /* 关键配置一次性打印：all_open 必须和 TCFG_MIC_CHANNEL_NUM 匹配。
       单 MIC 板如果 all_open=1，ADC 会按多路 slot 出数，MIC 数据约 4x 实时。 */
#ifdef TCFG_MIC_CHANNEL_MAP
    printf("%s adc cfg: all_open=%d mic_map=0x%02x mic_num=%d\n",
           VR_TAG, all_adc_open,
           (unsigned)TCFG_MIC_CHANNEL_MAP, TCFG_MIC_CHANNEL_NUM);
#endif

    if (server_request(vr_enc_server, AUDIO_REQ_ENC, &req)) {
        printf("%s enc open fail\n", VR_TAG);
        vr_mic_close();
        return -1;
    }
    vr_enc_opened = 1;
    printf("%s enc open ok: %dHz/%dch frame=%d gain=%d map=0x%02x\n",
           VR_TAG, VR_SAMPLE_RATE, VR_CHANNELS, VR_MIC_FRAME_BYTES,
           VR_MIC_GAIN, (unsigned)BIT(VR_MIC_ADC_CH));
    return 0;
}

/* ---------------- WebSocket 收发 ---------------- */

static void vr_ws_reg(struct websocket_struct *ws)
{
    memset(ws, 0, sizeof(*ws));

    ws->_init         = websockets_client_socket_init;
    ws->_exit         = websockets_client_socket_exit;
    ws->_handshack    = webcockets_client_socket_handshack;
    ws->_send         = websockets_client_socket_send;
    ws->_recv_thread  = websockets_client_socket_recv_thread;
    ws->_heart_thread = websockets_client_socket_heart_thread;
    ws->_recv_cb      = NULL;
    ws->_recv         = NULL;
    ws->websocket_mode = WEBSOCKETS_MODE;
}

static int vr_ws_send_text(const char *text)
{
    int ret;

    if (!vr_ws || vr_ws->websocket_valid != ESTABLISHED) {
        return -1;
    }
    ret = vr_ws->_send(vr_ws, (u8 *)text, strlen(text), WCT_TXTDATA);
    return (ret > 0) ? 0 : -1;
}

/* 下行音频：response.audio.delta -> base64 PCM16/16k -> 播放缓存 */
static void vr_on_audio_delta(const char *text)
{
    const char *p = strstr(text, "\"delta\":\"");
    const char *q;
    int b64_len;
    int max;
    int n;
    u8 *pcm;

    if (vr_ignore_audio) {
        return;     /* 已取消的旧响应残余音频，丢弃 */
    }
    if (!p) {
        return;
    }
    p += 9;
    q = strchr(p, '"');
    if (!q) {
        return;
    }
    b64_len = (int)(q - p);
    max = b64_len / 4 * 3 + 3;
    pcm = malloc(max);
    if (!pcm) {
        return;
    }
    n = vr_b64_decode(p, b64_len, pcm, max);
    if (n > 0 && vr_pcm) {
        if (vr_pcm_write(vr_pcm, pcm, n) == 0) {
            vr_state = VOLC_RT_STATE_SPEAKING;
        }
    }
    free(pcm);
}

/* 从 JSON 文本中提取字符串字段（支持 \" \\ \/ \n \r \t \uXXXX 反转义）；
   key_quoted 形如 "\"delta\""。成功返回 0。 */
static int vr_json_get_str(const char *json, const char *key_quoted, char *out, int out_size)
{
    const char *p = strstr(json, key_quoted);
    int o = 0;

    if (!p || out_size <= 0) {
        return -1;
    }
    p += strlen(key_quoted);
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != ':') {
        return -1;
    }
    p++;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != '"') {
        return -1;
    }
    p++;
    while (*p && *p != '"') {
        char c = *p++;

        if (c == '\\' && *p) {
            char e = *p++;

            switch (e) {
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'u': {
                u32 cp = 0;
                for (int i = 0; i < 4 && *p; i++) {
                    char h = *p++;
                    cp <<= 4;
                    if (h >= '0' && h <= '9') {
                        cp |= (u32)(h - '0');
                    } else if (h >= 'a' && h <= 'f') {
                        cp |= (u32)(h - 'a' + 10);
                    } else if (h >= 'A' && h <= 'F') {
                        cp |= (u32)(h - 'A' + 10);
                    }
                }
                if (cp < 0x80) {
                    c = (char)cp;
                } else if (cp < 0x800) {
                    if (o + 1 < out_size) {
                        out[o++] = (char)(0xC0 | (cp >> 6));
                        out[o++] = (char)(0x80 | (cp & 0x3F));
                    }
                    continue;
                } else {
                    if (o + 2 < out_size) {
                        out[o++] = (char)(0xE0 | (cp >> 12));
                        out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        out[o++] = (char)(0x80 | (cp & 0x3F));
                    }
                    continue;
                }
                break;
            }
            default: c = e; break;
            }
        }
        if (o + 1 >= out_size) {
            break;
        }
        out[o++] = c;
    }
    out[o] = 0;
    return 0;
}

/* 云端转写事件 -> 实时字幕；返回 1 表示已消费。
   豆包 realtime agent 只有助手转写(response.audio_transcript.*)；
   用户输入转写标准协议里是 conversation.item.input_audio_transcription.*，
   网关下发就展示，不下发则忽略。 */
static int vr_handle_text_event(const char *text)
{
    char buf[384];

    /* 已取消的旧响应残余转写，丢弃 */
    if (vr_ignore_audio &&
        (strstr(text, "\"type\":\"response.audio_transcript") ||
         strstr(text, "\"type\":\"response.text."))) {
        return 1;
    }
    if (strstr(text, "\"type\":\"response.audio_transcript.delta\"") ||
        strstr(text, "\"type\":\"response.text.delta\"")) {
        if (vr_json_get_str(text, "\"delta\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_reply_append(buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"response.audio_transcript.done\"")) {
        if (vr_json_get_str(text, "\"transcript\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_reply_set(buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"response.text.done\"")) {
        if (vr_json_get_str(text, "\"text\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_reply_set(buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"conversation.item.input_audio_transcription.delta\"")) {
        if (vr_json_get_str(text, "\"delta\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_user_append(buf);
        } else if (vr_json_get_str(text, "\"transcript\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_user_set(buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"conversation.item.input_audio_transcription.completed\"") ||
        strstr(text, "\"type\":\"conversation.item.input_audio_transcription.result\"")) {
        if (vr_json_get_str(text, "\"transcript\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_user_set(buf);
        }
        return 1;
    }
    return 0;
}

/* 运行在 websocket recv 线程 */
static void vr_ws_recv_cb(u8 *buf, u32 len, u8 type)
{
    /* SDK 的 recv 回调 type 是 websocket 首字节（0x81=text / 0x82=binary），
       不能直接和 WCT_TXTDATA(0x01) 比较；只取低 4 位 opcode 判断 */
    if ((type & 0x0f) != WCT_TXTDATA) {
        return;
    }
    if (len > VR_RX_TEXT_MAX) {
        len = VR_RX_TEXT_MAX;
    }
    memcpy(vr_rx_text, buf, len);
    vr_rx_text[len] = 0;

    /* 音频 delta 是 base64，单独打摘要；其余事件（session/transcript/done/error）
       全部打印出来，方便确认服务端到底回了什么 */
    if (strstr(vr_rx_text, "\"type\":\"response.audio.delta\"")) {
        vr_rx_audio_pkts++;
        if (vr_rx_audio_pkts == 1 || (vr_rx_audio_pkts % 20) == 0) {
            printf("%s rx audio.delta #%d (%d bytes)\n",
                   VR_TAG, vr_rx_audio_pkts, (int)len);
        }
        vr_resp_started = 1;
        vr_on_audio_delta(vr_rx_text);
        return;
    }

    /* 字幕文本事件（回答文本流式/完成、用户输入转写）先于普通日志处理 */
    if (vr_handle_text_event(vr_rx_text)) {
        return;
    }

    printf("%s rx: %.300s\n", VR_TAG, vr_rx_text);

    if (strstr(vr_rx_text, "\"type\":\"response.created\"")) {
        vr_resp_started = 1;
        if (vr_state != VOLC_RT_STATE_LISTEN) {
            vr_state = VOLC_RT_STATE_THINKING;
        }
        story_voice_subtitle_reply_clear();     /* 新一轮回答开始：清掉上一轮字幕 */
        return;
    }
    if (strstr(vr_rx_text, "\"type\":\"response.done\"") ||
        strstr(vr_rx_text, "\"type\":\"response.audio.done\"")) {
        vr_resp_started = 0;
        if (vr_state != VOLC_RT_STATE_LISTEN) {
            vr_state = VOLC_RT_STATE_READY;
        }
        return;
    }
    if (strstr(vr_rx_text, "\"type\":\"session.created\"") ||
        strstr(vr_rx_text, "\"type\":\"session.updated\"")) {
        vr_session_ok = 1;
        return;
    }
    if (strstr(vr_rx_text, "server_error") || strstr(vr_rx_text, "\"type\":\"error\"")) {
        printf("%s server error\n", VR_TAG);
        /* response.cancel 等场景服务端可能回 error：只在思考中回落 READY，
           不要打断正在进行的 LISTEN */
        if (vr_state == VOLC_RT_STATE_THINKING) {
            vr_state = VOLC_RT_STATE_READY;
        }
        return;
    }
}


/* recv 线程真正退出后才允许 free(ws)，避免切换平台时踩堆 */
static void vr_ws_recv_thread(void *p)
{
    struct websocket_struct *ws = (struct websocket_struct *)p;

    ws->_recv_thread(ws);
    if (ws == vr_ws) {
        ws->recv_thread_id = 0;
        vr_ws_recv_exited = 1;
    }
}

static int vr_ws_connect(void)
{
    int inited = 0;

    snprintf(vr_auth, sizeof(vr_auth), "Authorization: Bearer %s\r\n", VOLC_RT_API_KEY);

    vr_ws = malloc(sizeof(*vr_ws));
    if (!vr_ws) {
        return -1;
    }

    vr_ws_reg(vr_ws);
    vr_ws->ip_or_url = (u8 *)VOLC_RT_WS_URL;
    vr_ws->origin_str = NULL;
    vr_ws->user_agent_str = vr_auth;
    /* AC79 SDK 里 recv_time_out 同时是收包线程的空闲轮询间隔；
       保持 1s（与 ASR agent/原平台一致），放大会导致会话帧迟迟不读、
       关闭时 KILL_WAIT 等很久。 */
    vr_ws->recv_time_out = 1000;
    vr_ws->recv_buf_size = VR_WS_RECV_BUF_SIZE;
    vr_ws->recv_buf = malloc(VR_WS_RECV_BUF_SIZE);
    if (!vr_ws->recv_buf) {
        goto fail;
    }
    vr_ws->_recv_cb = vr_ws_recv_cb;

    if (websockets_struct_check(sizeof(*vr_ws)) == FALSE) {
        printf("%s websocket struct mismatch\n", VR_TAG);
        goto fail;
    }
    if (vr_ws->_init(vr_ws) == FALSE) {
        printf("%s websocket init fail\n", VR_TAG);
        goto fail;
    }
    inited = 1;

    /* 明确清掉线程 id：本工程不启动库心跳，失败路径也不能 kill 野 id */
    vr_ws->recv_thread_id = 0;
    vr_ws->ping_thread_id = 0;

    printf("%s connecting %s\n", VR_TAG, VOLC_RT_WS_URL);
    if (vr_ws->_handshack(vr_ws) == FALSE) {
        printf("%s websocket handshake fail\n", VR_TAG);
        goto fail;
    }

    vr_ws_recv_exited = 0;
    thread_fork("vr_ws_recv", 18, 2048, 0, &vr_ws->recv_thread_id,
                vr_ws_recv_thread, vr_ws);

    /* 不启动 SDK 自带心跳线程：它会周期发 PING，火山网关回 PONG 后
       SDK 收包解析会直接退出连接。保活改用主循环 20s 的 session.update。 */
    vr_ws->ping_thread_id = 0;

    printf("%s websocket connected\n", VR_TAG);
    return 0;

fail:
    if (inited) {
        vr_ws->_exit(vr_ws);
    } else if (vr_ws->recv_buf) {
        free(vr_ws->recv_buf);
        vr_ws->recv_buf = NULL;
    }
    free(vr_ws);
    vr_ws = NULL;
    return -1;
}

static void vr_ws_close(void)
{
    if (!vr_ws) {
        return;
    }

    /* 先让 recv 线程自己退出，再调 _exit 释放 SSL/socket：
       收包线程此时可能正阻塞在 mbedtls_ssl_read 里，先 _exit 会立刻
       free 掉 SSL 上下文，造成 use-after-free/踩堆 → 设备重启。
       把 websocket_valid 置为非 ESTABLISHED，收包线程在下一次 recv 返回
       （最长一个 recv_time_out=1s）后就会走正常退出路径。 */
    vr_ws->websocket_valid = NOT_ESTABLISHED;
    if (vr_ws->recv_thread_id) {
        thread_kill(&vr_ws->recv_thread_id, KILL_REQ);
    }
    if (vr_ws->ping_thread_id) {
        thread_kill(&vr_ws->ping_thread_id, KILL_REQ);
    }

    for (int i = 0; i < 150 && !vr_ws_recv_exited; i++) {
        msleep(10);
    }
    if (!vr_ws_recv_exited) {
        printf("%s warn: ws recv not exit, force kill\n", VR_TAG);
        if (vr_ws->recv_thread_id) {
            thread_kill(&vr_ws->recv_thread_id, KILL_FORCE);
        }
        msleep(30);
    }

    /* recv 线程已退出（或已强制终止），此时再释放 SSL/socket 资源 */
    vr_ws->_exit(vr_ws);
    free(vr_ws);
    vr_ws = NULL;
    vr_ws_recv_exited = 1;
}

static int vr_session_setup(void)
{
    int n;

    vr_session_ok = 0;
    n = snprintf(vr_tx_buf, sizeof(vr_tx_buf),
                 "{\"type\":\"session.update\",\"session\":{"
                 "\"modalities\":[\"text\",\"audio\"],"
                 "\"instructions\":\"%s\","
                 "\"input_audio_format\":\"pcm16\","
                 "\"temperature\":0.7,"
                 "\"tts\":{\"speaker\":\"%s\",\"audio_config\":"
                 "{\"format\":\"pcm16\",\"sample_rate\":16000,\"channel\":1}}"
                 "}}",
                 VOLC_RT_INSTRUCTIONS, VOLC_RT_TTS_SPEAKER);
    if (n <= 0 || n >= (int)sizeof(vr_tx_buf)) {
        return -1;
    }
    if (vr_ws_send_text(vr_tx_buf) != 0) {
        printf("%s session.update send fail\n", VR_TAG);
        return -1;
    }

    for (int i = 0; i < 500; i++) {
        if (vr_session_ok) {
            printf("%s session ready\n", VR_TAG);
            return 0;
        }
        if (!vr_ws || vr_ws->websocket_valid != ESTABLISHED) {
            return -1;
        }
        msleep(10);
    }
    printf("%s session.update timeout\n", VR_TAG);
    return -1;
}

/* ---------------- 上行麦克风 ---------------- */

static int vr_send_audio_frame(const u8 *data, int len)
{
    int b64_len;
    int n;

    b64_len = vr_b64_encode(data, len, vr_b64_buf, sizeof(vr_b64_buf));
    if (b64_len <= 0) {
        return -1;
    }
    n = snprintf(vr_tx_buf, sizeof(vr_tx_buf),
                 "{\"type\":\"input_audio_buffer.append\",\"audio\":\"%s\"}",
                 vr_b64_buf);
    if (n <= 0 || n >= (int)sizeof(vr_tx_buf)) {
        return -1;
    }

    n = vr_ws_send_text(vr_tx_buf);
    if (n == 0) {
        vr_tx_frames++;
        vr_tx_bytes += len;
        if (vr_tx_frames == 1 || (vr_tx_frames % 20) == 0) {
            printf("%s tx %d frames (%d bytes)\n", VR_TAG, vr_tx_frames, vr_tx_bytes);
        }
    } else {
        vr_tx_fail++;
        if (vr_tx_fail == 1 || (vr_tx_fail % 20) == 0) {
            printf("%s tx FAIL #%d (append %d bytes, ret %d)\n",
                   VR_TAG, vr_tx_fail, len, n);
        }
    }
    return n;
}

/* 凑满一帧（60ms）就发；剩余数据在 stop 时 flush。
   每次循环最多补发几帧：网络/TLS 发送偶发阻塞后能追回积压，避免只发出开头
   几秒、用户后面说话全被丢在 cbuf 里（云端 audio_tokens=0 的典型现象）。 */
static void vr_mic_pump(void)
{
    u32 now = timer_get_ms();
    int budget = 4;

    while (budget-- > 0) {
        if (now - vr_mic_last_send < VR_SEND_FRAME_MS) {
            break;
        }

        while (vr_mic_frame_len < VR_SEND_FRAME_BYTES) {
            int n = cbuf_read(&vr_mic_cbuf, vr_mic_frame + vr_mic_frame_len,
                              VR_SEND_FRAME_BYTES - vr_mic_frame_len);
            if (n <= 0) {
                break;
            }
            vr_mic_frame_len += n;
        }

        if (vr_mic_frame_len < VR_SEND_FRAME_BYTES) {
            break;
        }

        vr_mic_last_send += VR_SEND_FRAME_MS;
        if (now - vr_mic_last_send > VR_SEND_FRAME_MS * 4) {
            vr_mic_last_send = now;
        }
        if (vr_send_audio_frame(vr_mic_frame, VR_SEND_FRAME_BYTES) != 0) {
            /* 发送失败：保留这一帧下轮重试，并退避到下一拍 */
            vr_mic_last_send = now;
            break;
        }
        vr_mic_frame_len = 0;
    }
}

static void vr_mic_flush(void)
{
    for (;;) {
        int n;

        while (vr_mic_frame_len < VR_SEND_FRAME_BYTES) {
            n = cbuf_read(&vr_mic_cbuf, vr_mic_frame + vr_mic_frame_len,
                          VR_SEND_FRAME_BYTES - vr_mic_frame_len);
            if (n <= 0) {
                break;
            }
            vr_mic_frame_len += n;
        }
        if (vr_mic_frame_len <= 0) {
            break;
        }
        vr_send_audio_frame(vr_mic_frame, vr_mic_frame_len);
        vr_mic_frame_len = 0;
        if (cbuf_get_data_size(&vr_mic_cbuf) == 0) {
            break;
        }
    }
}

/* 开始一轮收音：复用已打开的监听编码器（打断/连续对话），否则新开麦。
   清掉上一阶段残留的 cbuf/状态。返回 0 成功。 */
static int vr_begin_listen(void)
{
    if (!(vr_enc_server ? vr_enc_opened : (vr_mic_open() == 0))) {
        return -1;
    }
    vr_monitor = 0;
    vr_mon_reset();
    cbuf_clear(&vr_mic_cbuf);
    vr_mic_frame_len = 0;
    vr_mic_last_send = timer_get_ms();
    vr_tx_frames = 0;
    vr_tx_bytes = 0;
    vr_tx_fail = 0;
    vr_mic_cb_cnt = 0;
    vr_mic_bytes = 0;
    vr_mic_peak = 0;
    vr_talk_start_ms = timer_get_ms();
    vr_last_voice_ms = vr_talk_start_ms;
    vr_voice_seen = 0;
    vr_rx_audio_pkts = 0;
    vr_resp_started = 0;
    vr_ignore_audio = 0;
    story_voice_subtitle_user_set("");      /* 新一轮用户字幕从空开始 */
    vr_state = VOLC_RT_STATE_LISTEN;
    return 0;
}

/* 打断当前回答：停本地播放 + 发 response.cancel，回 READY。
   麦克风保持打开（monitor），后续可复用编码器立即进入收音。 */
static void vr_cancel_response(void)
{
    if (vr_pcm) {
        vr_pcm_t *old = vr_pcm;

        vr_pcm = NULL;
        vr_pcm_abort(old);
        if (vr_pcm_reap) {
            vr_pcm_close(vr_pcm_reap);
        }
        vr_pcm_reap = old;
        vr_pcm_reap_ms = timer_get_ms();
    }
    vr_ws_send_text("{\"type\":\"response.cancel\"}");
    vr_ignore_audio = 1;
    vr_resp_started = 0;
    vr_state = VOLC_RT_STATE_READY;
    vr_idle_pcm_ms = 0;
}

/* ---------------- 主循环 ---------------- */

static void vr_run_loop(void)
{
    u32 think_start = 0;

    while (vr_ws) {
        if (!vr_active) {
            return;
        }
        if (vr_ws->websocket_valid != ESTABLISHED) {
            printf("%s disconnected\n", VR_TAG);
            return;
        }

        /* 延迟回收被打断的播放器句柄：避开 recv 线程可能还在写旧句柄 */
        if (vr_pcm_reap && timer_get_ms() - vr_pcm_reap_ms >= 50) {
            vr_pcm_t *r = vr_pcm_reap;

            vr_pcm_reap = NULL;
            vr_pcm_close(r);
        }

        if (vr_talk_req == 1 || vr_talk_req == 2) {
            int with_beep = (vr_talk_req == 2);

            vr_talk_req = 0;
            if (vr_state == VOLC_RT_STATE_READY) {
                /* 唤醒路径先播提示音；提示音播完再关播放器/开麦 */
                if (with_beep) {
                    if (!vr_pcm) {
                        vr_pcm = vr_pcm_open();
                    }
                    if (vr_pcm) {
                        vr_beeping = 1;
                        vr_play_beep();
                        vr_beeping = 0;
                    }
                }
                /* 收音期间必须关掉播放器：DAC 解码器先打开时 MIC ADC 会采到全零 */
                if (vr_pcm) {
                    vr_pcm_t *old = vr_pcm;
                    vr_pcm = NULL;      /* 先摘指针，避免 recv 线程写已关闭的句柄 */
                    vr_pcm_close(old);
                    printf("%s pcm out closed for mic\n", VR_TAG);
                }
                if (vr_begin_listen() == 0) {
                    printf("%s listen start\n", VR_TAG);
                }
            }
        } else if (vr_talk_req == -1) {
            vr_talk_req = 0;
            if (vr_state == VOLC_RT_STATE_LISTEN) {
                /* 保留麦克风编码器做播放期间的打断监听：切到 monitor
                   （之后帧不再进 cbuf，只做峰值检测），把已采集的语音 flush
                   出去再 commit；不关编码器，保持“先开麦、后开播放器”的顺序 */
                vr_monitor = 1;
                vr_mon_reset();
                vr_mic_flush();
                cbuf_clear(&vr_mic_cbuf);
                /* 重新打开 PCM 播放器（必须在 response.audio.delta 之前就绪） */
                if (!vr_pcm) {
                    vr_pcm = vr_pcm_open();
                    if (!vr_pcm) {
                        printf("%s pcm out reopen fail\n", VR_TAG);
                    }
                }
                printf("%s commit (%d frames, %d bytes, fail=%d, mic %d frames/%d bytes, peak %d)\n",
                       VR_TAG, vr_tx_frames, vr_tx_bytes, vr_tx_fail,
                       vr_mic_cb_cnt, vr_mic_bytes, vr_mic_peak);
                {
                    int commit_ret = vr_ws_send_text("{\"type\":\"input_audio_buffer.commit\"}");
                    /* 火山 agent 必须带 response.modalities，否则不会生成回答 */
                    int resp_ret = vr_ws_send_text("{\"type\":\"response.create\","
                                                   "\"response\":{\"modalities\":[\"text\",\"audio\"]}}");
                    printf("%s commit send=%d, response.create send=%d\n",
                           VR_TAG, commit_ret, resp_ret);
                }
                vr_state = VOLC_RT_STATE_THINKING;
                think_start = timer_get_ms();
                vr_resp_started = 0;
                vr_rx_audio_pkts = 0;
                vr_ignore_audio = 0;
                printf("%s talk end, wait response\n", VR_TAG);
            }
        } else if (vr_talk_req == -2) {
            /* 静音超时（一直没人说话）：不发 commit/response，清云端输入缓冲回空闲 */
            vr_talk_req = 0;
            if (vr_state == VOLC_RT_STATE_LISTEN) {
                vr_monitor = 0;
                vr_mic_close();
                vr_ws_send_text("{\"type\":\"input_audio_buffer.clear\"}");
                vr_resp_started = 0;
                vr_state = VOLC_RT_STATE_READY;
                printf("%s listen timeout -> ready\n", VR_TAG);
            }
        } else if (vr_talk_req == 3) {
            /* 点屏打断当前回答 */
            vr_talk_req = 0;
            if (vr_state == VOLC_RT_STATE_THINKING || vr_state == VOLC_RT_STATE_SPEAKING ||
                (vr_state == VOLC_RT_STATE_READY && vr_pcm)) {
                printf("%s interrupt response\n", VR_TAG);
                vr_cancel_response();
            }
        }

        /* 播放中打断（监听回调置位）：取消当前回答并立即进入下一轮收音 */
        if (vr_barge) {
            vr_barge = 0;
            if (vr_state == VOLC_RT_STATE_THINKING || vr_state == VOLC_RT_STATE_SPEAKING) {
                printf("%s barge-in -> cancel response\n", VR_TAG);
                vr_cancel_response();
                if (vr_begin_listen() == 0) {
                    printf("%s barge listen start\n", VR_TAG);
                }
            }
        }

        if (vr_state == VOLC_RT_STATE_LISTEN) {
            vr_mic_pump();
        } else if (vr_state == VOLC_RT_STATE_THINKING || vr_state == VOLC_RT_STATE_SPEAKING) {
            /* 思考/回答期间：麦克风编码器保持打开做打断监听；PCM 按需打开 */
            if (vr_enc_server && !vr_monitor) {
                vr_monitor = 1;
                vr_mon_reset();
                cbuf_clear(&vr_mic_cbuf);
                vr_mic_frame_len = 0;
            }
            if (!vr_pcm) {
                vr_pcm = vr_pcm_open();
            }
        } else if (vr_enc_server && !vr_beeping) {
            /* 空闲（READY 等）：关掉监听麦克风，把 MIC0 让给本地 KWS */
            vr_monitor = 0;
            vr_mic_close();
        }

        if (vr_state == VOLC_RT_STATE_THINKING) {
            u32 now = timer_get_ms();

            /* 不再自动重发 response.create：实测服务端 response.created 可能
               晚于 8s（2026-12-14 日志：重发后 0.3s 才到），重发会生成两个
               response，随后云端 server_error 并断链。宁可等到超时回 READY，
               也不要制造重复 response。 */
            if (!vr_resp_started && now - think_start > VR_RESPONSE_TIMEOUT_MS) {
                printf("%s response timeout\n", VR_TAG);
                vr_state = VOLC_RT_STATE_READY;
            }
        }

        /* 云端空闲（READY、无收音/播放）时关闭 PCM 解码器，把 MIC0 让给本地 KWS。
           等播放缓存排空并留 150ms 尾音再关，避免截断最后一个音节。 */
        if (vr_state == VOLC_RT_STATE_READY && vr_pcm && vr_talk_req == 0 && !vr_beeping) {
            if (cbuf_get_data_size(&vr_pcm->cbuf) == 0) {
                if (!vr_idle_pcm_ms) {
                    vr_idle_pcm_ms = timer_get_ms();
                } else if (timer_get_ms() - vr_idle_pcm_ms >= 150) {
                    vr_pcm_t *old = vr_pcm;
                    vr_pcm = NULL;
                    vr_pcm_close(old);
                    vr_idle_pcm_ms = 0;
                    printf("%s pcm out closed idle\n", VR_TAG);
                }
            } else {
                vr_idle_pcm_ms = 0;
            }
        } else {
            vr_idle_pcm_ms = 0;
        }

        os_time_dly(1);     /* 10ms */
    }
}

static void vr_task(void *p)
{
    (void)p;
    printf("%s task start\n", VR_TAG);

    while (1) {
        if (!vr_active) {
            if (vr_ws) {
                vr_state = VOLC_RT_STATE_IDLE;
                vr_monitor = 0;
                vr_barge = 0;
                vr_ignore_audio = 0;
                if (vr_pcm) {
                    vr_pcm_abort(vr_pcm);
                }
                vr_ws_close();
                vr_mic_close();
                if (vr_pcm) {
                    vr_pcm_close(vr_pcm);
                    vr_pcm = NULL;
                }
                if (vr_pcm_reap) {
                    vr_pcm_close(vr_pcm_reap);
                    vr_pcm_reap = NULL;
                }
            }
            if (vr_state != VOLC_RT_STATE_IDLE) {
                vr_state = VOLC_RT_STATE_IDLE;
            }
            if (!vr_active) {
                vr_quiesced = 1;
            }
            msleep(200);
            continue;
        }

        if (wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
            if (vr_state != VOLC_RT_STATE_IDLE) {
                vr_state = VOLC_RT_STATE_IDLE;
            }
            msleep(1000);
            continue;
        }

        if (!vr_ws) {
            vr_state = VOLC_RT_STATE_CONNECTING;
            if (vr_ws_connect() == 0 && vr_session_setup() == 0) {
                if (!vr_active) {
                    vr_ws_close();
                    continue;
                }
                /* 不在这里常开 PCM 解码器：DAC 解码器常开会令本板 MIC ADC 采到全零，
                   静止等待时 KWS 需要用 MIC0 听唤醒词；提示音/回答播放时按需打开。 */
                vr_state = VOLC_RT_STATE_READY;
                printf("%s ready\n", VR_TAG);
            } else {
                vr_ws_close();
                vr_state = VOLC_RT_STATE_ERROR;
            }
            if (vr_state == VOLC_RT_STATE_ERROR) {
                msleep(2000);
            }
            continue;
        }

        vr_run_loop();

        /* 先置 IDLE：避免 UI 在下面的资源释放过程中调用 start_talk，
           访问即将被释放的 PCM 播放句柄 */
        vr_state = VOLC_RT_STATE_IDLE;
        vr_monitor = 0;
        vr_barge = 0;
        vr_ignore_audio = 0;

        /* 先让可能阻塞在 pcm_write 的 recv 线程退出，再停 WS/释放播放器 */
        if (vr_pcm) {
            vr_pcm_abort(vr_pcm);
        }
        /* 先停 WS 线程（接收回调里会写播放缓存），再关播放器和麦克风 */
        vr_ws_close();
        vr_mic_close();
        if (vr_pcm) {
            vr_pcm_close(vr_pcm);
            vr_pcm = NULL;
        }
        if (vr_pcm_reap) {
            vr_pcm_close(vr_pcm_reap);
            vr_pcm_reap = NULL;
        }
        /* 资源已释放完，允许挂起方（story_voice_suspend）立刻返回；
           后面的 msleep 只是空闲轮询间隔，不应让等待方白等 500ms */
        vr_quiesced = 1;
        msleep(500);
    }
}

/* ---------------- 对外接口 ---------------- */

void volc_rt_set_active(int on)
{
    if (on) {
        vr_quiesced = 0;
    }
    vr_active = on ? 1 : 0;
}

int volc_rt_is_quiesced(void)
{
    return vr_quiesced;
}

int volc_rt_init(void)
{
    if (vr_inited) {
        return 0;
    }
    vr_inited = 1;
    return thread_fork("volc_rt", 15, 2048, 0, NULL, vr_task, NULL);
}

int volc_rt_start_talk(void)
{
    if (!vr_inited || vr_state != VOLC_RT_STATE_READY) {
        return -1;
    }
    /* 上一轮回答还没播完时先不收音，避免两轮音频混在一起 */
    if (vr_pcm && cbuf_get_data_size(&vr_pcm->cbuf) > 0) {
        return -1;
    }
    vr_talk_req = 1;
    return 0;
}

int volc_rt_start_talk_beep(void)
{
    if (!vr_inited || vr_state != VOLC_RT_STATE_READY) {
        return -1;
    }
    if (vr_pcm && cbuf_get_data_size(&vr_pcm->cbuf) > 0) {
        return -1;
    }
    vr_talk_req = 2;    /* 2 = 先播提示音再收音 */
    return 0;
}

int volc_rt_stop_talk(void)
{
    if (!vr_inited) {
        return -1;
    }
    /* 无条件置停止请求：即使 start 还没来得及被 worker 处理，
       也能把排队中的开始请求覆盖掉，不会出现"按下后一直收音" */
    vr_talk_req = -1;
    return 0;
}

int volc_rt_interrupt(void)
{
    if (!vr_inited) {
        return -1;
    }
    vr_talk_req = 3;    /* 3 = 打断当前回答（停播放 + response.cancel） */
    return 0;
}

int volc_rt_is_playing(void)
{
    return vr_beeping || (vr_pcm && cbuf_get_data_size(&vr_pcm->cbuf) > 0);
}

int volc_rt_get_state(void)
{
    /* response.done 到达时播放缓存里可能还有没播完的音频。
       对外保持 SPEAKING 直到播完，避免 UI 提前回 READY、
       最后一次重绘和音频播放抢总线导致状态停在“思考中” */
    if (vr_beeping ||
        (vr_state == VOLC_RT_STATE_READY && vr_pcm)) {
        /* READY 但播放器/尾音还没关完也按 SPEAKING 对外：UI 要等解码器
           真正关闭（空闲子循环关闭后 vr_pcm=NULL）再回 IDLE 恢复 KWS。 */
        return VOLC_RT_STATE_SPEAKING;
    }
    return vr_state;
}

const char *volc_rt_state_str(void)
{
    switch (volc_rt_get_state()) {
    case VOLC_RT_STATE_CONNECTING:
        return "连接中...";
    case VOLC_RT_STATE_READY:
        return "按住屏幕说话";
    case VOLC_RT_STATE_LISTEN:
        return "聆听中...";
    case VOLC_RT_STATE_THINKING:
        return "思考中...";
    case VOLC_RT_STATE_SPEAKING:
        return "正在回答...";
    case VOLC_RT_STATE_ERROR:
        return "连接失败，请检查网络";
    default:
        return "网络未就绪";
    }
}

#endif /* CONFIG_STORY_VOLC_RT_ENABLE */
