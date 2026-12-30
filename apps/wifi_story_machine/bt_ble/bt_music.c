#include "system/app_core.h"
#include "server/server_core.h"
#include "server/audio_server.h"
#include "tone_player.h"
#include "app_config.h"
#include "action.h"
#include "btstack/avctp_user.h"
#include "btstack/le/ble_api.h"
#include "btstack/btstack_task.h"
#include "btctrler/btctrler_task.h"
#include "btcontroller_modules.h"
#include "app_music.h"
#include "bt_common.h"
#include "a2dp_media_codec.h"
#include "btstack/bluetooth.h"
#include "btstack/btstack_error.h"
#include "bt_ble/bt_emitter.h"
#include "bt_ble/bt_text_enc.h"
#include "event/bt_event.h"
#include "app_power_manage.h"
#include "syscfg/syscfg_id.h"
#include "wifi/wifi_connect.h"
#include "asm/rf_coexistence_config.h"
#include "system/spinlock.h"

#if RCSP_MODE
#include "soundbox.h"
#endif

#ifdef CONFIG_NET_ENABLE
#include "wbcp.h"
#endif

#ifdef CONFIG_BT_ENABLE

#define LOG_TAG_CONST        BT
#define LOG_TAG             "[BT]"
#define LOG_ERROR_ENABLE
#define LOG_DEBUG_ENABLE
#define LOG_INFO_ENABLE
#define LOG_DUMP_ENABLE
#define LOG_CLI_ENABLE
#include "debug.h"

#define TIMEOUT_CONN_TIME         30 //超时断开之后回连的时间s
#define POWERON_AUTO_CONN_TIME    18  //开机去回连的时间,要取6的倍数
#define BT_INBAND_RINGTONE        1

extern void *phone_call_begin(void *priv, u8 volume);
extern void phone_call_end(void);
extern void *earphone_a2dp_audio_codec_open(int media_type, u8 volume);
extern void earphone_a2dp_audio_codec_close(void);
extern u8 get_esco_coder_busy_flag(void);
extern void bredr_set_dut_enble(u8 en, u8 phone);
extern void get_remote_device_info_from_vm(void);
extern bool get_esco_busy_flag(void);
extern void bredr_close_all_scan(void);
extern int lmp_private_esco_suspend_resume(int flag);
extern const struct music_dec_ops *get_bt_music_dec_ops(void);
extern void set_app_music_dec_ops(const struct music_dec_ops *ops);
extern void __set_a2dp_auto_play_flag(u8 auto_en);
extern void __set_simple_pair_flag(bool flag);
extern void set_bt_dec_end_handler(void *handler);
extern u8 get_bt_connecting_flag(void);
extern void low_power_hw_unsleep_lock(void);
extern void low_power_hw_unsleep_unlock(void);
extern void wl_set_beaconlosttime(int sec);
extern void set_pbap_phone_history_call_num(u8 num);

struct app_bt_opr {
    //phone
    u8 phone_ring_flag: 1;
    u8 phone_num_flag: 1;
    u8 phone_income_flag: 1;
    u8 phone_call_dec_begin: 1;
    u8 phone_con_sync_num_ring: 1;
    u8 phone_con_sync_ring: 1;
    u8 emitter_or_receiver: 2;

    u8 media_play_flag : 1;
    u8 call_flag : 1;	// 1-由于蓝牙打电话命令切回蓝牙模式
    u8 exit_flag : 1;	// 1-可以退出蓝牙标志
    u8 enable    : 1;
    u8 mute      : 1;
    u8 emitter_reconnect_flag : 1;
    u8 media_type : 2;

    u8 emitter_reconnect_cnt;
    u8 siri_stu;		// ios siri
    u8 call_volume;
    u8 media_volume;
    u8 inband_ringtone;
    u8 last_call_type;
    u8 power_off_busy;          /* 1=bt_power_off 正在等 POWER_OFF 生效/关闭 bredr，期间不要重新 init */
    u8 enable_retry_wake;       /* 1=待执行的延后使能走“熄屏唤醒快速恢复”（不跑 18s 自动回连） */
    u8 auto_connection_no_rearm;/* 1=本次回连轮次结束后直接常开 scan，不再自动重置 18s 轮次 */
    u8 auto_connection_addr[6];
    u8 income_phone_num[30];
    u8 income_phone_len;
    u8 calllog_pending: 1;      /* 当前有一次通话等待落盘到本地通话记录 */
    u8 calllog_hungup: 1;       /* 已挂断但号码可能还没上报 */
    u8 calllog_answered: 1;     /* 来电已接通（区分来电/未接） */
    u8 calllog_dir: 2;          /* 0=来电 1=呼出 */
    u8 calllog_num_len;
    char calllog_num[24];
    u16 phone_timer_id;
    u16 poweroff_timer_id;
    u16 enable_retry_timer;     /* bt_enable_retry 定时器（避开 poweroff_timer_id） */
    u16 a2dp_drop_frame_timer;
    u16 auto_connection_timer;
    u16 sniff_timer;
    u16 auto_stop_page_scan_timer;
    u16 get_music_player_timer;
    int auto_connection_counter;
    void *dec_server;
};

static struct app_bt_opr app_bt_hdl;
#define __this 	(&app_bt_hdl)

/* 给 UI（watch_ui）用的蓝牙音乐信息和远端设备名 */
char bt_music_title[64];
char bt_music_artist[64];
char bt_music_album[64];
char bt_remote_name[64];
/* 最近一次连接的手机地址（bt_read_remote_name 回调里记录）：息屏唤醒时主动 page 回连用 */
static u8 bt_last_remote_addr[6];
static u8 bt_last_remote_addr_ok;

/* 取消配对时清掉记录的手机地址，避免唤醒时去 page 已解除配对的手机 */
void bt_forget_last_remote(void)
{
    memset(bt_last_remote_addr, 0, sizeof(bt_last_remote_addr));
    bt_last_remote_addr_ok = 0;
}
u32  bt_music_total_ms;
u32  bt_music_pos_ms;

#define BT_MUSIC_DEC_EVENT_VOL_SET	0x01
#define BT_MUSIC_DEC_EVENT_MUTE_SET	0x02
#define BT_MUSIC_DEC_EVENT_CHANNEL_SET	0x03	/* 音频通道切换（在 app_core 上下文执行） */
#define BT_MUSIC_DEC_EVENT_PBAP_SYNC	0x04	/* 电话簿/通话记录同步请求（在 app_core 上下文执行） */

/* ---------------- 蓝牙电话本 / 通话记录 ---------------- */
#define BT_PB_MAX          60
#define BT_CALL_MAX        40
#define BT_PH_NAME_LEN     32
#define BT_PH_NUM_LEN      24
#define BT_PH_DATE_LEN     20

typedef struct {
    char name[BT_PH_NAME_LEN];
    char number[BT_PH_NUM_LEN];
} bt_pb_entry_t;

typedef struct {
    char name[BT_PH_NAME_LEN];
    char number[BT_PH_NUM_LEN];
    char date[BT_PH_DATE_LEN];
    u8   dir;                   /* 0=来电 1=呼出 2=未接 */
} bt_call_entry_t;

static bt_pb_entry_t   s_pb_entries[BT_PB_MAX];
static volatile int    s_pb_count;
static bt_call_entry_t s_pb_calls[BT_CALL_MAX];
static volatile int    s_pb_call_count;
static bt_call_entry_t s_local_calls[BT_CALL_MAX];
static volatile int    s_local_call_count;
static volatile u32    s_phone_version;
static DEFINE_SPINLOCK(s_phone_lock);

int bt_phonebook_sync_start(void);

static volatile u8     s_pbap_syncing;
static volatile u8     s_pbap_read_req;
static volatile u8     s_pbap_done_seen;
static volatile u8     s_pbap_read_retry;    /* 1=READ_ALL 一直没数据，已补发过一次 */
static volatile u8     s_pbap_auto;          /* 1=连接后自动发起的同步（失败可自动重试） */
static volatile u8     s_pbap_auto_retry;    /* 自动重试次数 */
static volatile u32    s_pbap_start_ms;
static volatile u32    s_pbap_last_pkt_ms;
static volatile u32    s_pbap_retry_ms;      /* 上次重发 PBAP_CONNECT 的时刻 */
static u16             s_pbap_timer;

static void ph_str_copy(char *dst, int dst_sz, const u8 *src)
{
    int i = 0;
    if (dst == NULL || dst_sz <= 0) return;
    if (src == NULL) {
        dst[0] = 0;
        return;
    }
    while (i < dst_sz - 1 && src[i]) {
        char c = (char)src[i];
        dst[i++] = (c == '\r' || c == '\n' || c == '\t') ? ' ' : c;
    }
    while (i > 0 && dst[i - 1] == ' ') i--;
    dst[i] = 0;
}

static void ph_digits_only(const char *src, char *dst, int dst_sz)
{
    int i = 0;
    if (dst == NULL || dst_sz <= 0) return;
    dst[0] = 0;
    if (src == NULL) return;
    for (; *src && i < dst_sz - 1; src++) {
        if (*src >= '0' && *src <= '9') dst[i++] = *src;
    }
    dst[i] = 0;
}

static int ph_num_same(const char *a, const char *b)
{
    if (a == NULL || b == NULL) return 0;
    if (strcmp(a, b) == 0) return 1;
    char da[BT_PH_NUM_LEN], db[BT_PH_NUM_LEN];
    ph_digits_only(a, da, sizeof(da));
    ph_digits_only(b, db, sizeof(db));
    int la = (int)strlen(da), lb = (int)strlen(db);
    if (la == 0 || lb == 0) return 0;
    if (la == lb) return strcmp(da, db) == 0;
    /* 忽略 +86 / 0 前缀等差异，比较末尾较短号码 */
    if (la > lb && la - lb <= 3) return strcmp(da + la - lb, db) == 0;
    if (lb > la && lb - la <= 3) return strcmp(db + lb - la, da) == 0;
    return 0;
}

static const char *ph_lookup_name_locked(const char *number)
{
    if (number == NULL || number[0] == 0) return NULL;
    for (int i = 0; i < s_pb_count; i++) {
        if (s_pb_entries[i].name[0] && ph_num_same(s_pb_entries[i].number, number)) {
            return s_pb_entries[i].name;
        }
    }
    return NULL;
}

static int ph_add_entry_locked(const char *name, const char *number)
{
    if (number == NULL || number[0] == 0) return 0;
    for (int i = 0; i < s_pb_count; i++) {
        if (ph_num_same(s_pb_entries[i].number, number)) {
            if (s_pb_entries[i].name[0] == 0 && name && name[0]) {
                strncpy(s_pb_entries[i].name, name, sizeof(s_pb_entries[i].name) - 1);
                s_pb_entries[i].name[sizeof(s_pb_entries[i].name) - 1] = 0;
                return 1;
            }
            return 0;
        }
    }
    if (s_pb_count >= BT_PB_MAX) return 0;
    bt_pb_entry_t *e = &s_pb_entries[s_pb_count++];
    memset(e, 0, sizeof(*e));
    if (name && name[0]) {
        strncpy(e->name, name, sizeof(e->name) - 1);
    }
    strncpy(e->number, number, sizeof(e->number) - 1);
    return 1;
}

static void ph_local_call_add(const char *number, u8 dir)
{
    if (number == NULL || number[0] == 0) return;
    spin_lock(&s_phone_lock);
    if (s_local_call_count >= BT_CALL_MAX) {
        s_local_call_count = BT_CALL_MAX - 1;
    }
    if (s_local_call_count > 0) {
        memmove(&s_local_calls[1], &s_local_calls[0],
                (size_t)s_local_call_count * sizeof(s_local_calls[0]));
    }
    bt_call_entry_t *e = &s_local_calls[0];
    memset(e, 0, sizeof(*e));
    const char *n = ph_lookup_name_locked(number);
    if (n) {
        strncpy(e->name, n, sizeof(e->name) - 1);
    }
    strncpy(e->number, number, sizeof(e->number) - 1);
    e->dir = dir;
    s_local_call_count++;
    s_phone_version++;
    spin_unlock(&s_phone_lock);
}

static void ph_pb_call_add(const char *name, const char *number, u8 dir, const char *date)
{
    if (number == NULL || number[0] == 0) return;
    spin_lock(&s_phone_lock);
    if (s_pb_call_count < BT_CALL_MAX) {
        bt_call_entry_t *e = &s_pb_calls[s_pb_call_count++];
        memset(e, 0, sizeof(*e));
        const char *n = (name && name[0]) ? name : ph_lookup_name_locked(number);
        if (n) {
            strncpy(e->name, n, sizeof(e->name) - 1);
        }
        strncpy(e->number, number, sizeof(e->number) - 1);
        if (date && date[0]) {
            strncpy(e->date, date, sizeof(e->date) - 1);
        }
        e->dir = dir;
        s_phone_version++;
    }
    spin_unlock(&s_phone_lock);
}

static void bt_pbap_sync_stop(void)
{
    if (s_pbap_timer) {
        sys_timer_del(s_pbap_timer);
        s_pbap_timer = 0;
    }
    s_pbap_syncing = 0;
    s_pbap_read_req = 0;
}

static void bt_pbap_autosync_timeout(void *p)
{
    (void)p;
    if (get_total_connect_dev() > 0 && !s_pbap_syncing && s_pb_count == 0) {
        s_pbap_auto = 1;
        bt_phonebook_sync_start();
    }
}

/* 自动同步失败（PBAP 没连上 / 没拿到数据）时过 3s 再自动试一次，最多 2 次。
   刚连上时手机侧还在建 HFP/A2DP，第一次 PBAP 连接可能被拒或超时。 */
static void bt_pbap_auto_retry_sched(void)
{
    if (!s_pbap_auto || s_pbap_auto_retry >= 2 || get_total_connect_dev() <= 0) {
        return;
    }
    s_pbap_auto_retry++;
    printf("[PBAP] auto retry %u in 3s\n", (unsigned)s_pbap_auto_retry);
    sys_timeout_add_to_task("app_core", NULL, bt_pbap_autosync_timeout, 3000);
}

static void bt_pbap_timer_cb(void *p)
{
    (void)p;
    u32 now = sys_timer_get_ms();
    if (!s_pbap_syncing) {
        bt_pbap_sync_stop();
        return;
    }
    if (get_total_connect_dev() <= 0) {
        bt_pbap_sync_stop();
        return;
    }
    if (!s_pbap_read_req) {
        if (get_curr_channel_state() & PBAP_CH) {
            user_send_cmd_prepare(USER_CTRL_PBAP_READ_ALL, 0, NULL);
            s_pbap_read_req = 1;
            s_pbap_done_seen = 0;
            s_pbap_read_retry = 0;
            s_pbap_last_pkt_ms = now;
            printf("[PBAP] connected -> READ_ALL\n");
        } else if ((now - s_pbap_start_ms) > 1500 &&
                   (now - s_pbap_retry_ms) >= 2000) {
            /* 每 2s 重发 PBAP_CONNECT 直到 PBAP_CH 建立（最多等 12s） */
            s_pbap_retry_ms = now;
            user_send_cmd_prepare(USER_CTRL_PBAP_CONNECT, 0, NULL);
            printf("[PBAP] retry connect (%ums)\n", (unsigned)(now - s_pbap_start_ms));
        } else if ((now - s_pbap_start_ms) > 12000) {
            printf("[PBAP] connect timeout ch=0x%x\n", get_curr_channel_state());
            bt_pbap_sync_stop();
            bt_pbap_auto_retry_sched();
        }
        return;
    }
    /* READ_ALL 发出后一直没收到任何联系人或结束标志：补发一次 READ_ALL */
    if (!s_pbap_done_seen && !s_pbap_read_retry &&
        (now - s_pbap_last_pkt_ms) > 4000) {
        s_pbap_read_retry = 1;
        s_pbap_last_pkt_ms = now;
        user_send_cmd_prepare(USER_CTRL_PBAP_READ_ALL, 0, NULL);
        printf("[PBAP] no data, resend READ_ALL\n");
    }
    if ((s_pbap_done_seen && (now - s_pbap_last_pkt_ms) > 2500) ||
        (now - s_pbap_start_ms) > 20000) {
        printf("[PBAP] sync done pb=%d calls=%d\n", s_pb_count, s_pb_call_count);
        int got_nothing = (s_pb_count == 0 && s_pb_call_count == 0);
        bt_pbap_sync_stop();
        if (got_nothing) {
            bt_pbap_auto_retry_sched();
        }
    }
}

int bt_phonebook_sync_start(void)
{
    if (get_total_connect_dev() <= 0) return -1;
    spin_lock(&s_phone_lock);
    s_pb_count = 0;
    s_pb_call_count = 0;
    spin_unlock(&s_phone_lock);
    s_phone_version++;
    if (s_pbap_timer) {
        sys_timer_del(s_pbap_timer);
        s_pbap_timer = 0;
    }
    s_pbap_syncing = 1;
    s_pbap_read_req = 0;
    s_pbap_done_seen = 0;
    s_pbap_read_retry = 0;
    s_pbap_start_ms = sys_timer_get_ms();
    s_pbap_last_pkt_ms = s_pbap_start_ms;
    s_pbap_retry_ms = s_pbap_start_ms;
    user_send_cmd_prepare(USER_CTRL_PBAP_CONNECT, 0, NULL);
    s_pbap_timer = sys_timer_add_to_task("app_core",NULL, bt_pbap_timer_cb, 300);
    printf("[PBAP] sync start\n");
    return 0;
}

void bt_phonebook_sync_request(void)
{
    if (get_total_connect_dev() <= 0 || s_pbap_syncing) return;
    s_pbap_auto = 0;
    s_pbap_auto_retry = 0;
    struct bt_event evt = {0};
    evt.event = BT_MUSIC_DEC_EVENT_PBAP_SYNC;
    evt.value = 1;
    bt_event_notify(BT_EVENT_FROM_USER, &evt);
}

int bt_phonebook_is_syncing(void)
{
    return s_pbap_syncing ? 1 : 0;
}

int bt_phonebook_count(void)
{
    return s_pb_count;
}

int bt_phonebook_get(int idx, char *name, int name_sz, char *number, int num_sz)
{
    if (name == NULL || number == NULL) return -1;
    spin_lock(&s_phone_lock);
    if (idx < 0 || idx >= s_pb_count) {
        spin_unlock(&s_phone_lock);
        return -1;
    }
    if (name_sz > 0) {
        strncpy(name, s_pb_entries[idx].name, (size_t)name_sz - 1);
        name[name_sz - 1] = 0;
    }
    if (num_sz > 0) {
        strncpy(number, s_pb_entries[idx].number, (size_t)num_sz - 1);
        number[num_sz - 1] = 0;
    }
    spin_unlock(&s_phone_lock);
    return 0;
}

int bt_phonebook_lookup_name(const char *number, char *name, int name_sz)
{
    if (number == NULL || number[0] == 0 || name == NULL || name_sz <= 0) return -1;
    spin_lock(&s_phone_lock);
    const char *n = ph_lookup_name_locked(number);
    if (n == NULL) {
        spin_unlock(&s_phone_lock);
        return -1;
    }
    strncpy(name, n, (size_t)name_sz - 1);
    name[name_sz - 1] = 0;
    spin_unlock(&s_phone_lock);
    return 0;
}

int bt_calllog_count(void)
{
    return (s_pb_call_count > 0) ? s_pb_call_count : s_local_call_count;
}

int bt_calllog_get(int idx, char *name, int name_sz, char *number, int num_sz,
                   u8 *dir, char *date, int date_sz)
{
    spin_lock(&s_phone_lock);
    int use_pb = (s_pb_call_count > 0);
    int cnt = use_pb ? s_pb_call_count : s_local_call_count;
    if (idx < 0 || idx >= cnt) {
        spin_unlock(&s_phone_lock);
        return -1;
    }
    bt_call_entry_t *e = use_pb ? &s_pb_calls[idx] : &s_local_calls[idx];
    if (name && name_sz > 0) {
        strncpy(name, e->name, (size_t)name_sz - 1);
        name[name_sz - 1] = 0;
    }
    if (number && num_sz > 0) {
        strncpy(number, e->number, (size_t)num_sz - 1);
        number[num_sz - 1] = 0;
    }
    if (dir) *dir = e->dir;
    if (date && date_sz > 0) {
        strncpy(date, e->date, (size_t)date_sz - 1);
        date[date_sz - 1] = 0;
    }
    spin_unlock(&s_phone_lock);
    return 0;
}

void bt_calllog_clear(void)
{
    spin_lock(&s_phone_lock);
    s_pb_call_count = 0;
    s_local_call_count = 0;
    spin_unlock(&s_phone_lock);
    s_phone_version++;
}

u32 bt_phone_version(void)
{
    return s_phone_version;
}

static void bt_calllog_reset(void)
{
    __this->calllog_pending = 0;
    __this->calllog_hungup = 0;
    __this->calllog_answered = 0;
    __this->calllog_dir = 0;
    __this->calllog_num_len = 0;
    __this->calllog_num[0] = 0;
}

static void bt_calllog_commit(void)
{
    if (!__this->calllog_pending) return;
    if (__this->calllog_num_len > 0) {
        u8 dir = __this->calllog_dir;
        if (dir == 0 && !__this->calllog_answered) dir = 2;   /* 来电未接 */
        ph_local_call_add(__this->calllog_num, dir);
    }
    bt_calllog_reset();
}

static void bt_calllog_begin(u8 dir, u8 answered)
{
    if (__this->calllog_pending) {
        if (__this->calllog_num_len > 0) bt_calllog_commit();
        else bt_calllog_reset();
    }
    __this->calllog_pending = 1;
    __this->calllog_hungup = 0;
    __this->calllog_answered = answered;
    __this->calllog_dir = dir;
    __this->calllog_num_len = 0;
    __this->calllog_num[0] = 0;
}

static void bt_calllog_set_number(const char *num)
{
    if (num == NULL) return;
    int len = (int)strlen(num);
    if (len >= BT_PH_NUM_LEN) len = BT_PH_NUM_LEN - 1;
    memcpy(__this->calllog_num, num, (size_t)len);
    __this->calllog_num[len] = 0;
    __this->calllog_num_len = (u8)len;
}

int bt_phone_dial(const char *number)
{
    if (number == NULL) return -2;
    /* 电话簿号码可能带空格/横线/括号（+86 138-xxxx），只保留可拨字符 */
    char dial[BT_PH_NUM_LEN];
    int len = 0;
    for (const char *p = number; p && *p && len < (int)sizeof(dial) - 1; p++) {
        char c = *p;
        if ((c >= '0' && c <= '9') || c == '+' || c == '*' || c == '#') {
            dial[len++] = c;
        }
    }
    dial[len] = 0;
    if (len < 3) return -2;
    if (get_total_connect_dev() <= 0) return -1;
    if (get_call_status() != BT_CALL_HANGUP) return -4;
    bt_calllog_begin(1, 1);
    bt_calllog_set_number(dial);
    /* 预填当前拨出号码：通话页在手机回连号码之前直接显示正确号码，而不是“未知号码” */
    {
        int nlen = len;
        if (nlen > (int)sizeof(__this->income_phone_num) - 1)
            nlen = (int)sizeof(__this->income_phone_num) - 1;
        memcpy(__this->income_phone_num, dial, (size_t)nlen);
        __this->income_phone_num[nlen] = 0;
        __this->income_phone_len = (u8)nlen;
        __this->phone_num_flag = 0;
    }
    u32 ret = user_send_cmd_prepare(USER_CTRL_DIAL_NUMBER, (u16)len, (u8 *)dial);
    printf("[BT_PHONE] dial %s len=%d ret=%u\n", dial, len, (unsigned)ret);
    if (ret) {
        bt_calllog_reset();
        return -3;
    }
    return 0;
}

int bt_call_active(void)
{
    u8 st = get_call_status();
    if (__this->call_flag || __this->phone_ring_flag) return 1;
    return (st == BT_CALL_INCOMING || st == BT_CALL_OUTGOING ||
            st == BT_CALL_ACTIVE || st == BT_CALL_ALERT) ? 1 : 0;
}

int bt_call_get_volume(void)
{
    return __this->call_volume;
}

void bt_call_set_volume(int volume)
{
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    __this->call_volume = (u8)volume;
    if (__this->call_flag && __this->dec_server) {
        union audio_req req = {0};
        req.dec.cmd = AUDIO_DEC_SET_VOLUME;
        req.dec.volume = (u8)volume;
        server_request(__this->dec_server, AUDIO_REQ_DEC, &req);
    }
    if (get_total_connect_dev() > 0) {
        u8 v15 = (u8)((u16)volume * 15 / 100);
        user_send_cmd_prepare(USER_CTRL_HFP_CALL_SET_VOLUME, 1, &v15);
    }
}

/* UI 调音量：本地 A2DP 解码器立即生效，同时同步给手机（AVRCP absolute volume） */
#define BT_MUSIC_VOL_MAX 80   /* 最大音量下调到 80%：满音量会破音 */

void bt_music_set_volume(int volume)
{
    if (volume < 0) {
        volume = 0;
    }
    if (volume > BT_MUSIC_VOL_MAX) {
        volume = BT_MUSIC_VOL_MAX;
    }

    __this->media_volume = (u8)volume;
    set_app_music_volume(volume, BT_MUSIC_MODE);

    if (__this->dec_server) {
        union audio_req req = {0};
        req.dec.cmd    = AUDIO_DEC_SET_VOLUME;
        req.dec.volume = volume;
        server_request(__this->dec_server, AUDIO_REQ_DEC, &req);
    }

    user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_SEND_VOL, 0, NULL);
}

#define SBC_FILTER_TIME_MS			2000	//后台音频过滤时间ms
#define SBC_ZERO_TIME_MS			500		//静音多长时间认为已经退出
#define NO_SBC_TIME_MS				100		//无音频时间ms

__attribute__((weak)) void del_bt_emitter_fix_timer()
{
    ;
}

/*开关可发现可连接的函数接口*/
static void bt_wait_phone_connect_control(u8 enable)
{
    if (!__this->enable && enable) {
        return;
    }

    if (enable) {
        log_info("is_1t2_connection:%d \t total_conn_dev:%d", is_1t2_connection(), get_total_connect_dev());
        if (is_1t2_connection()) {
            /*达到最大连接数，可发现(0)可连接(0)*/
            user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_DISABLE, 0, NULL);
            user_send_cmd_prepare(USER_CTRL_WRITE_CONN_DISABLE, 0, NULL);
        } else {
            if (get_total_connect_dev() == 1) {
                /*支持连接2台，只连接一台的情况下，可发现(0)可连接(1)*/
                user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_DISABLE, 0, NULL);
                user_send_cmd_prepare(USER_CTRL_WRITE_CONN_ENABLE, 0, NULL);
            } else {
                /*可发现(1)可连接(1)*/
                user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_ENABLE, 0, NULL);
                user_send_cmd_prepare(USER_CTRL_WRITE_CONN_ENABLE, 0, NULL);
            }
        }
    } else {
        user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_DISABLE, 0, NULL);
        user_send_cmd_prepare(USER_CTRL_WRITE_CONN_DISABLE, 0, NULL);
    }
}

static void bt_init_ok_search_index(void)
{
    if (!__this->auto_connection_counter && get_current_poweron_memory_search_index(__this->auto_connection_addr)) {
        log_info("bt_wait_connect_and_phone_connect_switch");
        clear_current_poweron_memory_search_index(1);
#if (TCFG_BD_NUM == 2)
        clear_current_poweron_memory_search_index(1);
#endif
        __this->auto_connection_counter = POWERON_AUTO_CONN_TIME * 1000; //8000ms
    }
}

static int bt_wait_connect_and_phone_connect_switch(void *p)
{
    int ret = 0;
    int timeout = 0;

    log_info("connect_switch: %d, %d", (int)p, __this->auto_connection_counter);

    if (!__this->enable) {
        return 0;
    }

    __this->auto_connection_timer = 0;

    if (__this->auto_connection_counter <= 0) {
        __this->auto_connection_counter = 0;
        user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);

        if (!__this->auto_connection_no_rearm && get_current_poweron_memory_search_index(NULL)) {
            bt_init_ok_search_index();
            return bt_wait_connect_and_phone_connect_switch(0);
        } else {
            __this->auto_connection_no_rearm = 0;
            bt_wait_phone_connect_control(1);
            return 0;
        }
    }
    /* log_info(">>>phone_connect_switch=%d",__this->auto_connection_counter ); */
    if (!p) {
        if (__this->auto_connection_counter) {
            timeout = 4000;
            bt_wait_phone_connect_control(0);
            switch_rf_coexistence_config_table(7);
            user_send_cmd_prepare(USER_CTRL_START_CONNEC_VIA_ADDR, 6, __this->auto_connection_addr);
            ret = 1;
        }
    } else {
        timeout = 2000;
        user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
        bt_wait_phone_connect_control(1);
        switch_rf_coexistence_config_table(0);
    }

    if (__this->auto_connection_counter) {
        __this->auto_connection_counter -= timeout;
        log_info("do=%d", __this->auto_connection_counter);
    }

    __this->auto_connection_timer = sys_timeout_add_to_task("app_core",(void *)(!(int)p),
                                    (void (*)(void *))bt_wait_connect_and_phone_connect_switch, timeout);

    return ret;
}

#define SYS_BT_EVENT_TYPE_DECODE_STATUS (('D' << 24) | ('E' << 16) | ('C' << 8) | '\0')

static void bt_set_music_device_volume(int volume)
{
    struct bt_event evt = {0};
    if (volume == 0xff) {
        return;
    }
    volume = volume * 100 / 127;
    if (volume > BT_MUSIC_VOL_MAX) {
        volume = BT_MUSIC_VOL_MAX;
    }
    log_info("bt music set volume : %d", volume);
    __this->media_volume = volume;
    set_app_music_volume(volume, BT_MUSIC_MODE);
    evt.event = BT_MUSIC_DEC_EVENT_VOL_SET;
    evt.value = volume;
    bt_event_notify(BT_EVENT_FROM_USER, &evt);
}

void bt_music_set_mute_status(u8 mute)
{
    struct bt_event evt = {0};
    evt.event = BT_MUSIC_DEC_EVENT_MUTE_SET;
    evt.value = mute;
    bt_event_notify(BT_EVENT_FROM_USER, &evt);
}

int check_a2dp_media_if_mute(void)
{
    return __this->mute;
}

/*----------------------------------------------------------------------------*/
/**@brief    蓝牙电话本获取回调函数
   @param
   @return
   @note
*/
/*----------------------------------------------------------------------------*/
void phonebook_packet_handler(u8 type, const u8 *name, const u8 *number, const u8 *date)
{
    if (type == 0xff) {
        s_pbap_done_seen = 1;
        s_pbap_last_pkt_ms = sys_timer_get_ms();
        printf("[PBAP] transfer end pb=%d calls=%d\n", s_pb_count, s_pb_call_count);
        return;
    }

    char nbuf[BT_PH_NAME_LEN] = {0};
    char numbuf[BT_PH_NUM_LEN] = {0};
    char dbuf[BT_PH_DATE_LEN] = {0};
    if (name) {
        int nl = 0;
        while (nl < 256 && name[nl]) nl++;
        bt_text_to_utf8(nbuf, sizeof(nbuf), name, nl);
        /* 去掉控制字符，避免名称里混入换行/制表符 */
        for (int i = 0; nbuf[i]; i++) {
            if (nbuf[i] == '\r' || nbuf[i] == '\n' || nbuf[i] == '\t') nbuf[i] = ' ';
        }
    }
    ph_str_copy(numbuf, sizeof(numbuf), number);
    ph_str_copy(dbuf, sizeof(dbuf), date);
    if (numbuf[0] == 0) return;

    s_pbap_last_pkt_ms = sys_timer_get_ms();
    switch (type) {
    case 0:     /* phonebook */
        spin_lock(&s_phone_lock);
        if (ph_add_entry_locked(nbuf, numbuf)) s_phone_version++;
        spin_unlock(&s_phone_lock);
        break;
    case 1:     /* och 呼出 */
        ph_pb_call_add(nbuf, numbuf, 1, dbuf);
        break;
    case 2:     /* ich 来电 */
        ph_pb_call_add(nbuf, numbuf, 0, dbuf);
        break;
    case 3:     /* mch 未接 */
        ph_pb_call_add(nbuf, numbuf, 2, dbuf);
        break;
    default:
        break;
    }
    printf("[PBAP] type=%u name=%s num=%s date=%s\n", type, nbuf, numbuf, dbuf);
}

static u8 music_info_poll_cnt;

/* 音频通道选择：只有用户在播放界面选了“蓝牙”，才允许打开 A2DP 解码占用 DAC；
   否则手机连接后自动推流时只丢包并回 AVRCP 暂停，不抢 SD/其它音源。 */
static volatile u8 bt_music_channel_on;
static u8 bt_a2dp_streaming;            /* 1=A2DP 正在推流（MEDIA_START~MEDIA_STOP） */

static void a2dp_audio_codec_open(void);
static void a2dp_drop_frame(void *p);

u8 bt_music_channel_enabled(void)
{
    return bt_music_channel_on ? 1 : 0;
}

/* 真正的通道切换动作（打开/关闭 A2DP 解码、AVRCP PAUSE）必须在 app_core
   事件任务上下文执行：earphone_a2dp_audio_codec_open() 里的
   server_register_event_handler() 会把 audio_server 事件绑到调用者任务上，
   从 LVGL 线程调用会把事件发给 lvgl_demo 导致 wait_send_event 死等/队列卡死。 */
static void bt_music_channel_apply(u8 on)
{
    if (on != bt_music_channel_on) {
        return;     /* 已有更新的通道选择 */
    }
    if (!on) {
        if (__this->dec_server) {
            __this->dec_server = NULL;
            earphone_a2dp_audio_codec_close();
            __this->media_play_flag = 0;
        }
        if (bt_a2dp_streaming && !__this->a2dp_drop_frame_timer) {
            __this->a2dp_drop_frame_timer = sys_timer_add_to_task("app_core",NULL, a2dp_drop_frame, 100);
        }
        if (get_total_connect_dev() > 0) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PAUSE, 0, NULL);
        }
    } else {
        if (bt_a2dp_streaming) {
            if (__this->a2dp_drop_frame_timer) {
                sys_timeout_del(__this->a2dp_drop_frame_timer);
                __this->a2dp_drop_frame_timer = 0;
            }
            a2dp_audio_codec_open();
        }
        /* 切到蓝牙通道时补发一次 PLAY，覆盖之前未选蓝牙时自动回的 PAUSE，
           避免手机刚被暂停/仍在暂停导致切过来没声音（概率性暂停） */
        if (get_total_connect_dev() > 0 && get_call_status() == BT_CALL_HANGUP &&
            !__this->phone_ring_flag && !__this->call_flag) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PLAY, 0, NULL);
            printf("[BT_MUSIC] channel on -> PLAY\n");
        }
    }
}

void bt_music_set_channel(u8 on)
{
    on = on ? 1 : 0;
    if (bt_music_channel_on == on) {
        return;
    }
    bt_music_channel_on = on;
    printf("[BT_MUSIC] audio channel %s\n", on ? "BT" : "off");

    struct bt_event evt = {0};
    evt.event = BT_MUSIC_DEC_EVENT_CHANNEL_SET;
    evt.value = on;
    bt_event_notify(BT_EVENT_FROM_USER, &evt);
}

static void music_player_time_deal(void *priv)
{
    u16 ch = get_curr_channel_state();

    if (get_total_connect_dev() == 0) {
        return;
    }
    /* 不再只认 BT_STATUS_PLAYING_MUSIC：有些手机/场景状态位停在 CONNECTING，
       但 A2DP/AVCTP 通道已建立，元数据仍应同步。 */
    if (!(ch & (A2DP_CH | AVCTP_CH))) {
        return;
    }
    /* 播放进度也按固定 800ms 拉取，不依赖 BT_STATUS_PLAYING_MUSIC：
       状态位偶发滞后时若停止拉取，UI 只能本地外推，进度会漂到曲尾再跳回。 */
    user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_GET_PLAY_TIME, 0, NULL);
    /* 有些手机切歌后不发 TRACK_CHANGED 通知，或第一次通知丢失：
       每隔一次轮询（1.6s）主动拉一遍歌名/歌手/总时长，保证 UI 及时跟上。 */
    if ((++music_info_poll_cnt & 1) == 0) {
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_GET_MUSIC_INFO, 0, NULL);
    }
}

static void bt_music_player_time_timer_deal(u8 en)
{
    if (en) {
        if (__this->get_music_player_timer == 0) {
            __this->get_music_player_timer = sys_timer_add_to_task("app_core",NULL, music_player_time_deal, 800);
        }
    } else {
        if (__this->get_music_player_timer) {
            sys_timer_del(__this->get_music_player_timer);
            __this->get_music_player_timer = 0;
        }
    }
}

static int phone_get_device_vol(void)
{
    log_info("bt music get volume");
    return get_app_music_volume() * 127 / 100;
}

static void phone_sync_vol(u8 volume)
{
    volume = (u16)volume * 15 / 100;
    user_send_cmd_prepare(USER_CTRL_HFP_CALL_SET_VOLUME, 1, &volume);
}

static void bt_read_remote_name(u8 status, u8 *addr, u8 *name)
{
    if (status) {
        log_error("remote_name fail ");
    } else {
        log_info("remote_name : %s ", name);
        if (name) {
            int nlen = 0;
            while (nlen < (int)sizeof(bt_remote_name) - 1 && name[nlen]) nlen++;
            bt_text_to_utf8(bt_remote_name, sizeof(bt_remote_name), name, nlen);
        }
    }
    if (addr) {
        memcpy(bt_last_remote_addr, addr, 6);
        bt_last_remote_addr_ok = 1;
    }

    put_buf(addr, 6);

#if TCFG_USER_EMITTER_ENABLE
    emitter_search_noname(status, addr, (char *)name);
#endif
}

static int bt_get_battery_value()
{
    //取消默认蓝牙定时发送电量给手机，需要更新电量给手机使用USER_CTRL_HFP_CMD_UPDATE_BATTARY命令
    /*电量协议的是0-9个等级，请比例换算*/
    return get_app_music_battery_power() * 9 / 100;
}

static void bt_dut_api(u8 value)
{
    log_info("bt in dut");
    bredr_close_all_scan();
#if TCFG_USER_BLE_ENABLE && TRANS_DATA_EN
    bt_ble_adv_enable(0);
#endif
}

static void user_get_bt_music_info(u8 type, u32 time, u8 *info, u16 len)
{
    static u8 deal_type = 0;
    char buf[65] = {0};

    if (type != 0 && info == NULL) {
        return;
    }

    switch (type) {
    case 0:
        /* AVRCP 规范里 0xFFFFFFFF 表示位置未知，部分手机暂停/切歌瞬间会回这个值；
           直接赋值会让进度条跳满再恢复，这里忽略异常值 */
        if (time != 0xFFFFFFFFu && time <= 24u * 3600u * 1000u) {
            bt_music_pos_ms = time;
        }
        break;
    case 1: {
        char nb[64];
        nb[0] = 0;
        if (len > 0) {
            bt_text_to_utf8(nb, sizeof(nb), info, (len > 256) ? 256 : len);
        }
        if (strcmp(nb, bt_music_title) != 0) {
            if (bt_music_title[0] && nb[0]) {
                bt_music_pos_ms = 0;    /* 换歌：清掉上一首的位置，等新位置上报 */
            }
            strcpy(bt_music_title, nb);
            log_debug("bt music title : %s", nb);
        }
        deal_type |= BIT(type);
        break;
    }
    case 2: {
        char nb[64];
        nb[0] = 0;
        if (len > 0) {
            bt_text_to_utf8(nb, sizeof(nb), info, (len > 256) ? 256 : len);
        }
        if (strcmp(nb, bt_music_artist) != 0) {
            strcpy(bt_music_artist, nb);
            log_debug("bt music artist : %s", nb);
        }
        deal_type |= BIT(type);
        break;
    }
    case 3: {
        char nb[64];
        nb[0] = 0;
        if (len > 0) {
            bt_text_to_utf8(nb, sizeof(nb), info, (len > 256) ? 256 : len);
        }
        if (strcmp(nb, bt_music_album) != 0) {
            strcpy(bt_music_album, nb);
            log_debug("bt music album : %s", nb);
        }
        deal_type |= BIT(type);
        break;
    }
    case 4:
        if (len > 0) {
            memcpy(buf, info, 1);
            log_debug("bt music num : %d", atoi(buf));
        }
        deal_type |= BIT(type);
        break;
    case 5:
        if (len > 0) {
            memcpy(buf, info, 1);
            log_debug("bt music total num : %d", atoi(buf));
        }
        deal_type |= BIT(type);
        break;
    case 6:
        if (len > 0) {
            memcpy(buf, info, len >= sizeof(buf) ? sizeof(buf) - 1 : len);
            log_debug("bt music genre : %s", buf);
        }
        deal_type |= BIT(type);
        break;
    case 7: {
        u32 total = 0;

        if (len == 4 && (info[0] < '0' || info[0] > '9' ||
                         info[1] < '0' || info[1] > '9' ||
                         info[2] < '0' || info[2] > '9' ||
                         info[3] < '0' || info[3] > '9')) {
            /* AVRCP PlayingTime 属性为 4 字节大端毫秒数 */
            total = ((u32)info[0] << 24) | ((u32)info[1] << 16) |
                    ((u32)info[2] << 8) | (u32)info[3];
        } else {
            char tbuf[16] = {0};
            if (len > 8) {
                len = 8;
            }
            memcpy(tbuf, info, len);
            total = (u32)atoi(tbuf);
        }
        if (total != 0xFFFFFFFFu && total <= 24u * 3600u * 1000u) {
            if (total != bt_music_total_ms) {
                log_debug("bt music total time : %u ms", total);
            }
            bt_music_total_ms = total;
        }
        deal_type |= BIT(type);
        deal_type = 0;
        break;
    }
    default:
        break;
    }
}

static void bredr_handle_register(void)
{
#if USER_SUPPORT_PROFILE_SPP
    extern void user_spp_data_handler(u8 packet_type, u16 ch, u8 * packet, u16 size);
    spp_data_deal_handle_register(user_spp_data_handler);
#if APP_ONLINE_DEBUG
    extern void online_spp_init(void);
    online_spp_init();
#endif
#endif

#if BT_SUPPORT_MUSIC_VOL_SYNC
    ///蓝牙音乐和通话音量同步
    music_vol_change_handle_register(bt_set_music_device_volume, phone_get_device_vol);
#endif
#if BT_SUPPORT_DISPLAY_BAT
    ///电量显示获取电量的接口
    get_battery_value_register(bt_get_battery_value);   /*电量显示获取电量的接口*/
#endif
    ///被测试盒链接上进入快速测试回调
    /* bt_fast_test_handle_register(bt_fast_test_api); */

    ///样机进入dut被测试仪器链接上回调
    bt_dut_test_handle_register(bt_dut_api);

    ///获取远端设备蓝牙名字回调
    read_remote_name_handle_register(bt_read_remote_name);

    ////获取歌曲信息回调
    bt_music_info_handle_register(user_get_bt_music_info);

#if TCFG_USER_EMITTER_ENABLE
    ////发射器设置回调等
    inquiry_result_handle_register(emitter_search_result);
#endif
}

static void bt_function_select_init(void)
{
    /* 原厂 demo 会在这里初始化 A2DP/HFP 音量；本工程漏了，
       media_volume 静态初始化为 0，手机不推 absolute volume 时
       earphone_a2dp_audio_codec_open(..., 0) 直接把 A2DP 打开成静音。 */
    __this->media_volume = 60;
    __this->call_volume  = 60;

    /* __set_a2dp_auto_play_flag(1); */
    __set_user_ctrl_conn_num(TCFG_BD_NUM);
    __set_support_msbc_flag(1);
#if TCFG_BT_SUPPORT_AAC
    __set_support_aac_flag(1);
#endif
#if BT_SUPPORT_DISPLAY_BAT
    __bt_set_update_battery_time(60);
#else
    __bt_set_update_battery_time(0);
#endif
    __set_page_timeout_value(8000); /*回连搜索时间长度设置,可使用该函数注册使用，ms单位,u16*/
    __set_super_timeout_value(8000); /*回连时超时参数设置。ms单位。做主机有效*/

#if (TCFG_BD_NUM == 2)
    ////设置开机回链的设备个数
    __set_auto_conn_device_num(2);
#endif

    __set_simple_pair_flag(1); //是否打开简易配对功能，打开后不需要输入pincode
    ////设置蓝牙加密的level
    //io_capabilities ; /*0: Display only 1: Display YesNo 2: KeyboardOnly 3: NoInputNoOutput*/
    //authentication_requirements: 0:not protect  1 :protect
    __set_simple_pair_param(3, 0, 2);

    /* __set_disable_hfp_ag_flag(1); */

#if (USER_SUPPORT_PROFILE_PBAP==1)
    ////设置蓝牙设备类型（车机/电话本共享权限）
    __change_hci_class_type(BD_CLASS_CAR_AUDIO);
    /* 通话记录每次最多读取的条数 */
    set_pbap_phone_history_call_num(20);
#endif

#if (TCFG_BT_SNIFF_ENABLE == 0)
    void lmp_set_sniff_disable(void);
    lmp_set_sniff_disable();
#endif

#if TCFG_USER_BLE_ENABLE
    u8 tmp_ble_addr[6];
    extern const u8 *bt_get_mac_addr(void);
    extern void lib_make_ble_address(u8 * ble_address, u8 * edr_address);
    extern int le_controller_set_mac(void *addr);
#if (TCFG_BLE_DEMO_SELECT == DEF_BLE_DEMO_ADV)
    memcpy(tmp_ble_addr, (u8 *)bt_get_mac_addr(), 6);
#else
    lib_make_ble_address(tmp_ble_addr, (u8 *)bt_get_mac_addr());
#endif //
    le_controller_set_mac((void *)tmp_ble_addr);
    log_info("\n-----edr + ble 's address-----");
    put_buf((void *)bt_get_mac_addr(), 6);
    put_buf((void *)tmp_ble_addr, 6);
#if BT_NET_CENTRAL_EN || TRANS_MULTI_BLE_MASTER_NUMS
    extern void ble_client_config_init(void);
    ble_client_config_init();
#endif
#endif
}

/*配置通话时前面丢掉的数据包包数*/
#define ESCO_DUMP_PACKET_ADJUST		1	/*配置使能*/
#define ESCO_DUMP_PACKET_DEFAULT	0
#define ESCO_DUMP_PACKET_CALL		120 /*0~0xFF*/

static u8 esco_dump_packet = ESCO_DUMP_PACKET_CALL;

#if ESCO_DUMP_PACKET_ADJUST
u8 get_esco_packet_dump(void)
{
    //log_info("esco_dump_packet:%d", esco_dump_packet);
    return esco_dump_packet;
}
#endif


#define  SNIFF_CNT_TIME               5/////<空闲5S之后进入sniff模式

#define SNIFF_MAX_INTERVALSLOT        800
#define SNIFF_MIN_INTERVALSLOT        100
#define SNIFF_ATTEMPT_SLOT            4
#define SNIFF_TIMEOUT_SLOT            1

static int exit_sniff_timer = 0;

static void bt_check_exit_sniff(void)
{
    sys_timeout_del(exit_sniff_timer);
    exit_sniff_timer = 0;
    user_send_cmd_prepare(USER_CTRL_ALL_SNIFF_EXIT, 0, NULL);
}

static void bt_check_enter_sniff(void *priv)
{
    struct sniff_ctrl_config_t sniff_ctrl_config;
    u8 addr[12];
    u8 conn_cnt = 0;
    u8 i = 0;
    /*putchar('H');*/
    conn_cnt = bt_api_enter_sniff_status_check(SNIFF_CNT_TIME, addr);

    ASSERT(conn_cnt <= 2);

    for (i = 0; i < conn_cnt; i++) {
        log_info("-----USER SEND SNIFF IN %d %d", i, conn_cnt);
        sniff_ctrl_config.sniff_max_interval = SNIFF_MAX_INTERVALSLOT;
        sniff_ctrl_config.sniff_mix_interval = SNIFF_MIN_INTERVALSLOT;
        sniff_ctrl_config.sniff_attemp = SNIFF_ATTEMPT_SLOT;
        sniff_ctrl_config.sniff_timeout  = SNIFF_TIMEOUT_SLOT;
        memcpy(sniff_ctrl_config.sniff_addr, addr + i * 6, 6);
        user_send_cmd_prepare(USER_CTRL_SNIFF_IN, sizeof(struct sniff_ctrl_config_t), (u8 *)&sniff_ctrl_config);
    }
}

static void sys_auto_sniff_controle(u8 enable, u8 *addr)
{
#if (TCFG_BT_SNIFF_ENABLE == 0)
    return;
#endif

    if (addr) {
        if (bt_api_conn_mode_check(enable, addr) == 0) {
            log_info("sniff ctr not change");
            return;
        }
    }

    if (enable) {
        if (get_total_connect_dev() == 0) {
            return;
        }

        if (addr) {
            log_info("sniff cmd timer init");
            user_cmd_timer_init();
        }

        if (__this->sniff_timer == 0) {
            log_info("check_sniff_enable");
            __this->sniff_timer = sys_timer_add_to_task("app_core",NULL, bt_check_enter_sniff, 1000);
        }
    } else {
        if (get_total_connect_dev() > 0) {
            return;
        }

        if (addr) {
            log_info("sniff cmd timer remove");
            remove_user_cmd_timer();
        }

        if (__this->sniff_timer) {
            log_info("check_sniff_disable");
            sys_timeout_del(__this->sniff_timer);
            __this->sniff_timer = 0;

            if (exit_sniff_timer == 0) {
                /* exit_sniff_timer = sys_timer_add_to_task("app_core",NULL, bt_check_exit_sniff, 5000); */
            }
        }
    }
}

static const u32 num0_9[] = {
    (u32)TONE_NUM_0,
    (u32)TONE_NUM_1,
    (u32)TONE_NUM_2,
    (u32)TONE_NUM_3,
    (u32)TONE_NUM_4,
    (u32)TONE_NUM_5,
    (u32)TONE_NUM_6,
    (u32)TONE_NUM_7,
    (u32)TONE_NUM_8,
    (u32)TONE_NUM_9,
} ;

#if 0
static u8 check_phone_income_idle(void)
{
    if (__this->phone_ring_flag) {
        return 0;
    }
    return 1;
}

REGISTER_LP_TARGET(phone_incom_lp_target) = {
    .name       = "phone_check",
    .is_idle    = check_phone_income_idle,
};
#endif

static void number_to_play_list(char *num, u32 *lst)
{
    u8 i = 0;

    if (num) {
        for (; i < strlen(num); i++) {
            lst[i] = num0_9[num[i] - '0'] ;
        }
    }
    lst[i++] = (u32)TONE_REPEAT_BEGIN(-1);
    lst[i++] = (u32)TONE_RING;
    lst[i++] = (u32)TONE_REPEAT_END();
    lst[i++] = (u32)NULL;
}

static void phone_num_play_timer(void *priv)
{
    if (get_call_status() == BT_CALL_HANGUP) {
        log_info("hangup,--phone num play return");
        return;
    }

    if (__this->phone_num_flag) {
        u32 *len_lst = malloc(4 * 34);
        number_to_play_list((char *)(__this->income_phone_num), len_lst);
        /* tone_file_list_play((const char **)len_lst); */
    } else {
        /*电话号码还没有获取到，定时查询*/
        __this->phone_timer_id = sys_timeout_add_to_task("app_core",NULL, phone_num_play_timer, 200);
    }
}

static void phone_num_play_start(void)
{
    /* check if support inband ringtone */
    if (!__this->inband_ringtone) {
        __this->phone_num_flag = 0;
        __this->phone_timer_id = sys_timeout_add_to_task("app_core",NULL, phone_num_play_timer, 500);
    }
}

#if !CONFIG_STORY_UI_LVGL_DEMO
static void phone_ring_play_timer(void *priv)
{
    struct intent it = {0};
    it.name = "app_music";
    /* it.action = ACTION_MUSIC_PLAY_FILE; */
    /* it.data = CONFIG_VOICE_PROMPT_FILE_PATH"ring.mp3"; */
    it.action = ACTION_MUSIC_PLAY_VOICE_PROMPT;
    it.data = "ring.mp3";
    start_app(&it);
    //通话铃声逻辑暂未处理
    __this->phone_timer_id = sys_timeout_add_to_task("app_core",NULL, phone_ring_play_timer, 1000);
}

static void phone_ring_play_start(void)
{
    if (get_call_status() == BT_CALL_HANGUP) {
        log_info("hangup,--phone ring play return");
        return;
    }
    /* check if support inband ringtone */
    if (!__this->inband_ringtone) {
        __this->phone_timer_id = sys_timeout_add_to_task("app_core",NULL, phone_ring_play_timer, 1000);
    }
}
#endif /* !CONFIG_STORY_UI_LVGL_DEMO */

static void sync_call_volume_timer(void *p)
{
    /* 通话音量独立于音乐音量：同步手机当前通话音量而不是音乐音量 */
    u8 call_volume = (u8)((u16)__this->call_volume * 15 / 100);
    user_send_cmd_prepare(USER_CTRL_HFP_CALL_SET_VOLUME, 1, &call_volume);
}

static void a2dp_drop_frame(void *p)
{
    int len;
    u8 *frame;
    int num = a2dp_media_get_packet_num();
    if (num > 1) {
        for (int i = 0; i < (num - 1); i++) {
            len = a2dp_media_get_packet(&frame);
            if (len <= 0) {
                break;
            }
            /* log_info("a2dp_drop_frame: %d", len); */
            a2dp_media_free_packet(frame);
        }
    }
}

/* 用 app_music 的全局音量（设置页 / 音量浮层 / syscfg 恢复值）作为 A2DP 打开音量 */
static u8 bt_music_app_volume(void)
{
    int v = get_app_music_volume();
    if (v < 0 || v > 100) {
        return __this->media_volume ? __this->media_volume : 60;
    }
    return (u8)v;
}

static void a2dp_audio_codec_open(void)
{
    if (!bt_music_channel_on) {
        /* 未选择蓝牙音源：不打开 A2DP 解码（不占 audio_server/DAC），继续丢包 */
        if (!__this->a2dp_drop_frame_timer) {
            __this->a2dp_drop_frame_timer = sys_timer_add_to_task("app_core",NULL, a2dp_drop_frame, 100);
        }
        return;
    }
    if (__this->a2dp_drop_frame_timer) {
        sys_timeout_del(__this->a2dp_drop_frame_timer);
        __this->a2dp_drop_frame_timer = 0;
    }
    if (!__this->dec_server) {
        __this->media_volume = bt_music_app_volume();
        __this->dec_server = earphone_a2dp_audio_codec_open(__this->media_type, __this->media_volume);//A2DP_CODEC_SBC);
        if (__this->dec_server) {
            __this->media_play_flag = 1;
        }
    }
}

int get_a2dp_drop_frame_timer(void)
{
    return __this->a2dp_drop_frame_timer;
}

/* 供 LVGL 通话 UI 查询：来电号码 / 手机是否走带内铃声（带内则本地不再叠加响铃） */
const char *bt_music_get_income_phone_num(void)
{
    return (const char *)__this->income_phone_num;
}

u8 bt_music_is_inband_ringtone(void)
{
    return __this->inband_ringtone ? 1 : 0;
}

void bt_ble_module_init(void)
{
    bt_function_select_init();
    bredr_handle_register();
    btstack_init();

#if RCSP_MODE
    BT_STATE_INIT();
#endif
}

static void bt_enable_retry(void *p);
static void bt_connection_enable_internal(u8 wake_restore);

void bt_connection_enable(void)
{
    bt_connection_enable_internal(0);
}

/* 息屏唤醒恢复蓝牙：跳过开机 18s 自动回连（4s page 关扫描 / 2s 开扫描循环），
   直接进入可发现 + 可连接，让手机侧立刻回连（或用户点一下就连上）。 */
void bt_connection_wake_restore(void)
{
    bt_connection_enable_internal(1);
}

static void bt_connection_enable_internal(u8 wake_restore)
{
    if (__this->enable) {
        return;
    }
    if (__this->power_off_busy) {
        /* bt_power_off 还在 os_time_dly(50) 里等 POWER_OFF 生效：此时 init_bredr 会被
           随后的 close_bredr 抵消（息屏后很快唤醒时会发生）。延后重试，等关闭流程结束。 */
        if (__this->enable_retry_timer) {
            sys_timeout_del(__this->enable_retry_timer);
        }
        __this->enable_retry_wake = wake_restore ? 1 : 0;
        __this->enable_retry_timer = sys_timeout_add_to_task("app_core",NULL, bt_enable_retry, 100);
        return;
    }
    if (__this->enable_retry_timer) {
        sys_timeout_del(__this->enable_retry_timer);
        __this->enable_retry_timer = 0;
    }
    __this->enable_retry_wake = 0;
    if (__this->poweroff_timer_id) {
        sys_timeout_del(__this->poweroff_timer_id);
        __this->poweroff_timer_id = 0;
    }
#ifdef CONFIG_LOW_POWER_ENABLE
    low_power_hw_unsleep_lock();
    btctrler_task_init_bredr();
#if (TCFG_BT_SNIFF_ENABLE == 0)
    {
        void lmp_set_sniff_disable(void);
        lmp_set_sniff_disable();    /* 重新 init_bredr 后再禁用 sniff，防手机侧请求 sniff */
    }
#endif
    low_power_hw_unsleep_unlock();
#endif
    __this->enable = 1;
    __this->auto_connection_counter = 0;
    __this->auto_connection_no_rearm = 0;
    get_remote_device_info_from_vm();

    if (wake_restore) {
        if (__this->auto_connection_timer) {
            sys_timeout_del(__this->auto_connection_timer);
            __this->auto_connection_timer = 0;
        }
        user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
        switch_rf_coexistence_config_table(0);

        /* 息屏唤醒回连：先主动 page 已配对手机（之前只开 scan 等手机自己连，
           很多手机不会主动连回来，表现为唤醒后蓝牙一直断开）；page 不成功再
           开可发现+可连接等手机连。
           注意：一次 page 只有 4s，手机偶发不在 page scan（锁屏/忙碌/时序）
           就会错过后直接变被动等待，iPhone 等手机不会主动连回来。这里按
           4s page + 2s scan 轮询 5 轮（30s），期间持续主动 page，仍失败才常开
           scan 等手机连。 */
        bt_init_ok_search_index();
        if (!__this->auto_connection_counter && bt_last_remote_addr_ok) {
            memcpy(__this->auto_connection_addr, bt_last_remote_addr, 6);
        }
        if (__this->auto_connection_counter || bt_last_remote_addr_ok) {
            __this->auto_connection_counter = 30000;  /* 5 轮：4s page + 2s scan */
            __this->auto_connection_no_rearm = 1;
            bt_wait_connect_and_phone_connect_switch(0);
        } else {
            bt_wait_phone_connect_control(1);
        }
        return;
    }

    bt_init_ok_search_index();

#if ((CONFIG_BT_MODE == BT_BQB)||(CONFIG_BT_MODE == BT_PER))
    bt_wait_phone_connect_control(1);
#else
#if TCFG_USER_EMITTER_ENABLE || defined CONFIG_DUI_SDK_ENABLE
    bt_wait_connect_and_phone_connect_switch(0);
    /* bt_wait_phone_connect_control(1); */
#else
    bt_wait_connect_and_phone_connect_switch(0);
#endif
#endif
}

static void bt_enable_retry(void *p)
{
    u8 wake = __this->enable_retry_wake;
    (void)p;
    __this->enable_retry_timer = 0;
    __this->enable_retry_wake = 0;
    bt_connection_enable_internal(wake);
}

/* 配对页/配对按钮：立刻进入可发现+可连接，并取消开机回连搜索，
   让手机蓝牙列表马上能搜到本机（bt_connection_enable 已开启时是幂等的）。 */
void bt_enter_pairing_mode(void)
{
    if (!__this->enable) {
        bt_connection_enable();
    }
    if (__this->auto_connection_timer) {
        sys_timeout_del(__this->auto_connection_timer);
        __this->auto_connection_timer = 0;
    }
    __this->auto_connection_counter = 0;
    user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
    bt_wait_phone_connect_control(1);
}

static void bt_power_off(void *p)
{
    if (is_1t2_connection() || get_total_connect_dev() > 0) {
        user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
        user_send_cmd_prepare(USER_CTRL_CONNECTION_CANCEL, 0, NULL);
        user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
        __this->poweroff_timer_id = sys_timeout_add_to_task("app_core",NULL, bt_power_off, 100);
        return;
    }
    __this->poweroff_timer_id = 0;
    __this->power_off_busy = 1;
    user_send_cmd_prepare(USER_CTRL_POWER_OFF, 0, NULL);
#ifdef CONFIG_LOW_POWER_ENABLE
    os_time_dly(50);
    low_power_hw_unsleep_lock();
    btctrler_task_close_bredr();
    low_power_hw_unsleep_unlock();
#endif
    __this->power_off_busy = 0;
#if TCFG_BT_SNIFF_ENABLE
    lmp_set_sniff_establish_by_remote(0);
#endif
}

void bt_delete_power_off_timer(void)
{
    if (__this->poweroff_timer_id) {
        sys_timeout_del(__this->poweroff_timer_id);
        __this->poweroff_timer_id = 0;
    }
}

//关闭蓝牙
void bt_connection_disable(void)
{
    /* 关蓝牙时取消尚未触发的延后使能（息屏关闭 500ms 内唤醒又立刻关开关的情况） */
    if (__this->enable_retry_timer) {
        sys_timeout_del(__this->enable_retry_timer);
        __this->enable_retry_timer = 0;
    }
    __this->enable_retry_wake = 0;
#if !TCFG_USER_EMITTER_ENABLE
    if (!__this->enable) {
        return;
    }
#endif
    __this->enable = 0;
    if (__this->auto_connection_timer) {
        sys_timer_del(__this->auto_connection_timer);
        __this->auto_connection_timer = 0;
    }
    switch_rf_coexistence_config_table(0);
    bt_wait_phone_connect_control(0);
    user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
    user_send_cmd_prepare(USER_CTRL_CONNECTION_CANCEL, 0, NULL);
    user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
#if TCFG_USER_EMITTER_ENABLE
    emitter_or_receiver_switch(0);
#endif
    if (!__this->poweroff_timer_id) {
        __this->poweroff_timer_id = sys_timeout_add_to_task("app_core",NULL, bt_power_off, 500);
    }
    /* user_send_cmd_prepare(USER_CTRL_INQUIRY_CANCEL, 0, NULL); */
}

void bredr_a2dp_open_and_close(void)
{
    if (get_curr_channel_state() & A2DP_CH) {
        puts("start to disconnect a2dp ");
        user_send_cmd_prepare(USER_CTRL_DISCONN_A2DP, 0, NULL);
    } else {
        puts("start to connect a2dp ");
        user_send_cmd_prepare(USER_CTRL_CONN_A2DP, 0, NULL);
    }
}

void bredr_hfp_open_and_close(void)
{
    if (get_curr_channel_state() & HFP_CH) {
        user_send_cmd_prepare(USER_CTRL_HFP_DISCONNECT, 0, NULL);
    } else {
        user_send_cmd_prepare(USER_CTRL_HFP_CMD_BEGIN, 0, NULL);
    }
}

static void bt_close_page_scan(void *p)
{
    bt_wait_phone_connect_control(0);
    __this->auto_stop_page_scan_timer = 0;
}

#if defined CONFIG_WIFI_IDLE_RESUME_BASEBAND_ENABLE
extern void set_bredr_esco_idle_callback(void (*func)(int idle));
extern void wf_set_mac_sys_tx_ctr(int en);
extern void wf_set_mac_sys_rx_ctr(int en);

static void bredr_esco_idle_callback(int idle)
{
    if (idle) {
        wf_set_mac_sys_rx_ctr(1);
        wf_set_mac_sys_tx_ctr(1);
    } else {
        wf_set_mac_sys_tx_ctr(0);
        wf_set_mac_sys_rx_ctr(0);
    }
}
#endif

/*
 * 对应原来的状态处理函数，连接，电话状态等
 */
static int bt_connction_status_event_handler(struct bt_event *bt)
{
    struct intent it = {0};
    log_info("-+-bt_connction_status_event_handler 0x%x", bt->event);

    switch (bt->event) {
    case BT_STATUS_INIT_OK:
        /*
         * 蓝牙初始化完成
         */
        log_info("===================BT_STATUS_INIT_OK");
#if CONFIG_POWER_ON_ENABLE_BT
        bt_connection_enable();
#elif CONFIG_POWER_ON_ENABLE_EMITTER
#if TCFG_BT_SNIFF_ENABLE
        lmp_set_sniff_establish_by_remote(1);
#endif
        emitter_or_receiver_switch(BT_EMITTER_EN);
#else
#if ((CONFIG_BT_MODE == BT_BQB)||(CONFIG_BT_MODE == BT_PER))
        bt_wait_phone_connect_control(1);
#endif
#ifdef CONFIG_LOW_POWER_ENABLE
        btctrler_task_close_bredr();
#endif
#endif
#if BT_NET_CENTRAL_EN && !CONFIG_POWER_ON_ENABLE_BLE
        extern void bt_master_ble_init(void);
        bt_master_ble_init();
#endif
#if TCFG_USER_BLE_ENABLE && CONFIG_POWER_ON_ENABLE_BLE
        if (BT_MODE_IS(BT_BQB)) {
            ble_bqb_test_thread_init();
        } else {
            bt_ble_init();
        }
#endif
#if CONFIG_BT_BREDR_DUT_MODE_ENABLE
        bredr_set_dut_enble(1, 1);
#endif
#if (TCFG_USER_EDR_ENABLE && SPP_TRANS_DATA_EN)
        extern void transport_spp_init(void);
        transport_spp_init();
        extern void bt_wait_phone_connect_control_ext(u8 inquiry_en, u8 page_scan_en);
        bt_wait_phone_connect_control_ext(1, 1);
#endif
#if CONFIG_BLE_MESH_ENABLE
        void bt_ble_mesh_init(void);
        bt_ble_mesh_init();
#ifdef CONFIG_WIFI_ENABLE
        void set_rf_coexistence_mesh_config(u8 enable);
        set_rf_coexistence_mesh_config(2);
#endif
#endif
#if defined CONFIG_WIFI_IDLE_RESUME_BASEBAND_ENABLE
        set_bredr_esco_idle_callback(bredr_esco_idle_callback);
#endif
        break;
    case BT_STATUS_START_CONNECTED:
        log_info(" BT_STATUS_START_CONNECTED");
        break;
    case BT_STATUS_ENCRY_COMPLETE:
        log_info(" BT_STATUS_ENCRY_COMPLETE");
        break;
    case BT_STATUS_SECOND_CONNECTED:
        clear_current_poweron_memory_search_index(0);
    case BT_STATUS_FIRST_CONNECTED:
        log_info("BT_STATUS_CONNECTED");
        /* 远端设备名由协议栈/ bt_read_remote_name 回调异步上报；
           USER_CTRL_READ_REMOTE_NAME 需要 6 字节蓝牙地址参数，传 NULL 会崩 */
        __this->emitter_reconnect_cnt = 0;
        __this->emitter_reconnect_flag = 0;
        sys_auto_sniff_controle(1, NULL);
        sys_power_auto_shutdown_pause();
        /* 连接一建立就开 AVRCP 元数据轮询，不依赖后续 A2DP_MEDIA_START 事件 */
        bt_music_player_time_timer_deal(1);
        /* 连接稳定后自动同步一次电话簿/通话记录（PBAP） */
        s_pbap_auto_retry = 0;
        sys_timeout_add_to_task("app_core",NULL, bt_pbap_autosync_timeout, 2000);
#if (TCFG_BD_NUM == 2)
        if (get_current_poweron_memory_search_index(NULL) == 0) {
#if USER_SUPPORT_DUAL_A2DP_SOURCE
            bt_emitter_dev_search();
#else
            bt_wait_phone_connect_control(1);
#endif
        }
#if TCFG_AUTO_STOP_PAGE_SCAN_TIME
        if (get_total_connect_dev() == 1) {   //当前有一台连接上了
            if (__this->auto_stop_page_scan_timer == 0) {
                __this->auto_stop_page_scan_timer = sys_timeout_add_to_task("app_core",NULL, bt_close_page_scan, (TCFG_AUTO_STOP_PAGE_SCAN_TIME * 1000));
            }
        } else {
            if (__this->auto_stop_page_scan_timer) {
                sys_timeout_del(__this->auto_stop_page_scan_timer);
                __this->auto_stop_page_scan_timer = 0;
            }
        }
#endif
#endif
        /* user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_SEND_VOL, 0, NULL); */
        it.name = "app_music";
        it.action = ACTION_MUSIC_PLAY_VOICE_PROMPT;
        it.data = "BtSucceed.mp3";
        it.exdata = 1;
        start_app(&it);
        break;
    case BT_STATUS_FIRST_DISCONNECT:
    case BT_STATUS_SECOND_DISCONNECT:
        log_info("BT_STATUS_DISCONNECT");
        if (get_total_connect_dev() == 0) {
            bt_music_title[0] = 0;
            bt_music_artist[0] = 0;
            bt_music_album[0] = 0;
            /* 保留 bt_remote_name：息屏/断线后在蓝牙页显示“已配对·未连接”的设备名，
               而不是只剩一串 MAC；取消配对/恢复出厂时由 UI 清掉 */
            bt_music_total_ms = 0;
            bt_music_pos_ms = 0;
            bt_music_player_time_timer_deal(0);
            /* 断开后清空从手机同步的电话簿/通话记录，避免换手机后残留 */
            bt_pbap_sync_stop();
            spin_lock(&s_phone_lock);
            s_pb_count = 0;
            s_pb_call_count = 0;
            spin_unlock(&s_phone_lock);
            s_phone_version++;
            if (__this->calllog_pending) {
                __this->calllog_hungup = 1;
                bt_calllog_commit();
            }
        }
        /* __this->call_flag = 0; */
        /* __this->media_play_flag = 0; */
        sys_auto_sniff_controle(0, NULL);
#if TCFG_USER_EMITTER_ENABLE
        bt_emitter_stu_set(0);
#endif
#if TCFG_BD_NUM == 2
        if (get_total_connect_dev() == 0)  {
#endif
            sys_power_auto_shutdown_resume();
#ifdef CONFIG_WIFI_ENABLE
            switch_rf_coexistence_config_table(0);
#endif
#if TCFG_BD_NUM == 2
        }
#endif
        it.name = "app_music";
        it.action = ACTION_MUSIC_PLAY_VOICE_PROMPT;
        it.data = "BtDisc.mp3";
        it.exdata = 1;
        start_app(&it);
        break;
    //phone status deal
    case BT_STATUS_PHONE_INCOME:
        log_info("BT_STATUS_PHONE_INCOME");
        //此处要关掉混响
        esco_dump_packet = ESCO_DUMP_PACKET_CALL;

        u8 tmp_bd_addr[6];
        memcpy(tmp_bd_addr, bt->args, 6);
        /*
         *(1)1t2有一台通话的时候，另一台如果来电不要提示
         *(2)1t2两台同时来电，先来的提示，后来的不播
         */
        if ((check_esco_state_via_addr(tmp_bd_addr) != BD_ESCO_BUSY_OTHER) && (__this->phone_ring_flag == 0)) {
#if BT_INBAND_RINGTONE
            extern u8 get_device_inband_ringtone_flag(void);
            __this->inband_ringtone = get_device_inband_ringtone_flag();
#else
            __this->inband_ringtone = 0;
            lmp_private_esco_suspend_resume(3);
#endif
            __this->phone_ring_flag = 1;
            __this->phone_income_flag = 1;
            /* 新一轮来电：清掉上一次号码，号码事件回来后由 UI 刷新 */
            __this->income_phone_len = 0;
            memset(__this->income_phone_num, 0, sizeof(__this->income_phone_num));
            bt_calllog_begin(0, 0);
#if BT_PHONE_NUMBER
            phone_num_play_start();
#elif !CONFIG_STORY_UI_LVGL_DEMO
            phone_ring_play_start();
#endif
            user_send_cmd_prepare(USER_CTRL_HFP_CALL_CURRENT, 0, NULL); //发命令获取电话号码
        } else {
            log_info("SCO busy now:%d,%d", check_esco_state_via_addr(tmp_bd_addr), __this->phone_ring_flag);
        }
        break;
    case BT_STATUS_PHONE_OUT:
        log_info("BT_STATUS_PHONE_OUT");
        lmp_private_esco_suspend_resume(4);
        esco_dump_packet = ESCO_DUMP_PACKET_CALL;
        /* App 内拨号已预填号码，保留该底稿；否则新建一条呼出记录 */
        if (!(__this->calllog_pending && __this->calllog_dir == 1 && __this->calllog_num_len > 0)) {
            bt_calllog_begin(1, 1);
        }
        __this->phone_income_flag = 0;
        if (!(__this->calllog_pending && __this->calllog_dir == 1 && __this->calllog_num_len > 0)) {
            __this->income_phone_len = 0;
            memset(__this->income_phone_num, 0, sizeof(__this->income_phone_num));
        }
        user_send_cmd_prepare(USER_CTRL_HFP_CALL_CURRENT, 0, NULL); //发命令获取电话号码
        break;
    case BT_STATUS_PHONE_ACTIVE:
        log_info("BT_STATUS_PHONE_ACTIVE");
        if (__this->phone_call_dec_begin) {
            log_info("call_active,dump_packet clear");
            esco_dump_packet = ESCO_DUMP_PACKET_DEFAULT;
        }
        if (__this->phone_ring_flag) {
            __this->phone_ring_flag = 0;
            if (__this->phone_timer_id) {
                sys_timeout_del(__this->phone_timer_id);
                __this->phone_timer_id = 0;
            }
        }
        lmp_private_esco_suspend_resume(4);
        __this->phone_income_flag = 0;
        __this->phone_num_flag = 0;
        __this->phone_con_sync_num_ring = 0;
        __this->phone_con_sync_ring = 0;
        if (__this->calllog_pending) {
            __this->calllog_answered = 1;
        }
        log_info("phone_active:%d", __this->call_volume);
        break;
    case BT_STATUS_PHONE_HANGUP:
        esco_dump_packet = ESCO_DUMP_PACKET_CALL;
        log_info("phone_hangup");
        if (__this->calllog_pending) {
            __this->calllog_hungup = 1;
            if (__this->calllog_num_len > 0) bt_calllog_commit();
        }
        if (__this->phone_ring_flag) {
            __this->phone_ring_flag = 0;
            if (__this->phone_timer_id) {
                sys_timeout_del(__this->phone_timer_id);
                __this->phone_timer_id = 0;
            }
        }
        lmp_private_esco_suspend_resume(4);
        __this->phone_num_flag = 0;
        __this->phone_con_sync_num_ring = 0;
        __this->phone_con_sync_ring = 0;
        break;
    case BT_STATUS_PHONE_NUMBER:
        log_info("BT_STATUS_PHONE_NUMBER");
        u8 *phone_number = (u8 *)bt->value;
        if (__this->phone_num_flag == 1) {
            break;
        }
        __this->income_phone_len = 0;
        memset(__this->income_phone_num, '\0', sizeof(__this->income_phone_num));
        for (int i = 0; i < strlen((const char *)phone_number); i++) {
            if (phone_number[i] >= '0' && phone_number[i] <= '9') {
                //过滤，只有数字才能报号
                __this->income_phone_num[__this->income_phone_len++] = phone_number[i];
                if (__this->income_phone_len >= sizeof(__this->income_phone_num)) {
                    break;    /*buffer 空间不够，后面不要了*/
                }
            }
        }
        if (__this->income_phone_len > 0) {
            __this->phone_num_flag = 1;
        } else {
            log_error("PHONE_NUMBER len err");
        }
        if (__this->calllog_pending) {
            if (__this->calllog_num_len == 0) {
                bt_calllog_set_number((const char *)__this->income_phone_num);
            }
            if (__this->calllog_hungup && __this->calllog_num_len > 0) {
                bt_calllog_commit();
            }
        }
        break;
    case BT_STATUS_INBAND_RINGTONE:
        log_info("BT_STATUS_INBAND_RINGTONE");
#if BT_INBAND_RINGTONE
        __this->inband_ringtone = bt->value;
#else
        __this->inband_ringtone = 0;
#endif
        break;
    case BT_STATUS_BEGIN_AUTO_CON:
        log_info("BT_STATUS_BEGIN_AUTO_CON");
        break;
    case BT_STATUS_A2DP_MEDIA_START:
        log_info(" BT_STATUS_A2DP_MEDIA_START");
        bt_a2dp_streaming = 1;
        /* 主动拉一次歌曲信息和播放进度给 UI */
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_GET_MUSIC_INFO, 0, NULL);
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_GET_PLAY_TIME, 0, NULL);
        __this->call_flag = 0;
        __this->mute = 0;
        if (!bt_music_channel_on) {
            /* 用户没选蓝牙通道：手机自动推流时只丢包 + 暂停手机，不抢占音频输出 */
            __this->media_type = bt->value;
            __this->media_play_flag = 0;
            if (!__this->a2dp_drop_frame_timer) {
                __this->a2dp_drop_frame_timer = sys_timer_add_to_task("app_core",NULL, a2dp_drop_frame, 100);
            }
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PAUSE, 0, NULL);
            printf("[BT_MUSIC] A2DP start ignored (channel off)\n");
            bt_music_player_time_timer_deal(1);
            break;
        }
        if (get_bt_connecting_flag()) {
            __this->media_type = bt->value;
            __this->a2dp_drop_frame_timer = sys_timer_add_to_task("app_core",NULL, a2dp_drop_frame, 100);
            set_bt_dec_end_handler(a2dp_audio_codec_open);
            break;
        }
        if (!__this->dec_server) {
            __this->media_volume = bt_music_app_volume();
            __this->dec_server = earphone_a2dp_audio_codec_open(bt->value, __this->media_volume);//A2DP_CODEC_SBC);
            if (__this->dec_server) {
                __this->media_play_flag = 1;
            }
        }
        bt_music_player_time_timer_deal(1);
        break;
    case BT_STATUS_A2DP_MEDIA_STOP:
        log_info(" BT_STATUS_A2DP_MEDIA_STOP");
        bt_a2dp_streaming = 0;
        /* 暂停也会走 MEDIA_STOP：保留最后上报的播放位置，
           否则 UI 进度条/时间会在每次暂停时归零；断开连接时才清零 */
        if (__this->a2dp_drop_frame_timer) {
            sys_timeout_del(__this->a2dp_drop_frame_timer);
            __this->a2dp_drop_frame_timer = 0;
        }
        /* 保持连接期间轮询不断：暂停后手机可能换歌/通知丢失，恢复播放前也能同步 */
        if (get_bt_connecting_flag()) {
            set_bt_dec_end_handler(NULL);
        }
        if (__this->dec_server) {
            __this->dec_server = NULL;
            earphone_a2dp_audio_codec_close();
        }
        __this->media_play_flag = 0;
#if (TCFG_BD_NUM == 2)
        extern void free_a2dp_using_decoder_conn(void);
        free_a2dp_using_decoder_conn();
#endif
        break;
    case BT_STATUS_SCO_STATUS_CHANGE:
        log_info(" BT_STATUS_SCO_STATUS_CHANGE len:%d ,type:%d", (bt->value >> 16), (bt->value & 0x0000ffff));
        if (bt->value != 0xff) {
#ifdef CONFIG_WIFI_ENABLE
            wl_set_beaconlosttime(0);
#endif
            if (!__this->dec_server) {
                __this->dec_server = phone_call_begin(&bt->value, __this->call_volume);
            }
            __this->call_flag = 1;
            __this->phone_call_dec_begin = 1;
            if (get_call_status() == BT_CALL_ACTIVE) {
                log_info("dec_begin,dump_packet clear");
                esco_dump_packet = ESCO_DUMP_PACKET_DEFAULT;
            }
        } else {
#ifdef CONFIG_WIFI_ENABLE
            wl_set_beaconlosttime(-1);
#endif
            __this->phone_call_dec_begin = 0;
            esco_dump_packet = ESCO_DUMP_PACKET_CALL;
            if (__this->dec_server) {
                phone_call_end();
                __this->dec_server = NULL;
            }
            __this->call_flag = 0;
        }
        break;
    case BT_STATUS_CALL_VOL_CHANGE: {
        log_info(" BT_STATUS_CALL_VOL_CHANGE %d", bt->value);
        u8 volume = (u8)(100 * bt->value / 15);
        u8 call_status = get_call_status();
        __this->call_volume = volume;
        /* 通话音量只作用于通话解码器，不能覆盖音乐音量（get_app_music_volume） */
        if (__this->call_flag && __this->dec_server &&
            (call_status == BT_CALL_ACTIVE || call_status == BT_CALL_OUTGOING ||
             call_status == BT_CALL_INCOMING || call_status == BT_CALL_ALERT || __this->siri_stu)) {
            union audio_req req = {0};
            req.dec.cmd = AUDIO_DEC_SET_VOLUME;
            req.dec.volume = volume;
            server_request(__this->dec_server, AUDIO_REQ_DEC, &req);
        }
        break;
    }
    case BT_STATUS_SNIFF_STATE_UPDATE:
        log_info(" BT_STATUS_SNIFF_STATE_UPDATE %d", bt->value);    //0退出SNIFF
        if (bt->value == 0) {
            sys_auto_sniff_controle(1, bt->args);
        } else {
            sys_auto_sniff_controle(0, bt->args);
        }
        break;
    case BT_STATUS_LAST_CALL_TYPE_CHANGE:
        log_info("BT_STATUS_LAST_CALL_TYPE_CHANGE:%d", bt->value);
        __this->last_call_type = bt->value;
        break;
    case BT_STATUS_CONN_A2DP_CH:
#if TCFG_USER_EMITTER_ENABLE && BT_SUPPORT_EMITTER_AUTO_A2DP_START
        //收到对方的开始播放指令才打开A2DP流
        extern void emitter_media_init();
        emitter_media_init();
        bt_emitter_stu_sw();
#endif
        bt_music_player_time_timer_deal(1);
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_GET_MUSIC_INFO, 0, NULL);
        break;
    case BT_STATUS_CONN_HFP_CH:
        if ((!is_1t2_connection()) && (get_current_poweron_memory_search_index(NULL))) { //回连下一个device
            if (get_esco_coder_busy_flag()) {
                clear_current_poweron_memory_search_index(0);
            } else {
                user_send_cmd_prepare(USER_CTRL_START_CONNECTION, 0, NULL);
            }
        }
        break;
    case BT_STATUS_PHONE_MANUFACTURER:
        log_info("BT_STATUS_PHONE_MANUFACTURER:%d", bt->value);
        extern const u8 hid_conn_depend_on_dev_company;
        if (hid_conn_depend_on_dev_company) {
            if (bt->value) {
                //user_send_cmd_prepare(USER_CTRL_HID_CONN, 0, NULL);
            } else {
                user_send_cmd_prepare(USER_CTRL_HID_DISCONNECT, 0, NULL);
            }
        }
        sys_timeout_add_to_task("app_core",NULL, sync_call_volume_timer, 500);
        break;
    case BT_STATUS_VOICE_RECOGNITION:
        log_info(" BT_STATUS_VOICE_RECOGNITION:%d", bt->value);
        esco_dump_packet = ESCO_DUMP_PACKET_DEFAULT;
        /* put_buf(bt, sizeof(struct bt_event)); */
        __this->siri_stu = bt->value;
        break;
    case BT_STATUS_AVRCP_INCOME_OPID:
#define AVC_VOLUME_UP			0x41
#define AVC_VOLUME_DOWN			0x42
        log_info("BT_STATUS_AVRCP_INCOME_OPID:%d", bt->value);
        if (bt->value == AVC_VOLUME_UP) {

        }
        if (bt->value == AVC_VOLUME_DOWN) {

        }
        break;
    case BT_STATUS_RECONN_OR_CONN:
        log_info(" BT_STATUS_RECONN_OR_CONN");
        del_bt_emitter_fix_timer();
#if USER_SUPPORT_PROFILE_PAN
        user_pan_send_cmd(NULL, 2, 0, NULL);
#endif
        break;
    default:
        log_info(" BT STATUS DEFAULT");
        break;
    }

    return 0;
}

static void emitter_auto_connection_deal(void *arg)
{
    if (++__this->emitter_reconnect_cnt > 5) {
        __this->emitter_reconnect_flag = 0;
        __this->emitter_reconnect_cnt = 0;
        user_send_cmd_prepare(USER_CTRL_WRITE_CONN_ENABLE, 0, NULL);
#if BT_SUPPORT_EMITTER_PAGE_SCAN
        user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_ENABLE, 0, NULL);
#endif
        return;
    }
    __this->emitter_reconnect_flag = 1;
    if (get_total_connect_dev() == 0) {
        switch_rf_coexistence_config_table(7);
    }
    log_info("bt emitter auto reconnect remote addr : ");
    put_buf(__this->auto_connection_addr, 6);
    user_send_cmd_prepare(USER_CTRL_START_CONNEC_VIA_ADDR, 6, __this->auto_connection_addr);
}

static void bt_send_pair(u8 en)
{
    user_send_cmd_prepare(USER_CTRL_PAIR, 1, &en);
}

static u8 bt_hci_event_filter(struct bt_event *bt)
{
    if (bt->event == HCI_EVENT_VENDOR_REMOTE_TEST) {
        if (0 == bt->value) {
            set_remote_test_flag(0);
            /* log_debug("clear_test_box_flag"); */
            return 0;
        } else {
#if TCFG_USER_BLE_ENABLE && TRANS_DATA_EN
            //1:edr con;2:ble con;
            if (1 == bt->value) {
                extern void bt_ble_adv_enable(u8 enable);
                bt_ble_adv_enable(0);
            }
#endif
        }
    }

    if ((bt->event != HCI_EVENT_CONNECTION_COMPLETE) ||
        ((bt->event == HCI_EVENT_CONNECTION_COMPLETE) && (bt->value != ERROR_CODE_SUCCESS))) {
#if TCFG_TEST_BOX_ENABLE
        if (chargestore_get_testbox_status()) {
            if (get_remote_test_flag()) {
                chargestore_clear_connect_status();
            }
            //return 0;
        }
#endif
        if (get_remote_test_flag() \
            && !(HCI_EVENT_DISCONNECTION_COMPLETE == bt->event) \
            && !(HCI_EVENT_VENDOR_REMOTE_TEST == bt->event)) {
            log_info("cpu reset");
            /* cpu_reset(); */
        }
    }

    return 1;
}

static int bt_hci_event_handler(struct bt_event *bt)
{
    //对应原来的蓝牙连接上断开处理函数  ,bt->value=reason
    log_info("+-+bt_hci_event_handler reason 0x%x", bt->event);

#ifdef CONFIG_WIFIBOX_ENABLE
    if (bt->event == HCI_EVENT_VENDOR_REMOTE_TEST) {
        int wifibox_bt_connect_post(void);
        wifibox_bt_connect_post();
    }
#endif

    if (bt_hci_event_filter(bt) == 0) {
        return 0;
    }

    switch (bt->event) {
    case HCI_EVENT_INQUIRY_COMPLETE:
        log_info(" HCI_EVENT_INQUIRY_COMPLETE");
#if TCFG_USER_EMITTER_ENABLE
        emitter_search_stop(bt->value);
#endif
        break;
    case HCI_EVENT_IO_CAPABILITY_REQUEST:
        log_info(" HCI_EVENT_IO_CAPABILITY_REQUEST");
        break;
    case HCI_EVENT_USER_CONFIRMATION_REQUEST:
        log_info(" HCI_EVENT_USER_CONFIRMATION_REQUEST");
        ///<可通过按键来确认是否配对 1：配对   0：取消
        bt_send_pair(1);
        break;
    case HCI_EVENT_USER_PASSKEY_REQUEST:
        log_info(" HCI_EVENT_USER_PASSKEY_REQUEST");
        ///<可以开始输入6位passkey
        break;
    case HCI_EVENT_USER_PRESSKEY_NOTIFICATION:
        log_info(" HCI_EVENT_USER_PRESSKEY_NOTIFICATION %x", bt->value);
        ///<可用于显示输入passkey位置 value 0:start  1:enrer  2:earse   3:clear  4:complete
        break;
    case HCI_EVENT_PIN_CODE_REQUEST :
        log_info("HCI_EVENT_PIN_CODE_REQUEST");
        bt_send_pair(1);
        break;
    case HCI_EVENT_VENDOR_NO_RECONN_ADDR :
        log_info("HCI_EVENT_VENDOR_NO_RECONN_ADDR");
    case HCI_EVENT_DISCONNECTION_COMPLETE :
        log_info("HCI_EVENT_DISCONNECTION_COMPLETE");
#if (TCFG_AUTO_STOP_PAGE_SCAN_TIME && TCFG_BD_NUM == 2)
        if (get_total_connect_dev() == 1) {   //当前有一台连接上了
            if (__this->auto_stop_page_scan_timer == 0) {
                __this->auto_stop_page_scan_timer = sys_timeout_add_to_task("app_core",NULL, bt_close_page_scan, (TCFG_AUTO_STOP_PAGE_SCAN_TIME * 1000));
            }
        } else {
            if (__this->auto_stop_page_scan_timer) {
                sys_timeout_del(__this->auto_stop_page_scan_timer);
                __this->auto_stop_page_scan_timer = 0;
            }
        }
#endif
#if (TCFG_BD_NUM == 2)
        if ((bt->value == ERROR_CODE_CONNECTION_REJECTED_DUE_TO_UNACCEPTABLE_BD_ADDR) ||
            (bt->value == ERROR_CODE_CONNECTION_ACCEPT_TIMEOUT_EXCEEDED)) {
            /*
             *连接接受超时
             *如果支持1t2，可以选择继续回连下一台，除非已经回连完毕
             */
            if (get_current_poweron_memory_search_index(NULL)) {
                user_send_cmd_prepare(USER_CTRL_START_CONNECTION, 0, NULL);
                break;
            }
        }
#endif
#if TCFG_USER_EMITTER_ENABLE
        if (!__this->emitter_reconnect_flag) {
            if (bt_emitter_disconnect()) {
                bt_wait_phone_connect_control(1);
            }
        }
        __this->emitter_reconnect_flag = 0;
#else
#ifndef CONFIG_DUI_SDK_ENABLE
        bt_wait_phone_connect_control(1);
#else
        user_send_cmd_prepare(USER_CTRL_WRITE_CONN_ENABLE, 0, NULL);
#endif
#endif
        break;
    case BTSTACK_EVENT_HCI_CONNECTIONS_DELETE:
    case HCI_EVENT_CONNECTION_COMPLETE:
        log_info("HCI_EVENT_CONNECTION_COMPLETE : 0x%x", bt->value);
        switch (bt->value) {
        case ERROR_CODE_SUCCESS :
            log_info("ERROR_CODE_SUCCESS");
            if (__this->auto_connection_timer) {
                sys_timeout_del(__this->auto_connection_timer);
                __this->auto_connection_timer = 0;
            }
            __this->auto_connection_counter = 0;
            __this->auto_connection_no_rearm = 0;
            bt_wait_phone_connect_control(0);
#ifdef CONFIG_WIFI_ENABLE
            /* 回连 page 阶段会把共存表切到 7（给 WiFi 让带宽）；若手机 4s 内
               快速回连成功，原来的 4s 定时器被取消，table7 会一直残留。
               WiFi PSM 活跃时 BT 收包会被饿死，约 8s 后 supervision timeout 断链
               并反复重连。连接建立后恢复均衡模式 0（A2DP 打开解码时再切 6）。 */
            switch_rf_coexistence_config_table(0);
#endif
            user_send_cmd_prepare(USER_CTRL_ALL_SNIFF_EXIT, 0, NULL);
            break;

        case ERROR_CODE_REMOTE_USER_TERMINATED_CONNECTION   :
#ifdef CONFIG_WIFIBOX_ENABLE
            if (get_wbcp_connect_status()) {
                break;
            }
#endif
        case ERROR_CODE_PIN_OR_KEY_MISSING:
            log_info(" ERROR_CODE_PIN_OR_KEY_MISSING");
#if TCFG_USER_EMITTER_ENABLE
            if (__this->emitter_reconnect_flag) {
                sys_timeout_add_to_task("app_core",NULL, emitter_auto_connection_deal, 500);
                break;
            }
#endif
        case ERROR_CODE_SYNCHRONOUS_CONNECTION_LIMIT_TO_A_DEVICE_EXCEEDED :
        case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_LIMITED_RESOURCES:
        case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_UNACCEPTABLE_BD_ADDR:
        case ERROR_CODE_CONNECTION_ACCEPT_TIMEOUT_EXCEEDED  :
        case ERROR_CODE_CONNECTION_TERMINATED_BY_LOCAL_HOST :
        case ERROR_CODE_AUTHENTICATION_FAILURE :
        case CUSTOM_BB_AUTO_CANCEL_PAGE:
#if (TCFG_AUTO_STOP_PAGE_SCAN_TIME && TCFG_BD_NUM == 2)
            if (get_total_connect_dev() == 1) {   //当前有一台连接上了
                if (__this->auto_stop_page_scan_timer == 0) {
                    __this->auto_stop_page_scan_timer = sys_timeout_add_to_task("app_core",NULL, bt_close_page_scan, (TCFG_AUTO_STOP_PAGE_SCAN_TIME * 1000));
                }
            } else {
                if (__this->auto_stop_page_scan_timer) {
                    sys_timeout_del(__this->auto_stop_page_scan_timer);
                    __this->auto_stop_page_scan_timer = 0;
                }
            }
#endif
#if (TCFG_BD_NUM == 2)
            if ((bt->value == ERROR_CODE_CONNECTION_REJECTED_DUE_TO_UNACCEPTABLE_BD_ADDR) ||
                (bt->value == ERROR_CODE_CONNECTION_ACCEPT_TIMEOUT_EXCEEDED)) {
                /*
                 *连接接受超时
                 *如果支持1t2，可以选择继续回连下一台，除非已经回连完毕
                 */
                if (get_current_poweron_memory_search_index(NULL)) {
                    user_send_cmd_prepare(USER_CTRL_START_CONNECTION, 0, NULL);
                    break;
                }
            }
#endif
#if TCFG_USER_EMITTER_ENABLE
            if (__this->emitter_reconnect_flag) {
                sys_timeout_add_to_task("app_core",NULL, emitter_auto_connection_deal, 500);
                break;
            }
#endif
#if TCFG_USER_EMITTER_ENABLE
            if (bt_emitter_disconnect()) {
                bt_wait_phone_connect_control(1);
            }
#else
            bt_wait_phone_connect_control(1);
#endif
            break;
        case ERROR_CODE_PAGE_TIMEOUT:
            log_info(" ERROR_CODE_PAGE_TIMEOUT");
            if (__this->auto_connection_timer) {
                sys_timer_del(__this->auto_connection_timer);
                __this->auto_connection_timer = 0;
            }
#if (TCFG_BD_NUM == 2)
            if (get_current_poweron_memory_search_index(NULL)) {
                user_send_cmd_prepare(USER_CTRL_START_CONNECTION, 0, NULL);
                break;
            }
#endif
#if TCFG_USER_EMITTER_ENABLE
#if BT_SUPPORT_EMITTER_PAGE_SCAN
            if (__this->emitter_reconnect_flag) {
                sys_timeout_add_to_task("app_core",NULL, emitter_auto_connection_deal, 500);
                break;
            }
#endif
            int ret = bt_emitter_page_timeout();
            if (ret) {
                if (ret == 1) {
                    __this->enable = 1;
                }
                bt_wait_phone_connect_control(1);
            }
#else
            bt_wait_phone_connect_control(1);
#endif
            break;
        case ERROR_CODE_CONNECTION_TIMEOUT:
            log_info(" ERROR_CODE_CONNECTION_TIMEOUT");
#ifdef CONFIG_WIFIBOX_ENABLE
            if (get_wbcp_connect_status()) {
                break;
            }
#endif
#if TCFG_USER_EMITTER_ENABLE
            if (0 == bt_emitter_disconnect()) {
#if BT_SUPPORT_EMITTER_PAGE_SCAN
                user_send_cmd_prepare(USER_CTRL_WRITE_CONN_DISABLE, 0, NULL);
                user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_DISABLE, 0, NULL);
                memcpy(__this->auto_connection_addr, bt->args, 6);
                sys_timeout_add_to_task("app_core",NULL, emitter_auto_connection_deal, 800);
                __this->emitter_reconnect_flag = 1;
#endif
                break;
            }
#endif
            if (!get_remote_test_flag() && !get_esco_busy_flag()) {
                __this->auto_connection_counter = (TIMEOUT_CONN_TIME * 1000);
                memcpy(__this->auto_connection_addr, bt->args, 6);
                if (__this->auto_connection_timer) {
                    sys_timer_del(__this->auto_connection_timer);
                    __this->auto_connection_timer = 0;
                }
#if ((CONFIG_BT_MODE == BT_BQB)||(CONFIG_BT_MODE == BT_PER))
                bt_wait_phone_connect_control(1);
#else
                user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
                bt_wait_connect_and_phone_connect_switch(0);
#endif
                //user_send_cmd_prepare(USER_CTRL_START_CONNEC_VIA_ADDR, 6, bt->args);
            } else {
                bt_wait_phone_connect_control(1);
            }
            break;
        case ERROR_CODE_ACL_CONNECTION_ALREADY_EXISTS  :
            log_info("ERROR_CODE_ACL_CONNECTION_ALREADY_EXISTS");
            if (!get_remote_test_flag() && !get_esco_busy_flag()) {
                __this->auto_connection_counter = (8 * 1000);
                memcpy(__this->auto_connection_addr, bt->args, 6);
                if (__this->auto_connection_timer) {
                    sys_timer_del(__this->auto_connection_timer);
                    __this->auto_connection_timer = 0;
                }
                bt_wait_connect_and_phone_connect_switch(0);
            } else {
                bt_wait_phone_connect_control(1);
            }
            break;
        default:
            break;
        }

        break;
    default:
        break;
    }

    return 0;
}

#if (TCFG_USER_EDR_ENABLE && SPP_TRANS_DATA_EN)
void bt_wait_phone_connect_control_ext(u8 inquiry_en, u8 page_scan_en)
{
    if (inquiry_en) {
        user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_ENABLE, 0, NULL);
    } else {
        user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_DISABLE, 0, NULL);
    }

    if (page_scan_en) {
        user_send_cmd_prepare(USER_CTRL_WRITE_CONN_ENABLE, 0, NULL);
    } else {
        user_send_cmd_prepare(USER_CTRL_WRITE_CONN_DISABLE, 0, NULL);
    }
}

static int bt_hci_spp_event_handler(struct bt_event *bt)
{
    //对应原来的蓝牙连接上断开处理函数  ,bt->value=reason
    log_info("bt_hci_event_handler reason %x %x", bt->event, bt->value);

    switch (bt->event) {
    case HCI_EVENT_INQUIRY_COMPLETE:
        log_info(" HCI_EVENT_INQUIRY_COMPLETE");
        /* bt_hci_event_inquiry(bt); */
        break;
    case HCI_EVENT_USER_CONFIRMATION_REQUEST:
        log_info(" HCI_EVENT_USER_CONFIRMATION_REQUEST");
        ///<可通过按键来确认是否配对 1：配对   0：取消
        bt_send_pair(1);
        break;
    case HCI_EVENT_USER_PASSKEY_REQUEST:
        log_info(" HCI_EVENT_USER_PASSKEY_REQUEST");
        ///<可以开始输入6位passkey
        break;
    case HCI_EVENT_USER_PRESSKEY_NOTIFICATION:
        log_info(" HCI_EVENT_USER_PRESSKEY_NOTIFICATION %x", bt->value);
        ///<可用于显示输入passkey位置 value 0:start  1:enrer  2:earse   3:clear  4:complete
        break;
    case HCI_EVENT_PIN_CODE_REQUEST :
        log_info("HCI_EVENT_PIN_CODE_REQUEST");
        bt_send_pair(1);
        break;
    case HCI_EVENT_VENDOR_NO_RECONN_ADDR :
        log_info("HCI_EVENT_VENDOR_NO_RECONN_ADDR");
        bt_wait_phone_connect_control_ext(1, 1);
        break;
    case HCI_EVENT_DISCONNECTION_COMPLETE :
        log_info("HCI_EVENT_DISCONNECTION_COMPLETE");
        bt_wait_phone_connect_control_ext(1, 1);
        break;
    case BTSTACK_EVENT_HCI_CONNECTIONS_DELETE:
    case HCI_EVENT_CONNECTION_COMPLETE:
        log_info(" HCI_EVENT_CONNECTION_COMPLETE");
        switch (bt->value) {
        case ERROR_CODE_SUCCESS :
            log_info("ERROR_CODE_SUCCESS");
            bt_wait_phone_connect_control_ext(0, 0);
            break;
        case ERROR_CODE_PIN_OR_KEY_MISSING:
            log_info(" ERROR_CODE_PIN_OR_KEY_MISSING");
        case ERROR_CODE_SYNCHRONOUS_CONNECTION_LIMIT_TO_A_DEVICE_EXCEEDED :
        case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_LIMITED_RESOURCES:
        case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_UNACCEPTABLE_BD_ADDR:
        case ERROR_CODE_CONNECTION_ACCEPT_TIMEOUT_EXCEEDED  :
        case ERROR_CODE_REMOTE_USER_TERMINATED_CONNECTION   :
        case ERROR_CODE_CONNECTION_TERMINATED_BY_LOCAL_HOST :
        case ERROR_CODE_AUTHENTICATION_FAILURE :
        case CUSTOM_BB_AUTO_CANCEL_PAGE:
            bt_wait_phone_connect_control_ext(1, 1);
            break;
        case ERROR_CODE_PAGE_TIMEOUT:
            log_info(" ERROR_CODE_PAGE_TIMEOUT");
            bt_wait_phone_connect_control_ext(1, 1);
            break;
        case ERROR_CODE_CONNECTION_TIMEOUT:
            log_info(" ERROR_CODE_CONNECTION_TIMEOUT");
            bt_wait_phone_connect_control_ext(1, 1);
            break;
        case ERROR_CODE_ACL_CONNECTION_ALREADY_EXISTS  :
            log_info("ERROR_CODE_ACL_CONNECTION_ALREADY_EXISTS");
            bt_wait_phone_connect_control_ext(1, 1);
            break;
        default:
            break;
        }
        break;
    default:
        break;

    }

    return 0;
}
#endif

static int bt_music_decode_event_handler(struct bt_event *bt)
{
    switch (bt->event) {
    case BT_MUSIC_DEC_EVENT_VOL_SET:
        if (__this->dec_server) {
            union audio_req req = {0};
            req.dec.cmd     = AUDIO_DEC_SET_VOLUME;
            req.dec.volume  = bt->value;
            server_request(__this->dec_server, AUDIO_REQ_DEC, &req);
        }
        break;
    case BT_MUSIC_DEC_EVENT_MUTE_SET:
        if (__this->dec_server) {
            puts("bt set no mute");
            set_app_music_dec_ops(get_bt_music_dec_ops());
            __this->mute = 0;
            union audio_req req = {0};
            req.dec.cmd = AUDIO_DEC_DIGITAL_MUTE_SET;
            req.dec.attr = 0;
            return server_request(__this->dec_server, AUDIO_REQ_DEC, &req);
        }
        break;
    case BT_MUSIC_DEC_EVENT_CHANNEL_SET:
        bt_music_channel_apply(bt->value ? 1 : 0);
        break;
    case BT_MUSIC_DEC_EVENT_PBAP_SYNC:
        bt_phonebook_sync_start();
        break;
    default:
        break;
    }

    return 0;
}

int app_music_bt_event_handler(struct sys_event *event)
{
    if (event->from == BT_EVENT_FROM_CON) {
        return bt_connction_status_event_handler((struct bt_event *)event->payload);
    } else if (event->from == BT_EVENT_FROM_HCI) {
#if (TCFG_USER_EDR_ENABLE && SPP_TRANS_DATA_EN)
        /* return bt_hci_spp_event_handler((struct bt_event *)event->payload); */
#endif
        return bt_hci_event_handler((struct bt_event *)event->payload);
    } else if (event->from == BT_EVENT_FROM_USER) {
        return bt_music_decode_event_handler((struct bt_event *)event->payload);
    }
    return false;
}

static const struct music_dec_ops bt_music_dec_ops;

static int bt_music_dec_play_pause(u8 notify)
{
#if TCFG_USER_EMITTER_ENABLE
    if (bt_emitter_role_get() == BT_EMITTER_EN) {
        /* return bt_emitter_stu_sw(); */
        return 0;
    }
#endif
    if (__this->phone_ring_flag) {
        user_send_cmd_prepare(USER_CTRL_HFP_CALL_ANSWER, 0, NULL);
    } else if (__this->call_flag) {
        user_send_cmd_prepare(USER_CTRL_HFP_CALL_HANGUP, 0, NULL);
    } else {
        puts("bt_music_dec_play");
        if (notify) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PLAY, 0, NULL);
        }
    }

    return 0;
}

static int bt_music_dec_breakpoint(int priv)
{
    union audio_req req = {0};

    puts("bt_music_dec_play_breakpoint");

    if (__this->dec_server) {
        req.dec.cmd = AUDIO_DEC_DIGITAL_MUTE_SET;
        req.dec.attr = 0;
        return server_request(__this->dec_server, AUDIO_REQ_DEC, &req);
    }

    return 0;
}

static int bt_music_dec_stop(int save_breakpoint)
{
    union audio_req req = {0};

    puts("bt_music_dec_play_stop");

    if (__this->dec_server && save_breakpoint >= 0) {
        req.dec.cmd = AUDIO_DEC_DIGITAL_MUTE_SET;
        req.dec.attr = AUDIO_ATTR_DEC_MUTE_EN;
        return server_request(__this->dec_server, AUDIO_REQ_DEC, &req);
    }

    if (save_breakpoint == -1 && __this->media_play_flag) {
        /* user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_STOP, 0, NULL); */
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PAUSE, 0, NULL);
        os_time_dly(10);
        __this->mute = 1;
    }

    return 0;
}

static int bt_music_dec_switch_file(int fsel_mode)
{
    puts("bt_music_dec_switch_file");

    if (!__this->call_flag) {
        if (fsel_mode == FSEL_NEXT_FILE) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_NEXT, 0, NULL);
        } else if (fsel_mode == FSEL_PREV_FILE) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PREV, 0, NULL);
        }
    }

    return 0;
}

static int bt_music_dec_volume(int step)
{
    union audio_req req = {0};

    /* 通话中步进只调通话音量，不能串到音乐音量 */
    if (__this->call_flag || bt_call_active()) {
        int v = (int)__this->call_volume + ((step > 0) ? 5 : -5);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        __this->call_volume = (u8)v;
        if (step > 0) {
            user_send_cmd_prepare(USER_CTRL_HFP_CALL_VOLUME_UP, 0, NULL);
        } else {
            user_send_cmd_prepare(USER_CTRL_HFP_CALL_VOLUME_DOWN, 0, NULL);
        }
        if (__this->dec_server) {
            req.dec.cmd     = AUDIO_DEC_SET_VOLUME;
            req.dec.volume  = __this->call_volume;
            return server_request(__this->dec_server, AUDIO_REQ_DEC, &req);
        }
        return 0;
    }

    if (__this->media_play_flag) {
        if (step > 0) {
            user_send_cmd_prepare(USER_CTRL_CMD_SYNC_VOL_INC, 0, NULL);
        } else {
            user_send_cmd_prepare(USER_CTRL_CMD_SYNC_VOL_DEC, 0, NULL);
        }
        if (__this->dec_server) {
            req.dec.cmd     = AUDIO_DEC_SET_VOLUME;
            req.dec.volume  = get_app_music_volume();
            return server_request(__this->dec_server, AUDIO_REQ_DEC, &req);
        }
    }

    return 0;
}

static int bt_music_dec_progress(int priv)
{
    if (__this->phone_ring_flag) {
        user_send_cmd_prepare(USER_CTRL_HFP_CALL_HANGUP, 0, NULL);
    } else {
        user_send_cmd_prepare(USER_CTRL_HFP_CALL_LAST_NO, 0, NULL);
    }

    return 0;
}

static int bt_music_get_dec_status(int priv)
{
#if 1
    return __this->media_play_flag ? AUDIO_DEC_START : AUDIO_DEC_PAUSE;
#else
    union audio_req req = {0};
    req.dec.cmd     = AUDIO_DEC_GET_STATUS;
    server_request(__this->dec_server, AUDIO_REQ_DEC, &req);

    return req.dec.status == AUDIO_DEC_START ? AUDIO_DEC_START : AUDIO_DEC_PAUSE;
#endif
}

static const struct music_dec_ops bt_music_dec_ops = {
    .switch_dir     = NULL,
    .switch_file    = bt_music_dec_switch_file,
    .dec_file       = NULL,
    .dec_breakpoint = bt_music_dec_breakpoint,
    .dec_play_pause = bt_music_dec_play_pause,
    .dec_volume     = bt_music_dec_volume,
    .dec_progress   = bt_music_dec_progress,
    .dec_stop       = bt_music_dec_stop,
    .dec_seek       = NULL,
    .dec_status     = bt_music_get_dec_status,
};

const struct music_dec_ops *get_bt_music_dec_ops(void)
{
    return &bt_music_dec_ops;
}

#endif
