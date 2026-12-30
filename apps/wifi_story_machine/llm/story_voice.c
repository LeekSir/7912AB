/* 语音 agent 运行时调度：豆包 / 千问 / 京东
 *
 * 三个 agent 各自有常驻任务，但默认处于 inactive（休眠）状态；
 * 同一时刻只激活一个，切换时先把旧 agent 停到 IDLE，再激活新的。
 */

#include "system/includes.h"
#include "app_config.h"
#include "story_voice.h"
#include "volc_rt.h"
#include "qwen_rt.h"
#include "jd_voice.h"

#if STORY_VOICE_ENABLE

#define SV_TAG                      "[STORY_VOICE]"
#define SV_SWITCH_TIMEOUT_MS        15000

static volatile int sv_inited;
static volatile int sv_selected = STORY_VOICE_PLATFORM_DEFAULT;
static volatile int sv_pending = -1;
static volatile int sv_switching;
static volatile int sv_suspended;   /* 配网等场景挂起：agent 断开云端连接 */
static int sv_task_id;

/* ---------------- agent 分发 ---------------- */

static void sv_agent_set_active(int platform, int on)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        volc_rt_set_active(on);
        break;
    case STORY_VOICE_PLATFORM_QWEN:
        qwen_rt_set_active(on);
        break;
    case STORY_VOICE_PLATFORM_JD:
        jd_voice_set_active(on);
        break;
    default:
        break;
    }
}

static int sv_agent_state(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        return volc_rt_get_state();
    case STORY_VOICE_PLATFORM_QWEN:
        return qwen_rt_get_state();
    case STORY_VOICE_PLATFORM_JD:
        return jd_voice_get_state();
    default:
        return STORY_VOICE_STATE_IDLE;
    }
}

static int sv_agent_playing(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        return volc_rt_is_playing();
    case STORY_VOICE_PLATFORM_QWEN:
        return qwen_rt_is_playing();
    case STORY_VOICE_PLATFORM_JD:
        return jd_voice_is_playing();
    default:
        return 0;
    }
}

static int sv_agent_quiesced(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        return volc_rt_is_quiesced();
    case STORY_VOICE_PLATFORM_QWEN:
        return qwen_rt_is_quiesced();
    case STORY_VOICE_PLATFORM_JD:
        return jd_voice_is_quiesced();
    default:
        return 1;
    }
}

static int sv_agent_start_talk(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        return volc_rt_start_talk();
    case STORY_VOICE_PLATFORM_QWEN:
        return qwen_rt_start_talk();
    case STORY_VOICE_PLATFORM_JD:
        return jd_voice_start_talk();
    default:
        return -1;
    }
}

static int sv_agent_start_talk_beep(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        return volc_rt_start_talk_beep();
    case STORY_VOICE_PLATFORM_QWEN:
        return qwen_rt_start_talk_beep();
    case STORY_VOICE_PLATFORM_JD:
        return jd_voice_start_talk_beep();
    default:
        return -1;
    }
}

static int sv_agent_stop_talk(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        return volc_rt_stop_talk();
    case STORY_VOICE_PLATFORM_QWEN:
        return qwen_rt_stop_talk();
    case STORY_VOICE_PLATFORM_JD:
        return jd_voice_stop_talk();
    default:
        return -1;
    }
}

static const char *sv_agent_state_str(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        return volc_rt_state_str();
    case STORY_VOICE_PLATFORM_QWEN:
        return qwen_rt_state_str();
    case STORY_VOICE_PLATFORM_JD:
        return jd_voice_state_str();
    default:
        return "网络未就绪";
    }
}

static int sv_agent_interrupt(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        return volc_rt_interrupt();
    case STORY_VOICE_PLATFORM_QWEN:
        return qwen_rt_interrupt();
    default:
        return -1;
    }
}

static int sv_agent_play_progress(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        return volc_rt_play_progress();
    case STORY_VOICE_PLATFORM_QWEN:
        return qwen_rt_play_progress();
    default:
        return 1000;
    }
}

/* ---------------- 对话字幕 ---------------- */

static char sv_sub_user[STORY_VOICE_SUB_USER_MAX];
static char sv_sub_reply[STORY_VOICE_SUB_REPLY_MAX];
static volatile u32 sv_sub_seq;     /* 写 seq：奇数=正在写，偶数=稳定 */
static volatile u32 sv_sub_ver;     /* 文本版本号，UI 轮询判断是否变化 */

static void sv_sub_lock(void)
{
    sv_sub_seq++;
    __asm_csync();
}

static void sv_sub_unlock(void)
{
    sv_sub_ver++;
    __asm_csync();
    sv_sub_seq++;
}

/* UTF-8 字符长度（不合法字节按 1 返回，交由 UI 侧清洗时跳过） */
static int sv_utf8_len(const char *p)
{
    unsigned char c = (unsigned char)p[0];

    if (c < 0x80) {
        return 1;
    }
    if ((c >> 5) == 0x6) {
        return 2;
    }
    if ((c >> 4) == 0xE) {
        return 3;
    }
    if ((c >> 3) == 0x1E) {
        return 4;
    }
    return 1;
}

/* 截到 UTF-8 字符边界：返回不超过 max 的完整字符字节数 */
static int sv_utf8_boundary(const char *s, int max)
{
    int i = 0;

    while (i < max && s[i]) {
        int n = sv_utf8_len(s + i);
        if (i + n > max) {
            break;
        }
        i += n;
    }
    return i;
}

/* 追加（保 UTF-8 边界；缓冲满时从头部按整字符丢弃，保留最新内容） */
static void sv_str_append(char *dst, int size, const char *src)
{
    int dlen, slen, over, cut;

    if (!dst || size <= 1 || !src) {
        return;
    }
    dlen = strlen(dst);
    slen = sv_utf8_boundary(src, size - 1);
    if (dlen + slen > size - 1) {
        over = dlen + slen - (size - 1);
        cut = sv_utf8_boundary(dst, over);
        if (cut < over && dst[cut]) {
            cut += sv_utf8_len(dst + cut);      /* 保证至少丢掉覆盖 over 的整字符 */
        }
        if (cut > dlen) {
            cut = dlen;
        }
        memmove(dst, dst + cut, (size_t)(dlen - cut + 1));
        dlen -= cut;
    }
    if (slen > size - 1 - dlen) {
        slen = sv_utf8_boundary(src, size - 1 - dlen);
    }
    if (slen > 0) {
        memcpy(dst + dlen, src, (size_t)slen);
        dlen += slen;
    }
    dst[dlen] = 0;
}

/* 覆盖写入（保 UTF-8 边界；超长时保留末尾最新内容） */
static void sv_str_set(char *dst, int size, const char *src)
{
    int slen;

    if (!dst || size <= 0) {
        return;
    }
    if (!src) {
        dst[0] = 0;
        return;
    }
    slen = strlen(src);
    if (slen > size - 1) {
        int start = slen - (size - 1);
        while (start < slen && ((unsigned char)src[start] & 0xC0) == 0x80) {
            start++;        /* 起点不能落在续字节上 */
        }
        src += start;
        slen -= start;
    }
    if (slen > 0) {
        memcpy(dst, src, (size_t)slen);
    }
    dst[slen] = 0;
}

void story_voice_subtitle_user_append(const char *delta)
{
    if (!delta || !delta[0]) {
        return;
    }
    sv_sub_lock();
    sv_str_append(sv_sub_user, sizeof(sv_sub_user), delta);
    sv_sub_unlock();
}

void story_voice_subtitle_user_set(const char *text)
{
    if (!text) {
        return;
    }
    sv_sub_lock();
    sv_str_set(sv_sub_user, sizeof(sv_sub_user), text);
    sv_sub_unlock();
}

void story_voice_subtitle_reply_clear(void)
{
    sv_sub_lock();
    sv_sub_reply[0] = 0;
    sv_sub_unlock();
}

void story_voice_subtitle_reply_append(const char *delta)
{
    if (!delta || !delta[0]) {
        return;
    }
    sv_sub_lock();
    sv_str_append(sv_sub_reply, sizeof(sv_sub_reply), delta);
    sv_sub_unlock();
}

void story_voice_subtitle_reply_set(const char *text)
{
    if (!text) {
        return;
    }
    sv_sub_lock();
    sv_str_set(sv_sub_reply, sizeof(sv_sub_reply), text);
    sv_sub_unlock();
}

void story_voice_subtitle_clear(void)
{
    sv_sub_lock();
    sv_sub_user[0] = 0;
    sv_sub_reply[0] = 0;
    sv_sub_unlock();
}

u32 story_voice_subtitle_version(void)
{
    return sv_sub_ver;
}

int story_voice_subtitle_snapshot(char *user, int user_size, char *reply, int reply_size)
{
    for (int tries = 0; tries < 4; tries++) {
        u32 seq = sv_sub_seq;

        __asm_csync();
        if (seq & 1) {
            continue;   /* 正在写，重试 */
        }
        if (user && user_size > 0) {
            snprintf(user, (size_t)user_size, "%s", sv_sub_user);
        }
        if (reply && reply_size > 0) {
            snprintf(reply, (size_t)reply_size, "%s", sv_sub_reply);
        }
        __asm_csync();
        if (seq == sv_sub_seq) {
            return 0;
        }
    }
    return -1;
}

/* ---------------- agent 共用：JSON 字段提取 / 转写事件解析 / 打断检测 ---------------- */

int story_voice_json_get_str(const char *json, const char *key_quoted, char *out, int out_size)
{
    const char *p;

    if (!json || !key_quoted || !out || out_size <= 0) {
        return -1;
    }
    p = strstr(json, key_quoted);
    if (!p) {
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

    {
        int o = 0;

        out[0] = 0;
        while (*p && *p != '"') {
            unsigned char uc = (unsigned char)*p;

            if (uc < 0x80) {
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
                        if (cp >= 0xD800 && cp <= 0xDFFF) {
                            continue;   /* 代理项（emoji 等，字库不支持）：直接跳过 */
                        }
                        if (cp < 0x80) {
                            c = (char)cp;
                        } else if (cp < 0x800) {
                            if (o + 3 > out_size) {
                                goto done;
                            }
                            out[o++] = (char)(0xC0 | (cp >> 6));
                            out[o++] = (char)(0x80 | (cp & 0x3F));
                            continue;
                        } else {
                            if (o + 4 > out_size) {
                                goto done;
                            }
                            out[o++] = (char)(0xE0 | (cp >> 12));
                            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                            out[o++] = (char)(0x80 | (cp & 0x3F));
                            continue;
                        }
                        break;
                    }
                    default: c = e; break;
                    }
                }
                if (o + 2 > out_size) {
                    break;
                }
                out[o++] = c;
            } else {
                /* 原始 UTF-8 多字节：整个字符一起拷，避免截断成半个汉字乱码 */
                int n = sv_utf8_len(p);
                int avail = 0;

                if (n == 1 || o + n + 1 > out_size) {
                    break;
                }
                while (avail < n && p[avail] && p[avail] != '"') {
                    avail++;
                }
                if (avail < n) {
                    break;
                }
                memcpy(out + o, p, (size_t)n);
                o += n;
                p += n;
                continue;
            }
        }
done:
        out[o] = 0;
    }
    return 0;
}

/* 云端转写事件 -> 实时字幕；返回 1 表示已消费。
   豆包 realtime agent 只有助手转写(response.audio_transcript.*)；
   用户输入转写标准协议里是 conversation.item.input_audio_transcription.*，
   网关下发就展示，不下发则忽略。 */
static char sv_evt_buf[STORY_VOICE_SUB_REPLY_MAX];   /* 静态缓冲：recv 线程栈只有 2KB */

int story_voice_handle_text_event(const char *text, int ignore_reply)
{
    /* 已取消的旧响应残余转写，丢弃 */
    if (ignore_reply &&
        (strstr(text, "\"type\":\"response.audio_transcript") ||
         strstr(text, "\"type\":\"response.text."))) {
        return 1;
    }
    if (strstr(text, "\"type\":\"response.audio_transcript.delta\"") ||
        strstr(text, "\"type\":\"response.text.delta\"")) {
        if (story_voice_json_get_str(text, "\"delta\"", sv_evt_buf, sizeof(sv_evt_buf)) == 0 &&
            sv_evt_buf[0]) {
            story_voice_subtitle_reply_append(sv_evt_buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"response.audio_transcript.done\"")) {
        if (story_voice_json_get_str(text, "\"transcript\"", sv_evt_buf, sizeof(sv_evt_buf)) == 0 &&
            sv_evt_buf[0]) {
            story_voice_subtitle_reply_set(sv_evt_buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"response.text.done\"")) {
        if (story_voice_json_get_str(text, "\"text\"", sv_evt_buf, sizeof(sv_evt_buf)) == 0 &&
            sv_evt_buf[0]) {
            story_voice_subtitle_reply_set(sv_evt_buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"conversation.item.input_audio_transcription.delta\"")) {
        if (story_voice_json_get_str(text, "\"delta\"", sv_evt_buf, sizeof(sv_evt_buf)) == 0 &&
            sv_evt_buf[0]) {
            story_voice_subtitle_user_append(sv_evt_buf);
        } else if (story_voice_json_get_str(text, "\"transcript\"", sv_evt_buf, sizeof(sv_evt_buf)) == 0 &&
                   sv_evt_buf[0]) {
            story_voice_subtitle_user_set(sv_evt_buf);
        }
        return 1;
    }
    if (strstr(text, "\"type\":\"conversation.item.input_audio_transcription.completed\"") ||
        strstr(text, "\"type\":\"conversation.item.input_audio_transcription.result\"")) {
        if (story_voice_json_get_str(text, "\"transcript\"", sv_evt_buf, sizeof(sv_evt_buf)) == 0 &&
            sv_evt_buf[0]) {
            story_voice_subtitle_user_set(sv_evt_buf);
        }
        return 1;
    }
    return 0;
}

void sv_barge_mon_reset(sv_barge_mon_t *m)
{
    if (!m) {
        return;
    }
    m->start_ms = 0;
    m->base = 0;
    m->zero_ms = 0;
    m->cnt = 0;
    m->zero_logged = 0;
    m->dbg_logged = 0;
}

int sv_barge_mon_feed(sv_barge_mon_t *m, u32 peak, u32 play_peak, int active, u32 frame_ms)
{
    u32 now, thr;

    if (!m) {
        return 0;
    }
    now = timer_get_ms();
    if (!m->start_ms) {
        m->start_ms = now;
    }
    if (!m->base) {
        m->base = peak;
    }
    thr = m->base * SV_BARGE_ECHO_RATIO / 100;
    if (thr < SV_BARGE_FLOOR) {
        thr = SV_BARGE_FLOOR;
    }

    /* 诊断：播放中麦克风连续全零（DAC 解码器把 MIC 压静音时会这样） */
    if (play_peak > 0 && peak == 0) {
        m->zero_ms += frame_ms;
        if (!m->zero_logged && m->zero_ms >= 600) {
            m->zero_logged = 1;
            printf("%s warn: mic silent during playback\n", m->tag ? m->tag : "[SV]");
        }
    } else {
        m->zero_ms = 0;
    }

    /* 开始阶段先校准回声基底，不判定打断 */
    if (now - m->start_ms < SV_BARGE_CALIB_MS) {
        if (peak > m->base) {
            m->base += (peak - m->base) / 16;
        } else {
            m->base -= (m->base - peak) / 32;
        }
        m->cnt = 0;
        return 0;
    }
    if (!m->dbg_logged && now - m->start_ms >= 1000) {
        m->dbg_logged = 1;
        printf("%s mon: peak=%u base=%u play=%u\n", m->tag ? m->tag : "[SV]",
               (unsigned)peak, (unsigned)m->base, (unsigned)play_peak);
    }

    if (peak > thr) {
        /* 打断候选：期间不抬高基底，避免阈值被用户语音带高 */
        if (++m->cnt >= SV_BARGE_FRAMES) {
            m->cnt = 0;
            if (active) {
                printf("%s barge-in: peak=%u base=%u thr=%u\n", m->tag ? m->tag : "[SV]",
                       (unsigned)peak, (unsigned)m->base, (unsigned)thr);
                return 1;
            }
        }
        return 0;
    }
    m->cnt = 0;
    if (peak > m->base) {
        m->base += (peak - m->base) / 16;   /* 慢升 */
    } else {
        m->base -= (m->base - peak) / 32;   /* 慢降 */
    }
    return 0;
}

/* ---------------- 切换任务 ---------------- */

static void sv_task(void *p)
{
    (void)p;
    printf("%s task start\n", SV_TAG);

    while (1) {
        int to = sv_pending;

        if (to >= 0 && to < STORY_VOICE_PLATFORM_NUM) {
            int from;

            sv_pending = -1;
            from = sv_selected;
            if (to == from) {
                sv_switching = 0;
                continue;
            }

            printf("%s switch %s -> %s\n", SV_TAG,
                   story_voice_platform_name(from), story_voice_platform_name(to));
            sv_switching = 1;

            /* 停掉旧平台：先置 inactive，它的任务会在 run_loop 里退出并释放资源；
               再发 stop_talk（顺序反了会在 LISTEN 中走一轮 commit） */
            sv_agent_set_active(from, 0);
            sv_agent_stop_talk(from);

            for (int i = 0; i < SV_SWITCH_TIMEOUT_MS / 20; i++) {
                if (sv_agent_quiesced(from) && !sv_agent_playing(from)) {
                    break;
                }
                msleep(20);
            }
            if (!sv_agent_quiesced(from)) {
                printf("%s warn: %s not quiesced before switch\n", SV_TAG,
                       story_voice_platform_name(from));
            }

            sv_selected = to;
            sv_agent_set_active(to, 1);
            sv_switching = 0;
            printf("%s switched to %s\n", SV_TAG, story_voice_platform_name(to));
        }

        msleep(50);
    }
}

/* ---------------- 对外接口 ---------------- */

int story_voice_init(void)
{
    if (sv_inited) {
        /* 之前被配网挂起过：回到豆包页时恢复云端连接 */
        if (sv_suspended) {
            story_voice_resume();
        }
        return 0;
    }
    sv_inited = 1;

    /* 三个任务都先 fork 出来，默认不进网，后面按选择激活 */
    volc_rt_init();
    qwen_rt_init();
    jd_voice_init();

    sv_selected = STORY_VOICE_PLATFORM_DEFAULT;
    sv_agent_set_active(sv_selected, 1);
    thread_fork("story_voice", 14, 2048, 0, &sv_task_id, sv_task, NULL);

    printf("%s init, default=%s\n", SV_TAG,
           story_voice_platform_name(sv_selected));
    return 0;
}

int story_voice_select(int platform)
{
    if (!sv_inited || platform < 0 || platform >= STORY_VOICE_PLATFORM_NUM) {
        return -1;
    }
    if (platform == sv_selected && sv_pending < 0) {
        return 0;
    }
    sv_pending = platform;
    sv_switching = 1;
    return 0;
}

int story_voice_get_platform(void)
{
    if (sv_pending >= 0 && sv_pending < STORY_VOICE_PLATFORM_NUM) {
        return sv_pending;
    }
    return sv_selected;
}

int story_voice_suspend(void)
{
    if (!sv_inited || sv_suspended) {
        return 0;
    }
    sv_suspended = 1;
    sv_pending = -1;
    /* 先置 inactive 再发 stop_talk：避免正在 LISTEN 的 agent 在收到 stop_talk
       后还走一遍 commit/response.create（千问还会阻塞等 committed 1s），
       拖慢退出并可能和 KWS 抢 MIC。run_loop 顶部会先检查 active 直接退出。 */
    sv_agent_set_active(sv_selected, 0);
    sv_agent_stop_talk(sv_selected);
    /* agent 在自己的 run_loop 里关闭 WS/播放器（收包线程退出最多等 1s，
       ws_close 最长等 1.5s）；给足时间，确保 quiesced 后再恢复 KWS。 */
    for (int i = 0; i < 120; i++) {
        if (sv_agent_quiesced(sv_selected) && !sv_agent_playing(sv_selected)) {
            break;
        }
        msleep(20);
    }
    printf("%s suspended (%s)\n", SV_TAG,
           story_voice_platform_name(sv_selected));
    return 0;
}

int story_voice_resume(void)
{
    if (!sv_inited || !sv_suspended) {
        return 0;
    }
    sv_suspended = 0;
    sv_agent_set_active(sv_selected, 1);
    printf("%s resumed (%s)\n", SV_TAG,
           story_voice_platform_name(sv_selected));
    return 0;
}

const char *story_voice_platform_name(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC:
        return "豆包";
    case STORY_VOICE_PLATFORM_QWEN:
        return "千问";
    case STORY_VOICE_PLATFORM_JD:
        return "京东";
    default:
        return "未知";
    }
}

int story_voice_start_talk(void)
{
    if (!sv_inited || sv_switching || sv_pending >= 0) {
        return -1;
    }
    return sv_agent_start_talk(sv_selected);
}

int story_voice_start_talk_beep(void)
{
    if (!sv_inited || sv_switching || sv_pending >= 0) {
        return -1;
    }
    return sv_agent_start_talk_beep(sv_selected);
}

int story_voice_stop_talk(void)
{
    if (!sv_inited) {
        return -1;
    }
    return sv_agent_stop_talk(sv_selected);
}

int story_voice_interrupt(void)
{
    if (!sv_inited || sv_switching || sv_pending >= 0) {
        return -1;
    }
    return sv_agent_interrupt(sv_selected);
}

int story_voice_play_progress(void)
{
    if (!sv_inited || sv_switching || sv_pending >= 0) {
        return 1000;
    }
    return sv_agent_play_progress(sv_selected);
}

int story_voice_get_state(void)
{
    if (!sv_inited) {
        return STORY_VOICE_STATE_IDLE;
    }
    if (sv_switching || sv_pending >= 0) {
        return STORY_VOICE_STATE_CONNECTING;
    }
    return sv_agent_state(sv_selected);
}

int story_voice_is_playing(void)
{
    if (!sv_inited) {
        return 0;
    }
    if (sv_switching || sv_pending >= 0) {
        return 0;
    }
    return sv_agent_playing(sv_selected);
}

const char *story_voice_state_str(void)
{
    if (!sv_inited) {
        return "网络未就绪";
    }
    if (sv_switching || sv_pending >= 0) {
        return "切换中...";
    }
    return sv_agent_state_str(sv_selected);
}

#endif /* STORY_VOICE_ENABLE */
