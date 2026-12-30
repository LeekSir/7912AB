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

static void sv_str_append(char *dst, int size, const char *src)
{
    int len;

    if (!dst || size <= 0 || !src) {
        return;
    }
    len = strlen(dst);
    if (len >= size - 1) {
        return;
    }
    strncpy(dst + len, src, (size_t)(size - 1 - len));
    dst[size - 1] = 0;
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
    snprintf(sv_sub_user, sizeof(sv_sub_user), "%s", text);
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
    snprintf(sv_sub_reply, sizeof(sv_sub_reply), "%s", text);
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
