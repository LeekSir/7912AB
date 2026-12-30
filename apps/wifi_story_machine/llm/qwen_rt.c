/* 千问 Qwen-Omni-Realtime 语音 agent
 *
 * 链路：
 *   触摸屏按住/唤醒词 -> MIC PCM16/16k 采集 -> WebSocket input_audio_buffer.append
 *   松开/静音1s -> input_audio_buffer.commit -> 等 committed -> response.create
 *        -> response.audio.delta（base64 PCM16/24k）-> DAC 播放
 *
 * 接入：百炼业务空间专属域名 + DashScope API Key；
 * Manual 模式（turn_detection=null）；enable_search 走平台侧联网搜索。
 */

#include "system/includes.h"
#include "app_config.h"
#include "wifi/wifi_connect.h"
#include "web_socket/websocket_api.h"
#include "server/audio_server.h"
#include "server/server_core.h"
#include "generic/circular_buf.h"
#include "os/os_api.h"

#include "qwen_rt.h"
#include "qwen_rt_config.h"
#include "story_voice.h"

#if CONFIG_STORY_QWEN_RT_ENABLE

#define QW_TAG                      "[QWEN_RT]"

#define QW_SAMPLE_RATE              16000   /* MIC 输入 */
#define QW_OUTPUT_RATE              24000   /* Qwen 下行为 24k PCM */
#define QW_CHANNELS                 1
#define QW_BITS                     16

#define QW_MIC_ADC_CH               0       /* MIC0 -> ADC 逻辑通道 0（PA2/PA1 差分） */
#define QW_MIC_GAIN                 70      /* 与 MIC 自测一致，100 容易削顶 */
#define QW_MIC_FRAME_MS             20
#define QW_MIC_FRAME_BYTES          (QW_SAMPLE_RATE / 1000 * QW_MIC_FRAME_MS * (QW_BITS / 8) * QW_CHANNELS)
#define QW_SEND_FRAME_MS            100
#define QW_SEND_FRAME_BYTES         (QW_SAMPLE_RATE / 1000 * QW_SEND_FRAME_MS * (QW_BITS / 8) * QW_CHANNELS)

#define QW_MIC_CBUF_SIZE            (16 * 1024)
/* Qwen 的 response.audio.delta 是整段 base64 JSON：实测单帧最大 ~20680 字节
 * （24k PCM 每包 320ms，JSON 约 16.4~20.7KB）。SDK 官方 websocket 示例
 * recv_buf 用 30KB；这里 8KB/16KB 会把 JSON 尾部截掉，导致整包解析失败、无声。 */
#define QW_WS_RECV_BUF_SIZE         (32 * 1024)
#define QW_RX_TEXT_MAX              (32 * 1024)
#define QW_B64_BUF_SIZE             (QW_SEND_FRAME_BYTES * 4 / 3 + 8)
#define QW_TX_BUF_SIZE              (QW_B64_BUF_SIZE + 128)
#define QW_PCM_CACHE_SIZE           (QW_OUTPUT_RATE * 2)    /* 1s 24k mono PCM16 */
#define QW_DAC_VOLUME               70
#define QW_RESPONSE_TIMEOUT_MS      20000

/* ---------------- 状态 ---------------- */

static volatile int qw_state = QWEN_RT_STATE_IDLE;
static volatile int qw_active;
static volatile int qw_quiesced = 1;
static volatile int qw_inited;
static volatile int qw_talk_req;        /* 1=开始说话,-1=结束说话,-2=静音超时取消,3=打断回答 */
static volatile int qw_session_ok;
static volatile int qw_resp_started;    /* 本轮已收到 response.created / audio.delta */
static volatile int qw_committed;       /* input_audio_buffer.committed 已收到 */
static volatile int qw_beeping;         /* 正在播唤醒提示音 */
static volatile int qw_ignore_audio;    /* 1=刚 response.cancel，忽略旧响应残余 audio.delta */
static volatile int qw_monitor;         /* 1=思考/回答期间麦克风做打断监听 */
static volatile int qw_barge;           /* 1=监听检测到用户说话，run loop 处理打断 */
static volatile u32 qw_play_peak;       /* 最近一帧播放 PCM 峰值（回声门限参考） */
static u8  qw_mon_cnt;
static u32 qw_mon_start_ms;
static u32 qw_mon_base;                 /* 回声基底（麦克风峰值平滑） */
static u32 qw_mon_zero_ms;              /* 监听连续全零时长（诊断） */
static u8  qw_mon_zero_logged;
static u8  qw_mon_dbg_logged;
static u32 qw_idle_pcm_ms;              /* 空闲关解码器前的尾音等待起点 */
static int qw_rx_audio_pkts;
static int qw_tx_frames;
static int qw_tx_bytes;
static int qw_tx_fail;

/* ---------------- WebSocket ---------------- */

static struct websocket_struct *qw_ws;
static volatile int qw_ws_recv_exited = 1;
static char qw_auth[256];
static char qw_ws_url[512];
static char qw_rx_text[QW_RX_TEXT_MAX + 1];
static char qw_tx_buf[QW_TX_BUF_SIZE];
static char qw_b64_buf[QW_B64_BUF_SIZE];

/* ---------------- 麦克风采集 ---------------- */

static void *qw_enc_server;
static u8 qw_enc_opened;
static u8 *qw_mic_pool;
static cbuffer_t qw_mic_cbuf;
static u8 qw_mic_frame[QW_SEND_FRAME_BYTES];
static int qw_mic_frame_len;
static u32 qw_mic_last_send;

/* ---------------- PCM 播放 ---------------- */

typedef struct {
    void *dec_server;
    u8 *cache;
    u32 cache_size;
    cbuffer_t cbuf;
    OS_SEM w_sem;
    OS_SEM r_sem;
    volatile u8 run;
} qw_pcm_t;

static qw_pcm_t *qw_pcm;
static qw_pcm_t *qw_pcm_reap;           /* 打断后延迟回收的播放器（避开 recv 线程正在写） */
static u32 qw_pcm_reap_ms;

/* ---------------- base64 ---------------- */

static const char qw_b64_tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int qw_b64_encode(const u8 *src, int len, char *out, int out_size)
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
        out[o++] = qw_b64_tab[(v >> 18) & 0x3f];
        out[o++] = qw_b64_tab[(v >> 12) & 0x3f];
        out[o++] = (remain > 1) ? qw_b64_tab[(v >> 6) & 0x3f] : '=';
        out[o++] = (remain > 2) ? qw_b64_tab[v & 0x3f] : '=';
    }
    out[o] = 0;
    return o;
}

static int qw_b64_val(char c)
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

static int qw_b64_decode(const char *src, int len, u8 *out, int out_size)
{
    u32 v = 0;
    int bits = 0;
    int o = 0;

    for (int i = 0; i < len; i++) {
        int d;

        if (src[i] == '=') {
            break;
        }
        d = qw_b64_val(src[i]);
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

static void qw_pcm_mono_to_stereo(s16 *data, int mono_bytes)
{
    s16 *start = (s16 *)((u8 *)data + mono_bytes);
    s16 *end = (s16 *)((u8 *)data + mono_bytes * 2);

    for (int i = 0; i < mono_bytes / 2; i++) {
        *--end = *--start;
        *--end = *start;
    }
}

static int qw_pcm_fread(void *priv, void *data, u32 len)
{
    qw_pcm_t *h = (qw_pcm_t *)priv;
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
        qw_play_peak = pk;
    }
    qw_pcm_mono_to_stereo((s16 *)data, (int)rlen);
    return (int)(rlen << 1);
}

static const struct audio_vfs_ops qw_pcm_vfs_ops = {
    .fread = qw_pcm_fread,
};

static void qw_pcm_close(qw_pcm_t *h)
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

static void qw_pcm_abort(qw_pcm_t *h)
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

static qw_pcm_t *qw_pcm_open(void)
{
    union audio_req req = {0};
    qw_pcm_t *h = zalloc(sizeof(*h));

    if (!h) {
        return NULL;
    }

    os_sem_create(&h->w_sem, 0);
    os_sem_create(&h->r_sem, 0);

    h->cache_size = QW_PCM_CACHE_SIZE;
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
    req.dec.volume          = QW_DAC_VOLUME;
    req.dec.sample_rate     = QW_OUTPUT_RATE;
    req.dec.channel         = 2;    /* 混音器/DAC 只接受双声道，fread 里做单声道展开 */
    req.dec.output_buf_len  = h->cache_size;
    req.dec.vfs_ops         = &qw_pcm_vfs_ops;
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

    printf("%s pcm out open\n", QW_TAG);
    return h;

err:
    qw_pcm_close(h);
    return NULL;
}

static int qw_pcm_write(qw_pcm_t *h, const u8 *data, u32 size)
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

#define QW_BEEP_MS                  120
static s16 qw_beep_buf[QW_OUTPUT_RATE / 1000 * QW_BEEP_MS];

static void qw_beep_gen(void)
{
    int n = (int)(sizeof(qw_beep_buf) / sizeof(qw_beep_buf[0]));

    /* 前 60ms 880Hz、后 60ms 1320Hz 的三角波，线性淡出 */
    for (int i = 0; i < n; i++) {
        int period = (i < n / 2) ? (QW_OUTPUT_RATE / 880) : (QW_OUTPUT_RATE / 1320);
        int ph = i % period;
        int tri = (ph < period / 2) ? ph * 2 : (period - ph) * 2;
        int env = (n - i) * 64 / n;

        qw_beep_buf[i] = (s16)((tri - period / 2) * 16000 / period * env / 64);
    }
}

static void qw_play_beep(void)
{
    if (!qw_pcm) {
        return;
    }
    qw_beep_gen();
    qw_pcm_write(qw_pcm, (const u8 *)qw_beep_buf, sizeof(qw_beep_buf));
    /* 解码器会先把 PCM 取进内部缓冲，cbuf 很快就空；
       按提示音时长等够，确保完整播完再关播放器开麦 */
    msleep(QW_BEEP_MS + 80);
}

/* ---------------- 麦克风采集 ---------------- */

static u32 qw_mic_bytes;
static u32 qw_mic_cb_cnt;
static u32 qw_mic_peak;

/* 静音自动收麦：说话后 1s 静音上传；唤醒后 5s 没说话结束；单次最长 10s */
#define QW_VAD_PEAK                 800
#define QW_VAD_SILENCE_MS           1000
#define QW_VAD_NO_SPEECH_MS         5000
#define QW_VAD_MAX_MS               10000
static u32 qw_talk_start_ms;
static u32 qw_last_voice_ms;
static u8 qw_voice_seen;

/* 播放中打断（barge-in）门限：与豆包侧一致（自适应回声基底 + 连续帧确认） */
#define QW_BARGE_FLOOR              900
#define QW_BARGE_ECHO_RATIO         190     /* 相对回声基底 1.9x */
#define QW_BARGE_FRAMES             6       /* 连续 6 帧（20ms/帧 ≈ 120ms） */
#define QW_BARGE_CALIB_MS           350     /* 开始监听后先校准回声基底 */

static void qw_mon_reset(void)
{
    qw_mon_cnt = 0;
    qw_mon_start_ms = 0;
    qw_mon_base = 0;
    qw_mon_zero_ms = 0;
    qw_mon_zero_logged = 0;
    qw_mon_dbg_logged = 0;
    qw_barge = 0;
    qw_play_peak = 0;
}

static void qw_mon_handle(u32 peak)
{
    u32 now = timer_get_ms();
    u32 thr;

    if (!qw_mon_start_ms) {
        qw_mon_start_ms = now;
    }
    if (!qw_mon_base) {
        qw_mon_base = peak;
    }
    thr = qw_mon_base * QW_BARGE_ECHO_RATIO / 100;
    if (thr < QW_BARGE_FLOOR) {
        thr = QW_BARGE_FLOOR;
    }

    if (qw_play_peak > 0 && peak == 0) {
        qw_mon_zero_ms += QW_MIC_FRAME_MS;
        if (!qw_mon_zero_logged && qw_mon_zero_ms >= 600) {
            qw_mon_zero_logged = 1;
            printf("%s warn: mic silent during playback\n", QW_TAG);
        }
    } else {
        qw_mon_zero_ms = 0;
    }

    if (now - qw_mon_start_ms < QW_BARGE_CALIB_MS) {
        if (peak > qw_mon_base) {
            qw_mon_base += (peak - qw_mon_base) / 16;
        } else {
            qw_mon_base -= (qw_mon_base - peak) / 32;
        }
        qw_mon_cnt = 0;
        return;
    }
    if (!qw_mon_dbg_logged && now - qw_mon_start_ms >= 1000) {
        qw_mon_dbg_logged = 1;
        printf("%s mon: peak=%u base=%u play=%u\n", QW_TAG,
               (unsigned)peak, (unsigned)qw_mon_base, (unsigned)qw_play_peak);
    }

    if (peak > thr) {
        if (++qw_mon_cnt >= QW_BARGE_FRAMES) {
            qw_mon_cnt = 0;
            if (qw_state == QWEN_RT_STATE_THINKING ||
                qw_state == QWEN_RT_STATE_SPEAKING) {
                qw_barge = 1;
                printf("%s barge-in: peak=%u base=%u thr=%u\n", QW_TAG,
                       (unsigned)peak, (unsigned)qw_mon_base, (unsigned)thr);
            }
        }
        return;
    }
    qw_mon_cnt = 0;
    if (peak > qw_mon_base) {
        qw_mon_base += (peak - qw_mon_base) / 16;
    } else {
        qw_mon_base -= (qw_mon_base - peak) / 32;
    }
}

static int qw_mic_fwrite(void *file, void *data, u32 len)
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

    if (qw_monitor) {
        qw_mon_handle(peak);
        return len;
    }

    if (qw_state == QWEN_RT_STATE_LISTEN) {
        u32 now = timer_get_ms();

        if (peak > qw_mic_peak) {
            qw_mic_peak = peak;
        }
        if (peak > QW_VAD_PEAK) {
            qw_voice_seen = 1;
            qw_last_voice_ms = now;
        }
        if (qw_voice_seen && now - qw_last_voice_ms > QW_VAD_SILENCE_MS) {
            qw_talk_req = -1;
        } else if (!qw_voice_seen && now - qw_talk_start_ms > QW_VAD_NO_SPEECH_MS) {
            qw_talk_req = -2;   /* 一直没人说话：取消本轮，不提交 */
        } else if (now - qw_talk_start_ms > QW_VAD_MAX_MS) {
            qw_talk_req = -1;
        }

        qw_mic_cb_cnt++;
        qw_mic_bytes += len;
        if (qw_mic_cb_cnt == 1) {
            printf("%s mic first frame: %u bytes, peak %u\n", QW_TAG, len, peak);
        } else if ((qw_mic_cb_cnt % 50) == 0) {
            printf("%s mic %u frames, %u bytes, peak %u\n",
                   QW_TAG, qw_mic_cb_cnt, qw_mic_bytes, qw_mic_peak);
            qw_mic_peak = 0;
        }

        if (cbuf_write(cbuf, data, len) == 0) {
            cbuf_clear(cbuf);
        }
        return len;
    }

    return len;
}

static const struct audio_vfs_ops qw_mic_vfs_ops = {
    .fwrite = qw_mic_fwrite,
};

/* 停编码器（保留 cbuffer，先把剩余音频 flush 出去再释放） */
static void qw_mic_stop(void)
{
    union audio_req req = {0};

    if (qw_enc_server) {
        if (qw_enc_opened) {
            req.enc.cmd = AUDIO_ENC_CLOSE;
            server_request(qw_enc_server, AUDIO_REQ_ENC, &req);
            qw_enc_opened = 0;
        }
        server_close(qw_enc_server);
        qw_enc_server = NULL;
    }
}

static void qw_mic_free(void)
{
    if (qw_mic_pool) {
        free(qw_mic_pool);
        qw_mic_pool = NULL;
    }
}

static void qw_mic_close(void)
{
    qw_mic_stop();
    qw_mic_free();
}

static int qw_mic_open(void)
{
    union audio_req req;

    if (qw_enc_server) {
        return 0;
    }

    qw_enc_server = server_open("audio_server", "enc");
    if (!qw_enc_server) {
        printf("%s open enc fail\n", QW_TAG);
        return -1;
    }

    qw_mic_pool = malloc(QW_MIC_CBUF_SIZE);
    if (!qw_mic_pool) {
        printf("%s no mem for mic cbuf\n", QW_TAG);
        qw_mic_close();
        return -1;
    }
    cbuf_init(&qw_mic_cbuf, qw_mic_pool, QW_MIC_CBUF_SIZE);
    qw_mic_frame_len = 0;

    memset(&req, 0, sizeof(req));
    req.enc.cmd = AUDIO_ENC_OPEN;
    req.enc.channel = QW_CHANNELS;
    req.enc.channel_bit_map = BIT(QW_MIC_ADC_CH);
    req.enc.volume = QW_MIC_GAIN;
    req.enc.sample_rate = QW_SAMPLE_RATE;
    req.enc.frame_size = QW_MIC_FRAME_BYTES;
    req.enc.output_buf_len = req.enc.frame_size * 3;
    req.enc.format = "pcm";
    req.enc.sample_source = "mic";
    req.enc.dns_enable = 1;
    req.enc.vfs_ops = &qw_mic_vfs_ops;
    req.enc.file = (FILE *)&qw_mic_cbuf;

#ifdef CONFIG_ALL_ADC_CHANNEL_OPEN_ENABLE
    /* 四路 ADC 全开时，原厂 ASR/DUI 路径都会先显式设置 MIC 通道模拟增益，
       不设置时 ADC 可能采到全零（自测固件无此问题是因为初始化顺序不同） */
    extern void adc_multiplex_set_gain(const char *source, u8 channel_bit_map, u8 gain);
    adc_multiplex_set_gain("mic", BIT(QW_MIC_ADC_CH), QW_MIC_GAIN);
#endif

    if (server_request(qw_enc_server, AUDIO_REQ_ENC, &req)) {
        printf("%s enc open fail\n", QW_TAG);
        qw_mic_close();
        return -1;
    }
    qw_enc_opened = 1;
    printf("%s enc open ok: %dHz/%dch frame=%d gain=%d map=0x%02x\n",
           QW_TAG, QW_SAMPLE_RATE, QW_CHANNELS, QW_MIC_FRAME_BYTES,
           QW_MIC_GAIN, (unsigned)BIT(QW_MIC_ADC_CH));
    return 0;
}

/* ---------------- WebSocket 收发 ---------------- */

static void qw_ws_reg(struct websocket_struct *ws)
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

static int qw_ws_send_text(const char *text)
{
    int ret;

    if (!qw_ws || qw_ws->websocket_valid != ESTABLISHED) {
        return -1;
    }
    ret = qw_ws->_send(qw_ws, (u8 *)text, strlen(text), WCT_TXTDATA);
    return (ret > 0) ? 0 : -1;
}

/* 下行音频：response.audio.delta -> base64 PCM16/16k -> 播放缓存 */
static void qw_on_audio_delta(const char *text)
{
    const char *p = strstr(text, "\"delta\":\"");
    const char *q;
    int b64_len;
    int max;
    int n;
    u8 *pcm;

    if (qw_ignore_audio) {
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
    n = qw_b64_decode(p, b64_len, pcm, max);
    if (n > 0 && qw_pcm) {
        if (qw_pcm_write(qw_pcm, pcm, n) == 0) {
            qw_state = QWEN_RT_STATE_SPEAKING;
        }
    }
    free(pcm);
}

/* 从 JSON 文本中提取字符串字段（支持 \" \\ \/ \n \r \t \uXXXX 反转义）；
   key_quoted 形如 "\"delta\""。成功返回 0。 */
static int qw_json_get_str(const char *json, const char *key_quoted, char *out, int out_size)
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

/* 云端转写事件 -> 实时字幕；返回 1 表示已消费 */
static int qw_handle_text_event(const char *text)
{
    char buf[384];

    /* 已取消的旧响应残余转写，丢弃 */
    if (qw_ignore_audio &&
        (strstr(text, "\"type\":\"response.audio_transcript") ||
         strstr(text, "\"type\":\"response.text."))) {
        return 1;
    }
    if (strstr(text, "\"type\":\"response.audio_transcript.delta\"") ||
        strstr(text, "\"type\":\"response.text.delta\"")) {
        if (qw_json_get_str(text, "\"delta\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_reply_append(buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"response.audio_transcript.done\"")) {
        if (qw_json_get_str(text, "\"transcript\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_reply_set(buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"response.text.done\"")) {
        if (qw_json_get_str(text, "\"text\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_reply_set(buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"conversation.item.input_audio_transcription.delta\"")) {
        if (qw_json_get_str(text, "\"delta\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_user_append(buf);
        } else if (qw_json_get_str(text, "\"transcript\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_user_set(buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"conversation.item.input_audio_transcription.completed\"") ||
        strstr(text, "\"type\":\"conversation.item.input_audio_transcription.result\"")) {
        if (qw_json_get_str(text, "\"transcript\"", buf, sizeof(buf)) == 0 && buf[0]) {
            story_voice_subtitle_user_set(buf);
        }
        return 1;
    }
    return 0;
}

/* 运行在 websocket recv 线程 */
static void qw_ws_recv_cb(u8 *buf, u32 len, u8 type)
{
    u32 raw_len = len;

    /* Qwen realtime 走文本帧 JSON；音频在 response.audio.delta 里 base64 */
    if ((type & 0x0f) != WCT_TXTDATA) {
        return;
    }
    if (len > QW_RX_TEXT_MAX) {
        /* 截断后 JSON 不再完整，audio.delta 会整包丢弃；这里必须打出来定位 */
        printf("%s rx frame truncated: %u > %d\n", QW_TAG, raw_len, QW_RX_TEXT_MAX);
        len = QW_RX_TEXT_MAX;
    }
    memcpy(qw_rx_text, buf, len);
    qw_rx_text[len] = 0;

    /* 只打印关键事件，audio.delta 单独摘要 */
    if (strstr(qw_rx_text, "\"type\":\"response.audio.delta\"")) {
        qw_rx_audio_pkts++;
        if (qw_rx_audio_pkts == 1 || (qw_rx_audio_pkts % 20) == 0) {
            printf("%s rx audio.delta #%d (%u bytes)\n",
                   QW_TAG, qw_rx_audio_pkts, raw_len);
        }
        qw_resp_started = 1;
        qw_on_audio_delta(qw_rx_text);
        return;
    }

    /* 字幕文本事件（回答文本流式/完成、用户输入转写）先于普通日志处理 */
    if (qw_handle_text_event(qw_rx_text)) {
        return;
    }

    printf("%s rx: %.300s\n", QW_TAG, qw_rx_text);

    if (strstr(qw_rx_text, "\"type\":\"session.created\"")) {
        printf("%s session.created\n", QW_TAG);
        return;
    }
    if (strstr(qw_rx_text, "\"type\":\"session.updated\"")) {
        qw_session_ok = 1;
        return;
    }
    if (strstr(qw_rx_text, "\"type\":\"response.created\"")) {
        qw_resp_started = 1;
        if (qw_state != QWEN_RT_STATE_LISTEN) {
            qw_state = QWEN_RT_STATE_THINKING;
        }
        story_voice_subtitle_reply_clear();     /* 新一轮回答开始：清掉上一轮字幕 */
        return;
    }
    if (strstr(qw_rx_text, "\"type\":\"input_audio_buffer.committed\"")) {
        qw_committed = 1;
        return;
    }
    if (strstr(qw_rx_text, "\"type\":\"response.done\"") ||
        strstr(qw_rx_text, "\"type\":\"response.audio.done\"")) {
        qw_resp_started = 0;
        if (qw_state != QWEN_RT_STATE_LISTEN) {
            qw_state = QWEN_RT_STATE_READY;
        }
        return;
    }
    if (strstr(qw_rx_text, "\"type\":\"error\"") ||
        strstr(qw_rx_text, "server_error")) {
        printf("%s server error\n", QW_TAG);
        if (qw_state == QWEN_RT_STATE_THINKING) {
            qw_state = QWEN_RT_STATE_READY;
        }
        return;
    }
}


/* recv 线程真正退出后才允许 free(ws)，避免切换平台时踩堆 */
static void qw_ws_recv_thread(void *p)
{
    struct websocket_struct *ws = (struct websocket_struct *)p;

    ws->_recv_thread(ws);
    if (ws == qw_ws) {
        ws->recv_thread_id = 0;
        qw_ws_recv_exited = 1;
    }
}

static int qw_ws_connect(void)
{
    int inited = 0;

    if (QWEN_RT_WORKSPACE_ID[0] == 0 || QWEN_RT_API_KEY[0] == 0) {
        printf("%s please fill QWEN_RT_WORKSPACE_ID / QWEN_RT_API_KEY\n", QW_TAG);
        return -1;
    }

    if (QWEN_RT_USE_WORKSPACE_DOMAIN) {
        snprintf(qw_ws_url, sizeof(qw_ws_url),
                 "wss://%s.%s.maas.aliyuncs.com/api-ws/v1/realtime?model=%s",
                 QWEN_RT_WORKSPACE_ID, QWEN_RT_REGION, QWEN_RT_MODEL);
    } else {
        const char *host = !strcmp(QWEN_RT_REGION, "ap-southeast-1")
                           ? "dashscope-intl.aliyuncs.com"
                           : "dashscope.aliyuncs.com";

        snprintf(qw_ws_url, sizeof(qw_ws_url),
                 "wss://%s/api-ws/v1/realtime?model=%s",
                 host, QWEN_RT_MODEL);
    }
    snprintf(qw_auth, sizeof(qw_auth), "Authorization: Bearer %s\r\n", QWEN_RT_API_KEY);

    qw_ws = malloc(sizeof(*qw_ws));
    if (!qw_ws) {
        return -1;
    }

    qw_ws_reg(qw_ws);
    qw_ws->ip_or_url = (u8 *)qw_ws_url;
    qw_ws->origin_str = NULL;
    qw_ws->user_agent_str = qw_auth;
    /* AC79 SDK 里 recv_time_out 同时是收包线程的空闲轮询间隔；
       保持 1s（与 ASR agent/原平台一致），放大会导致会话帧迟迟不读、
       关闭时 KILL_WAIT 等很久。 */
    qw_ws->recv_time_out = 1000;
    qw_ws->recv_buf_size = QW_WS_RECV_BUF_SIZE;
    qw_ws->recv_buf = malloc(QW_WS_RECV_BUF_SIZE);
    if (!qw_ws->recv_buf) {
        goto fail;
    }
    qw_ws->_recv_cb = qw_ws_recv_cb;

    if (websockets_struct_check(sizeof(*qw_ws)) == FALSE) {
        printf("%s websocket struct mismatch\n", QW_TAG);
        goto fail;
    }
    if (qw_ws->_init(qw_ws) == FALSE) {
        printf("%s websocket init fail\n", QW_TAG);
        goto fail;
    }
    inited = 1;

    /* 明确清掉线程 id：本工程不启动库心跳，失败路径也不能 kill 野 id */
    qw_ws->recv_thread_id = 0;
    qw_ws->ping_thread_id = 0;

    printf("%s connecting %s\n", QW_TAG, qw_ws_url);
    if (qw_ws->_handshack(qw_ws) == FALSE) {
        printf("%s websocket handshake fail\n", QW_TAG);
        goto fail;
    }

    qw_ws_recv_exited = 0;
    thread_fork("qw_ws_recv", 18, 2048, 0, &qw_ws->recv_thread_id,
                qw_ws_recv_thread, qw_ws);

    /* 不启动 SDK 自带心跳线程：它会周期发 PING，火山网关回 PONG 后
       SDK 收包解析会直接退出连接。保活改用主循环 20s 的 session.update。 */
    qw_ws->ping_thread_id = 0;

    printf("%s websocket connected\n", QW_TAG);
    return 0;

fail:
    if (inited) {
        qw_ws->_exit(qw_ws);
    } else if (qw_ws->recv_buf) {
        free(qw_ws->recv_buf);
        qw_ws->recv_buf = NULL;
    }
    free(qw_ws);
    qw_ws = NULL;
    return -1;
}

static void qw_ws_close(void)
{
    if (!qw_ws) {
        return;
    }

    /* 先让 recv 线程自己退出，再调 _exit 释放 SSL/socket：
       收包线程此时可能正阻塞在 mbedtls_ssl_read 里，先 _exit 会立刻
       free 掉 SSL 上下文，造成 use-after-free/踩堆 → 设备重启。
       把 websocket_valid 置为非 ESTABLISHED，收包线程在下一次 recv 返回
       （最长一个 recv_time_out=1s）后就会走正常退出路径。 */
    qw_ws->websocket_valid = NOT_ESTABLISHED;
    if (qw_ws->recv_thread_id) {
        thread_kill(&qw_ws->recv_thread_id, KILL_REQ);
    }
    if (qw_ws->ping_thread_id) {
        thread_kill(&qw_ws->ping_thread_id, KILL_REQ);
    }

    for (int i = 0; i < 150 && !qw_ws_recv_exited; i++) {
        msleep(10);
    }
    if (!qw_ws_recv_exited) {
        printf("%s warn: ws recv not exit, force kill\n", QW_TAG);
        if (qw_ws->recv_thread_id) {
            thread_kill(&qw_ws->recv_thread_id, KILL_FORCE);
        }
        msleep(30);
    }

    /* recv 线程已退出（或已强制终止），此时再释放 SSL/socket 资源 */
    qw_ws->_exit(qw_ws);
    free(qw_ws);
    qw_ws = NULL;
    qw_ws_recv_exited = 1;
}

static int qw_session_setup(void)
{
    int n;

    qw_session_ok = 0;
    n = snprintf(qw_tx_buf, sizeof(qw_tx_buf),
                 "{\"type\":\"session.update\",\"session\":{"
                 "\"modalities\":[\"text\",\"audio\"],"
                 "\"turn_detection\":null,"
                 "\"instructions\":\"%s\","
                 "\"audio\":{"
                 "\"input\":{\"format\":{\"type\":\"pcm\","
                 "\"sample_rate\":16000,\"sample_format\":\"s16le\","
                 "\"channels\":1,\"packing\":\"interleaved\","
                 "\"channel_layout\":\"mono\"}},"
                 "\"output\":{\"voice\":\"%s\","
                 "\"format\":{\"type\":\"pcm\",\"sample_rate\":24000}}},"
                 "\"enable_search\":%s,"
                 "\"search_options\":{\"enable_source\":true}"
                 "}}",
                 QWEN_RT_INSTRUCTIONS, QWEN_RT_VOICE,
                 QWEN_RT_ENABLE_SEARCH ? "true" : "false");
    if (n <= 0 || n >= (int)sizeof(qw_tx_buf)) {
        return -1;
    }
    if (qw_ws_send_text(qw_tx_buf) != 0) {
        printf("%s session.update send fail\n", QW_TAG);
        return -1;
    }

    for (int i = 0; i < 500; i++) {
        if (qw_session_ok) {
            printf("%s session ready\n", QW_TAG);
            return 0;
        }
        if (!qw_ws || qw_ws->websocket_valid != ESTABLISHED) {
            return -1;
        }
        msleep(10);
    }
    printf("%s session.update timeout\n", QW_TAG);
    return -1;
}

/* ---------------- 上行麦克风 ---------------- */

static int qw_send_audio_frame(const u8 *data, int len)
{
    int b64_len;
    int n;

    b64_len = qw_b64_encode(data, len, qw_b64_buf, sizeof(qw_b64_buf));
    if (b64_len <= 0) {
        return -1;
    }
    n = snprintf(qw_tx_buf, sizeof(qw_tx_buf),
                 "{\"type\":\"input_audio_buffer.append\",\"audio\":\"%s\"}",
                 qw_b64_buf);
    if (n <= 0 || n >= (int)sizeof(qw_tx_buf)) {
        return -1;
    }

    n = qw_ws_send_text(qw_tx_buf);
    if (n == 0) {
        qw_tx_frames++;
        qw_tx_bytes += len;
        if (qw_tx_frames == 1 || (qw_tx_frames % 20) == 0) {
            printf("%s tx %d frames (%d bytes)\n", QW_TAG, qw_tx_frames, qw_tx_bytes);
        }
    } else {
        qw_tx_fail++;
        if (qw_tx_fail == 1 || (qw_tx_fail % 20) == 0) {
            printf("%s tx FAIL #%d (append %d bytes, ret %d)\n",
                   QW_TAG, qw_tx_fail, len, n);
        }
    }
    return n;
}

/* 凑满一帧（60ms）就发；剩余数据在 stop 时 flush */
static void qw_mic_pump(void)
{
    u32 now = timer_get_ms();

    if (now - qw_mic_last_send < QW_SEND_FRAME_MS) {
        return;
    }

    while (qw_mic_frame_len < QW_SEND_FRAME_BYTES) {
        int n = cbuf_read(&qw_mic_cbuf, qw_mic_frame + qw_mic_frame_len,
                          QW_SEND_FRAME_BYTES - qw_mic_frame_len);
        if (n <= 0) {
            break;
        }
        qw_mic_frame_len += n;
    }

    if (qw_mic_frame_len < QW_SEND_FRAME_BYTES) {
        return;
    }

    qw_mic_last_send = now;
    qw_send_audio_frame(qw_mic_frame, QW_SEND_FRAME_BYTES);
    qw_mic_frame_len = 0;
}

static void qw_mic_flush(void)
{
    for (;;) {
        int n;

        while (qw_mic_frame_len < QW_SEND_FRAME_BYTES) {
            n = cbuf_read(&qw_mic_cbuf, qw_mic_frame + qw_mic_frame_len,
                          QW_SEND_FRAME_BYTES - qw_mic_frame_len);
            if (n <= 0) {
                break;
            }
            qw_mic_frame_len += n;
        }
        if (qw_mic_frame_len <= 0) {
            break;
        }
        qw_send_audio_frame(qw_mic_frame, qw_mic_frame_len);
        qw_mic_frame_len = 0;
        if (cbuf_get_data_size(&qw_mic_cbuf) == 0) {
            break;
        }
    }
}

/* 开始一轮收音：复用已打开的监听编码器（打断/连续对话），否则新开麦。返回 0 成功。 */
static int qw_begin_listen(void)
{
    if (!(qw_enc_server ? qw_enc_opened : (qw_mic_open() == 0))) {
        return -1;
    }
    qw_monitor = 0;
    qw_mon_reset();
    cbuf_clear(&qw_mic_cbuf);
    qw_mic_frame_len = 0;
    qw_mic_last_send = timer_get_ms();
    qw_tx_frames = 0;
    qw_tx_bytes = 0;
    qw_tx_fail = 0;
    qw_mic_cb_cnt = 0;
    qw_mic_bytes = 0;
    qw_mic_peak = 0;
    qw_talk_start_ms = timer_get_ms();
    qw_last_voice_ms = qw_talk_start_ms;
    qw_voice_seen = 0;
    qw_rx_audio_pkts = 0;
    qw_resp_started = 0;
    qw_ignore_audio = 0;
    story_voice_subtitle_user_set("");      /* 新一轮用户字幕从空开始 */
    qw_state = QWEN_RT_STATE_LISTEN;
    return 0;
}

/* 打断当前回答：停本地播放 + 发 response.cancel，回 READY。 */
static void qw_cancel_response(void)
{
    if (qw_pcm) {
        qw_pcm_t *old = qw_pcm;

        qw_pcm = NULL;
        qw_pcm_abort(old);
        if (qw_pcm_reap) {
            qw_pcm_close(qw_pcm_reap);
        }
        qw_pcm_reap = old;
        qw_pcm_reap_ms = timer_get_ms();
    }
    qw_ws_send_text("{\"type\":\"response.cancel\"}");
    qw_ignore_audio = 1;
    qw_resp_started = 0;
    qw_state = QWEN_RT_STATE_READY;
    qw_idle_pcm_ms = 0;
}

/* ---------------- 主循环 ---------------- */

static void qw_run_loop(void)
{
    u32 think_start = 0;
    int resp_retries = 0;

    while (qw_ws) {
        if (!qw_active) {
            return;
        }
        if (qw_ws->websocket_valid != ESTABLISHED) {
            printf("%s disconnected\n", QW_TAG);
            return;
        }

        /* 延迟回收被打断的播放器句柄 */
        if (qw_pcm_reap && timer_get_ms() - qw_pcm_reap_ms >= 50) {
            qw_pcm_t *r = qw_pcm_reap;

            qw_pcm_reap = NULL;
            qw_pcm_close(r);
        }

        if (qw_talk_req == 1 || qw_talk_req == 2) {
            int with_beep = (qw_talk_req == 2);

            qw_talk_req = 0;
            if (qw_state == QWEN_RT_STATE_READY) {
                /* 唤醒路径先播提示音；提示音播完再关播放器/开麦 */
                if (with_beep) {
                    if (!qw_pcm) {
                        qw_pcm = qw_pcm_open();
                    }
                    if (qw_pcm) {
                        qw_beeping = 1;
                        qw_play_beep();
                        qw_beeping = 0;
                    }
                }
                /* 收音期间必须关掉播放器：DAC 解码器先打开时 MIC ADC 会采到全零 */
                if (qw_pcm) {
                    qw_pcm_t *old = qw_pcm;
                    qw_pcm = NULL;      /* 先摘指针，避免 recv 线程写已关闭的句柄 */
                    qw_pcm_close(old);
                    printf("%s pcm out closed for mic\n", QW_TAG);
                }
                if (qw_begin_listen() == 0) {
                    printf("%s listen start\n", QW_TAG);
                }
            }
        } else if (qw_talk_req == -1) {
            qw_talk_req = 0;
            if (qw_state == QWEN_RT_STATE_LISTEN) {
                /* 保留麦克风编码器做播放期间的打断监听：切 monitor（之后帧不再
                   进 cbuf，只做峰值检测），把已采集的语音 flush 出去再 commit；
                   不关编码器，保持“先开麦、后开播放器”的顺序 */
                qw_monitor = 1;
                qw_mon_reset();
                qw_mic_flush();
                cbuf_clear(&qw_mic_cbuf);
                /* 重新打开 PCM 播放器（必须在 response.audio.delta 之前就绪） */
                if (!qw_pcm) {
                    qw_pcm = qw_pcm_open();
                    if (!qw_pcm) {
                        printf("%s pcm out reopen fail\n", QW_TAG);
                    }
                }
                printf("%s commit (%d frames, %d bytes, mic %d frames/%d bytes, peak %d)\n",
                       QW_TAG, qw_tx_frames, qw_tx_bytes,
                       qw_mic_cb_cnt, qw_mic_bytes, qw_mic_peak);
                qw_committed = 0;
                qw_ignore_audio = 0;
                /* 先切 THINKING 再等 committed：等待期间麦克风走监听分支，
                   不再把帧写进 cbuf 或触发 VAD 超时 */
                qw_state = QWEN_RT_STATE_THINKING;
                think_start = timer_get_ms();
                resp_retries = 0;
                qw_resp_started = 0;
                qw_rx_audio_pkts = 0;
                {
                    int commit_ret = qw_ws_send_text("{\"type\":\"input_audio_buffer.commit\"}");
                    int resp_ret = -1;

                    if (commit_ret == 0) {
                        /* Qwen 要求 commit 生效后再 response.create */
                        for (int i = 0; i < 100 && !qw_committed; i++) {
                            msleep(10);
                        }
                        if (!qw_committed) {
                            printf("%s wait committed timeout\n", QW_TAG);
                        }
                        resp_ret = qw_ws_send_text("{\"type\":\"response.create\"}");
                    }
                    printf("%s commit send=%d, response.create send=%d, committed=%d\n",
                           QW_TAG, commit_ret, resp_ret, qw_committed);
                }
                printf("%s talk end, wait response\n", QW_TAG);
            }
        } else if (qw_talk_req == -2) {
            /* 静音超时（一直没人说话）：不发 commit/response，清云端输入缓冲回空闲 */
            qw_talk_req = 0;
            if (qw_state == QWEN_RT_STATE_LISTEN) {
                qw_monitor = 0;
                qw_mic_close();
                qw_ws_send_text("{\"type\":\"input_audio_buffer.clear\"}");
                qw_resp_started = 0;
                qw_state = QWEN_RT_STATE_READY;
                printf("%s listen timeout -> ready\n", QW_TAG);
            }
        } else if (qw_talk_req == 3) {
            /* 点屏打断当前回答 */
            qw_talk_req = 0;
            if (qw_state == QWEN_RT_STATE_THINKING || qw_state == QWEN_RT_STATE_SPEAKING ||
                (qw_state == QWEN_RT_STATE_READY && qw_pcm)) {
                printf("%s interrupt response\n", QW_TAG);
                qw_cancel_response();
            }
        }

        /* 播放中打断：取消当前回答并立即进入下一轮收音 */
        if (qw_barge) {
            qw_barge = 0;
            if (qw_state == QWEN_RT_STATE_THINKING || qw_state == QWEN_RT_STATE_SPEAKING) {
                printf("%s barge-in -> cancel response\n", QW_TAG);
                qw_cancel_response();
                if (qw_begin_listen() == 0) {
                    printf("%s barge listen start\n", QW_TAG);
                }
            }
        }

        if (qw_state == QWEN_RT_STATE_LISTEN) {
            qw_mic_pump();
        } else if (qw_state == QWEN_RT_STATE_THINKING || qw_state == QWEN_RT_STATE_SPEAKING) {
            /* 思考/回答期间：麦克风编码器保持打开做打断监听；PCM 按需打开 */
            if (qw_enc_server && !qw_monitor) {
                qw_monitor = 1;
                qw_mon_reset();
                cbuf_clear(&qw_mic_cbuf);
                qw_mic_frame_len = 0;
            }
            if (!qw_pcm) {
                qw_pcm = qw_pcm_open();
            }
        } else if (qw_enc_server && !qw_beeping) {
            /* 空闲（READY 等）：关掉监听麦克风，把 MIC0 让给本地 KWS */
            qw_monitor = 0;
            qw_mic_close();
        }

        if (qw_state == QWEN_RT_STATE_THINKING) {
            u32 now = timer_get_ms();

            /* 15s 内没有任何响应事件才重发一次；Qwen 联网搜索可能较慢，
               且在已有响应生成时重复 response.create 会被拒绝。 */
            if (!qw_resp_started && now - think_start > 15000 && resp_retries < 1) {
                resp_retries++;
                printf("%s no response, retry response.create (%d/1)\n",
                       QW_TAG, resp_retries);
                qw_ws_send_text("{\"type\":\"response.create\"}");
                think_start = now;
            } else if (!qw_resp_started && now - think_start > QW_RESPONSE_TIMEOUT_MS) {
                printf("%s response timeout\n", QW_TAG);
                qw_state = QWEN_RT_STATE_READY;
            }
        }

        /* 云端空闲（READY、无收音/播放）时关闭 PCM 解码器，把 MIC0 让给本地 KWS。
           等播放缓存排空并留 150ms 尾音再关，避免截断最后一个音节。 */
        if (qw_state == QWEN_RT_STATE_READY && qw_pcm && qw_talk_req == 0 && !qw_beeping) {
            if (cbuf_get_data_size(&qw_pcm->cbuf) == 0) {
                if (!qw_idle_pcm_ms) {
                    qw_idle_pcm_ms = timer_get_ms();
                } else if (timer_get_ms() - qw_idle_pcm_ms >= 150) {
                    qw_pcm_t *old = qw_pcm;
                    qw_pcm = NULL;
                    qw_pcm_close(old);
                    qw_idle_pcm_ms = 0;
                    printf("%s pcm out closed idle\n", QW_TAG);
                }
            } else {
                qw_idle_pcm_ms = 0;
            }
        } else {
            qw_idle_pcm_ms = 0;
        }

        os_time_dly(1);     /* 10ms */
    }
}

static void qw_task(void *p)
{
    (void)p;
    printf("%s task start\n", QW_TAG);

    while (1) {
        if (!qw_active) {
            if (qw_ws) {
                qw_state = QWEN_RT_STATE_IDLE;
                qw_monitor = 0;
                qw_barge = 0;
                qw_ignore_audio = 0;
                if (qw_pcm) {
                    qw_pcm_abort(qw_pcm);
                }
                qw_ws_close();
                qw_mic_close();
                if (qw_pcm) {
                    qw_pcm_close(qw_pcm);
                    qw_pcm = NULL;
                }
                if (qw_pcm_reap) {
                    qw_pcm_close(qw_pcm_reap);
                    qw_pcm_reap = NULL;
                }
            }
            if (qw_state != QWEN_RT_STATE_IDLE) {
                qw_state = QWEN_RT_STATE_IDLE;
            }
            if (!qw_active) {
                qw_quiesced = 1;
            }
            msleep(200);
            continue;
        }

        if (wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
            if (qw_state != QWEN_RT_STATE_IDLE) {
                qw_state = QWEN_RT_STATE_IDLE;
            }
            msleep(1000);
            continue;
        }

        if (!qw_ws) {
            qw_state = QWEN_RT_STATE_CONNECTING;
            if (qw_ws_connect() == 0 && qw_session_setup() == 0) {
                if (!qw_active) {
                    qw_ws_close();
                    continue;
                }
                /* 不在这里常开 PCM 解码器：DAC 解码器常开会令本板 MIC ADC 采到全零，
                   静止等待时 KWS 需要用 MIC0 听唤醒词；提示音/回答播放时按需打开。 */
                qw_state = QWEN_RT_STATE_READY;
                printf("%s ready\n", QW_TAG);
            } else {
                qw_ws_close();
                qw_state = QWEN_RT_STATE_ERROR;
            }
            if (qw_state == QWEN_RT_STATE_ERROR) {
                msleep(2000);
            }
            continue;
        }

        qw_run_loop();

        /* 先置 IDLE：避免 UI 在下面的资源释放过程中调用 start_talk，
           访问即将被释放的 PCM 播放句柄 */
        qw_state = QWEN_RT_STATE_IDLE;
        qw_monitor = 0;
        qw_barge = 0;
        qw_ignore_audio = 0;

        /* 先让可能阻塞在 pcm_write 的 recv 线程退出，再停 WS/释放播放器 */
        if (qw_pcm) {
            qw_pcm_abort(qw_pcm);
        }
        /* 先停 WS 线程（接收回调里会写播放缓存），再关播放器和麦克风 */
        qw_ws_close();
        qw_mic_close();
        if (qw_pcm) {
            qw_pcm_close(qw_pcm);
            qw_pcm = NULL;
        }
        if (qw_pcm_reap) {
            qw_pcm_close(qw_pcm_reap);
            qw_pcm_reap = NULL;
        }
        qw_quiesced = 1;
        msleep(500);
    }
}

/* ---------------- 对外接口 ---------------- */

void qwen_rt_set_active(int on)
{
    if (on) {
        qw_quiesced = 0;
    }
    qw_active = on ? 1 : 0;
}

int qwen_rt_is_quiesced(void)
{
    return qw_quiesced;
}

int qwen_rt_init(void)
{
    if (qw_inited) {
        return 0;
    }
    qw_inited = 1;
    return thread_fork("qwen_rt", 15, 2048, 0, NULL, qw_task, NULL);
}

int qwen_rt_start_talk(void)
{
    if (!qw_inited || qw_state != QWEN_RT_STATE_READY) {
        return -1;
    }
    /* 上一轮回答还没播完时先不收音，避免两轮音频混在一起 */
    if (qw_pcm && cbuf_get_data_size(&qw_pcm->cbuf) > 0) {
        return -1;
    }
    qw_talk_req = 1;
    return 0;
}

int qwen_rt_start_talk_beep(void)
{
    if (!qw_inited || qw_state != QWEN_RT_STATE_READY) {
        return -1;
    }
    if (qw_pcm && cbuf_get_data_size(&qw_pcm->cbuf) > 0) {
        return -1;
    }
    qw_talk_req = 2;    /* 2 = 先播提示音再收音 */
    return 0;
}

int qwen_rt_stop_talk(void)
{
    if (!qw_inited) {
        return -1;
    }
    /* 无条件置停止请求：即使 start 还没来得及被 worker 处理，
       也能把排队中的开始请求覆盖掉，不会出现"按下后一直收音" */
    qw_talk_req = -1;
    return 0;
}

int qwen_rt_interrupt(void)
{
    if (!qw_inited) {
        return -1;
    }
    qw_talk_req = 3;    /* 3 = 打断当前回答（停播放 + response.cancel） */
    return 0;
}

int qwen_rt_is_playing(void)
{
    return qw_beeping || (qw_pcm && cbuf_get_data_size(&qw_pcm->cbuf) > 0);
}

int qwen_rt_get_state(void)
{
    /* response.done 到达时播放缓存里可能还有没播完的音频。
       对外保持 SPEAKING 直到播完，避免 UI 提前回到 READY，
       也避免最后一次重绘和音频播放抢总线导致状态停在"思考中" */
    if (qw_beeping ||
        (qw_state == QWEN_RT_STATE_READY && qw_pcm)) {
        /* READY 但播放器/尾音还没关完也按 SPEAKING 对外：UI 要等解码器
           真正关闭（空闲子循环关闭后 qw_pcm=NULL）再回 IDLE 恢复 KWS。 */
        return QWEN_RT_STATE_SPEAKING;
    }
    return qw_state;
}

const char *qwen_rt_state_str(void)
{
    switch (qwen_rt_get_state()) {
    case QWEN_RT_STATE_CONNECTING:
        return "连接中...";
    case QWEN_RT_STATE_READY:
        return "按住屏幕说话";
    case QWEN_RT_STATE_LISTEN:
        return "聆听中...";
    case QWEN_RT_STATE_THINKING:
        return "思考中...";
    case QWEN_RT_STATE_SPEAKING:
        return "正在回答...";
    case QWEN_RT_STATE_ERROR:
        return "连接失败，请检查网络";
    default:
        return "网络未就绪";
    }
}

#endif /* CONFIG_STORY_QWEN_RT_ENABLE */
