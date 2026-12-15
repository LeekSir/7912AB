/* 京东 JoyInside 语音 agent（移植自 WS63 aitoy joyinside_voice）
 *
 * 链路：
 *   触摸屏按住 -> MIC PCM16/16k 采集 -> WebSocket binary PCM
 *   松开 -> CLIENT_AUDIO_FINISH
 *        -> 服务端 binary PCM16/16k -> DAC 播放
 *
 * 鉴权：HTTPS auth/getToken (HMAC-MD5) + device/register (MAC -> botId)
 * WebSocket：wss://ws.joyinside.com/soulmate/voiceChat/v1
 */

#include "system/includes.h"
#include "app_config.h"
#include "wifi/wifi_connect.h"
#include "web_socket/websocket_api.h"
#include "server/audio_server.h"
#include "server/server_core.h"
#include "generic/circular_buf.h"
#include "os/os_api.h"
#include "http/http_cli.h"
#include "syscfg/syscfg_id.h"
#include "mbedtls/md.h"
#include <time.h>

#include "jd_voice.h"
#include "jd_voice_config.h"

#if CONFIG_STORY_JD_VOICE_ENABLE

#define JD_TAG                      "[JD_VOICE]"

#define JD_SAMPLE_RATE              16000
#define JD_CHANNELS                 1
#define JD_BITS                     16

#define JD_MIC_ADC_CH               0       /* MIC0 -> ADC 逻辑通道 0（PA2/PA1 差分） */
#define JD_MIC_GAIN                 70      /* 与 MIC 自测一致，100 容易削顶 */
#define JD_MIC_FRAME_MS             20
#define JD_MIC_FRAME_BYTES          (JD_SAMPLE_RATE / 1000 * JD_MIC_FRAME_MS * (JD_BITS / 8) * JD_CHANNELS)
#define JD_SEND_FRAME_MS            60
#define JD_SEND_FRAME_BYTES         (JD_SAMPLE_RATE / 1000 * JD_SEND_FRAME_MS * (JD_BITS / 8) * JD_CHANNELS)

#define JD_MIC_CBUF_SIZE            (16 * 1024)
#define JD_WS_RECV_BUF_SIZE         (8 * 1024)
#define JD_RX_TEXT_MAX              (16 * 1024)
#define JD_TX_BUF_SIZE              (1024)
#define JD_PCM_CACHE_SIZE           (JD_SAMPLE_RATE * 2)    /* 0.5s mono PCM16 */
#define JD_DAC_VOLUME               70
#define JD_RESPONSE_TIMEOUT_MS      20000
#define JD_KEEPALIVE_MS             30000

/* ---------------- 鉴权状态 ---------------- */

static char jd_token[512];
static char jd_bot_id[64];
static char jd_ws_url[512];
static volatile int jd_token_1004;

/* ---------------- 状态 ---------------- */

static volatile int jd_state = JD_VOICE_STATE_IDLE;
static volatile int jd_active;
static volatile int jd_quiesced = 1;
static volatile int jd_inited;
static volatile int jd_talk_req;        /* 1=开始说话，-1=结束说话 */
static volatile int jd_session_ok;
static volatile int jd_resp_started;    /* 本轮已收到响应事件/二进制音频 */
static volatile int jd_beeping;         /* 正在播唤醒提示音 */
static int jd_rx_audio_pkts;
static int jd_tx_frames;
static int jd_tx_bytes;
static int jd_tx_fail;

/* ---------------- WebSocket ---------------- */

static struct websocket_struct *jd_ws;
static volatile int jd_ws_recv_exited = 1;
static char jd_auth[600];
static char jd_rx_text[JD_RX_TEXT_MAX + 1];
static char jd_tx_buf[JD_TX_BUF_SIZE];

/* ---------------- 麦克风采集 ---------------- */

static void *jd_enc_server;
static u8 jd_enc_opened;
static u8 *jd_mic_pool;
static cbuffer_t jd_mic_cbuf;
static u8 jd_mic_frame[JD_SEND_FRAME_BYTES];
static int jd_mic_frame_len;
static u32 jd_mic_last_send;

/* ---------------- PCM 播放 ---------------- */


typedef struct {
    void *dec_server;
    u8 *cache;
    u32 cache_size;
    cbuffer_t cbuf;
    OS_SEM w_sem;
    OS_SEM r_sem;
    volatile u8 run;
} jd_pcm_t;

static jd_pcm_t *jd_pcm;

/* ---------------- PCM 播放（参考 tts_agent） ---------------- */

static void jd_pcm_mono_to_stereo(s16 *data, int mono_bytes)
{
    s16 *start = (s16 *)((u8 *)data + mono_bytes);
    s16 *end = (s16 *)((u8 *)data + mono_bytes * 2);

    for (int i = 0; i < mono_bytes / 2; i++) {
        *--end = *--start;
        *--end = *start;
    }
}

static int jd_pcm_fread(void *priv, void *data, u32 len)
{
    jd_pcm_t *h = (jd_pcm_t *)priv;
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
    jd_pcm_mono_to_stereo((s16 *)data, (int)rlen);
    return (int)(rlen << 1);
}

static const struct audio_vfs_ops jd_pcm_vfs_ops = {
    .fread = jd_pcm_fread,
};

static void jd_pcm_close(jd_pcm_t *h)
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

static void jd_pcm_abort(jd_pcm_t *h)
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

static jd_pcm_t *jd_pcm_open(void)
{
    union audio_req req = {0};
    jd_pcm_t *h = zalloc(sizeof(*h));

    if (!h) {
        return NULL;
    }

    os_sem_create(&h->w_sem, 0);
    os_sem_create(&h->r_sem, 0);

    h->cache_size = JD_PCM_CACHE_SIZE;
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
    req.dec.volume          = JD_DAC_VOLUME;
    req.dec.sample_rate     = JD_SAMPLE_RATE;
    req.dec.channel         = 2;    /* 混音器/DAC 只接受双声道，fread 里做单声道展开 */
    req.dec.output_buf_len  = h->cache_size;
    req.dec.vfs_ops         = &jd_pcm_vfs_ops;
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

    printf("%s pcm out open\n", JD_TAG);
    return h;

err:
    jd_pcm_close(h);
    return NULL;
}

static int jd_pcm_write(jd_pcm_t *h, const u8 *data, u32 size)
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

#define JD_BEEP_MS                  120
static s16 jd_beep_buf[JD_SAMPLE_RATE / 1000 * JD_BEEP_MS];

static void jd_beep_gen(void)
{
    int n = (int)(sizeof(jd_beep_buf) / sizeof(jd_beep_buf[0]));

    /* 前 60ms 880Hz、后 60ms 1320Hz 的三角波，线性淡出 */
    for (int i = 0; i < n; i++) {
        int period = (i < n / 2) ? (JD_SAMPLE_RATE / 880) : (JD_SAMPLE_RATE / 1320);
        int ph = i % period;
        int tri = (ph < period / 2) ? ph * 2 : (period - ph) * 2;
        int env = (n - i) * 64 / n;

        jd_beep_buf[i] = (s16)((tri - period / 2) * 16000 / period * env / 64);
    }
}

static void jd_play_beep(void)
{
    if (!jd_pcm) {
        return;
    }
    jd_beep_gen();
    jd_pcm_write(jd_pcm, (const u8 *)jd_beep_buf, sizeof(jd_beep_buf));
    /* 解码器会先把 PCM 取进内部缓冲，cbuf 很快就空；
       按提示音时长等够，确保完整播完再关播放器开麦 */
    msleep(JD_BEEP_MS + 80);
}

/* ---------------- 麦克风采集 ---------------- */

static u32 jd_mic_bytes;
static u32 jd_mic_cb_cnt;
static u32 jd_mic_peak;

/* 静音自动收麦：说话后 1s 静音上传；唤醒后 5s 没说话结束；单次最长 10s */
#define JD_VAD_PEAK                 800
#define JD_VAD_SILENCE_MS           1000
#define JD_VAD_NO_SPEECH_MS         5000
#define JD_VAD_MAX_MS               10000
static u32 jd_talk_start_ms;
static u32 jd_last_voice_ms;
static u8 jd_voice_seen;

static int jd_mic_fwrite(void *file, void *data, u32 len)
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
    if (peak > jd_mic_peak) {
        jd_mic_peak = peak;
    }
    if (peak > JD_VAD_PEAK) {
        jd_voice_seen = 1;
        jd_last_voice_ms = timer_get_ms();
    }
    if (jd_state == JD_VOICE_STATE_LISTEN) {
        u32 now = timer_get_ms();

        if (jd_voice_seen && now - jd_last_voice_ms > JD_VAD_SILENCE_MS) {
            jd_talk_req = -1;
        } else if (!jd_voice_seen && now - jd_talk_start_ms > JD_VAD_NO_SPEECH_MS) {
            jd_talk_req = -1;
        } else if (now - jd_talk_start_ms > JD_VAD_MAX_MS) {
            jd_talk_req = -1;
        }
    }

    jd_mic_cb_cnt++;
    jd_mic_bytes += len;
    if (jd_mic_cb_cnt == 1) {
        printf("%s mic first frame: %u bytes, peak %u\n", JD_TAG, len, peak);
    } else if ((jd_mic_cb_cnt % 50) == 0) {
        printf("%s mic %u frames, %u bytes, peak %u\n",
               JD_TAG, jd_mic_cb_cnt, jd_mic_bytes, jd_mic_peak);
        jd_mic_peak = 0;
    }

    if (cbuf_write(cbuf, data, len) == 0) {
        cbuf_clear(cbuf);
    }
    return len;
}

static const struct audio_vfs_ops jd_mic_vfs_ops = {
    .fwrite = jd_mic_fwrite,
};

/* 停编码器（保留 cbuffer，先把剩余音频 flush 出去再释放） */
static void jd_mic_stop(void)
{
    union audio_req req = {0};

    if (jd_enc_server) {
        if (jd_enc_opened) {
            req.enc.cmd = AUDIO_ENC_CLOSE;
            server_request(jd_enc_server, AUDIO_REQ_ENC, &req);
            jd_enc_opened = 0;
        }
        server_close(jd_enc_server);
        jd_enc_server = NULL;
    }
}

static void jd_mic_free(void)
{
    if (jd_mic_pool) {
        free(jd_mic_pool);
        jd_mic_pool = NULL;
    }
}

static void jd_mic_close(void)
{
    jd_mic_stop();
    jd_mic_free();
}

static int jd_mic_open(void)
{
    union audio_req req;

    if (jd_enc_server) {
        return 0;
    }

    jd_enc_server = server_open("audio_server", "enc");
    if (!jd_enc_server) {
        printf("%s open enc fail\n", JD_TAG);
        return -1;
    }

    jd_mic_pool = malloc(JD_MIC_CBUF_SIZE);
    if (!jd_mic_pool) {
        printf("%s no mem for mic cbuf\n", JD_TAG);
        jd_mic_close();
        return -1;
    }
    cbuf_init(&jd_mic_cbuf, jd_mic_pool, JD_MIC_CBUF_SIZE);
    jd_mic_frame_len = 0;

    memset(&req, 0, sizeof(req));
    req.enc.cmd = AUDIO_ENC_OPEN;
    req.enc.channel = JD_CHANNELS;
    req.enc.channel_bit_map = BIT(JD_MIC_ADC_CH);
    req.enc.volume = JD_MIC_GAIN;
    req.enc.sample_rate = JD_SAMPLE_RATE;
    req.enc.frame_size = JD_MIC_FRAME_BYTES;
    req.enc.output_buf_len = req.enc.frame_size * 3;
    req.enc.format = "pcm";
    req.enc.sample_source = "mic";
    req.enc.dns_enable = 1;
    req.enc.vfs_ops = &jd_mic_vfs_ops;
    req.enc.file = (FILE *)&jd_mic_cbuf;

#ifdef CONFIG_ALL_ADC_CHANNEL_OPEN_ENABLE
    /* 四路 ADC 全开时，原厂 ASR/DUI 路径都会先显式设置 MIC 通道模拟增益，
       不设置时 ADC 可能采到全零（自测固件无此问题是因为初始化顺序不同） */
    extern void adc_multiplex_set_gain(const char *source, u8 channel_bit_map, u8 gain);
    adc_multiplex_set_gain("mic", BIT(JD_MIC_ADC_CH), JD_MIC_GAIN);
#endif

    if (server_request(jd_enc_server, AUDIO_REQ_ENC, &req)) {
        printf("%s enc open fail\n", JD_TAG);
        jd_mic_close();
        return -1;
    }
    jd_enc_opened = 1;
    printf("%s enc open ok: %dHz/%dch frame=%d gain=%d map=0x%02x\n",
           JD_TAG, JD_SAMPLE_RATE, JD_CHANNELS, JD_MIC_FRAME_BYTES,
           JD_MIC_GAIN, (unsigned)BIT(JD_MIC_ADC_CH));
    return 0;
}

/* ---------------- WebSocket 收发 ---------------- */

static void jd_ws_reg(struct websocket_struct *ws)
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

static int jd_ws_send_text(const char *text)
{
    int ret;

    if (!jd_ws || jd_ws->websocket_valid != ESTABLISHED) {
        return -1;
    }
    ret = jd_ws->_send(jd_ws, (u8 *)text, strlen(text), WCT_TXTDATA);
    return (ret > 0) ? 0 : -1;
}

/* 下行二进制：服务端 output codec=pcm，直接写播放缓存 */
static void jd_on_binary(const u8 *data, u32 len)
{
    if (len == 0) {
        return;
    }
    jd_rx_audio_pkts++;
    if (jd_rx_audio_pkts == 1 || (jd_rx_audio_pkts % 20) == 0) {
        printf("%s rx pcm #%d (%d bytes)\n", JD_TAG, jd_rx_audio_pkts, (int)len);
    }
    jd_resp_started = 1;
    if (jd_pcm) {
        if (jd_pcm_write(jd_pcm, data, len) == 0) {
            jd_state = JD_VOICE_STATE_SPEAKING;
        }
    } else {
        printf("%s rx pcm but player closed, drop %d\n", JD_TAG, (int)len);
    }
}

/* 运行在 websocket recv 线程 */
static void jd_ws_recv_cb(u8 *buf, u32 len, u8 type)
{
    u8 op = type & 0x0f;

    if (op == WCT_BINDATA) {
        jd_on_binary(buf, len);
        return;
    }
    if (op != WCT_TXTDATA) {
        return;
    }
    if (len > JD_RX_TEXT_MAX) {
        len = JD_RX_TEXT_MAX;
    }
    memcpy(jd_rx_text, buf, len);
    jd_rx_text[len] = 0;

    printf("%s rx: %.300s\n", JD_TAG, jd_rx_text);

    if (strstr(jd_rx_text, "voice_chat_updated")) {
        jd_session_ok = 1;
        if (jd_state != JD_VOICE_STATE_LISTEN) {
            jd_state = JD_VOICE_STATE_READY;
        }
        return;
    }
    if (strstr(jd_rx_text, "CALL_AGENT_START_EVENT")) {
        jd_resp_started = 1;
        jd_state = JD_VOICE_STATE_THINKING;
        return;
    }
    if (strstr(jd_rx_text, "TTS_SENTENCE_START")) {
        jd_resp_started = 1;
        jd_state = JD_VOICE_STATE_SPEAKING;
        return;
    }
    if (strstr(jd_rx_text, "EMPTY_CONTENT")) {
        printf("%s EMPTY_CONTENT\n", JD_TAG);
        if (jd_state != JD_VOICE_STATE_LISTEN) {
            jd_state = JD_VOICE_STATE_READY;
        }
        return;
    }
    if (strstr(jd_rx_text, "TTS_COMPLETE") ||
        strstr(jd_rx_text, "\"eventType\":\"COMPLETE\"")) {
        if (jd_state != JD_VOICE_STATE_LISTEN) {
            jd_state = JD_VOICE_STATE_READY;
        }
        return;
    }
    if (strstr(jd_rx_text, "CALL_AGENT_INTERRUPTED")) {
        return;
    }
    if (strstr(jd_rx_text, "PONG")) {
        return;
    }
    if (strstr(jd_rx_text, "\"error\"") || strstr(jd_rx_text, "ERROR")) {
        printf("%s server error event\n", JD_TAG);
        if (jd_state != JD_VOICE_STATE_LISTEN) {
            jd_state = JD_VOICE_STATE_READY;
        }
    }
}

/* ---------------- 京东鉴权 / 设备注册 ---------------- */

static void jd_gen_uuid(char *out)
{
    static u32 seed;

    if (!seed) {
        seed = timer_get_ms() ^ 0x9e3779b9;
    }
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    snprintf(out, 33, "%08x%08x%08x%08x",
             (u32)time(NULL), seed, (u32)(seed * 2654435761u), 0x40008000);
}

static void jd_hmac_md5_hex(const char *key, const char *data, char *out)
{
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_MD5);
    unsigned char hmac[16];
    mbedtls_md_context_t ctx;

    if (!info) {
        out[0] = 0;
        return;
    }
    mbedtls_md_init(&ctx);
    mbedtls_md_setup(&ctx, info, 1);
    mbedtls_md_hmac_starts(&ctx, (const unsigned char *)key, strlen(key));
    mbedtls_md_hmac_update(&ctx, (const unsigned char *)data, strlen(data));
    mbedtls_md_hmac_finish(&ctx, hmac);
    mbedtls_md_free(&ctx);
    for (int i = 0; i < 16; i++) {
        sprintf(out + i * 2, "%02x", hmac[i]);
    }
    out[32] = 0;
}

static int jd_http_post(const char *url, const char *body,
                        const char *auth_header, char *resp, int resp_size)
{
    httpcli_ctx ctx = {0};
    http_body_obj body_obj = {0};
    int http_more_data[2] = {0};
    int http_more_data_len[3] = {0};
    char *buf = malloc(resp_size);
    char header[1024];
    const char *host = strstr(url, "://");
    const char *path;
    int host_len;
    int ret;

    if (!buf) {
        return -1;
    }
    memset(buf, 0, resp_size);
    body_obj.buf_len = resp_size;
    body_obj.buf_count = 1;
    body_obj.p = buf;
    body_obj.recv_len = 0;

    /* user_http_header 是完整请求头（库不再自己生成），必须带请求行/Host/
       Content-Length/Connection；auth_header 只传 Authorization 那一行。 */
    host = host ? host + 3 : url;
    path = strchr(host, '/');
    host_len = path ? (int)(path - host) : (int)strlen(host);
    if (!path) {
        path = "/";
    }
    snprintf(header, sizeof(header),
             "POST %s HTTP/1.1\r\n"
             "Host: %.*s\r\n"
             "Content-Type: application/json\r\n"
             "%s"
             "Content-Length: %d\r\n"
             "Connection: close\r\n"
             "\r\n",
             path, host_len, host,
             auth_header ? auth_header : "",
             (int)strlen(body));

    ctx.url = url;
    ctx.timeout_millsec = 8000;
    ctx.priv = &body_obj;
    ctx.connection = "close";
    ctx.user_http_header = header;

    /* 自定义 user_http_header 时，body 必须走 more_data；
       只设 post_data 会被库忽略，JD 收到空 POST 后重定向到错误页。 */
    http_more_data[0] = (int)body;
    http_more_data_len[0] = strlen(body);
    http_more_data_len[1] = 0;
    ctx.more_data = http_more_data;
    ctx.more_data_len = http_more_data_len;

    ret = httpcli_post(&ctx);
    httpcli_close(&ctx);

    if (ret != HERROR_OK) {
        printf("%s http post fail %d (%s)\n", JD_TAG, ret, url);
        if (body_obj.p != buf) {
            free(body_obj.p);
        } else {
            free(buf);
        }
        return -1;
    }

    if (body_obj.p != buf) {
        int n = body_obj.recv_len < resp_size - 1 ? body_obj.recv_len : resp_size - 1;

        memcpy(resp, body_obj.p, n);
        resp[n] = 0;
        free(body_obj.p);
    } else {
        int n = body_obj.recv_len < resp_size - 1 ? body_obj.recv_len : resp_size - 1;

        resp[n] = 0;
        free(buf);
    }
    return 0;
}

static int jd_load_bot_id(void)
{
    int n;

    jd_bot_id[0] = 0;
    n = syscfg_read(CFG_JD_BOT_ID, jd_bot_id, sizeof(jd_bot_id) - 1);
    if (n <= 0 || jd_bot_id[0] == 0) {
        jd_bot_id[0] = 0;
        return -1;
    }
    jd_bot_id[sizeof(jd_bot_id) - 1] = 0;
    printf("%s botId loaded: %s\n", JD_TAG, jd_bot_id);
    return 0;
}

static void jd_save_bot_id(void)
{
    syscfg_write(CFG_JD_BOT_ID, jd_bot_id, strlen(jd_bot_id) + 1);
}

static int jd_get_token(const char *bot_id, const char *vendor_id)
{
    char ts[24], nonce[40], canonical[512], sign[40], body[1024], resp[2048];
    int64_t now_ms = (int64_t)time(NULL) * 1000;

    snprintf(ts, sizeof(ts), "%lld", (long long)now_ms);
    jd_gen_uuid(nonce);
    snprintf(canonical, sizeof(canonical),
             "accesskeyid=%s&accessnonce=%s&accesstimestamp=%s&accessversion=V2",
             JD_ACCESS_KEY_ID, nonce, ts);
    jd_hmac_md5_hex(JD_ACCESS_KEY_SECRET, canonical, sign);

    if (bot_id) {
        snprintf(body, sizeof(body),
                 "{\"accessKeyId\":\"%s\",\"accessTimestamp\":\"%s\","
                 "\"accessNonce\":\"%s\",\"accessVersion\":\"V2\","
                 "\"accessSign\":\"%s\",\"botId\":\"%s\"}",
                 JD_ACCESS_KEY_ID, ts, nonce, sign, bot_id);
    } else {
        snprintf(body, sizeof(body),
                 "{\"accessKeyId\":\"%s\",\"accessTimestamp\":\"%s\","
                 "\"accessNonce\":\"%s\",\"accessVersion\":\"V2\","
                 "\"accessSign\":\"%s\",\"vendorId\":\"%s\"}",
                 JD_ACCESS_KEY_ID, ts, nonce, sign, vendor_id);
    }

    if (jd_http_post("https://" JD_VOICE_TOKEN_HOST "/auth/getToken",
                     body, NULL, resp, sizeof(resp)) != 0) {
        return -1;
    }

    {
        char *p = strstr(resp, "\"accessToken\":\"");
        char *q;
        int n;

        if (!p) {
            if (strstr(resp, "\"code\":1004")) {
                jd_token_1004 = 1;
            }
            if (strstr(resp, "\"code\":1003")) {
                /* 时间戳签名错误：等 NTP 把时间同步到 RTC 后重试 */
                printf("%s token: timestamp error, time=%lld (wait NTP)\n",
                       JD_TAG, (long long)time(NULL));
            }
            printf("%s token fail: %.200s\n", JD_TAG, resp);
            return -1;
        }
        p += strlen("\"accessToken\":\"");
        q = strchr(p, '"');
        if (!q) {
            return -1;
        }
        n = (int)(q - p);
        if (n >= (int)sizeof(jd_token)) {
            n = sizeof(jd_token) - 1;
        }
        memcpy(jd_token, p, n);
        jd_token[n] = 0;
    }
    printf("%s token ok\n", JD_TAG);
    return 0;
}

static int jd_register_device(void)
{
    u8 mac[6] = {0};
    char dev_id[16];
    char auth[600], body[512], resp[2048];

    memset(mac, 0, sizeof(mac));
    wifi_get_mac(mac);
    if (!mac[0] && !mac[1] && !mac[2] && !mac[3] && !mac[4] && !mac[5]) {
        printf("%s get mac fail\n", JD_TAG);
        return -1;
    }
    snprintf(dev_id, sizeof(dev_id), "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    if (jd_get_token(NULL, JD_VENDOR_ID) != 0) {
        return -1;
    }
    snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", jd_token);
    snprintf(body, sizeof(body),
             "{\"vendorId\":\"%s\",\"appId\":\"%s\",\"type\":\"%s\","
             "\"name\":\"%s\",\"deviceId\":\"%s\"}",
             JD_VENDOR_ID, JD_APP_ID, JD_DEVICE_TYPE, JD_DEVICE_NAME, dev_id);

    printf("%s register device, deviceId=%s\n", JD_TAG, dev_id);
    if (jd_http_post("https://" JD_VOICE_TOKEN_HOST "/device/register",
                     body, auth, resp, sizeof(resp)) != 0) {
        return -1;
    }

    {
        char *p = strstr(resp, "\"data\":\"");
        char *q;
        int n;

        if (!p) {
            printf("%s register fail: %.200s\n", JD_TAG, resp);
            return -1;
        }
        p += strlen("\"data\":\"");
        q = strchr(p, '"');
        if (!q) {
            return -1;
        }
        n = (int)(q - p);
        if (n >= (int)sizeof(jd_bot_id)) {
            n = sizeof(jd_bot_id) - 1;
        }
        memcpy(jd_bot_id, p, n);
        jd_bot_id[n] = 0;
    }
    jd_save_bot_id();
    printf("%s register ok, botId=%s\n", JD_TAG, jd_bot_id);
    return 0;
}

static int jd_prepare_auth(void)
{
    for (int i = 0; i < 100 && time(NULL) < 1700000000; i++) {
        msleep(100);
    }
    if (time(NULL) < 1700000000) {
        printf("%s time not synced, wait NTP\n", JD_TAG);
        return -1;
    }

    if (jd_load_bot_id() != 0) {
        if (jd_register_device() != 0) {
            return -1;
        }
    }
    if (jd_get_token(jd_bot_id, NULL) != 0) {
        if (jd_token_1004) {
            printf("%s botId invalid, clear and re-register next time\n", JD_TAG);
            jd_bot_id[0] = 0;
            syscfg_write(CFG_JD_BOT_ID, jd_bot_id, 1);
            jd_token_1004 = 0;
        }
        return -1;
    }
    return 0;
}


/* recv 线程真正退出后才允许 free(ws)，避免切换平台时踩堆 */
static void jd_ws_recv_thread(void *p)
{
    struct websocket_struct *ws = (struct websocket_struct *)p;

    ws->_recv_thread(ws);
    if (ws == jd_ws) {
        ws->recv_thread_id = 0;
        jd_ws_recv_exited = 1;
    }
}

static int jd_ws_connect(void)
{
    int inited = 0;
    char session_id[96], req_id[40];
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);

    if (!jd_token[0] || !jd_bot_id[0] || !tm) {
        return -1;
    }

    snprintf(session_id, sizeof(session_id), "%s%04d%02d%02d_0",
             jd_bot_id, tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday);
    jd_gen_uuid(req_id);
    snprintf(jd_ws_url, sizeof(jd_ws_url),
             "wss://%s%s?botId=%s&sessionId=%s&requestId=%s&uid=JIuser%s",
             JD_VOICE_WS_HOST, JD_VOICE_WS_PATH, jd_bot_id, session_id,
             req_id, jd_bot_id);
    snprintf(jd_auth, sizeof(jd_auth), "Authorization: Bearer %s\r\n", jd_token);

    jd_ws = malloc(sizeof(*jd_ws));
    if (!jd_ws) {
        return -1;
    }

    jd_ws_reg(jd_ws);
    jd_ws->ip_or_url = (u8 *)jd_ws_url;
    jd_ws->origin_str = NULL;
    jd_ws->user_agent_str = jd_auth;
    jd_ws->recv_time_out = 1000;
    jd_ws->recv_buf_size = JD_WS_RECV_BUF_SIZE;
    jd_ws->recv_buf = malloc(JD_WS_RECV_BUF_SIZE);
    if (!jd_ws->recv_buf) {
        goto fail;
    }
    jd_ws->_recv_cb = jd_ws_recv_cb;

    if (websockets_struct_check(sizeof(*jd_ws)) == FALSE) {
        printf("%s websocket struct mismatch\n", JD_TAG);
        goto fail;
    }
    if (jd_ws->_init(jd_ws) == FALSE) {
        printf("%s websocket init fail\n", JD_TAG);
        goto fail;
    }
    inited = 1;

    jd_ws->recv_thread_id = 0;
    jd_ws->ping_thread_id = 0;

    printf("%s connecting %s\n", JD_TAG, jd_ws_url);
    if (jd_ws->_handshack(jd_ws) == FALSE) {
        printf("%s websocket handshake fail\n", JD_TAG);
        goto fail;
    }

    jd_ws_recv_exited = 0;
    thread_fork("jd_ws_recv", 18, 2048, 0, &jd_ws->recv_thread_id,
                jd_ws_recv_thread, jd_ws);

    /* 不启动 SDK 心跳线程；保活用应用层 JSON PING（30s） */
    jd_ws->ping_thread_id = 0;

    printf("%s websocket connected\n", JD_TAG);
    return 0;

fail:
    if (inited) {
        jd_ws->_exit(jd_ws);
    } else if (jd_ws->recv_buf) {
        free(jd_ws->recv_buf);
        jd_ws->recv_buf = NULL;
    }
    free(jd_ws);
    jd_ws = NULL;
    return -1;
}

static void jd_ws_close(void)
{
    if (!jd_ws) {
        return;
    }

    /* 先让 recv 线程自己退出，再调 _exit 释放 SSL/socket：
       收包线程此时可能正阻塞在 mbedtls_ssl_read 里，先 _exit 会立刻
       free 掉 SSL 上下文，造成 use-after-free/踩堆 → 设备重启。
       把 websocket_valid 置为非 ESTABLISHED，收包线程在下一次 recv 返回
       （最长一个 recv_time_out=1s）后就会走正常退出路径。 */
    jd_ws->websocket_valid = NOT_ESTABLISHED;
    if (jd_ws->recv_thread_id) {
        thread_kill(&jd_ws->recv_thread_id, KILL_REQ);
    }
    if (jd_ws->ping_thread_id) {
        thread_kill(&jd_ws->ping_thread_id, KILL_REQ);
    }

    for (int i = 0; i < 150 && !jd_ws_recv_exited; i++) {
        msleep(10);
    }
    if (!jd_ws_recv_exited) {
        printf("%s warn: ws recv not exit, force kill\n", JD_TAG);
        if (jd_ws->recv_thread_id) {
            thread_kill(&jd_ws->recv_thread_id, KILL_FORCE);
        }
        msleep(30);
    }

    /* recv 线程已退出（或已强制终止），此时再释放 SSL/socket 资源 */
    jd_ws->_exit(jd_ws);
    free(jd_ws);
    jd_ws = NULL;
    jd_ws_recv_exited = 1;
}

static int jd_session_setup(void)
{
    char mid[40];
    int n;

    jd_session_ok = 0;
    jd_gen_uuid(mid);
    n = snprintf(jd_tx_buf, sizeof(jd_tx_buf),
                 "{\"mid\":\"%s\",\"contentType\":\"EVENT\",\"uid\":\"JIuser%s\","
                 "\"content\":{\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\","
                 "\"eventData\":{\"audio\":{\"binary\":true,"
                 "\"input\":{\"codec\":\"pcm\",\"sampleRate\":\"16000\"},"
                 "\"output\":{\"codec\":\"pcm\",\"sampleRate\":\"16000\","
                 "\"frameSizeMs\":\"60\"},"
                 "\"timbre\":{\"voiceSpeed\":1.0}}}}}",
                 mid, jd_bot_id);
    if (n <= 0 || n >= (int)sizeof(jd_tx_buf)) {
        return -1;
    }
    if (jd_ws_send_text(jd_tx_buf) != 0) {
        printf("%s voice_chat_update send fail\n", JD_TAG);
        return -1;
    }
    printf("%s >> CLIENT_VOICE_CHAT_UPDATE\n", JD_TAG);

    for (int i = 0; i < 500; i++) {
        if (jd_session_ok) {
            printf("%s session ready\n", JD_TAG);
            return 0;
        }
        if (!jd_ws || jd_ws->websocket_valid != ESTABLISHED) {
            return -1;
        }
        msleep(10);
    }
    printf("%s session update timeout, continue\n", JD_TAG);
    return 0;   /* 欢迎语可能已到，先继续 */
}

static void jd_send_ping(void)
{
    char mid[40];

    jd_gen_uuid(mid);
    snprintf(jd_tx_buf, sizeof(jd_tx_buf),
             "{\"mid\":\"%s\",\"contentType\":\"PING\",\"uid\":\"JIuser%s\","
             "\"content\":{\"clientTimestamp\":%lld}}",
             mid, jd_bot_id, (long long)time(NULL) * 1000);
    if (jd_ws_send_text(jd_tx_buf) != 0) {
        printf("%s ping send fail\n", JD_TAG);
    }
}

static int jd_send_audio_finish(void)
{
    char mid[40];
    int ret;

    jd_gen_uuid(mid);
    snprintf(jd_tx_buf, sizeof(jd_tx_buf),
             "{\"mid\":\"%s\",\"contentType\":\"EVENT\",\"uid\":\"JIuser%s\","
             "\"content\":{\"eventType\":\"CLIENT_AUDIO_FINISH\"}}",
             mid, jd_bot_id);
    ret = jd_ws_send_text(jd_tx_buf);
    printf("%s >> CLIENT_AUDIO_FINISH%s\n", JD_TAG, ret ? " FAIL" : "");
    return ret;
}

/* ---------------- 上行麦克风 ---------------- */

static int jd_ws_send_binary(const u8 *data, int len)
{
    int ret;

    if (!jd_ws || jd_ws->websocket_valid != ESTABLISHED) {
        return -1;
    }
    ret = jd_ws->_send(jd_ws, (u8 *)data, len, WCT_BINDATA);
    return (ret > 0) ? 0 : -1;
}

static int jd_send_audio_frame(const u8 *data, int len)
{
    int n = jd_ws_send_binary(data, len);

    if (n == 0) {
        jd_tx_frames++;
        jd_tx_bytes += len;
        if (jd_tx_frames == 1 || (jd_tx_frames % 20) == 0) {
            printf("%s tx %d frames (%d bytes)\n", JD_TAG, jd_tx_frames, jd_tx_bytes);
        }
    } else {
        jd_tx_fail++;
        if (jd_tx_fail == 1 || (jd_tx_fail % 20) == 0) {
            printf("%s tx FAIL #%d (%d bytes, ret %d)\n",
                   JD_TAG, jd_tx_fail, len, n);
        }
    }
    return n;
}

/* 凑满一帧（60ms）就发；剩余数据在 stop 时 flush */
static void jd_mic_pump(void)
{
    u32 now = timer_get_ms();

    if (now - jd_mic_last_send < JD_SEND_FRAME_MS) {
        return;
    }

    while (jd_mic_frame_len < JD_SEND_FRAME_BYTES) {
        int n = cbuf_read(&jd_mic_cbuf, jd_mic_frame + jd_mic_frame_len,
                          JD_SEND_FRAME_BYTES - jd_mic_frame_len);
        if (n <= 0) {
            break;
        }
        jd_mic_frame_len += n;
    }

    if (jd_mic_frame_len < JD_SEND_FRAME_BYTES) {
        return;
    }

    jd_mic_last_send = now;
    jd_send_audio_frame(jd_mic_frame, JD_SEND_FRAME_BYTES);
    jd_mic_frame_len = 0;
}

static void jd_mic_flush(void)
{
    for (;;) {
        int n;

        while (jd_mic_frame_len < JD_SEND_FRAME_BYTES) {
            n = cbuf_read(&jd_mic_cbuf, jd_mic_frame + jd_mic_frame_len,
                          JD_SEND_FRAME_BYTES - jd_mic_frame_len);
            if (n <= 0) {
                break;
            }
            jd_mic_frame_len += n;
        }
        if (jd_mic_frame_len <= 0) {
            break;
        }
        jd_send_audio_frame(jd_mic_frame, jd_mic_frame_len);
        jd_mic_frame_len = 0;
        if (cbuf_get_data_size(&jd_mic_cbuf) == 0) {
            break;
        }
    }
}

/* ---------------- 主循环 ---------------- */

static void jd_run_loop(void)
{
    u32 think_start = 0;
    u32 last_ping = timer_get_ms();
    u32 speak_empty_since = 0;

    while (jd_ws) {
        if (!jd_active) {
            return;
        }
        if (jd_ws->websocket_valid != ESTABLISHED) {
            printf("%s disconnected\n", JD_TAG);
            return;
        }

        if (jd_talk_req == 1 || jd_talk_req == 2) {
            int with_beep = (jd_talk_req == 2);

            jd_talk_req = 0;
            if (jd_state == JD_VOICE_STATE_READY) {
                /* 唤醒路径先播提示音；播放器必须先于开麦关掉，
                   所以等提示音播完（jd_play_beep 内部等待）再进收音流程 */
                if (with_beep && jd_pcm) {
                    jd_beeping = 1;
                    jd_play_beep();
                    jd_beeping = 0;
                }
                /* 收音期间先关 PCM 解码器，避免 MIC ADC 采到全零 */
                if (jd_pcm) {
                    jd_pcm_t *old = jd_pcm;
                    jd_pcm = NULL;
                    jd_pcm_close(old);
                    printf("%s pcm out closed for mic\n", JD_TAG);
                }
                if (jd_mic_open() == 0) {
                    jd_mic_frame_len = 0;
                    jd_mic_last_send = timer_get_ms();
                    jd_tx_frames = 0;
                    jd_tx_bytes = 0;
                    jd_tx_fail = 0;
                    jd_mic_cb_cnt = 0;
                    jd_mic_bytes = 0;
                    jd_mic_peak = 0;
                    jd_talk_start_ms = timer_get_ms();
                    jd_last_voice_ms = jd_talk_start_ms;
                    jd_voice_seen = 0;
                    jd_rx_audio_pkts = 0;
                    jd_resp_started = 0;
                    jd_state = JD_VOICE_STATE_LISTEN;
                    printf("%s listen start\n", JD_TAG);
                }
            }
        } else if (jd_talk_req == -1) {
            jd_talk_req = 0;
            if (jd_state == JD_VOICE_STATE_LISTEN) {
                jd_mic_stop();
                jd_mic_flush();
                jd_mic_free();
                if (!jd_pcm) {
                    jd_pcm = jd_pcm_open();
                    if (!jd_pcm) {
                        printf("%s pcm out reopen fail\n", JD_TAG);
                    }
                }
                printf("%s audio end (%d frames, %d bytes, mic %d frames/%d bytes, peak %d)\n",
                       JD_TAG, jd_tx_frames, jd_tx_bytes,
                       jd_mic_cb_cnt, jd_mic_bytes, jd_mic_peak);
                jd_send_audio_finish();
                jd_state = JD_VOICE_STATE_THINKING;
                think_start = timer_get_ms();
                jd_resp_started = 0;
                jd_rx_audio_pkts = 0;
                printf("%s talk end, wait response\n", JD_TAG);
            }
        }

        if (jd_state == JD_VOICE_STATE_LISTEN) {
            jd_mic_pump();
        } else if (jd_enc_server) {
            /* 服务端先起响应时，把还开着的麦克风关掉并恢复播放器 */
            jd_mic_close();
            if (!jd_pcm) {
                jd_pcm = jd_pcm_open();
            }
        }

        if (jd_state == JD_VOICE_STATE_THINKING) {
            u32 now = timer_get_ms();

            if (!jd_resp_started && now - think_start > JD_RESPONSE_TIMEOUT_MS) {
                printf("%s response timeout\n", JD_TAG);
                jd_state = JD_VOICE_STATE_READY;
            }
        }

        /* TTS_COMPLETE 漏收时的兜底：播放缓存空了 800ms 就回 READY */
        if (jd_state == JD_VOICE_STATE_SPEAKING && jd_pcm &&
            cbuf_get_data_size(&jd_pcm->cbuf) == 0) {
            u32 now = timer_get_ms();

            if (!speak_empty_since) {
                speak_empty_since = now;
            } else if (now - speak_empty_since > 800) {
                jd_state = JD_VOICE_STATE_READY;
                speak_empty_since = 0;
            }
        } else {
            speak_empty_since = 0;
        }

        if (timer_get_ms() - last_ping >= JD_KEEPALIVE_MS) {
            last_ping = timer_get_ms();
            jd_send_ping();
        }

        os_time_dly(1);     /* 10ms */
    }
}

static void jd_task(void *p)
{
    (void)p;
    printf("%s task start\n", JD_TAG);

    while (1) {
        if (!jd_active) {
            if (jd_ws) {
                jd_state = JD_VOICE_STATE_IDLE;
                if (jd_pcm) {
                    jd_pcm_abort(jd_pcm);
                }
                jd_ws_close();
                jd_mic_close();
                if (jd_pcm) {
                    jd_pcm_close(jd_pcm);
                    jd_pcm = NULL;
                }
            }
            if (jd_state != JD_VOICE_STATE_IDLE) {
                jd_state = JD_VOICE_STATE_IDLE;
            }
            if (!jd_active) {
                jd_quiesced = 1;
            }
            msleep(200);
            continue;
        }

        if (wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
            if (jd_state != JD_VOICE_STATE_IDLE) {
                jd_state = JD_VOICE_STATE_IDLE;
            }
            msleep(1000);
            continue;
        }

        if (!jd_ws) {
            jd_state = JD_VOICE_STATE_CONNECTING;
            if (jd_prepare_auth() == 0 && jd_ws_connect() == 0) {
                if (!jd_active) {
                    jd_ws_close();
                    continue;
                }
                /* 先开播放器：欢迎语可能在 session update 期间就下发 */
                jd_pcm = jd_pcm_open();
                if (jd_pcm && jd_session_setup() == 0) {
                    jd_state = JD_VOICE_STATE_READY;
                    printf("%s ready\n", JD_TAG);
                } else {
                    if (jd_pcm) {
                        jd_pcm_close(jd_pcm);
                        jd_pcm = NULL;
                    }
                    jd_ws_close();
                    jd_state = JD_VOICE_STATE_ERROR;
                }
            } else {
                jd_ws_close();
                jd_state = JD_VOICE_STATE_ERROR;
            }
            if (jd_state == JD_VOICE_STATE_ERROR) {
                msleep(2000);
            }
            continue;
        }

        jd_run_loop();

        /* 先置 IDLE：避免 UI 在下面的资源释放过程中调用 start_talk，
           访问即将被释放的 PCM 播放句柄 */
        jd_state = JD_VOICE_STATE_IDLE;

        /* 先让可能阻塞在 pcm_write 的 recv 线程退出，再停 WS/释放播放器 */
        if (jd_pcm) {
            jd_pcm_abort(jd_pcm);
        }
        /* 先停 WS 线程（接收回调里会写播放缓存），再关播放器和麦克风 */
        jd_ws_close();
        jd_mic_close();
        if (jd_pcm) {
            jd_pcm_close(jd_pcm);
            jd_pcm = NULL;
        }
        jd_quiesced = 1;
        msleep(500);
    }
}

/* ---------------- 对外接口 ---------------- */

void jd_voice_set_active(int on)
{
    if (on) {
        jd_quiesced = 0;
    }
    jd_active = on ? 1 : 0;
}

int jd_voice_is_quiesced(void)
{
    return jd_quiesced;
}

int jd_voice_init(void)
{
    if (jd_inited) {
        return 0;
    }
    jd_inited = 1;
    return thread_fork("jd_voice", 15, 4096, 0, NULL, jd_task, NULL);
}

int jd_voice_start_talk(void)
{
    if (!jd_inited || jd_state != JD_VOICE_STATE_READY) {
        return -1;
    }
    /* 上一轮回答还没播完时先不收音，避免两轮音频混在一起 */
    if (jd_pcm && cbuf_get_data_size(&jd_pcm->cbuf) > 0) {
        return -1;
    }
    jd_talk_req = 1;
    return 0;
}

int jd_voice_start_talk_beep(void)
{
    if (!jd_inited || jd_state != JD_VOICE_STATE_READY) {
        return -1;
    }
    if (jd_pcm && cbuf_get_data_size(&jd_pcm->cbuf) > 0) {
        return -1;
    }
    jd_talk_req = 2;    /* 2 = 先播提示音再收音 */
    return 0;
}

int jd_voice_stop_talk(void)
{
    if (!jd_inited) {
        return -1;
    }
    /* 无条件置停止请求：即使 start 还没来得及被 worker 处理，
       也能把排队中的开始请求覆盖掉，不会出现"按下后一直收音" */
    jd_talk_req = -1;
    return 0;
}

int jd_voice_is_playing(void)
{
    return jd_beeping || (jd_pcm && cbuf_get_data_size(&jd_pcm->cbuf) > 0);
}

int jd_voice_get_state(void)
{
    /* response.done 到达时播放缓存里可能还有没播完的音频。
       对外保持 SPEAKING 直到播完，避免 UI 提前回 READY、
       最后一次重绘和音频播放抢总线导致状态停在“思考中” */
    if (jd_beeping ||
        (jd_state == JD_VOICE_STATE_READY && jd_pcm &&
         cbuf_get_data_size(&jd_pcm->cbuf) > 0)) {
        return JD_VOICE_STATE_SPEAKING;
    }
    return jd_state;
}

const char *jd_voice_state_str(void)
{
    switch (jd_voice_get_state()) {
    case JD_VOICE_STATE_CONNECTING:
        return "连接中...";
    case JD_VOICE_STATE_READY:
        return "按住屏幕说话";
    case JD_VOICE_STATE_LISTEN:
        return "聆听中...";
    case JD_VOICE_STATE_THINKING:
        return "思考中...";
    case JD_VOICE_STATE_SPEAKING:
        return "正在回答...";
    case JD_VOICE_STATE_ERROR:
        return "连接失败，请检查网络";
    default:
        return "网络未就绪";
    }
}

#endif /* CONFIG_STORY_JD_VOICE_ENABLE */
