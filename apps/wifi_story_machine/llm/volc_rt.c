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

#include "volc_rt.h"
#include "volc_rt_config.h"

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
#define VR_KEEPALIVE_MS             20000
#define VR_RESPONSE_TIMEOUT_MS      20000

/* ---------------- 状态 ---------------- */

static volatile int vr_state = VOLC_RT_STATE_IDLE;
static volatile int vr_inited;
static volatile int vr_talk_req;        /* 1=开始说话，-1=结束说话 */
static volatile int vr_session_ok;

/* ---------------- WebSocket ---------------- */

static struct websocket_struct *vr_ws;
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

/* ---------------- 麦克风采集 ---------------- */

static int vr_mic_fwrite(void *file, void *data, u32 len)
{
    cbuffer_t *cbuf = (cbuffer_t *)file;

    if (cbuf_write(cbuf, data, len) == 0) {
        cbuf_clear(cbuf);
    }
    return len;
}

static const struct audio_vfs_ops vr_mic_vfs_ops = {
    .fwrite = vr_mic_fwrite,
};

static void vr_mic_close(void)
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
    if (vr_mic_pool) {
        free(vr_mic_pool);
        vr_mic_pool = NULL;
    }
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

    if (server_request(vr_enc_server, AUDIO_REQ_ENC, &req)) {
        printf("%s enc open fail\n", VR_TAG);
        vr_mic_close();
        return -1;
    }
    vr_enc_opened = 1;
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

/* 运行在 websocket recv 线程 */
static void vr_ws_recv_cb(u8 *buf, u32 len, u8 type)
{
    if (type != WCT_TXTDATA) {
        return;
    }
    if (len > VR_RX_TEXT_MAX) {
        len = VR_RX_TEXT_MAX;
    }
    memcpy(vr_rx_text, buf, len);
    vr_rx_text[len] = 0;

    /* 只打印会话/错误事件，方便确认 session.created/updated 是否收到 */
    if (strstr(vr_rx_text, "\"type\":\"session.") ||
        strstr(vr_rx_text, "\"type\":\"error\"") ||
        strstr(vr_rx_text, "server_error")) {
        printf("%s rx: %.160s\n", VR_TAG, vr_rx_text);
    }

    if (strstr(vr_rx_text, "\"type\":\"response.audio.delta\"")) {
        vr_on_audio_delta(vr_rx_text);
        return;
    }
    if (strstr(vr_rx_text, "\"type\":\"response.created\"")) {
        vr_state = VOLC_RT_STATE_THINKING;
        return;
    }
    if (strstr(vr_rx_text, "\"type\":\"response.done\"") ||
        strstr(vr_rx_text, "\"type\":\"response.audio.done\"")) {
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
    if (strstr(vr_rx_text, "\"type\":\"input_audio_buffer.committed\"")) {
        return;
    }
    if (strstr(vr_rx_text, "server_error") || strstr(vr_rx_text, "\"type\":\"error\"")) {
        printf("%s server error: %.160s\n", VR_TAG, vr_rx_text);
        vr_state = VOLC_RT_STATE_READY;
        return;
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

    thread_fork("vr_ws_recv", 18, 2048, 0, &vr_ws->recv_thread_id,
                vr_ws->_recv_thread, vr_ws);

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

    if (vr_ws->recv_thread_id) {
        if (vr_ws->websocket_valid == ESTABLISHED) {
            thread_kill(&vr_ws->recv_thread_id, KILL_WAIT);
        } else {
            /* 连接断开时 recv 线程已自行退出；再对已死线程 KILL_WAIT
               会触发 OS "thread can't kill" 死循环，这里只等它跑完退出路径 */
            msleep(20);
        }
    }
    if (vr_ws->ping_thread_id) {
        thread_kill(&vr_ws->ping_thread_id, KILL_WAIT);
    }

    vr_ws->_exit(vr_ws);
    free(vr_ws);
    vr_ws = NULL;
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
    return vr_ws_send_text(vr_tx_buf);
}

/* 凑满一帧（60ms）就发；剩余数据在 stop 时 flush */
static void vr_mic_pump(void)
{
    u32 now = timer_get_ms();

    if (now - vr_mic_last_send < VR_SEND_FRAME_MS) {
        return;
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
        return;
    }

    vr_mic_last_send = now;
    vr_send_audio_frame(vr_mic_frame, VR_SEND_FRAME_BYTES);
    vr_mic_frame_len = 0;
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

/* ---------------- 主循环 ---------------- */

static void vr_run_loop(void)
{
    u32 keepalive = timer_get_ms();
    u32 think_start = 0;

    while (vr_ws) {
        if (vr_ws->websocket_valid != ESTABLISHED) {
            printf("%s disconnected\n", VR_TAG);
            return;
        }

        if (vr_talk_req == 1) {
            vr_talk_req = 0;
            if (vr_state == VOLC_RT_STATE_READY) {
                if (vr_mic_open() == 0) {
                    vr_mic_frame_len = 0;
                    vr_mic_last_send = timer_get_ms();
                    vr_state = VOLC_RT_STATE_LISTEN;
                    printf("%s listen start\n", VR_TAG);
                }
            }
        } else if (vr_talk_req == -1) {
            vr_talk_req = 0;
            if (vr_state == VOLC_RT_STATE_LISTEN) {
                vr_mic_close();
                vr_mic_flush();
                vr_ws_send_text("{\"type\":\"input_audio_buffer.commit\"}");
                vr_ws_send_text("{\"type\":\"response.create\"}");
                vr_state = VOLC_RT_STATE_THINKING;
                think_start = timer_get_ms();
                printf("%s talk end, wait response\n", VR_TAG);
            }
        }

        if (vr_state == VOLC_RT_STATE_LISTEN) {
            vr_mic_pump();
        } else if (vr_enc_server) {
            /* 服务端 VAD 可能先起响应把状态改成 THINKING/SPEAKING，
               此时必须把还开着的麦克风关掉 */
            vr_mic_close();
        }

        if (vr_state == VOLC_RT_STATE_THINKING &&
            timer_get_ms() - think_start > VR_RESPONSE_TIMEOUT_MS) {
            printf("%s response timeout\n", VR_TAG);
            vr_state = VOLC_RT_STATE_READY;
        }

        if (timer_get_ms() - keepalive > VR_KEEPALIVE_MS) {
            keepalive = timer_get_ms();
            vr_ws_send_text("{\"type\":\"session.update\",\"session\":{}}");
        }

        os_time_dly(1);     /* 10ms */
    }
}

static void vr_task(void *p)
{
    (void)p;
    printf("%s task start\n", VR_TAG);

    while (1) {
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
                vr_pcm = vr_pcm_open();
                if (vr_pcm) {
                    vr_state = VOLC_RT_STATE_READY;
                    printf("%s ready\n", VR_TAG);
                } else {
                    vr_ws_close();
                    vr_state = VOLC_RT_STATE_ERROR;
                }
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

        /* 先停 WS 线程（接收回调里会写播放缓存），再关播放器和麦克风 */
        vr_ws_close();
        vr_mic_close();
        if (vr_pcm) {
            vr_pcm_close(vr_pcm);
            vr_pcm = NULL;
        }
        msleep(500);
    }
}

/* ---------------- 对外接口 ---------------- */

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

int volc_rt_get_state(void)
{
    return vr_state;
}

const char *volc_rt_state_str(void)
{
    switch (vr_state) {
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
