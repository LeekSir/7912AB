/* PC 模拟器用的 SDK 桩：
 *   - WiFi：假扫描列表、假连接过程、内存 VM
 *   - 蓝牙/音乐：假连接状态、假歌名进度、AVRCP 命令
 *   - KWS / story_voice：假唤醒与对话状态机（点一下页面可走一轮 听→想→答）
 *   - syscfg / 电量：内存实现
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "sim_sdk.h"
#include "wifi/wifi_connect.h"
#include "syscfg/syscfg_id.h"
#include "btstack/avctp_user.h"
#include "story_voice.h"
#include "net_ota_update.h"

/* ==================== syscfg ==================== */
#define SIM_SYSCFG_MAX 320
#define SIM_SYSCFG_ITEM_MAX 128
static u8  sim_cfg[SIM_SYSCFG_MAX][SIM_SYSCFG_ITEM_MAX];
static u16 sim_cfg_len[SIM_SYSCFG_MAX];

int syscfg_read(u16 id, void *buf, u16 len)
{
    if (id >= SIM_SYSCFG_MAX || buf == NULL) return -1;
    if (sim_cfg_len[id] == 0) return -1;
    u16 n = len < sim_cfg_len[id] ? len : sim_cfg_len[id];
    memcpy(buf, sim_cfg[id], n);
    return (int)n;
}

int syscfg_write(u16 id, void *buf, u16 len)
{
    if (id >= SIM_SYSCFG_MAX || buf == NULL || len > SIM_SYSCFG_ITEM_MAX) return -1;
    memcpy(sim_cfg[id], buf, len);
    sim_cfg_len[id] = len;
    return (int)len;
}

/* ==================== WiFi ==================== */
static int  sim_wifi_on = 1;
static enum WIFI_MODE sim_wifi_mode = STA_MODE;
static enum wifi_sta_connect_state sim_sta_state = WIFI_STA_NETWORK_STACK_DHCP_SUCC;
static char sim_cur_ssid[33] = "Demo-WiFi";
static char sim_cur_pwd[65]  = "12345678";

static struct wifi_stored_sta_info sim_stored[NETWORK_SSID_INFO_CNT];
static int sim_stored_cnt;
static int sim_wifi_inited;

static int  sim_conn_pending;
static u32  sim_conn_done_tick;
static int  sim_conn_save;
static char sim_conn_ssid[33];
static char sim_conn_pwd[65];

static u32  sim_scan_ready_tick;
static int  sim_scan_active;

static void sim_wifi_ensure_init(void)
{
    if (sim_wifi_inited) return;
    sim_wifi_inited = 1;
    memset(sim_stored, 0, sizeof(sim_stored));
    strncpy((char *)sim_stored[0].ssid, "Demo-WiFi", sizeof(sim_stored[0].ssid) - 1);
    strncpy((char *)sim_stored[0].pwd, "12345678", sizeof(sim_stored[0].pwd) - 1);
    sim_stored_cnt = 1;
}

static void sim_wifi_store_add(const char *ssid, const char *pwd)
{
    if (!ssid || !ssid[0]) return;
    for (int i = 0; i < sim_stored_cnt; i++) {
        if (strcmp((char *)sim_stored[i].ssid, ssid) == 0) {
            memset(sim_stored[i].pwd, 0, sizeof(sim_stored[i].pwd));
            strncpy((char *)sim_stored[i].pwd, pwd ? pwd : "", sizeof(sim_stored[i].pwd) - 1);
            return;
        }
    }
    if (sim_stored_cnt >= NETWORK_SSID_INFO_CNT) return;
    memset(&sim_stored[sim_stored_cnt], 0, sizeof(sim_stored[sim_stored_cnt]));
    strncpy((char *)sim_stored[sim_stored_cnt].ssid, ssid, sizeof(sim_stored[sim_stored_cnt].ssid) - 1);
    strncpy((char *)sim_stored[sim_stored_cnt].pwd, pwd ? pwd : "", sizeof(sim_stored[sim_stored_cnt].pwd) - 1);
    sim_stored_cnt++;
}

static void sim_wifi_poll(void)
{
    if (!sim_conn_pending) return;
    if ((int32_t)(lv_tick_get() - sim_conn_done_tick) < 0) return;

    sim_conn_pending = 0;
    if (sim_conn_pwd[0] && strlen(sim_conn_pwd) < 8) {
        sim_sta_state = WIFI_STA_CONNECT_ASSOCIAT_FAIL;
        printf("[SIM_WIFI] connect fail (password too short)\n");
        return;
    }
    strncpy(sim_cur_ssid, sim_conn_ssid, sizeof(sim_cur_ssid) - 1);
    sim_cur_ssid[sizeof(sim_cur_ssid) - 1] = 0;
    strncpy(sim_cur_pwd, sim_conn_pwd, sizeof(sim_cur_pwd) - 1);
    sim_cur_pwd[sizeof(sim_cur_pwd) - 1] = 0;
    sim_wifi_mode = STA_MODE;
    sim_sta_state = WIFI_STA_NETWORK_STACK_DHCP_SUCC;
    if (sim_conn_save) sim_wifi_store_add(sim_cur_ssid, sim_cur_pwd);
    printf("[SIM_WIFI] connected [%s]\n", sim_cur_ssid);
}

void wifi_sta_connect(char *ssid, char *pwd, char save)
{
    sim_wifi_ensure_init();
    memset(sim_conn_ssid, 0, sizeof(sim_conn_ssid));
    memset(sim_conn_pwd, 0, sizeof(sim_conn_pwd));
    strncpy(sim_conn_ssid, ssid ? ssid : "", sizeof(sim_conn_ssid) - 1);
    strncpy(sim_conn_pwd, pwd ? pwd : "", sizeof(sim_conn_pwd) - 1);
    sim_conn_save = save;
    sim_conn_pending = 1;
    sim_conn_done_tick = lv_tick_get() + 1500;
    sim_sta_state = WIFI_STA_DISCONNECT;
    printf("[SIM_WIFI] connect [%s] pwd_len=%u\n", sim_conn_ssid, (unsigned)strlen(sim_conn_pwd));
}

void wifi_and_network_on(void)
{
    sim_wifi_ensure_init();
    if (!sim_wifi_on) {
        sim_wifi_on = 1;
        sim_wifi_mode = SMP_CFG_MODE;
        sim_cur_ssid[0] = 0;
        sim_cur_pwd[0] = 0;
        sim_sta_state = WIFI_STA_DISCONNECT;
        sim_conn_pending = 0;
    }
    printf("[SIM_WIFI] on\n");
}

void wifi_and_network_off(void)
{
    sim_wifi_ensure_init();
    sim_wifi_on = 0;
    sim_sta_state = WIFI_STA_DISCONNECT;
    sim_conn_pending = 0;
    sim_scan_active = 0;
    printf("[SIM_WIFI] off\n");
}

int wifi_is_on(void)
{
    return sim_wifi_on;
}

int wifi_scan_req(void)
{
    sim_wifi_ensure_init();
    if (!sim_wifi_on) return -1;
    sim_scan_active = 1;
    sim_scan_ready_tick = lv_tick_get() + 1200;
    printf("[SIM_WIFI] scan req\n");
    return 0;
}

static int sim_scan_done_flag;

void wifi_sta_scan_done_reset(void)
{
    sim_scan_done_flag = 0;
}

int wifi_sta_scan_done(void)
{
    if (sim_scan_active && lv_tick_get() >= sim_scan_ready_tick) sim_scan_done_flag = 1;
    return sim_scan_done_flag;
}

struct wifi_scan_ssid_info *wifi_get_scan_result(u32 *cnt)
{
    static const struct { const char *ssid; signed char rssi; } aps[] = {
        { "Demo-WiFi",       -42 },
        { "LivingRoom_5G",   -55 },
        { "TP-LINK_8821",    -63 },
        { "ChinaNet-8F2A",   -71 },
        { "Xiaomi_AX3000",   -77 },
        { "Guest",           -85 },
    };
    if (cnt) *cnt = 0;
    if (!sim_scan_active || lv_tick_get() < sim_scan_ready_tick) return NULL;

    int n = (int)(sizeof(aps) / sizeof(aps[0]));
    struct wifi_scan_ssid_info *res = (struct wifi_scan_ssid_info *)calloc((size_t)n, sizeof(*res));
    if (!res) return NULL;
    for (int i = 0; i < n; i++) {
        size_t l = strlen(aps[i].ssid);
        res[i].ssid_len = (unsigned char)l;
        memcpy(res[i].ssid, aps[i].ssid, l);
        res[i].rssi = aps[i].rssi;
        res[i].SignalStrength = (unsigned char)(100 + aps[i].rssi);
        res[i].SignalQuality = (unsigned char)(100 + aps[i].rssi);
    }
    sim_scan_active = 0;
    if (cnt) *cnt = (u32)n;
    return res;
}

void wifi_clear_scan_result(void)
{
    /* SDK 中返回给调用方的结果数组由调用方 free，这里只清扫描状态 */
    sim_scan_active = 0;
}

enum wifi_sta_connect_state wifi_get_sta_connect_state(void)
{
    sim_wifi_ensure_init();
    sim_wifi_poll();
    return sim_sta_state;
}

void wifi_get_mode_cur_info(struct wifi_mode_info *info)
{
    sim_wifi_ensure_init();
    if (!info) return;
    if (info->mode == STA_MODE || info->mode == NONE_MODE) {
        info->ssid = sim_cur_ssid;
        info->pwd  = sim_cur_pwd;
    }
    info->mode = sim_wifi_mode;
}

int wifi_store_mode_info(enum WIFI_MODE mode, char *ssid, char *pwd)
{
    sim_wifi_ensure_init();
    if (!ssid || strlen(ssid) > 32) return -1;
    if (pwd && pwd[0]) {
        size_t n = strlen(pwd);
        if (n != 5 && n < 8) return -1;
    }
    if (mode == SMP_CFG_MODE) {
        sim_wifi_mode = SMP_CFG_MODE;
        sim_cur_ssid[0] = 0;
        sim_cur_pwd[0] = 0;
        return 0;
    }
    if (mode == STA_MODE) {
        sim_wifi_mode = STA_MODE;
        strncpy(sim_cur_ssid, ssid, sizeof(sim_cur_ssid) - 1);
        sim_cur_ssid[sizeof(sim_cur_ssid) - 1] = 0;
        strncpy(sim_cur_pwd, pwd ? pwd : "", sizeof(sim_cur_pwd) - 1);
        sim_cur_pwd[sizeof(sim_cur_pwd) - 1] = 0;
        return 0;
    }
    sim_wifi_mode = mode;
    return 0;
}

int wifi_get_stored_sta_info(struct wifi_stored_sta_info stored[])
{
    sim_wifi_ensure_init();
    int n = 0;
    for (int i = 0; i < sim_stored_cnt; i++) {
        if (sim_stored[i].ssid[0] == 0) continue;
        if (stored) stored[n] = sim_stored[i];
        n++;
    }
    return n;
}

void wifi_set_sta_connect_timeout(int sec)
{
    (void)sec;
}

int wifi_del_stored_sta_info(char *ssid)
{
    sim_wifi_ensure_init();
    if (!ssid) return -1;
    for (int i = 0; i < sim_stored_cnt; i++) {
        if (strcmp((char *)sim_stored[i].ssid, ssid) == 0) {
            for (int j = i; j < sim_stored_cnt - 1; j++) sim_stored[j] = sim_stored[j + 1];
            sim_stored_cnt--;
            memset(&sim_stored[sim_stored_cnt], 0, sizeof(sim_stored[sim_stored_cnt]));
            if (strcmp(sim_cur_ssid, ssid) == 0) sim_cur_ssid[0] = 0;
            printf("[SIM_WIFI] del stored [%s]\n", ssid);
            return 0;
        }
    }
    return 0;
}

/* ==================== KWS / 电量 ==================== */
volatile u8 app_kws_running = 1;

int aisp_open(u16 sample_rate)
{
    (void)sample_rate;
    app_kws_running = 1;
    return 0;
}
void aisp_suspend(void) { }
void aisp_resume(void) { }
int  aisp_is_ready(void) { return 1; }
int  aisp_is_enc_open(void) { return 1; }

static int sim_batt_pct = 86;
int sys_power_get_battery_persent(void) { return sim_batt_pct; }
int sys_power_is_charging(void) { return 0; }

/* 息屏省电用到的硬件接口桩 */
int sim_backlight_on = 1;
void lcd_bl_pinstate(u8 state)
{
    sim_backlight_on = state ? 1 : 0;
    printf("[SIM] backlight %s\n", sim_backlight_on ? "on" : "off");
}
u8 power_key_is_user_off(void) { return 0; }
static int sim_power_short_click;
void sim_stub_power_key_click(void) { sim_power_short_click = 1; }
u8 power_key_take_short_click(void)
{
    u8 v = sim_power_short_click ? 1 : 0;
    sim_power_short_click = 0;
    return v;
}

/* 闹钟铃声桩：记录当前播放的铃声编号并打印日志 */
static int sim_alarm_ring = -1;
int alarm_sound_play(uint8_t ring_id, uint8_t volume)
{
    sim_alarm_ring = ring_id;
    printf("[SIM] alarm sound play ring=%u vol=%u\n", (unsigned)ring_id, (unsigned)volume);
    return 0;
}
void alarm_sound_stop(void)
{
    if (sim_alarm_ring >= 0) {
        printf("[SIM] alarm sound stop\n");
    }
    sim_alarm_ring = -1;
}
int alarm_sound_is_playing(void) { return sim_alarm_ring >= 0; }

/* ==================== 蓝牙 / 音乐 ==================== */
static int bt_connected = 1;
static int bt_playing = 1;
static int sim_music_vol = 62;
static int song_idx;

static const char *songs_title[]  = { "Sunflower", "Moonlight", "小星星" };
static const char *songs_artist[] = { "Demo Artist", "Ludwig", "儿歌" };
#define SONG_CNT ((int)(sizeof(songs_title) / sizeof(songs_title[0])))

char bt_music_title[64];
char bt_music_artist[64];
char bt_remote_name[64] = "iPhone 15 Pro";
u32  bt_music_total_ms = 213000;
u32  bt_music_pos_ms = 45000;

static void sim_bt_apply_song(void)
{
    memset(bt_music_title, 0, sizeof(bt_music_title));
    memset(bt_music_artist, 0, sizeof(bt_music_artist));
    strncpy(bt_music_title, songs_title[song_idx], sizeof(bt_music_title) - 1);
    strncpy(bt_music_artist, songs_artist[song_idx], sizeof(bt_music_artist) - 1);
    bt_music_pos_ms = 0;
}

static int sim_call_status = BT_CALL_HANGUP;
u8 get_total_connect_dev(void) { return bt_connected ? 1 : 0; }
u8 get_bt_connect_status(void) { return (bt_connected && bt_playing) ? BT_STATUS_PLAYING_MUSIC : 1; }
u8 get_call_status(void) { return (u8)sim_call_status; }
const char *bt_music_get_income_phone_num(void) { return "13800138000"; }
u8 bt_music_is_inband_ringtone(void) { return 0; }

void sim_stub_call_next(void)
{
    if (sim_call_status == BT_CALL_HANGUP) sim_call_status = BT_CALL_INCOMING;
    else if (sim_call_status == BT_CALL_INCOMING) sim_call_status = BT_CALL_ACTIVE;
    else sim_call_status = BT_CALL_HANGUP;
    printf("[SIM_CALL] status -> %d\n", sim_call_status);
}

void sim_stub_call_set(int st)
{
    sim_call_status = st;
    printf("[SIM_CALL] status -> %d\n", sim_call_status);
}

void bt_connection_enable(void)
{
    if (!bt_connected) {
        bt_connected = 1;
        bt_playing = 1;
        printf("[SIM_BT] connected\n");
    }
}
void bt_connection_disable(void)
{
    if (bt_connected) {
        bt_connected = 0;
        bt_playing = 0;
        printf("[SIM_BT] disconnected\n");
    }
}
void bt_enter_pairing_mode(void)
{
    printf("[SIM_BT] pairing mode (press B in simulator window to simulate phone connect)\n");
}
const char *bt_get_local_name(void) { return "AI-Speaker-7912AB"; }

void bt_music_set_volume(int volume)
{
    if (sim_music_vol != volume) {
        sim_music_vol = volume;
        printf("[SIM_BT] volume -> %d\n", volume);
    }
}
int get_app_music_volume(void) { return sim_music_vol; }

void server_assign_macaddr_pause(int pause) { (void)pause; }

void user_send_cmd_prepare(int cmd, int param, void *arg)
{
    (void)param; (void)arg;
    switch (cmd) {
    case USER_CTRL_AVCTP_OPID_PLAY:
        bt_playing = 1;
        printf("[SIM_BT] PLAY\n");
        break;
    case USER_CTRL_AVCTP_OPID_PAUSE:
        bt_playing = 0;
        printf("[SIM_BT] PAUSE\n");
        break;
    case USER_CTRL_AVCTP_OPID_NEXT:
        song_idx = (song_idx + 1) % SONG_CNT;
        sim_bt_apply_song();
        printf("[SIM_BT] NEXT -> %s\n", bt_music_title);
        break;
    case USER_CTRL_AVCTP_OPID_PREV:
        song_idx = (song_idx + SONG_CNT - 1) % SONG_CNT;
        sim_bt_apply_song();
        printf("[SIM_BT] PREV -> %s\n", bt_music_title);
        break;
    case USER_CTRL_HFP_CALL_ANSWER:
        sim_call_status = BT_CALL_ACTIVE;
        printf("[SIM_CALL] ANSWER -> ACTIVE\n");
        break;
    case USER_CTRL_HFP_CALL_HANGUP:
        sim_call_status = BT_CALL_HANGUP;
        printf("[SIM_CALL] HANGUP\n");
        break;
    case USER_CTRL_HFP_CALL_LAST_NO:
        sim_call_status = BT_CALL_OUTGOING;
        printf("[SIM_CALL] LAST_NO -> OUTGOING\n");
        break;
    default:
        break;
    }
}

/* ==================== story_voice 假对话 ==================== */
static int sv_inited;
static int sv_suspended;
static int sv_platform = STORY_VOICE_PLATFORM_VOLC;
static int sv_state = STORY_VOICE_STATE_IDLE;
static u32 sv_state_tick;

static void sv_advance(void)
{
    if (!sv_inited || sv_suspended) return;
    u32 now = lv_tick_get();
    switch (sv_state) {
    case STORY_VOICE_STATE_LISTEN:
        if (now - sv_state_tick >= 2200) { sv_state = STORY_VOICE_STATE_THINKING; sv_state_tick = now; }
        break;
    case STORY_VOICE_STATE_THINKING:
        if (now - sv_state_tick >= 1600) { sv_state = STORY_VOICE_STATE_SPEAKING; sv_state_tick = now; }
        break;
    case STORY_VOICE_STATE_SPEAKING:
        if (now - sv_state_tick >= 2600) { sv_state = STORY_VOICE_STATE_READY; sv_state_tick = now; }
        break;
    default:
        break;
    }
}

int story_voice_init(void)
{
    if (!sv_inited) {
        sv_inited = 1;
        sv_platform = STORY_VOICE_PLATFORM_DEFAULT;
        sv_state = STORY_VOICE_STATE_READY;
        printf("[SIM_VOICE] init\n");
    }
    if (sv_suspended) {
        sv_suspended = 0;
        sv_state = STORY_VOICE_STATE_READY;
        printf("[SIM_VOICE] resumed\n");
    }
    return 0;
}

int story_voice_select(int platform)
{
    if (platform < 0 || platform >= STORY_VOICE_PLATFORM_NUM) return -1;
    sv_platform = platform;
    return 0;
}

int story_voice_get_platform(void) { return sv_platform; }

const char *story_voice_platform_name(int platform)
{
    switch (platform) {
    case STORY_VOICE_PLATFORM_VOLC: return "豆包";
    case STORY_VOICE_PLATFORM_QWEN: return "千问";
    case STORY_VOICE_PLATFORM_JD:   return "京东";
    default: return "未知";
    }
}

int story_voice_start_talk(void)
{
    if (!sv_inited || sv_suspended) return -1;
    sv_state = STORY_VOICE_STATE_LISTEN;
    sv_state_tick = lv_tick_get();
    printf("[SIM_VOICE] start talk\n");
    return 0;
}
int story_voice_start_talk_beep(void) { return story_voice_start_talk(); }

int story_voice_stop_talk(void)
{
    if (!sv_inited) return -1;
    if (sv_state == STORY_VOICE_STATE_LISTEN) {
        sv_state = STORY_VOICE_STATE_THINKING;
        sv_state_tick = lv_tick_get();
        printf("[SIM_VOICE] stop talk -> thinking\n");
    }
    return 0;
}

int story_voice_suspend(void)
{
    if (!sv_inited || sv_suspended) return 0;
    sv_suspended = 1;
    sv_state = STORY_VOICE_STATE_IDLE;
    printf("[SIM_VOICE] suspended\n");
    return 0;
}

int story_voice_resume(void)
{
    if (!sv_inited || !sv_suspended) return 0;
    sv_suspended = 0;
    sv_state = STORY_VOICE_STATE_READY;
    printf("[SIM_VOICE] resumed\n");
    return 0;
}

int story_voice_get_state(void)
{
    sv_advance();
    if (!sv_inited) return STORY_VOICE_STATE_IDLE;
    return sv_state;
}

int story_voice_is_playing(void)
{
    sv_advance();
    return sv_state == STORY_VOICE_STATE_SPEAKING;
}

const char *story_voice_state_str(void)
{
    sv_advance();
    switch (sv_state) {
    case STORY_VOICE_STATE_READY:    return "就绪";
    case STORY_VOICE_STATE_LISTEN:   return "在听";
    case STORY_VOICE_STATE_THINKING: return "思考中";
    case STORY_VOICE_STATE_SPEAKING: return "回答中";
    default:                         return "空闲";
    }
}


/* ==================== OTA 假升级 ==================== */
static int sim_ota_chk_state = NET_OTA_CHECK_IDLE;
static int sim_ota_chk_err;
static u32 sim_ota_chk_tick;
static int sim_ota_dl_state = NET_OTA_STATE_IDLE;
static int sim_ota_dl_err;
static int sim_ota_dl_pct;
static u32 sim_ota_dl_start;

const char *net_ota_get_current_version(void)
{
    return "2612151203";
}

int net_ota_check_latest(void)
{
    if (sim_ota_dl_state == NET_OTA_STATE_DOWNLOADING) return -1;
    sim_ota_chk_err = 0;
    sim_ota_chk_state = NET_OTA_CHECK_BUSY;
    sim_ota_chk_tick = lv_tick_get();
    printf("[SIM_OTA] check start\n");
    return 0;
}

void net_ota_get_check_status(u8 *state, int *err, char *server_ver, int server_ver_size)
{
    if (sim_ota_chk_state == NET_OTA_CHECK_BUSY &&
        (u32)(lv_tick_get() - sim_ota_chk_tick) >= 900) {
        sim_ota_chk_state = NET_OTA_CHECK_AVAILABLE;
        printf("[SIM_OTA] check done: server=2612151300 current=2612151203\n");
    }
    if (state) *state = (u8)sim_ota_chk_state;
    if (err) *err = sim_ota_chk_err;
    if (server_ver && server_ver_size > 0) {
        const char *v = (sim_ota_chk_state == NET_OTA_CHECK_AVAILABLE ||
                         sim_ota_chk_state == NET_OTA_CHECK_SAME) ? "2612151300" : "";
        snprintf(server_ver, server_ver_size, "%s", v);
    }
}

int net_ota_update_download(void)
{
    if (sim_ota_chk_state != NET_OTA_CHECK_AVAILABLE) return -9;
    sim_ota_dl_err = 0;
    sim_ota_dl_pct = 0;
    sim_ota_dl_start = lv_tick_get();
    sim_ota_dl_state = NET_OTA_STATE_DOWNLOADING;
    printf("[SIM_OTA] download start\n");
    return 0;
}

void net_ota_update_get_status(u8 *state, u8 *percent, int *err)
{
    if (sim_ota_dl_state == NET_OTA_STATE_DOWNLOADING) {
        u32 dt = lv_tick_get() - sim_ota_dl_start;
        if (dt >= 3500) {
            sim_ota_dl_state = NET_OTA_STATE_DONE;
            sim_ota_dl_pct = 100;
            printf("[SIM_OTA] done, reset pending\n");
        } else {
            sim_ota_dl_pct = (int)(1 + dt * 98 / 3500);
        }
    }
    if (state) *state = (u8)sim_ota_dl_state;
    if (percent) *percent = (u8)sim_ota_dl_pct;
    if (err) *err = sim_ota_dl_err;
}

int net_ota_update_busy(void)
{
    return sim_ota_dl_state == NET_OTA_STATE_DOWNLOADING;
}

void net_ota_update_reset(void)
{
    if (sim_ota_dl_state != NET_OTA_STATE_DOWNLOADING) {
        sim_ota_dl_state = NET_OTA_STATE_IDLE;
        sim_ota_dl_err = 0;
        sim_ota_dl_pct = 0;
    }
}

void net_ota_check_reset(void)
{
    if (sim_ota_dl_state != NET_OTA_STATE_DOWNLOADING) {
        sim_ota_chk_state = NET_OTA_CHECK_IDLE;
        sim_ota_chk_err = 0;
    }
}

/* ==================== 模拟器热键 & tick ==================== */
void sim_stub_toggle_bt(void)
{
    bt_connected = !bt_connected;
    if (bt_connected) {
        bt_playing = 1;
        if (bt_music_title[0] == 0) sim_bt_apply_song();
    } else {
        bt_playing = 0;
    }
    printf("[SIM_BT] %s (hotkey B)\n", bt_connected ? "connected" : "disconnected");
}

void sim_stub_toggle_wifi(void)
{
    sim_wifi_ensure_init();
    if (sim_wifi_on) {
        wifi_and_network_off();
    } else {
        wifi_and_network_on();
        /* 模拟器里直接恢复成已连接，便于继续演示需要联网的页面 */
        if (sim_stored_cnt > 0) {
            strncpy(sim_cur_ssid, (char *)sim_stored[0].ssid, sizeof(sim_cur_ssid) - 1);
            strncpy(sim_cur_pwd, (char *)sim_stored[0].pwd, sizeof(sim_cur_pwd) - 1);
        } else {
            strncpy(sim_cur_ssid, "Demo-WiFi", sizeof(sim_cur_ssid) - 1);
            strncpy(sim_cur_pwd, "12345678", sizeof(sim_cur_pwd) - 1);
        }
        sim_wifi_mode = STA_MODE;
        sim_sta_state = WIFI_STA_NETWORK_STACK_DHCP_SUCC;
        printf("[SIM_WIFI] reconnected [%s] (hotkey W)\n", sim_cur_ssid);
    }
}

void sim_stubs_tick(void)
{
    static u32 last_tick;
    static int inited;
    u32 now = lv_tick_get();
    if (!inited) {
        inited = 1;
        last_tick = now;
        sim_bt_apply_song();
        bt_music_pos_ms = 45000;
    }
    u32 dt = now - last_tick;
    if (dt > 200) dt = 200;
    last_tick = now;

    sim_wifi_poll();

    if (bt_connected && bt_playing && bt_music_total_ms > 0) {
        bt_music_pos_ms += dt;
        if (bt_music_pos_ms >= bt_music_total_ms) bt_music_pos_ms = 0;
    }
    sv_advance();
}

int net_ota_was_just_upgraded(void) { return 0; }
