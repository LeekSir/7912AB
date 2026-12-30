// SPDX-License-Identifier: MIT
/**
 * @file watch_ui.c
 *  Apple Watch 风格界面（296x240 / LVGL v8.3）
 *
 *  四屏：
 *    1. scr_boot      开机：黑底 + 苹果标 + 进度条
 *    2. scr_clock     时钟表盘：大号时间 + 日期 + 三个复杂功能卡片
 *    3. scr_apps      应用列表：环形轮盘，中间选中项最大最长，上下依次缩小淡出
 *    4. scr_settings  设置列表：同样的轮盘，watchOS 设置项样式
 *
 *  轮盘怎么做的（重点）：
 *    不是靠 flex 排列，而是自己算圆柱投影：
 *      某一项相对中心的线性距离 d -> 角度 θ = d / (半屏高) * SPREAD
 *      屏幕纵向位置 y = cy + R * sin(θ)      （R 取半屏高/sin(SPREAD)，边缘正好落在屏幕上）
 *      缩放 zoom = cos(θ) 映射到 [zoom_min, zoom_max]   （近大远小）
 *      透明度同理，越远越淡
 *    sin 曲线会让中间的项间距大、两端的项挤在一起，配合缩放就是"环绕"的立体感。
 *    滑动用手势自己算偏移，松手动画吸附到最近一项。
 */

/*********************
 *      INCLUDES
 *********************/
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <time.h>
#include "lvgl.h"
#include "src/extra/others/snapshot/lv_snapshot.h"
#include "gui_guider.h"
#include "custom.h"
#include "ui_theme.h"
#include "ui_speaker.h"
#include "ai_bg.h"
#include "alarm_sound.h"
#include "audio_focus.h"
#include "sd_media.h"
/* stdbool.h 已把 bool 定义成 _Bool，SDK 的 cpu.h 会再 typedef unsigned char bool，
   必须在包含 SDK 头前定义该宏跳过它 */
#define BOOL_DEFINE_CONFLICT
#include "os/os_api.h"
#include "device/device.h"
#include "system/sys_time.h"
#include "wifi/wifi_connect.h"
#include "syscfg/syscfg_id.h"
#include "btstack/avctp_user.h"
#include "asm/cpu.h"
#include "../../../llm/story_voice.h"
#include "../../../llm/jd_voice_config.h"
#include "../../../ota/net_ota_update.h"

/* SDK lwIP 自带的 NTP 接口：单次查询（返回 UTC struct tm），用于校时 */
extern int ntp_client_get_time_once(const char *host, struct tm *s_tm, int recv_to);

/* 真实 WiFi / 语音业务接口（wifi_app_task.c / story_voice.c） */
extern void wifi_sta_connect(char *ssid, char *pwd, char save);
extern void wifi_and_network_on(void);
extern void wifi_and_network_off(void);
extern void wifi_sta_scan_done_reset(void);
extern int  wifi_sta_scan_done(void);

/* 真实电池 / 充电状态（app_power_manage.c） */
extern int sys_power_get_battery_persent(void);
extern int sys_power_is_charging(void);

/* 本地唤醒 KWS：开麦前必须让出 MIC0，退出对话页再恢复。
   旧豆包页就是这么做的；LVGL 对话页漏了这一步会“在听但云端全静音”。 */
extern int  aisp_open(u16 sample_rate);
extern void aisp_suspend(void);
extern void aisp_resume(void);
extern int  aisp_is_ready(void);
extern int  aisp_is_enc_open(void);
extern volatile u8 app_kws_running;
extern void server_assign_macaddr_pause(int pause);
/* OTA 期间禁止 WiFi 进入 PSM/RF 休眠（wifi_app_task.c） */
extern void wifi_lp_sleep_ota_lock(void);
extern void wifi_lp_sleep_ota_unlock(void);
/* BLE 配对表清空（btstack.a），恢复出厂设置时清除 BLE 绑定 */
extern bool ble_list_clear_all(void);
/* 经典蓝牙远端设备库（btstack.a）：逐条删除 / 回读校验 */
extern u8 delete_last_device_from_vm(void);
extern u8 get_remote_dev_info_index(void);
extern u8 restore_remote_device_info_opt(bd_addr_t *mac_addr, u8 conn_device_num, u8 id);
extern void get_remote_device_info_from_vm(void);
/* LVGL 软件 transform 快速混合开关：环形轮盘滑动期间置 1 走最近邻 */
extern volatile uint8_t lv_sw_transform_no_aa;
/* 硬件背光 / 电源键状态（板级 board_7911B.c） */
extern void lcd_bl_pinstate(u8 state);
extern int  lcd_sleep_control(u8 enter);     /* 面板 sleep in/out（lcd_drive.c） */
/* 触摸息屏降频（spt5113c.c）；非 SPT5113C 板型/模拟器用弱空实现兜底 */
__attribute__((weak)) void spt5113c_set_low_power(u8 on) { (void)on; }
extern u8 power_key_is_user_off(void);
extern u8 power_key_take_short_click(void);
/* 蓝牙 HFP 通话状态 / 来电信息（bt_music.c） */
extern const char *bt_music_get_income_phone_num(void);
extern u8 bt_music_is_inband_ringtone(void);
/* 蓝牙电话 App：拨号 / PBAP 电话簿 / 通话记录 / 独立通话音量 */
extern int  bt_phone_dial(const char *number);
extern void bt_phonebook_sync_request(void);
extern int  bt_phonebook_is_syncing(void);
extern int  bt_phonebook_count(void);
extern int  bt_phonebook_get(int idx, char *name, int name_sz, char *number, int num_sz);
extern int  bt_phonebook_lookup_name(const char *number, char *name, int name_sz);
extern int  bt_calllog_count(void);
extern int  bt_calllog_get(int idx, char *name, int name_sz, char *number, int num_sz,
                           u8 *dir, char *date, int date_sz);
extern void bt_calllog_clear(void);
extern u32  bt_phone_version(void);
extern int  bt_call_active(void);
extern int  bt_call_get_volume(void);
extern void bt_call_set_volume(int volume);

/*********************
 *      字体 / 图片
 *********************/
extern const lv_font_t lv_font_watch_20;      /* custom/lv_font_watch_20.c：中文 + ASCII 20px */
extern const lv_font_t lv_font_watch_14;      /* custom/lv_font_watch_14.c：中文 + ASCII 14px */
extern const lv_font_t lv_font_music_16;      /* custom/lv_font_music_16.c：GB2312 全字库+通用规范汉字，动态文本 */
extern const lv_font_t lv_font_ai_bg_14;      /* custom/lv_font_ai_bg_14.c：背景主题名（原表盘/星光猫…） */
extern const lv_img_dsc_t sunflower_logo_img;  /* custom/sunflower_logo.c：开机向日葵 184x184 */

/*********************
 *      配色
 *********************/
#define C_BG        lv_color_hex(0x000000)
#define C_WHITE     lv_color_hex(0xFFFFFF)
#define C_SUB       lv_color_hex(0x8E8E93)
#define C_ROW       lv_color_hex(0x1C1C1E)
#define C_HL        lv_color_hex(0x3A3A3C)
#define C_ACCENT    lv_color_hex(0x0A84FF)
#define C_ORANGE    lv_color_hex(0xFF9F0A)

/*********************
 *      轮盘参数
 *********************/
#define WHEEL_SPREAD     55     /* 可视范围对应 ±55 度，越大越"卷" */

#define APP_ITEM_H        46
#define APP_ITEM_W       210
#define APP_PITCH         48    /* 未变形时的行距 */
#define APP_ZOOM_MAX     300    /* 正中 1.14 倍 */
#define APP_ZOOM_MIN     120
#define APP_OPA_MIN       80

#define SET_ITEM_H        42
#define SET_ITEM_W       246
#define SET_PITCH         44
#define SET_ZOOM_MAX     290
#define SET_ZOOM_MIN     125
#define SET_OPA_MIN       85

/* ---- App 网格：3 列 × 2 行，一页 6 个，左右翻页 ----
 * 圆角屏友好：图标全部落在 UI_SAFE_LR/UI_SAFE_TB 安全区内，
 * 不再用「整片可拖 + 球面缩放」，避免角落图标被弧角裁掉且点不到。
 * 翻页方式是整条横向轨道平移：第 p 页第 c 列的 x = p * 屏宽 + 列基准 x。 */
#define GRID_ICON       64
#define GRID_PITCH_X    80                              /* 3 列：36 / 116 / 196 */
#define GRID_X0         UI_SAFE_LR
#define GRID_ROW0       48
#define GRID_PITCH_Y    88
#define GRID_PER_PAGE   6
#define GRID_PAGES      ((APP_CNT + GRID_PER_PAGE - 1) / GRID_PER_PAGE)
#define GRID_PAGE_W     296                             /* 一页宽度 = 屏宽 */
#define GRID_SWIPE_MIN  52                              /* 松手后翻页的最小位移 */

/* 菜单风格：0 = 蜂窝网格，1 = 轮盘列表 */
#define APPS_MODE_GRID  0
#define APPS_MODE_WHEEL 1

/* 本地校验开关：置 1 后运行会自动导出 w*.bmp 看效果，正常使用置 0 */
#define WATCH_SHOT     0

/* 空闲息屏省电：3 分钟无操作（触摸/语音交互）→ 关背光并暂停画面刷新，
   双击屏幕或语音“小杰”唤醒；单击电源键可切换息屏/唤醒。
   超时时间可由编译参数覆盖（便于模拟器验证）。 */
#define WATCH_IDLE_SCREEN_OFF_ENABLE 1
#ifndef WATCH_IDLE_SCREEN_OFF_MS
#define WATCH_IDLE_SCREEN_OFF_MS (3 * 60 * 1000)
#endif
/* 息屏双击唤醒：单次轻点最大按住时间、两次轻点最大间隔、位置容差(px) */
#define WATCH_WAKE_TAP_MAX_MS   350
#define WATCH_WAKE_DOUBLE_MS    400
#define WATCH_WAKE_TAP_SLOP     40

/**********************
 *      数据类型
 **********************/
typedef struct {
    const char * sym;       /* LV_SYMBOL_xxx 图标 */
    const char * name;
    uint32_t     c1;        /* 图标渐变亮色（上） */
    uint32_t     c2;        /* 图标渐变暗色（下） */
    uint8_t      action;    /* 0=占位 1=设置 2=网络 3=对话 5=音乐 6=蓝牙配对 8=电量 9=闹钟 10=相册 12=计时 13=电话 */
} app_def_t;

typedef struct {
    const char * sym;
    const char * name;
    const char * value;
    uint32_t     color;
    uint8_t      action;    /* 0=提示 1=闹钟 2=音量 3=蓝牙 4=无线网络 5=麦克风 6=亮度 7=关于本机 8=恢复出厂 9=日期时间 10=OTA 11=日历 */
} setting_def_t;

/* 一个轮盘 */
typedef struct {
    lv_obj_t * cont;
    int32_t    pos;         /* 当前偏移（内容像素） */
    int32_t    max_pos;
    lv_coord_t pitch;
    lv_coord_t item_h;
    uint16_t   cnt;
    int16_t    zoom_max;
    int16_t    zoom_min;
    lv_opa_t   opa_min;
    uint32_t   hl;          /* 中间项高亮底色，0 表示不处理 */
    int16_t    spread;
    uint8_t    win;         /* >0：只显示中心 ±win 项并收进容器，防止边缘项外溢 */
    int32_t    drag;        /* 本次按下累计滑动距离，用来抑制误触点击 */
    int32_t    vel;         /* 平滑后的拖动速度（像素/10ms） */
    uint32_t   last_move_tick; /* 最近一次有效位移的时间戳，松手停顿后不再惯性跳格 */
    int16_t    press_x, press_y; /* 按下位置，松手时算总位移抑制误触 */
    uint8_t    click_guard; /* 1=本次手势发生过拖动，忽略随后的 CLICKED */
    uint8_t    moving;      /* 1=拖动/吸附动画中 */
    uint8_t    keep_fx;     /* 1=保留环形缩放/透明特效（应用轮盘），运动时用快速最近邻混合 */
    uint8_t    plain;       /* 1=纯垂直菜单：线性排布，不做缩放/透明 */
} wheel_t;

/* 蜂窝网格里的一个图标 */
typedef struct {
    lv_obj_t * obj;
    lv_coord_t bx, by;      /* 在"整片"里的坐标 */
    lv_coord_t lx, ly;      /* 上一次写到对象上的屏幕坐标 */
    int16_t    lz;          /* 上一次的缩放 */
    lv_opa_t   lo;          /* 上一次的透明度 */
    int16_t    extra;       /* 额外缩放增益：256 = 正常，弹入/按压动画改它 */
    uint8_t    fresh;       /* 1 = 还没摆过位置，首帧直接到位不要插值 */
    uint8_t    hid;         /* 上一次的 HIDDEN 状态，0=显示；避免每帧重复 add/clear flag */
    lv_img_dsc_t *snap;     /* 离屏预渲染的图标位图（含外发光），右滑时只做贴图 */
    int16_t    pad;         /* 位图比图标本体大的边距（外发光扩展） */
} grid_item_t;

/**********************
 *      静态变量
 **********************/
static lv_ui   *gui;
static lv_obj_t *scr_boot;
static lv_obj_t *boot_logo;                /* 开机向日葵：转场后停掉无限动画 */
static lv_obj_t *scr_clock;
static lv_obj_t *scr_apps;
static lv_obj_t *scr_settings;
static lv_obj_t *scr_datetime;
static lv_obj_t *scr_ota;
static lv_obj_t *scr_photos;
static lv_obj_t *scr_sw;
static lv_obj_t *scr_phone;
static lv_obj_t *scr_call;                 /* 来电/通话全屏页 */
static lv_obj_t *scr_cc;                   /* 控制中心 */
static lv_obj_t *scr_notif;                /* 通知中心 */
#define NOTIF_CNT 2
static lv_obj_t *notif_card[NOTIF_CNT];
static lv_obj_t *notif_dot;                /* 表盘顶部的未读小红点（点击进通知中心） */
static uint8_t    notif_read[NOTIF_CNT];   /* 每条通知是否已读 */
static lv_obj_t *notif_cnt_lbl;            /* 通知中心右上角未读数 */

/* ---- 表盘：三套表盘叠在同一屏里，只显示一套 ---- */
#define FACE_CNT 3
static lv_obj_t *scr_charge;               /* 充电 / 低电量页 */

static lv_obj_t *clock_face[FACE_CNT];
static lv_obj_t *clock_time[FACE_CNT];
static lv_obj_t *clock_date[FACE_CNT];
static lv_obj_t *clock_dot[FACE_CNT];
static lv_obj_t *clock_alarm_ic;           /* 主页时间旁的小闹钟图标 */
static lv_obj_t *clock_bg_time_lbl;        /* AI 背景模式下顶部状态栏数字时间 */

/* 表盘 2：双行数字（上小时 / 下分钟）+ 竖向秒条 */
static lv_obj_t *face4_m;
static lv_obj_t *face4_sec_fill;
/* 表盘 3：指针盘（刻度 + 时分秒针） */
static lv_obj_t *face5_hour;
static lv_obj_t *face5_min;
static lv_obj_t *face5_sec;
static lv_point_t face5_hour_pts[2];
static lv_point_t face5_min_pts[2];
static lv_point_t face5_sec_pts[2];
static lv_point_t face5_tick_pts[12][2];
static int8_t    face_idx;
static int32_t   clock_last_min = -1;
static bool      clock_alive;              /* 表盘至少加载过一次，才做翻页动画 */
static int8_t    batt_alert_state;         /* 0 无 / 1 已提示低电量 / 2 已提示充满 */
static bool      batt_boot_low_prompted;   /* 本次开机低电(<=20%)已提示 */

/* ---- App 圆形放大转场 ---- */
static lv_obj_t *zoom_ovl;
static void (*zoom_action)(void);

static wheel_t wheel_apps;
static wheel_t wheel_set;

/* ---- 表盘时间/日期：可被「日期与时间」设置页修改 ----
 * 只存"基准分钟数 + 基准 tick"，走时靠两者差值推算，设置页改完重置基准即可。 */
static int32_t    clk_base_min = 10 * 60 + 9;
static uint32_t   clock_base_tick;
static int        clk_year = 2026, clk_month = 12, clk_day = 12, clk_wday = 6;   /* 6 = 周六 */

/* 设置页每行的右侧取值标签，方便运行期刷新（日期、蓝牙状态等） */
static lv_obj_t * set_val_lbl[16];

static const app_def_t apps[] = {
    { LV_SYMBOL_SETTINGS,     "设置", 0xCFCFD6, 0x7A7A82, 1 },
    { LV_SYMBOL_WIFI,         "网络", 0x6AAEFF, 0x0A62D6, 2 },
    { LV_SYMBOL_ENVELOPE,     "对话", 0x8E7BFF, 0x4B2FD6, 3 },   /* 图标在 make_app_item 里画成 AI 气泡 */
    { LV_SYMBOL_AUDIO,        "音乐", 0xFF7A7A, 0xD3173F, 5 },
    { LV_SYMBOL_IMAGE,        "相册", 0xFFC94D, 0xEE8600, 10 },
    { LV_SYMBOL_BATTERY_FULL, "电量", 0x7BE87B, 0x1E9E1E, 8 },
    { LV_SYMBOL_BLUETOOTH,    "蓝牙", 0x8FDDFF, 0x2085CC, 6 },
    { LV_SYMBOL_BELL,         "闹钟", 0xFFE066, 0xDFA200, 9 },
    { LV_SYMBOL_LOOP,         "计时", 0x9A9AFF, 0x3F3FD6, 12 },   /* 图标用自绘秒表 */
    { LV_SYMBOL_CALL,         "电话", 0x7BE87B, 0x1E9E1E, 13 },
    { LV_SYMBOL_SD_CARD,      "SD卡", 0x58D6C8, 0x1B8E85, 14 },
};
#define APP_CNT ((uint8_t)(sizeof(apps) / sizeof(apps[0])))

static const setting_def_t settings[] = {
    { LV_SYMBOL_BELL,       "闹钟",       "3 个",     0xFFD60A, 1 },
    { LV_SYMBOL_LIST,       "日历",       "12月",     0xBF5AF2, 11 },
    { LV_SYMBOL_VOLUME_MAX, "音量",       "62%",      0xFF375F, 2 },
    { LV_SYMBOL_BLUETOOTH,  "蓝牙",       "未连接",   0x0A84FF, 3 },
    { LV_SYMBOL_WIFI,       "无线网络",   "已连接",   0x0A84FF, 4 },
    { LV_SYMBOL_MUTE,       "麦克风",     "开启",     0xFF9F0A, 5 },
    { LV_SYMBOL_EYE_OPEN,   "亮度",       "40%",      0xBF5AF2, 6 },
    { LV_SYMBOL_LIST,       "日期与时间", "12月12日", 0x64D2FF, 9 },
    { LV_SYMBOL_REFRESH,    "系统更新",   "v1.0.0",   0x5E5CE6, 10 },
    { LV_SYMBOL_SETTINGS,   "关于本机",   "v1.0.0",   0x8E8E93, 7 },
    { LV_SYMBOL_WARNING,    "恢复出厂",   "",         0xFF453A, 8 },
};
#define SET_CNT ((uint8_t)(sizeof(settings) / sizeof(settings[0])))

/* 蜂窝网格的运行态（3×2 分页） */
static grid_item_t g_gi[APP_CNT];
static lv_coord_t  g_off_x;                          /* 横向轨道相对屏幕的偏移 */
static lv_coord_t  g_drag_x0, g_drag_y0;             /* 按下点 */
static lv_coord_t  g_off_x0;                         /* 按下瞬间的偏移 */
static bool        g_drag_on;
static int32_t     g_moved;                          /* 本次按下累计位移，用来区分点击/拖动 */
static uint8_t     g_click_guard;                    /* 1=本次手势滑动过，忽略随后的点击 */
#define UI_TAP_SLOP 14                               /* 点击容忍的单轴最大位移(px)：小于它才算点击；
                                                        用净位移而不是逐帧累加/两轴相加，避免触摸抖动把点击误判成拖动 */
static int32_t     g_vel_x;                          /* 松手瞬间的速度，用来区分快速轻扫 */
static lv_coord_t  g_last_px;                        /* 上一帧触点 */
static uint8_t     g_page;                           /* 当前页 0..GRID_PAGES-1 */
static lv_coord_t  g_page_target;                    /* 松手后的吸附目标 */
static bool        g_anim_on;                        /* 是否正在吸附动画 */
static lv_obj_t *  g_page_dots[GRID_PAGES];          /* 底部页点指示器 */
static uint8_t     g_mode = APPS_MODE_GRID;          /* 当前菜单风格 */
static lv_obj_t *  g_wheel_box;                      /* 轮盘容器（和网格互斥显示） */
static lv_obj_t *  g_mode_btn;                       /* 右上角风格切换按钮 */
static lv_timer_t *grid_tick_tmr;                    /* 仅松手吸附时才跑，常态不占 CPU */
static uint8_t     g_apps_ready;                     /* 1=App 页切屏动画已结束（SCREEN_LOADED）才允许点击 */

/* ---- 蓝牙音箱 / 音乐 ---- */
static lv_obj_t *  scr_pair;
static lv_obj_t *  scr_music;
static bool        bt_paired = false;                /* 手机连上后才让进播放页 */
static lv_timer_t *bt_poll_tmr;                      /* 轮询真实蓝牙连接数 */
static bool        bt_connected_prev;
extern void bt_connection_enable(void);
extern void bt_connection_disable(void);
extern void bt_connection_wake_restore(void);   /* 息屏唤醒快速恢复：直接可连接，不等 18s 自动回连 */
extern void bt_enter_pairing_mode(void);
extern const char *bt_get_local_name(void);
/* 蓝牙音乐信息（bt_music.c 维护） */
extern char bt_music_title[64];
extern char bt_music_artist[64];
extern char bt_remote_name[64];
extern u32  bt_music_total_ms;
extern u32  bt_music_pos_ms;
extern void bt_music_set_volume(int volume);
extern void bt_music_set_channel(u8 on);   /* 0=不允许蓝牙占用音频输出，1=蓝牙音源 */
extern u8 bt_music_channel_enabled(void);
extern int  get_app_music_volume(void);
static bool        pair_busy;                        /* 配对中，避免连点重复发起 */
static uint8_t     pair_from_settings;               /* 0=应用 / 1=设置 / 2=蓝牙子页，返回时回原页 */
static lv_obj_t *  pair_state_lbl;                   /* "等待连接 / 连接中 / 已连接" */
static lv_obj_t *  pair_card;                        /* 本机蓝牙名称卡片 */
static lv_obj_t *  pair_name_lbl;                    /* 卡片里的本机蓝牙名称 */
static lv_obj_t *  pair_hint_lbl;                    /* 配对页底部提示（取消配对后改文案） */
static volatile uint8_t pair_wait_tap;               /* 1=取消配对后等用户点卡片再开可发现 */
static lv_obj_t *  mus_cover;
static lv_obj_t *  mus_prog;
static lv_obj_t *  mus_time;
static lv_obj_t *  mus_play_sym;
static lv_obj_t *  mus_src_tag;                      /* 右上角音源选择：蓝牙 / SD卡 / 在线 */
static u8          mus_pref_bt;                      /* 用户上次选择的音源：0=SD卡 1=蓝牙 */
static int         sd_last_music_idx = -1;           /* 切走 SD 音源时记住的曲目，切回来继续放 */
static lv_obj_t *  mus_ttl;                          /* 顶部标题 */
static lv_obj_t *  mus_song_lbl;                     /* 歌曲名 */
static lv_obj_t *  mus_artist;                       /* 播放来源行 */
static lv_obj_t *  mus_ctrl;                         /* 控制区容器（3s 自动隐藏） */
static lv_timer_t *mus_ctrl_tmr;
static lv_timer_t *mus_sync_tmr;                     /* 蓝牙播放页 100ms 状态同步 */
static uint8_t     mus_cmd_pending;                  /* 1=刚发播放/暂停命令，等待手机状态确认 */
static uint8_t     mus_cmd_target;                   /* 期望的播放态 */
static uint32_t    mus_cmd_tick;
static bool        mus_ducking;                      /* AI 唤醒压低音量中 */
static uint8_t     mus_vol_save = 45;                /* ducking 前的音量 */
static bool        mus_playing = true;
/* 音频焦点：音乐（蓝牙/在线/后续 SD）的焦点持有与暂停恢复状态 */
static uint8_t     music_focus_held;                 /* 1=已请求 AUDIO_FOCUS_MUSIC */
static uint8_t     music_focus_paused;               /* 1=被高优先级暂停，释放后恢复 */
static uint32_t    music_focus_grace_until;          /* 恢复后等待手机回传播放态的时间戳 */
static int32_t     mus_pos = 0;                      /* 已播秒数 */
#define MUS_LEN 213
static int32_t     mus_total = 0;                    /* 当前曲目总秒数（0=未拿到，蓝牙显示 --:--） */
static uint32_t    mus_bt_pos_raw;                   /* 最近一次 AVRCP 上报的毫秒位置 */
static uint32_t    mus_bt_pos_tick;                  /* 收到该位置时的 lv_tick */
static uint8_t     mus_bt_pos_valid;
static int32_t     mus_bt_disp_pos = -1;             /* 当前已显示的秒数，避免重复刷新 */
static lv_timer_t *mus_bt_req_tmr;
static uint8_t     mus_bt_req_retry;                 /* 切歌后补拉次数 */
static uint32_t    mus_meta_poll_tick;               /* UI 兜底拉取 AVRCP 元数据的时间 */

/* ---- AI 语音助手 ---- */
#define AI_CY        106                             /* 中心圆核纵向位置（给底部字幕面板留空间） */
#define AI_CORE_D     54
typedef enum { AI_IDLE = 0, AI_LISTEN, AI_THINK, AI_REPLY } ai_state_t;

static lv_obj_t *  scr_ai;
static lv_obj_t *  ai_ripple[3];                     /* 收音涟漪 */
static lv_obj_t *  ai_core;                          /* 中心圆核 */
static lv_obj_t *  ai_state_lbl;                     /* 「在听」 */
static lv_obj_t *  ai_reply_lbl;                     /* 一句回复（旧布局，已隐藏） */
static lv_obj_t *  ai_wake_hint;                     /* 唤醒词提示（字幕面板空态显示） */
static lv_obj_t *  ai_sub_box;                       /* 底部对话字幕面板 */
static lv_obj_t *  ai_sub_user;                      /* 用户识别文本（一行） */
static lv_obj_t *  ai_sub_reply;                     /* AI 回答文本（两行，流式） */
static uint32_t    ai_sub_ver;                       /* 已同步的字幕版本号 */
static int         ai_sub_prog = 1000;               /* 上次显示时的回答播放进度 0..1000 */
static int         ai_reveal_bytes;                  /* 回答字幕已露出的 UTF-8 字节数（只增不减） */
static uint32_t    ai_ready_talking_since;           /* AI_LISTEN 且开麦状态下持续 READY 的起点 */
static lv_obj_t *  ai_dot[3];                        /* 思考三点 */
static lv_timer_t *ai_auto_tmr;                      /* 三态自动推进 */
static lv_obj_t *  ai_prev;                          /* 唤醒前的页面 */
static uint8_t     ai_state;
static uint32_t    ai_color = 0x0A84FF;              /* 当前平台主色 */
static uint8_t     ai_preempted;                     /* 1=被闹钟打断，等 agent 回空闲中 */

/* AI 平台：豆包 / 千问（京东暂时屏蔽），点顶部芯片即时切换 */
#define AI_PLATFORM_CNT 2
static uint8_t     ai_platform;                      /* 当前平台索引 */
static lv_obj_t *  ai_plat_pill[AI_PLATFORM_CNT];
static lv_obj_t *  ai_plat_lbl[AI_PLATFORM_CNT];
static uint8_t     ai_real;                          /* 1=已接真实语音 agent */
static uint8_t     ai_talking;                       /* 1=正在采集上行 */
static uint8_t     ai_kws_suspended;                 /* 1=已 aisp_suspend，退出时配对 resume */
static uint8_t     ai_session;                       /* 1=云端 agent/WS 已激活（仅一轮对话期间） */
static uint8_t     ai_listen_beep;                   /* 1=本次开麦前先播“叮咚”提示音 */
static uint8_t     ai_open_pending;                  /* 1=点对话缺网去配网，连上后回对话页 */
static uint8_t     ai_wake_start;                    /* 1=本次打开由唤醒词触发，就绪后直接听 */
static volatile uint8_t wake_word_req;               /* KWS 回调置位，LVGL 定时器消费 */
static uint8_t     local_wake_media_paused;          /* 1=SD,2=BT：唤醒小杰时暂停的音乐源，交互结束恢复 */
static lv_timer_t *ai_poll_tmr;                      /* 轮询 agent 真实状态 */
static const char *ai_plat_name(void);               /* 当前平台名（豆包/千问） */

/* ---- 息屏省电状态 ---- */
static volatile uint8_t screen_off;     /* 1=已息屏：背光关、LVGL 停止标脏/刷新（worker 线程也会读） */
static uint8_t screen_wake_bl_pending;  /* 1=已唤醒，等首帧整屏推完再开背光 */
static uint8_t screen_user_off_seen;    /* 1=检测到用户关机（USB 供电时 MCU 仍在跑） */
static uint8_t screen_modules_off;      /* 1=息屏已执行外设/业务关停（OTA 期间跳过） */
static uint8_t bt_off_by_screen;        /* 1=息屏时关了蓝牙，唤醒时恢复 */
static uint8_t screen_ai_was_active;    /* 1=息屏时停在 AI 页，唤醒需恢复云端连接 */
static uint8_t screen_music_kept;       /* 1=息屏时正在播放音乐（SD/蓝牙），保持播放不断开 */
static uint8_t screen_call_kept;        /* 1=息屏时有蓝牙来电/通话，保持蓝牙连接不断开 */
/* 息屏/唤醒时暂停/恢复的 LVGL 定时器句柄（wifi_status_tmr 在上方已声明） */
static lv_timer_t *photo_poll_tmr;
static lv_timer_t *bt_status_tmr;
static lv_timer_t *sd_status_tmr;
static lv_timer_t *idle_check_tmr;
static lv_timer_t *mus_tick_tmr;
static lv_timer_t *ota_poll_tmr;
static lv_timer_t *charge_poll_tmr;

/* ---- 息屏双击唤醒触摸状态 ---- */
static uint8_t  wake_touch_down;        /* 上一次触摸采样是否按下 */
static uint8_t  wake_touch_moved;       /* 本次按下期间位移是否超过阈值 */
static uint8_t  wake_touch_swallow;     /* 1=唤醒后这一下按住在抬手前不交给 LVGL */
static uint8_t  wake_tap_armed;         /* 1=息屏下已识别一次有效轻点，等待第二下 */
static uint32_t wake_down_ms;
static uint32_t wake_tap_ms;
static int      wake_down_x, wake_down_y;
static int      wake_tap_x, wake_tap_y;

/* ---- 设置：蓝牙子页 / WiFi 配网 / 关于本机 ---- */
static lv_obj_t *  scr_bt;
static uint8_t     bt_from_settings = 1;              /* 1=设置进来，0=应用进来，返回时回原页 */
static uint8_t     wifi_from_settings = 1;            /* 1=设置进来，0=应用进来，返回时回原页 */
static lv_obj_t *  scr_wifi;
static lv_obj_t *  scr_wifi_pass;
static lv_obj_t *  scr_wifi_state;
static lv_obj_t *  scr_about;

static lv_obj_t *  bt_switch;                        /* 蓝牙总开关 */
static lv_obj_t *  bt_state_lbl;                     /* 「蓝牙已开启 / 已关闭」 */
static lv_obj_t *  bt_local_name_lbl;                /* 本机蓝牙名称 */
static lv_obj_t *  bt_local_sub_lbl;                 /* 本机蓝牙状态小字 */
static lv_obj_t *  bt_paired_title_lbl;              /* 「已配对设备」小标题 */
static lv_obj_t *  bt_paired_card;                   /* 已配对设备卡片（有配对记录才显示） */
static lv_obj_t *  bt_paired_name_lbl;               /* 已配对设备名（无名称时显示 MAC） */
static lv_obj_t *  bt_paired_sub_lbl;                /* 已连接 / 已配对 · 未连接 */
static lv_obj_t *  bt_unpair_btn;                    /* 取消配对按钮（有配对才显示） */
static uint8_t     bt_dev_paired;                    /* 1=VM 远端设备库里有有效配对记录 */
static uint8_t     bt_dev_mac[6];                    /* 已配对设备地址 */
static uint8_t     bt_vm_ready;                      /* 1=btstack 已初始化，可查询 VM 配对库 */
static uint8_t     bt_conn_idx = 0;                  /* 当前连接设备下标，0xFF = 未连接 */
static volatile uint8_t bt_unpair_busy;              /* 1=解除配对清理线程进行中 */
static volatile uint8_t bt_unpair_done;              /* 清理线程完成，等 UI 轮询收尾 */
static volatile uint8_t bt_unpair_left;              /* 清理后 VM 里剩余记录数（应为 0） */

static lv_obj_t *  wifi_switch;
static lv_obj_t *  wifi_state_lbl;
static lv_obj_t *  wifi_conn_row;
static lv_obj_t *  wifi_conn_name;                   /* 已连接 SSID */
static lv_obj_t *  wifi_conn_sub;                    /* 已连接状态小字 */
static lv_obj_t *  wifi_scan_lbl;
static lv_obj_t *  wifi_list;                        /* 扫描结果滚动列表 */
#define WIFI_AP_MAX 20
#define WIFI_LIST_X 20
#define WIFI_LIST_W 256
#define WIFI_ROW_H 38
#define WIFI_ROW_PITCH 42
static char        wifi_ap_ssid[WIFI_AP_MAX][33];
static uint8_t     wifi_ap_auth[WIFI_AP_MAX];        /* WIFI_AUTH_MODE_*：开放网络不需要输密码 */
static uint8_t     wifi_ap_cnt;
static uint8_t     wifi_on_pending;                  /* 刚点开开关，等 wifi_is_on 生效 */
static uint8_t     wifi_on_prev;                     /* 上次同步的射频开关状态 */
static uint8_t     wifi_reconfig_active;             /* 1=重新配网中：忽略旧 WiFi 连接状态 */
static lv_timer_t *wifi_scan_tmr;
static lv_timer_t *wifi_conn_tmr;
static lv_timer_t *wifi_status_tmr;
static uint32_t    wifi_conn_t0;
static lv_obj_t *  wifi_pass_title;                  /* 密码页：SSID 标题 */
static lv_obj_t *  wifi_pass_txt;                    /* 密码页：密码文本（末位明文，其余圆点） */
static lv_obj_t *  wifi_pass_fld;                    /* 密码页：密码条容器 */
static lv_obj_t *  wifi_kb_key[4][10];               /* 密码页：软键盘 4 行 × 最多 10 键 */
static lv_obj_t *  wifi_kb_lbl[4][10];               /* 密码页：按键文字 */
static uint8_t     wifi_kb_cnt[4];                   /* 每行实际键数 */
static lv_obj_t *  wifi_st_title;                    /* 连接态屏：主标题 */
static lv_obj_t *  wifi_st_sub;                      /* 连接态屏：副标题 */
static lv_obj_t *  wifi_st_ring;                     /* 连接态屏：圆形底 */
static lv_obj_t *  wifi_st_sym;                      /* 连接态屏：中心符号（对勾 / 叉） */
static lv_obj_t *  wifi_st_spin;                     /* 连接态屏：转圈 */
static lv_obj_t *  wifi_st_btns;                     /* 连接态屏：重试 / 返回 */
static char        wifi_cur_ssid[32];                /* 当前 / 目标 SSID */
static uint8_t     wifi_cur_auth;                    /* 目标 AP 的认证方式（决定密码长度校验） */
static const char *wifi_st_err = "请检查密码后重试";  /* 连接失败原因（连接态页面展示） */
static char        wifi_pass_buf[64];                /* 已输入密码（ASCII） */
static uint8_t     wifi_pass_len;                    /* 已输入密码位数 */
static uint8_t     wifi_pass_editing;                /* 1=正在密码页选网输入，状态轮询不得覆盖 wifi_cur_ssid */
static uint8_t     wifi_kb_layer;                    /* 0/1=字母 2=数字 3~5=符号页 */
static uint8_t     wifi_kb_caps;                     /* 1=下一位大写 */
static uint8_t     wifi_st;                          /* 0=连接中 1=成功 2=失败 */
static bool        bt_switch_on = true;              /* 蓝牙总开关状态 */

/* 屏幕亮度：10 挡（10%~100%，每挡 10%），默认 40%（index 3）。
 * 硬件背光只有开/关，这里用顶层黑色遮罩的透明度做真实可见的软件调光。 */
#define BRIGHT_LEVEL_CNT      10
#define BRIGHT_LEVEL_DEFAULT  3
static uint8_t     bright_level = BRIGHT_LEVEL_DEFAULT;
static lv_obj_t *  bright_ovl;

/* ---- 闹钟 ---- */
#define ALARM_CNT       4
#define ALARM_REP_NONE  0
#define ALARM_REP_WORK  1
#define ALARM_REP_DAILY 2
#define ALARM_REP_CUSTOM 3

typedef struct {
    uint8_t hh, mm;
    uint8_t rep;            /* 0=不重复 1=工作日 2=每天 3=自定义 */
    uint8_t ring;           /* 0=经典 1=轻柔 2=清晨 3=鸟鸣 */
    uint8_t days;           /* 自定义：bit0=周一 .. bit6=周日 */
    bool    used;
    bool    on;
} alarm_t;

static alarm_t alarms[ALARM_CNT] = {
    {  7, 30, ALARM_REP_WORK,  0, 0x1F, true,  true  },
    {  9,  0, ALARM_REP_DAILY, 2, 0x7F, true,  true  },
    { 18, 45, ALARM_REP_NONE,  3, 0x00, true,  false },
    {  7,  0, ALARM_REP_NONE,  0, 0x00, false, false },   /* 预留给「新增」 */
};

static const char * alarm_rep_names[4] = { "不重复", "工作日", "每天", "自定义" };
static const char * ring_names[4]      = { "经典", "轻柔", "清晨", "鸟鸣" };
static const char * week_cn[7]         = { "一", "二", "三", "四", "五", "六", "日" };

/* 闹钟配置持久化（VM_STORY_ALARM_INDEX）：显式序列化，避免结构体 bool/padding 差异 */
#define ALARM_CFG_MAGIC     0x5A
#define ALARM_CFG_VERSION   1
typedef struct {
    u8 hh, mm;
    u8 rep;
    u8 ring;
    u8 days;
    u8 used;
    u8 on;
} alarm_rec_t;

typedef struct {
    u8 magic;
    u8 version;
    u8 count;
    u8 reserved;
    alarm_rec_t list[ALARM_CNT];
} alarm_cfg_t;

static int alarm_cfg_valid(const alarm_cfg_t *cfg)
{
    if(cfg->magic != ALARM_CFG_MAGIC || cfg->version != ALARM_CFG_VERSION ||
       cfg->count != ALARM_CNT) {
        return 0;
    }
    for(u8 i = 0; i < ALARM_CNT; i++) {
        const alarm_rec_t *r = &cfg->list[i];
        if(r->hh > 23 || r->mm > 59 || r->rep > ALARM_REP_CUSTOM || r->ring >= 4) {
            return 0;
        }
        if(r->used > 1 || r->on > 1) {
            return 0;
        }
        if(r->days & ~0x7F) {
            return 0;
        }
    }
    return 1;
}

static void alarm_save_cfg(void)
{
    alarm_cfg_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.magic   = ALARM_CFG_MAGIC;
    cfg.version = ALARM_CFG_VERSION;
    cfg.count   = ALARM_CNT;
    for(u8 i = 0; i < ALARM_CNT; i++) {
        cfg.list[i].hh   = alarms[i].hh;
        cfg.list[i].mm   = alarms[i].mm;
        cfg.list[i].rep  = alarms[i].rep;
        cfg.list[i].ring = alarms[i].ring;
        cfg.list[i].days = alarms[i].days;
        cfg.list[i].used = alarms[i].used ? 1 : 0;
        cfg.list[i].on   = alarms[i].on ? 1 : 0;
    }
    int n = syscfg_write(VM_STORY_ALARM_INDEX, &cfg, sizeof(cfg));
    if(n != (int)sizeof(cfg)) {
        printf("[ALARM] save cfg fail n=%d size=%u\n", n, (unsigned)sizeof(cfg));
    }
}

static void alarm_load_cfg(void)
{
    alarm_cfg_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    int n = syscfg_read(VM_STORY_ALARM_INDEX, &cfg, sizeof(cfg));
    if(n == (int)sizeof(cfg) && alarm_cfg_valid(&cfg)) {
        for(u8 i = 0; i < ALARM_CNT; i++) {
            alarms[i].hh   = cfg.list[i].hh;
            alarms[i].mm   = cfg.list[i].mm;
            alarms[i].rep  = cfg.list[i].rep;
            alarms[i].ring = cfg.list[i].ring;
            alarms[i].days = cfg.list[i].days;
            alarms[i].used = cfg.list[i].used ? true : false;
            alarms[i].on   = cfg.list[i].on ? true : false;
        }
        printf("[ALARM] cfg loaded (%u)\n", (unsigned)sizeof(cfg));
    } else {
        printf("[ALARM] no saved cfg (n=%d), use defaults\n", n);
    }
}

static lv_obj_t * scr_alarm;
static lv_obj_t * scr_alarm_edit;
static lv_obj_t * scr_ring;
static lv_obj_t * scr_alarm_ring;

/* 列表页 */
static lv_obj_t * alarm_row[ALARM_CNT];
static lv_obj_t * alarm_row_time[ALARM_CNT];
static lv_obj_t * alarm_row_sub[ALARM_CNT];
static lv_obj_t * alarm_row_sw[ALARM_CNT];
static uint8_t    alarm_from_settings;          /* 1 = 从设置进来，返回回设置 */

/* 编辑页：一份草稿，点「存储」才写回 alarms[] */
static uint8_t    alarm_edit_idx;               /* ALARM_CNT = 新增 */
static uint8_t    ed_hh, ed_mm, ed_rep, ed_ring, ed_days;
static bool       ed_on;
static wheel_t    wheel_hh, wheel_mm;
static lv_obj_t * alarm_edit_title;
static lv_obj_t * alarm_rep_val;
static lv_obj_t * alarm_ring_val;
static lv_obj_t * alarm_edit_sw;
static lv_obj_t * alarm_day_chip[7];
static lv_obj_t * alarm_day_row;

/* 铃声页 */
static lv_obj_t * ring_check[4];

/* 到点响铃页 */
static lv_obj_t * alarm_ring_time_lbl;
static lv_obj_t * alarm_ring_sub_lbl;
static lv_obj_t * alarm_ring_bell;
static uint8_t    alarm_ring_idx;                    /* 当前响铃的闹钟 */
static uint32_t   alarm_last_fire_tick;              /* 上次响铃时刻，避免同一分钟内重复触发 */
static uint32_t   alarm_warn_tick;                   /* 上次「即将响铃」提示时刻 */
static lv_obj_t * alarm_ring_prev;                   /* 响铃前所在页面，停止后回去 */
static lv_timer_t *alarm_snooze_tmr;                 /* 「稍后再响」一次性定时器 */
static lv_obj_t * alarm_add_row;                     /* 列表底部「新增闹钟」 */
static uint8_t    alarm_ringing;                     /* 1=闹钟音/页正在响 */
static int8_t     alarm_pending_after_call = -1;     /* 通话中到点的闹钟，挂断后补响 */

/* ---- 蓝牙 HFP 来电 / 通话 ---- */
static lv_obj_t * call_title_lbl;
static lv_obj_t * call_state_lbl;
static lv_obj_t * call_num_lbl;
static lv_obj_t * call_reject_btn;
static lv_obj_t * call_reject_lbl;
static lv_obj_t * call_answer_btn;
static lv_obj_t * call_answer_lbl;
static lv_obj_t * call_prev_scr;                     /* 来电前页面，挂断/拒接后返回 */
static uint8_t    call_last_status = BT_CALL_HANGUP;
static uint8_t    call_ringing;                      /* 1=本地来电铃声正在播放 */

/* ---- 日期与时间设置 ---- */
static lv_obj_t * dt_val_lbl[5];                     /* 年/月/日/时/分 */

/* ---- 日历 ---- */
static lv_obj_t * scr_calendar;
static int        cal_year, cal_month;               /* 当前翻到的年月 */
static lv_obj_t * cal_month_lbl;
static lv_obj_t * cal_cell[42];                      /* 6 行 × 7 列 */
static lv_obj_t * cal_day_lbl[42];

/* ---- 系统升级 ---- */
static lv_obj_t * ota_icon;                          /* 圆底图标 */
static lv_obj_t * ota_icon_sym;                      /* 圆底内的符号 */
static lv_obj_t * ota_cur_lbl;                       /* 当前版本行 */
static lv_obj_t * ota_ver_lbl;                       /* 新版本行 */
static lv_obj_t * ota_state_lbl;
static lv_obj_t * ota_prog;
static lv_obj_t * ota_btn_lbl;
static uint8_t    ota_step;                          /* OTA_STEP_* 见 4.2 */
static char       ota_server_ver[16];                /* 检查到的新版本号 */
static char       ota_fail_msg[48];
static uint8_t    ota_checked;                       /* 已检查到可升级版本 */
static uint8_t    ota_fail_stage;                    /* 0=检查失败 1=下载失败 */
static int        ota_pct_shown;
static uint8_t    ota_check_retry;                   /* 检查失败自动重试一次 */
static uint8_t    ota_bt_paused;                     /* 1=检查阶段暂停了蓝牙音乐 */
static uint8_t    ota_sd_paused;                     /* 1=检查阶段暂停了 SD 本地音乐 */
static uint8_t    ota_bt_off;                        /* 1=下载阶段关闭了蓝牙，退出/失败后恢复 */
static uint8_t    ota_ui_only;                       /* 1=仅界面资源（UIPACKRES）更新 */
static uint8_t    ota_auto_pending;                  /* 1=OTA 升级后自动检查/下载资源 */

/**********************
 *      前置声明
 **********************/
static void build_boot_screen(void);
static void build_clock_screen(void);
static void build_apps_screen(void);
static void build_settings_screen(void);
static void build_datetime_screen(void);
static void build_calendar_screen(void);
static void calendar_open(void);
static void build_ota_screen(void);
static void build_photos_screen(void);
static void build_photo_view_screen(void);
static void build_sd_files_screen(void);
static void build_txt_view_screen(void);
static void sd_files_open(void);
static void build_sw_screen(void);
static void build_phone_screen(void);
static void build_call_screen(void);
static void call_poll_cb(lv_timer_t * t);
static void call_ui_refresh(void);
static void call_ringtone_start(void);
static void call_ringtone_stop(void);
static void alarm_abort_for_call(void);
static void photos_open(void);
static void sw_open(void);
static void phone_open(void);
static void build_pair_screen(void);
static void build_bt_screen(void);
static void build_wifi_screen(void);
static void build_wifi_pass_screen(void);
static void build_wifi_state_screen(void);
static void build_about_screen(void);
static lv_obj_t * alarm_make_switch(lv_obj_t * parent);
static void settings_value_refresh(void);
static void dt_sync(void);
static void bt_refresh(void);
static void wifi_refresh(void);
static void wifi_state_apply(void);
static void wifi_scan_start(void);
static void wifi_scan_stop(void);
static void wifi_layout_refresh(void);
static void wifi_connect_start(void);
static void wifi_status_poll_cb(lv_timer_t * t);
static void ai_kws_suspend(void);
static void ai_kws_resume(void);
static void ai_preempt_for_alarm(void);
static void ai_preempt_for_call(void);
static void music_focus_sync(void);
static void ota_state_apply(void);
static void ota_begin_check(void);
static void ota_begin_download(void);
static void ota_open(void);
static void ota_auto_after_upgrade(void);
static void music_stop_all(void);
static void call_ringtone_stop(void);
static void wifi_open_pass(const char * ssid);
static void ai_voice_stop(void);
static void wifi_clear_provision(void);
static void build_music_screen(void);
static void build_cc_screen(void);
static void cc_open(void);
static void build_notif_screen(void);
static void notif_open(void);
static void notif_dot_cb(lv_event_t * e);
static void build_charge_screen(void);
static void charge_open(void);
#if WATCH_SHOT
static void charge_set_low(bool low);
#endif
static void build_alarm_list_screen(void);
static void build_alarm_edit_screen(void);
static void build_ring_screen(void);
static void build_alarm_ring_screen(void);
static void alarm_open(void);
static void alarm_edit_open(uint8_t idx);
static void ring_open(void);
static void alarm_ring_open(void);
static void alarm_ring_leave(void);
static void alarm_list_refresh(void);
static void act_alarm(void);
static void music_open(void);
static void mus_bt_sync(void);
static void mus_sd_sync(void);
static void mus_sync_cb(lv_timer_t * t);
static void mus_refresh(void);
static void music_enter(ui_src_t src);
static void mus_src_select(ui_src_t want);
static void mus_ctrl_show(void);
static void clock_refresh(void);
static void clock_analog_update(int32_t total_min, int32_t sec);
static void clock_seconds_refresh(int32_t sec);
static void grid_refresh(void);
static void grid_tick_start(void);
static void grid_tick_cb(lv_timer_t * t);
static void toast_show(const char * txt);
static void build_ai_screen(void);
static void watch_ui_local_bubble_show(const char *txt, uint32_t ms);
static void watch_ui_local_bubble_hide(void);
static void local_media_pause_for_wake(void);
static void local_media_resume_after_wake(void);static void ai_close(void);
static void screen_enter_off(void);
static void screen_music_stop(void);
static void screen_off_worker_task(void *p);
void watch_ui_ai_open(void);

/* 亮度 / 音量联动 */
static void bright_apply(void);
static uint8_t bright_pct(void);
static void cc_sync_state(void);
static void cc_bright_refresh(void);
void watch_ui_volume_changed(void);
#if WATCH_SHOT
static void wshot_cb(lv_timer_t * t);
static void wdump(wheel_t * w, const char * path);
#endif

/**********************
 *      轮盘核心
 **********************/
static void wheel_update(wheel_t * w)
{
    lv_coord_t h = lv_obj_get_height(w->cont);
    lv_coord_t cw = lv_obj_get_width(w->cont);
    if(h <= 0) return;

    const int32_t cy   = h / 2;
    const int32_t half = h / 2;

    /* 纯垂直列表（设置页）：普通滚动列表，不居中锁定、不等分吸附、不高亮单个条目。
       pos 即列表滚动偏移：0=第一项贴上边沿，max_pos=最后一项贴下边沿。 */
    if(w->plain) {
        int32_t content_h = (int32_t)(w->cnt - 1) * w->pitch + w->item_h;
        int32_t max_scroll = content_h - (int32_t)h;
        if(max_scroll < 0) max_scroll = 0;
        w->max_pos = max_scroll;
        if(w->pos < 0) w->pos = 0;
        if(w->pos > max_scroll) w->pos = max_scroll;

        for(uint16_t i = 0; i < w->cnt; i++) {
            lv_obj_t *it = lv_obj_get_child(w->cont, i);
            if(it == NULL) break;
            int32_t top = (int32_t)i * w->pitch - w->pos;
            int32_t bottom = top + w->item_h;
            uint8_t hide = (bottom <= 0 || top >= h) ? 1 : 0;
            if(hide) {
                if(!lv_obj_has_flag(it, LV_OBJ_FLAG_HIDDEN))
                    lv_obj_add_flag(it, LV_OBJ_FLAG_HIDDEN);
                continue;
            }
            if(lv_obj_has_flag(it, LV_OBJ_FLAG_HIDDEN))
                lv_obj_clear_flag(it, LV_OBJ_FLAG_HIDDEN);

            lv_obj_set_pos(it, (cw - lv_obj_get_width(it)) / 2, (lv_coord_t)top);
            /* 确保没有任何缩放/透明残留（设置页从不做菜单缩放） */
            if(lv_obj_get_style_transform_zoom(it, 0) != 256)
                lv_obj_set_style_transform_zoom(it, 256, 0);
            if(lv_obj_get_style_opa(it, 0) != LV_OPA_COVER)
                lv_obj_set_style_opa(it, LV_OPA_COVER, 0);
        }
        return;
    }

    /* 环形轮盘：运动时保留缩放特效的轮盘用快速最近邻 transform 混合，
       停稳后切回抗锯齿并重绘一次（否则静止画面会保留锯齿缩放）。 */
    uint8_t need_redraw = 0;
    if(w->keep_fx) {
        if(w->moving) {
            lv_sw_transform_no_aa = 1;
        } else if(lv_sw_transform_no_aa) {
            lv_sw_transform_no_aa = 0;
            need_redraw = 1;
        }
    }

    /* 窗口模式下用来判断"谁是当前中心项" */
    const int32_t ni   = (w->pos + w->pitch / 2) / w->pitch;

    /* 半径：让 ±spread 度正好落在屏幕上下边缘 */
    const int32_t sin_s = lv_trigo_sin(w->spread);
    const int32_t cos_s = lv_trigo_cos(w->spread);
    int32_t R = (sin_s > 0) ? (int32_t)half * 32767 / sin_s : half;

    for(uint16_t i = 0; i < w->cnt; i++) {
        lv_obj_t *it = lv_obj_get_child(w->cont, i);
        if(it == NULL) break;

        /* 这一项在"未变形"时离中心多远（pos = 0 时第 0 项正好居中） */
        int32_t d = (int32_t)i * w->pitch - w->pos;

        /* 窗口模式：超出中心 ±win 的项直接隐藏，避免画到容器外面 */
        uint8_t hide = 0;
        if(w->win) {
            int32_t dd = (int32_t)i - ni;
            if(dd < 0) dd = -dd;
            if(dd > (int32_t)w->win) hide = 1;
        }

        int32_t t = d * 1000 / half;                 /* 到边缘 = ±1000 */
        if(t > 1150) t = 1150;
        if(t < -1150) t = -1150;

        int32_t ang = t * w->spread / 1000;          /* ±spread 度 */
        int32_t s   = lv_trigo_sin((int16_t)ang);
        int32_t c   = lv_trigo_cos((int16_t)ang);

        /* 圆柱投影：纵向 sin 分布 —— 中间间距大，两端挤在一起 */
        int32_t y = cy + (int32_t)R * s / 32767;

        /* 窗口模式：把相邻项夹进容器可视区，形成"上一项/下一项"的小字提示 */
        if(w->win) {
            lv_coord_t lo_y = w->item_h / 2 + 1;
            lv_coord_t hi_y = h - w->item_h / 2 - 1;
            if(y < lo_y) y = lo_y;
            if(y > hi_y) y = hi_y;
        }

        /* 已经转到背面的项 / 完全在容器外的项：HIDDEN 隐藏（只在状态变化时改 flag），
           避免像以前那样每帧对所有项（闹钟滚轮有 60 项）反复写 opa/zoom 触发标脏 */
        if(LV_ABS(t) > 1100) hide = 1;
        if(!w->win && (y + w->item_h <= 0 || y - w->item_h >= h)) hide = 1;

        if(hide) {
            if(!lv_obj_has_flag(it, LV_OBJ_FLAG_HIDDEN))
                lv_obj_add_flag(it, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        if(lv_obj_has_flag(it, LV_OBJ_FLAG_HIDDEN))
            lv_obj_clear_flag(it, LV_OBJ_FLAG_HIDDEN);

        /* 近大远小：cos 映射到 [zoom_min, zoom_max]，再平方一次让落差更明显 */
        int32_t k = (c - cos_s) * 1000 / (32767 - cos_s);
        if(k < 0) k = 0;
        if(k > 1000) k = 1000;
        k = k * k / 1000;

        int32_t zoom = w->zoom_min + (w->zoom_max - w->zoom_min) * k / 1000;
        int32_t opa  = w->opa_min + (255 - (int32_t)w->opa_min) * k / 1000;

        /* 不保留特效的轮盘（闹钟滚轮）运动期间降级为固定尺寸+不透明；
           应用轮盘 keep_fx=1，运动中也保留缩放/透明（混合走快速最近邻）。 */
        if(w->moving && !w->keep_fx) {
            zoom = 256;
            opa  = LV_OPA_COVER;
        }

        lv_obj_set_pos(it, (cw - lv_obj_get_width(it)) / 2, y - w->item_h / 2);
        if(lv_obj_get_style_transform_zoom(it, 0) != zoom)
            lv_obj_set_style_transform_zoom(it, zoom, 0);
        if(lv_obj_get_style_opa(it, 0) != (lv_opa_t)opa)
            lv_obj_set_style_opa(it, (lv_opa_t)opa, 0);

        if(w->hl) {
            /* 中间那项底色提亮（越靠中心越亮），形成"选中"感 */
            lv_color_t nc = lv_color_mix(lv_color_hex(w->hl), C_BG, (uint8_t)(255 * k / 1000));
            if(lv_obj_get_style_bg_color(it, 0).full != nc.full)
                lv_obj_set_style_bg_color(it, nc, 0);
        }
    }

    if(need_redraw) lv_obj_invalidate(w->cont);
}

static void wheel_anim_cb(void * var, int32_t v)
{
    wheel_t * w = (wheel_t *)var;
    w->pos = v;
    wheel_update(w);
}

static void wheel_snap_ready(lv_anim_t * a)
{
    wheel_t * w = (wheel_t *)a->var;
    if(w == NULL) return;
    w->moving = 0;
    wheel_update(w);        /* 停稳后恢复近大远小/透明度样式 */
}

static void wheel_snap(wheel_t * w, int32_t extra)
{
    int32_t p = w->pos + extra;
    int32_t target = ((p + w->pitch / 2) / w->pitch) * w->pitch;

    if(target < 0) target = 0;
    if(target > w->max_pos) target = w->max_pos;
    if(target == w->pos) {
        if(w->moving) {
            w->moving = 0;
            wheel_update(w);
        }
        return;
    }

    lv_anim_del(w, NULL);
    w->moving = 1;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, w);
    lv_anim_set_values(&a, w->pos, target);
    /* 有惯性时给足时间，收尾仍是 ease_out，不会冲过头再弹回；
       垂直菜单吸附时间短一些，跟手不拖沓 */
    lv_anim_set_time(&a, w->plain ? (extra != 0 ? 200 : 160)
                                  : (extra != 0 ? 320 : 260));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, wheel_anim_cb);
    lv_anim_set_ready_cb(&a, wheel_snap_ready);
    lv_anim_start(&a);
}

static void wheel_pressed_cb(lv_event_t * e)
{
    wheel_t * w = (wheel_t *)lv_event_get_user_data(e);

    lv_indev_t * indev = lv_event_get_indev(e);
    if(indev == NULL) indev = lv_indev_get_act();
    if(w == &wheel_apps && !g_apps_ready) {
        /* App 页切屏动画期间按下的触摸：等抬手再释放，避免 LOADED 后误开列表项 */
        if(indev) lv_indev_wait_release(indev);
        return;
    }

    w->drag = 0;
    w->vel  = 0;
    w->last_move_tick = lv_tick_get();
    w->click_guard = w->moving ? 1 : 0;   /* 吸附动画中途按下只当作“抓停”，不触发点击 */
    if(indev) {
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        w->press_x = (int16_t)p.x;
        w->press_y = (int16_t)p.y;
    }
    lv_anim_del(w, NULL);
}

static void wheel_drag_cb(lv_event_t * e)
{
    wheel_t * w = (wheel_t *)lv_event_get_user_data(e);
    lv_indev_t * indev = lv_indev_get_act();
    if(indev == NULL) return;

    /* 用相对按下点的净位移判断是否拖动：不能逐帧累加 |v.y|，
       手指按压时 1~2px 的采样抖动累加几十帧就会超过门限，导致点击全被吞掉 */
    {
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        int32_t dx = (int32_t)p.x - (int32_t)w->press_x;
        int32_t dy = (int32_t)p.y - (int32_t)w->press_y;
        if(dx < 0) dx = -dx;
        if(dy < 0) dy = -dy;
        w->drag = (dx > dy) ? dx : dy;
        if(w->drag > UI_TAP_SLOP) w->click_guard = 1;
    }

    lv_point_t v;
    lv_indev_get_vect(indev, &v);
    if(v.y == 0) return;

    int32_t np = w->pos - v.y;
    if(np < 0) np = 0;
    if(np > w->max_pos) np = w->max_pos;

    /* 速度按真实时间归一化到「像素/10ms」并做低通平滑。
       原来直接把单次采样 delta 当速度（且停顿期间不清零），轻度滑动后只要
       最后一下采样偏大，松手就会惯性多跳 2~3 格。 */
    uint32_t now = lv_tick_get();
    uint32_t dt = now - w->last_move_tick;
    if(dt == 0) dt = 1;
    if(dt > 100) {
        /* 停顿后重新起手：速度历史清零，不能拿停顿前的速度做惯性 */
        w->vel = 0;
        dt = 100;
    }
    int32_t inst = (int32_t)((-v.y * 10) / (int32_t)dt);
    if(inst > 60) inst = 60;
    if(inst < -60) inst = -60;
    w->vel = (w->vel + inst) / 2;
    w->last_move_tick = now;

    w->pos = np;
    if(!w->moving) w->moving = 1;
    wheel_update(w);
}

static void wheel_released_cb(lv_event_t * e)
{
    wheel_t * w = (wheel_t *)lv_event_get_user_data(e);

    /* 松手时再按总位移兜底：触摸采样可能漏掉最后一次 PRESSING，
       只靠累计 drag 会漏判快速滑动导致松手误触。 */
    lv_indev_t * indev = lv_event_get_indev(e);
    if(indev == NULL) indev = lv_indev_get_act();
    if(indev) {
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        int32_t dx = (int32_t)p.x - (int32_t)w->press_x;
        int32_t dy = (int32_t)p.y - (int32_t)w->press_y;
        if(dx < 0) dx = -dx;
        if(dy < 0) dy = -dy;
        int32_t dm = (dx > dy) ? dx : dy;
        if(dm > w->drag) w->drag = dm;
        if(w->drag > UI_TAP_SLOP) w->click_guard = 1;
    }

    /* 设置页普通列表：松手就停在当前位置，不吸附居中、不做惯性跳格；
       越界时直接夹在首/尾（第一项贴上边沿、最后一项贴下边沿）。 */
    if(w->plain) {
        if(w->pos < 0) w->pos = 0;
        if(w->pos > w->max_pos) w->pos = w->max_pos;
        w->moving = 0;
        wheel_update(w);
        return;
    }

    /* 松手前已经停顿超过 80ms：不产生惯性，只吸附到最近项 */
    int32_t vel = w->vel;
    if((uint32_t)(lv_tick_get() - w->last_move_tick) > 80) vel = 0;

    /* 环形轮盘保持原来的 2 格惯性上限 */
    int32_t extra = vel * 6;
    if(extra >  w->pitch * 2) extra =  w->pitch * 2;
    if(extra < -w->pitch * 2) extra = -w->pitch * 2;

    wheel_snap(w, extra);
}

static void wheel_init(wheel_t * w, lv_obj_t * cont, lv_coord_t pitch, lv_coord_t item_h,
                       uint16_t cnt, int16_t zmax, int16_t zmin, lv_opa_t opa_min, uint32_t hl)
{
    w->cont     = cont;
    w->pitch    = pitch;
    w->item_h   = item_h;
    w->cnt      = cnt;
    w->zoom_max = zmax;
    w->zoom_min = zmin;
    w->opa_min  = opa_min;
    w->hl       = hl;
    w->spread   = WHEEL_SPREAD;
    w->pos      = 0;
    w->drag     = 0;
    w->vel      = 0;
    w->last_move_tick = 0;
    w->press_x  = 0;
    w->press_y  = 0;
    w->click_guard = 0;
    w->moving   = 0;
    w->keep_fx  = 0;
    w->plain    = 0;
    w->max_pos  = (int32_t)(cnt - 1) * pitch;

    /* 先把布局算出来，否则 lv_obj_get_width/height 还是 0，摆位会全错 */
    lv_obj_update_layout(cont);

    lv_obj_add_event_cb(cont, wheel_pressed_cb, LV_EVENT_PRESSED, w);
    lv_obj_add_event_cb(cont, wheel_drag_cb, LV_EVENT_PRESSING, w);
    lv_obj_add_event_cb(cont, wheel_released_cb, LV_EVENT_RELEASED, w);
    lv_obj_add_event_cb(cont, wheel_released_cb, LV_EVENT_PRESS_LOST, w);
}

/**********************
 *      提示气泡
 **********************/
/* 统一走全局窄浮条（顶部，2.5s 自动消失，非阻断） */
static void toast_show(const char * txt)
{
    speaker_toast(txt);
}

/**********************
 *      屏幕亮度（软件调光）
 **********************/
static uint8_t bright_pct(void)
{
    return (uint8_t)(((bright_level % BRIGHT_LEVEL_CNT) + 1) * 100 / BRIGHT_LEVEL_CNT);
}

/* 硬件背光只有开/关，没有 PWM 亮度；用顶层黑色遮罩做真实可见的调光。
 * 遮罩不接收触摸，事件仍然落到下面的页面。 */
static void bright_apply(void)
{
    const lv_opa_t opa = (lv_opa_t)(((100 - bright_pct()) * 255) / 100);

    if(bright_ovl == NULL) {
        bright_ovl = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(bright_ovl);
        lv_obj_set_size(bright_ovl, UI_W, UI_H);
        lv_obj_set_pos(bright_ovl, 0, 0);
        lv_obj_set_style_bg_color(bright_ovl, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(bright_ovl, LV_OPA_TRANSP, 0);
        lv_obj_clear_flag(bright_ovl, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    }

    lv_obj_set_style_bg_opa(bright_ovl, opa, 0);
    if(opa == 0) lv_obj_add_flag(bright_ovl, LV_OBJ_FLAG_HIDDEN);
    else         lv_obj_clear_flag(bright_ovl, LV_OBJ_FLAG_HIDDEN);

    /* 让 GIF 背景的反向抖动适配当前遮罩 alpha，避免调光后出现色带 */
    ai_bg_set_dim_opa((uint8_t)opa);
}

/* ---------- 亮度浮层（进度条 + 步进按钮） ---------- */
static lv_obj_t *  bri_ovl;
static lv_obj_t *  bri_slider;
static lv_obj_t *  bri_val_lbl;
static lv_timer_t *bri_ovl_tmr;
static uint8_t     bri_ovl_syncing;
static uint8_t     bri_ovl_pressing;

static void bright_set_level(uint8_t level)
{
    if(level >= BRIGHT_LEVEL_CNT) level = BRIGHT_LEVEL_CNT - 1;
    if(bright_level == level) return;
    bright_level = level;
    bright_apply();
    settings_value_refresh();
    cc_bright_refresh();
}

static void bri_ovl_hide_cb(lv_timer_t * t)
{
    lv_timer_del(t);
    bri_ovl_tmr = NULL;
    if(bri_ovl && !bri_ovl_pressing) {
        lv_obj_add_flag(bri_ovl, LV_OBJ_FLAG_HIDDEN);
    }
}

static void bri_ovl_restart_timer(void)
{
    if(bri_ovl_tmr) lv_timer_del(bri_ovl_tmr);
    bri_ovl_tmr = lv_timer_create(bri_ovl_hide_cb, 2500, NULL);
}

static void bri_ovl_sync_label(void)
{
    if(bri_val_lbl) {
        lv_label_set_text_fmt(bri_val_lbl, "亮度 %u%%", (unsigned)bright_pct());
    }
    if(bri_slider) {
        bri_ovl_syncing = 1;
        lv_slider_set_value(bri_slider, bright_level, LV_ANIM_OFF);
        bri_ovl_syncing = 0;
    }
}

static void bri_slider_cb(lv_event_t * e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if(code == LV_EVENT_PRESSED) {
        bri_ovl_pressing = 1;
        if(bri_ovl_tmr) { lv_timer_del(bri_ovl_tmr); bri_ovl_tmr = NULL; }
        return;
    }
    if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        bri_ovl_pressing = 0;
        bri_ovl_restart_timer();
        return;
    }
    if(code == LV_EVENT_VALUE_CHANGED) {
        if(bri_ovl_syncing) return;
        bright_set_level((uint8_t)lv_slider_get_value(bri_slider));
        if(bri_val_lbl) {
            lv_label_set_text_fmt(bri_val_lbl, "亮度 %u%%", (unsigned)bright_pct());
        }
        bri_ovl_restart_timer();
    }
}

static void bri_btn_cb(lv_event_t * e)
{
    int delta = (int)(intptr_t)lv_event_get_user_data(e);
    int32_t lv = (int32_t)bright_level + delta;

    if(lv < 0) lv = 0;
    if(lv >= BRIGHT_LEVEL_CNT) lv = BRIGHT_LEVEL_CNT - 1;
    bright_set_level((uint8_t)lv);
    bri_ovl_sync_label();
    bri_ovl_restart_timer();
}

static lv_obj_t * bri_btn_create(lv_obj_t * parent, lv_coord_t x, const char * sym, int delta)
{
    lv_obj_t * b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 28, 28);
    lv_obj_set_pos(b, x, 30);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, UI_HL, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, UI_ACCENT, LV_STATE_PRESSED);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 6);
    lv_obj_add_event_cb(b, bri_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)delta);

    lv_obj_t * l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l, UI_TEXT, 0);
    lv_label_set_text(l, sym);
    lv_obj_center(l);
    return b;
}

/* 亮度调节浮层：进度条 + 步进按钮，替代原来的单键循环档位 */
static void brightness_overlay_show(void)
{
    if(bri_ovl == NULL) {
        bri_ovl = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(bri_ovl);
        lv_obj_set_size(bri_ovl, 208, 64);
        lv_obj_align(bri_ovl, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_bg_color(bri_ovl, UI_CARD, 0);
        lv_obj_set_style_bg_opa(bri_ovl, LV_OPA_80, 0);
        lv_obj_set_style_radius(bri_ovl, 20, 0);
        lv_obj_set_style_border_width(bri_ovl, 1, 0);
        lv_obj_set_style_border_color(bri_ovl, UI_HL, 0);
        lv_obj_set_style_border_opa(bri_ovl, 255, 0);
        lv_obj_clear_flag(bri_ovl, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(bri_ovl, LV_OBJ_FLAG_CLICKABLE);

        bri_val_lbl = lv_label_create(bri_ovl);
        lv_obj_set_style_text_font(bri_val_lbl, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(bri_val_lbl, UI_TEXT, 0);
        lv_label_set_text(bri_val_lbl, "亮度 40%");
        lv_obj_align(bri_val_lbl, LV_ALIGN_TOP_MID, 0, 5);

        bri_btn_create(bri_ovl, 8, LV_SYMBOL_MINUS, -1);

        bri_slider = lv_slider_create(bri_ovl);
        lv_obj_set_size(bri_slider, 120, 12);
        lv_obj_set_pos(bri_slider, 44, 38);
        lv_slider_set_range(bri_slider, 0, BRIGHT_LEVEL_CNT - 1);
        lv_obj_set_style_bg_color(bri_slider, UI_HL, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bri_slider, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(bri_slider, 6, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bri_slider, UI_TEXT, LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(bri_slider, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_radius(bri_slider, 6, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(bri_slider, UI_TEXT, LV_PART_KNOB);
        lv_obj_set_style_bg_opa(bri_slider, LV_OPA_COVER, LV_PART_KNOB);
        lv_obj_set_style_pad_all(bri_slider, 0, LV_PART_KNOB);
        lv_obj_set_ext_click_area(bri_slider, 10);
        lv_obj_add_event_cb(bri_slider, bri_slider_cb, LV_EVENT_ALL, NULL);

        bri_btn_create(bri_ovl, 172, LV_SYMBOL_PLUS, 1);
        lv_obj_add_flag(bri_ovl, LV_OBJ_FLAG_HIDDEN);
    }

    bri_ovl_sync_label();
    lv_obj_clear_flag(bri_ovl, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(bri_ovl);
    if(!bri_ovl_pressing) {
        bri_ovl_restart_timer();
    }
}

/**********************
 *   1. 开机画面
 **********************/
static void boot_bar_anim_cb(void * var, int32_t v)
{
    lv_obj_set_width((lv_obj_t *)var, v);
}

/* 摇曳：角度左右摆，同时伴随极轻的呼吸缩放。
 * v 取值 -65..65，单位 0.1 度，即 -6.5° ~ +6.5° */
static void boot_sway_cb(void * var, int32_t v)
{
    lv_obj_t * o = (lv_obj_t *)var;
    int32_t a = (v < 0) ? -v : v;
    lv_obj_set_style_transform_angle(o, v, 0);
    lv_obj_set_style_transform_zoom(o, 256 + (a * 34) / 65, 0);
}

/* 上下轻微浮动，像被风吹 */
static void boot_bob_cb(void * var, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)var, v);
}

static void boot_fade_cb(void * var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void boot_ring_zoom_cb(void * var, int32_t v)
{
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, v, 0);
}

static void boot_ring_opa_cb(void * var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

/* 确保本地 KWS 真的跑起来了：aisp_open 成功但模型初始化失败时重开 */
static uint32_t kws_open_tick;
static uint32_t kws_last_try;
static uint8_t  kws_retry_cnt;

static void kws_ensure_open(void)
{
    const uint32_t now = lv_tick_get();

    /* 静音时不开 KWS，避免“已静音但麦克风仍在收音” */
    if(ui_st.mic_muted) return;

    if(app_kws_running && aisp_is_ready()) {
        kws_retry_cnt = 0;      /* 成功后清零，后续偶发重开仍允许重试 */
        return;
    }

    if(app_kws_running && !aisp_is_ready()) {
        /* 刚 open 还在加载模型，先给它 3s */
        if(now - kws_open_tick < 3000) return;
        if(kws_retry_cnt >= 10) return;
        if(now - kws_last_try < 1500) return;
        kws_retry_cnt++;
#if CONFIG_STORY_KWS_LEVEL_LOG
        printf("WATCH_UI: kws not ready, reopen (%u)\n", (unsigned)kws_retry_cnt);
#endif
    } else if(!app_kws_running) {
        /* aisp_open 上一次直接失败（如 audio_server 未就绪）：每秒重试 */
        if(now - kws_last_try < 1500) return;
    }
    kws_last_try = now;

    int r = aisp_open(16000);
#if CONFIG_STORY_KWS_LEVEL_LOG
    printf("WATCH_UI: kws open ret=%d ready=%d\n", r, aisp_is_ready());
#endif
    if(r >= 0) {
        app_kws_running = 1;
        kws_open_tick = now;
    }
}

static void boot_done_cb(lv_timer_t * t)
{
    lv_timer_del(t);

    /* 开机画面只出现 2.45s：摇曳/浮动是无限循环动画，
       不在这里停掉的话离开开机屏后仍会每帧回调并标脏。 */
    if(boot_logo) {
        lv_anim_del(boot_logo, NULL);
        boot_logo = NULL;
    }

    /* 开机动画结束、系统已稳定：这时再确保本地 KWS 已启动（对齐旧豆包页时序） */
    kws_ensure_open();

    /* 开机动画期间闹钟已到点抢屏：不要切回表盘打断响铃 */
    /* 开机动画期间闹钟已到点/来电抢屏：不要切回表盘打断 */
    if(lv_scr_act() == scr_alarm_ring || lv_scr_act() == scr_call) {
        printf("WATCH_UI: boot done while alarm/call active, keep screen\n");
        return;
    }

    /* 上次点了「重新配网」：旧配网信息已清空，开机直接进扫描页 */
    {
        u8 reconfig = 0;
        if(syscfg_read(VM_STORY_WIFI_RECONFIG_INDEX, &reconfig, sizeof(reconfig)) == sizeof(reconfig) &&
           reconfig) {
            printf("WATCH_UI: reconfig flag set, enter wifi scan\n");
            wifi_from_settings = 0;
            ai_open_pending = 0;
            wifi_refresh();
            wifi_scan_start();
            lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_FADE_ON, 320, 0, false);
            return;
        }
    }

    /* 不强制配网：始终进表盘，需要联网时用户自己从 网络/设置 进入 */
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_FADE_ON, 320, 0, false);
}

static void build_boot_screen(void)
{
    scr_boot = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_boot);
    lv_obj_set_style_bg_color(scr_boot, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_boot, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_boot, LV_OBJ_FLAG_SCROLLABLE);

    /* 开场一圈暖金光圈，向外扩散淡出 */
    lv_obj_t * ring = lv_obj_create(scr_boot);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, 110, 110);
    lv_obj_set_pos(ring, (296 - 110) / 2, 8 + (184 - 110) / 2);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(0xFFC44D), 0);
    lv_obj_set_style_border_opa(ring, LV_OPA_70, 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_transform_pivot_x(ring, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(ring, lv_pct(50), 0);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_opa(ring, LV_OPA_TRANSP, 0);

    /* 金灿灿的向日葵 184x184，比原来大一圈 */
    lv_obj_t * logo = lv_img_create(scr_boot);
    boot_logo = logo;
    lv_img_set_src(logo, &sunflower_logo_img);
    lv_obj_set_pos(logo, (296 - 184) / 2, 8);
    lv_obj_set_style_transform_pivot_x(logo, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(logo, lv_pct(50), 0);
    lv_obj_set_style_opa(logo, LV_OPA_TRANSP, 0);

    /* 底下那条细进度条 */
    lv_obj_t * track = lv_obj_create(scr_boot);
    lv_obj_remove_style_all(track);
    lv_obj_set_size(track, 84, 3);
    lv_obj_set_pos(track, (296 - 84) / 2, 206);
    lv_obj_set_style_radius(track, 2, 0);
    lv_obj_set_style_bg_color(track, lv_color_hex(0x2A1E08), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t * fill = lv_obj_create(track);
    lv_obj_remove_style_all(fill);
    lv_obj_set_size(fill, 0, 3);
    lv_obj_align(fill, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_radius(fill, 2, 0);
    lv_obj_set_style_bg_color(fill, lv_color_hex(0xFFE070), 0);
    lv_obj_set_style_bg_grad_color(fill, lv_color_hex(0xF09B00), 0);
    lv_obj_set_style_bg_grad_dir(fill, LV_GRAD_DIR_HOR, 0);
    lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
    lv_obj_clear_flag(fill, LV_OBJ_FLAG_SCROLLABLE);

    lv_anim_t a;

    /* 花开：淡入 */
    lv_anim_init(&a);
    lv_anim_set_var(&a, logo);
    lv_anim_set_values(&a, 0, 255);
    lv_anim_set_time(&a, 460);
    lv_anim_set_exec_cb(&a, boot_fade_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);

    /* 摇曳：左右各 6.5°，来回 900ms，无限循环 */
    lv_anim_init(&a);
    lv_anim_set_var(&a, logo);
    lv_anim_set_values(&a, -65, 65);
    lv_anim_set_time(&a, 900);
    lv_anim_set_playback_time(&a, 900);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_delay(&a, 320);
    lv_anim_set_exec_cb(&a, boot_sway_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);

    /* 浮动：上下 4px，和摇曳不同步，看起来更自然 */
    lv_anim_init(&a);
    lv_anim_set_var(&a, logo);
    lv_anim_set_values(&a, 5, 13);
    lv_anim_set_time(&a, 700);
    lv_anim_set_playback_time(&a, 700);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a, boot_bob_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);

    /* 光圈扩散 */
    lv_anim_init(&a);
    lv_anim_set_var(&a, ring);
    lv_anim_set_values(&a, 100, 268);
    lv_anim_set_time(&a, 760);
    lv_anim_set_delay(&a, 120);
    lv_anim_set_exec_cb(&a, boot_ring_zoom_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);

    lv_anim_init(&a);
    lv_anim_set_var(&a, ring);
    lv_anim_set_values(&a, 210, 0);
    lv_anim_set_time(&a, 760);
    lv_anim_set_delay(&a, 120);
    lv_anim_set_exec_cb(&a, boot_ring_opa_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);

    /* 进度条走满 */
    lv_anim_init(&a);
    lv_anim_set_var(&a, fill);
    lv_anim_set_values(&a, 0, 84);
    lv_anim_set_time(&a, 1950);
    lv_anim_set_delay(&a, 200);
    lv_anim_set_exec_cb(&a, boot_bar_anim_cb);
    lv_anim_start(&a);

    lv_timer_create(boot_done_cb, 2450, NULL);
}

/**********************
 *   2. 时钟表盘
 **********************/
static const char * const wday_cn[7] = { "周日", "周一", "周二", "周三", "周四", "周五", "周六" };

/* 0=周日 … 6=周六（Sakamoto 算法，不依赖 libc 时区） */
static int calc_wday(int y, int m, int d)
{
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if(m < 3) y -= 1;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

static int days_in_month(int y, int m)
{
    static const int dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if(m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return dm[m - 1];
}

static void clock_fade_exec(void * var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void clock_slide_exec(void * var, int32_t v)
{
    lv_obj_set_style_translate_y((lv_obj_t *)var, (lv_coord_t)v, 0);
}

/* 分钟跳变：数字从下方 12px 滑入并淡入，做出表盘翻页的感觉 */
static void clock_flip(lv_obj_t * lbl)
{
    if(lbl == NULL) return;

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, lbl);
    lv_anim_set_values(&a, 12, 0);
    lv_anim_set_time(&a, 260);
    lv_anim_set_exec_cb(&a, clock_slide_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);

    lv_anim_init(&a);
    lv_anim_set_var(&a, lbl);
    lv_anim_set_values(&a, 0, 255);
    lv_anim_set_time(&a, 200);
    lv_anim_set_exec_cb(&a, clock_fade_exec);
    lv_anim_start(&a);
}

/* 表盘 5：把 total_min / sec 换算成时 / 分 / 秒三根针的折点 */
static void clock_analog_update(int32_t total_min, int32_t sec)
{
    if(face5_hour == NULL) return;

    const lv_coord_t r = 72;            /* 与 build_clock_screen 的 F5_R 一致 */
    const float d2r = 3.14159265f / 180.0f;
    const int32_t hour = (total_min / 60) % 12;
    const int32_t min  = total_min % 60;

    const float a_h = ((float)hour + (float)min / 60.0f) * 30.0f * d2r;
    const float a_m = ((float)min  + (float)sec / 60.0f) * 6.0f  * d2r;
    const float a_s = (float)sec * 6.0f * d2r;

    face5_hour_pts[0].x = r;
    face5_hour_pts[0].y = r;
    face5_hour_pts[1].x = (lv_coord_t)(r + 38.0f * sinf(a_h));
    face5_hour_pts[1].y = (lv_coord_t)(r - 38.0f * cosf(a_h));

    face5_min_pts[0].x = r;
    face5_min_pts[0].y = r;
    face5_min_pts[1].x = (lv_coord_t)(r + 54.0f * sinf(a_m));
    face5_min_pts[1].y = (lv_coord_t)(r - 54.0f * cosf(a_m));

    face5_sec_pts[0].x = (lv_coord_t)(r - 14.0f * sinf(a_s));   /* 秒针带 14px 尾巴 */
    face5_sec_pts[0].y = (lv_coord_t)(r + 14.0f * cosf(a_s));
    face5_sec_pts[1].x = (lv_coord_t)(r + 60.0f * sinf(a_s));
    face5_sec_pts[1].y = (lv_coord_t)(r - 60.0f * cosf(a_s));

    lv_line_set_points(face5_hour, face5_hour_pts, 2);
    lv_line_set_points(face5_min,  face5_min_pts, 2);
    lv_line_set_points(face5_sec,  face5_sec_pts, 2);
}

/* LVGL 的 lv_label_set_text 开头就无条件 invalidate，
 * 即使文本没变也会标脏；配合 full_refresh 会变成整屏重绘。
 * 周期性刷新统一走这个比较后再写。 */
static void label_set_text_if_changed(lv_obj_t * lbl, const char * txt)
{
    if(lbl == NULL || txt == NULL) return;
    const char * cur = lv_label_get_text(lbl);
    if(cur != NULL && strcmp(cur, txt) == 0) return;
    lv_label_set_text(lbl, txt);
}

static int32_t clock_current_sec(void)
{
    int32_t sec = (int32_t)((lv_tick_get() - clock_base_tick) / 1000) % 60;
    if(sec < 0) sec += 60;
    return sec;
}

/* 只刷当前显示表盘的秒级元素（竖向秒条 / 指针），避免隐藏表盘白白标脏 */
static void clock_seconds_refresh(int32_t sec)
{
    if(face_idx == 1 && face4_sec_fill) {
        /* 表盘 2：竖向秒条从底部往上生长 */
        lv_coord_t fh = (lv_coord_t)(96 * sec / 60);
        if(fh < 8) fh = 8;
        lv_obj_set_height(face4_sec_fill, fh);
        lv_obj_set_y(face4_sec_fill, 172 - fh);
    }
    if(face_idx == 2) {
        /* 表盘 3：指针每秒重算 */
        clock_analog_update(clock_last_min, sec);
    }
}

/* 把 clk_* 状态刷到各套表盘（时间 + 日期 + 设置页里的日期取值） */
static void clock_refresh(void)
{
    int32_t total = clk_base_min + (int32_t)((lv_tick_get() - clock_base_tick) / 60000);
    total %= 24 * 60;
    if(total < 0) total += 24 * 60;

    const bool changed = (total != clock_last_min);
    clock_last_min = total;

    char tbuf[16];
    char dbuf[48];
    lv_snprintf(dbuf, sizeof(dbuf), "%d月%d日 %s", clk_month, clk_day,
                wday_cn[((clk_wday % 7) + 7) % 7]);

    for(int i = 0; i < FACE_CNT; i++) {
        if(clock_time[i]) {
            /* 表盘 2 是双行数字：上排小时、下排分钟 */
            if(i == 1)
                lv_snprintf(tbuf, sizeof(tbuf), "%02d", (int)(total / 60));
            else
                lv_snprintf(tbuf, sizeof(tbuf), "%02d:%02d", (int)(total / 60), (int)(total % 60));
            char prev[16];
            const char * cur = lv_label_get_text(clock_time[i]);
            if(cur) {
                strncpy(prev, cur, sizeof(prev) - 1);
                prev[sizeof(prev) - 1] = '\0';
            } else {
                prev[0] = '\0';
            }
            label_set_text_if_changed(clock_time[i], tbuf);
            if(changed && clock_alive && i == face_idx && strcmp(prev, tbuf) != 0)
                clock_flip(clock_time[i]);
        }
        if(clock_date[i])
            label_set_text_if_changed(clock_date[i], dbuf);
    }
    if(face4_m) {
        lv_snprintf(tbuf, sizeof(tbuf), "%02d", (int)(total % 60));
        label_set_text_if_changed(face4_m, tbuf);
    }

    /* AI 背景模式下表盘隐藏，数字时间常驻顶部状态栏 */
    if(clock_bg_time_lbl) {
        lv_snprintf(tbuf, sizeof(tbuf), "%02d:%02d", (int)(total / 60), (int)(total % 60));
        label_set_text_if_changed(clock_bg_time_lbl, tbuf);
    }

    /* 闹钟图标随时钟开关联动（状态没变不碰控件，避免每秒标脏） */
    if(clock_alarm_ic) {
        if(ui_st.alarm_on) {
            if(lv_obj_has_flag(clock_alarm_ic, LV_OBJ_FLAG_HIDDEN))
                lv_obj_clear_flag(clock_alarm_ic, LV_OBJ_FLAG_HIDDEN);
        } else {
            if(!lv_obj_has_flag(clock_alarm_ic, LV_OBJ_FLAG_HIDDEN))
                lv_obj_add_flag(clock_alarm_ic, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* ---------------- RTC / 网络校时 ----------------
 * RTC 里存的是北京时间（SDK NTP 写入方式：UTC+8 的本地日期时间字段）。
 * 网络校时（SDK lwIP 自动 NTP + 本文件 NTP 兜底）写 RTC 后，
 * UI 每秒轮询 RTC，发现日期/时间变化就同步表盘和设置页。 */
static u8 clock_rtc_read(struct sys_time * st)
{
    if(st == NULL) return 0;
    void *fd = dev_open("rtc", NULL);
    if(fd == NULL) return 0;
    memset(st, 0, sizeof(*st));
    dev_ioctl(fd, IOCTL_GET_SYS_TIME, (unsigned long)(uintptr_t)st);
    dev_close(fd);
    return 1;
}

static u8 clock_rtc_write(const struct sys_time * st)
{
    void *fd = dev_open("rtc", NULL);
    if(fd == NULL) return 0;
    dev_ioctl(fd, IOCTL_SET_SYS_TIME, (unsigned long)(uintptr_t)st);
    dev_close(fd);
    return 1;
}

static u8 clock_rtc_valid(const struct sys_time * st)
{
    /* 低于 2025 视为未校时的 RTC 默认值（SDK 编译时间） */
    if(st->year < 2025 || st->year > 2099) return 0;
    if(st->month < 1 || st->month > 12) return 0;
    if(st->day < 1 || st->day > days_in_month(st->year, st->month)) return 0;
    if(st->hour > 23 || st->min > 59 || st->sec > 59) return 0;
    return 1;
}

static void clock_apply_rtc_time(const struct sys_time * st, bool refresh_ui)
{
    clk_year  = st->year;
    clk_month = st->month;
    clk_day   = st->day;
    clk_wday  = calc_wday(clk_year, clk_month, clk_day);
    clk_base_min = (int32_t)st->hour * 60 + st->min;
    /* 用秒数回拨基准 tick，让 UI 秒数与 RTC 对齐 */
    clock_base_tick = lv_tick_get() - (uint32_t)st->sec * 1000u;
    clock_last_min = clk_base_min;      /* 校时不播放分钟翻页动画 */

    if(refresh_ui) {
        clock_refresh();
        clock_seconds_refresh(clock_current_sec());
        /* 正在编辑日期时间页时不要用后台校时结果覆盖用户的编辑值 */
        if(scr_datetime == NULL || lv_scr_act() != scr_datetime)
            dt_sync();
        settings_value_refresh();
    }
}

/* 把当前 UI 时间写回 RTC（手动设置日期/时间时调用，掉电保留） */
static void clock_save_rtc(void)
{
    int32_t total = clk_base_min + (int32_t)((lv_tick_get() - clock_base_tick) / 60000);
    total %= 24 * 60;
    if(total < 0) total += 24 * 60;

    struct sys_time st;
    memset(&st, 0, sizeof(st));
    st.year  = (u16)clk_year;
    st.month = (u8)clk_month;
    st.day   = (u8)clk_day;
    st.hour  = (u8)(total / 60);
    st.min   = (u8)(total % 60);
    st.sec   = 0;
    clock_rtc_write(&st);
}

static void clock_poll_rtc(void)
{
    struct sys_time st;
    if(!clock_rtc_read(&st) || !clock_rtc_valid(&st)) return;

    int32_t ui_total = clk_base_min + (int32_t)((lv_tick_get() - clock_base_tick) / 60000);
    ui_total %= 24 * 60;
    if(ui_total < 0) ui_total += 24 * 60;

    int32_t rtc_total = (int32_t)st.hour * 60 + st.min;
    int32_t diff = rtc_total - ui_total;
    if(diff > 12 * 60) diff -= 24 * 60;
    if(diff < -12 * 60) diff += 24 * 60;

    int32_t ui_sec = clock_current_sec();
    int32_t sec_diff = (int32_t)st.sec - ui_sec;
    if(sec_diff > 30) sec_diff -= 60;
    if(sec_diff < -30) sec_diff += 60;

    bool date_diff = (st.year != clk_year || st.month != clk_month || st.day != clk_day);
    if(date_diff || diff != 0 || sec_diff > 2 || sec_diff < -2) {
        printf("[CLOCK] sync RTC: %04d-%02d-%02d %02d:%02d:%02d (min_diff=%d sec_diff=%d)\n",
               st.year, st.month, st.day, st.hour, st.min, st.sec, (int)diff, (int)sec_diff);
        clock_apply_rtc_time(&st, true);
    }
}

/* 网络校时任务：连上 WiFi 后向国内 NTP 服务器取时间并写入 RTC。
   SDK lwIP 自带的 ntp.c 也会在 DHCP 成功时查询（默认 s2*.time.edu.cn），
   这里用阿里/腾讯 NTP 再做一层兜底，成功后 UI 的 RTC 轮询会自动更新表盘。 */
/* 向国内 NTP 服务器查询一次时间，返回北京时间字段；成功返回 true */
static OS_SEM clock_ntp_lock;
static u8 clock_ntp_lock_ready;

static bool clock_ntp_query_inner(struct sys_time * out, uint8_t attempts, int recv_ms)
{
    static const char * const hosts[] = {
        "ntp.aliyun.com",
        "ntp.tencent.com",
        "ntp1.aliyun.com",
        "cn.pool.ntp.org",
    };
    if(out == NULL) return false;

    struct tm utc_tm;
    for(uint8_t attempt = 0; attempt < attempts; attempt++) {
        for(uint8_t i = 0; i < (uint8_t)(sizeof(hosts) / sizeof(hosts[0])); i++) {
            if(wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC)
                return false;
            memset(&utc_tm, 0, sizeof(utc_tm));
            if(ntp_client_get_time_once(hosts[i], &utc_tm, recv_ms) == 0) {
                int y = utc_tm.tm_year + 1900;
                if(y >= 2025 && y <= 2099) {
                    /* NTP 返回 UTC，RTC 存北京时间字段（与 SDK ntp.c 的写法保持一致） */
                    time_t utc_ts = mktime(&utc_tm);
                    time_t bj_ts  = utc_ts + 28800;
                    struct tm local_tm;
                    memset(&local_tm, 0, sizeof(local_tm));
                    localtime_r(&bj_ts, &local_tm);

                    struct sys_time st;
                    memset(&st, 0, sizeof(st));
                    st.year  = (u16)(local_tm.tm_year + 1900);
                    st.month = (u8)(local_tm.tm_mon + 1);
                    st.day   = (u8)local_tm.tm_mday;
                    st.hour  = (u8)local_tm.tm_hour;
                    st.min   = (u8)local_tm.tm_min;
                    st.sec   = (u8)local_tm.tm_sec;
                    if(clock_rtc_valid(&st)) {
                        *out = st;
                        return true;
                    }
                }
            }
        }
        if(attempt + 1 < attempts) os_time_dly(300);
    }
    return false;
}

/* 串行化 NTP 查询：lwIP gethostbyname 使用静态 hostent，不能并发调用 */
static bool clock_ntp_query(struct sys_time * out, uint8_t attempts, int recv_ms)
{
    bool ok;

    if(clock_ntp_lock_ready) os_sem_pend(&clock_ntp_lock, 0);
    ok = clock_ntp_query_inner(out, attempts, recv_ms);
    if(clock_ntp_lock_ready) os_sem_post(&clock_ntp_lock);
    return ok;
}

static void clock_ntp_sync_task(void * priv)
{
    (void)priv;
    struct sys_time st;
    while(1) {
        while(wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
            os_time_dly(100);       /* 1s */
        }

        if(clock_ntp_query(&st, 2, 3000) && clock_rtc_write(&st)) {
            printf("[CLOCK] NTP sync ok: %04d-%02d-%02d %02d:%02d:%02d\n",
                   st.year, st.month, st.day, st.hour, st.min, st.sec);
            (void)time(NULL);       /* 让 SDK time() 首次缓存直接读到刚写入的 RTC */
            return;     /* 每次启动同步一次即可 */
        }

        /* 已连网但 NTP 暂时不可达：30s 后继续重试，直到成功一次 */
        os_time_dly(3000);
    }
}

static void clock_tick_cb(lv_timer_t * t)
{
    (void)t;
    clock_poll_rtc();
    clock_refresh();
    clock_seconds_refresh(clock_current_sec());
    ota_auto_after_upgrade();

    /* 真实电量 / 充电状态：状态栏、电量页、低电量提示都以此为准 */
    {
        int bp = sys_power_get_battery_persent();
        if(bp < 0 || bp > 100) bp = ui_st.batt_pct;
        bool chg = (sys_power_is_charging() != 0);
        if((uint8_t)bp != ui_st.batt_pct || chg != ui_st.charging) {
            if(chg != ui_st.charging)
                printf("[POWER] charging %d -> %d, batt %d%%\n", ui_st.charging, chg, bp);
            ui_st.batt_pct = (uint8_t)bp;
            ui_st.charging = chg;
            speaker_statusbar_refresh();
        }
    }

    /* 电量提示：
       - 低电关机后再次开机（<=20%）先提示一次“电量低”（充电中也提示）
       - 未充电且 <=30% 提示电量低，状态恢复后重新武装
       - 充电到 100% 提示已充满 */
    if(!batt_boot_low_prompted && ui_st.batt_pct <= 20) {
        batt_boot_low_prompted = true;
        if(!ui_st.charging) {
            batt_alert_state = 1;
        }
        speaker_toast("电量低，请充电");
    } else if(ui_st.charging && ui_st.batt_pct >= 100) {
        if(batt_alert_state != 2) {
            batt_alert_state = 2;
            speaker_toast("已充满");
        }
    } else if(!ui_st.charging && ui_st.batt_pct <= 30) {
        if(batt_alert_state != 1) {
            batt_alert_state = 1;
            speaker_toast("电量低，请充电");
        }
    } else {
        batt_alert_state = 0;
    }

    /* 闹钟：提前 1 分钟浮条提示；到点全屏抢占（音乐暂停） */
    {
        const int32_t now = clock_last_min;                 /* clock_refresh 刚刷新过 */
        const int     wd = ((clk_wday % 7) + 7) % 7;        /* 0=周日 */
        const int     day_bit = (wd + 6) % 7;               /* 0=周一 .. 6=周日 */

        for(int i = 0; i < ALARM_CNT; i++) {
            alarm_t * a = &alarms[i];
            if(!a->used || !a->on) continue;
            if(a->rep == ALARM_REP_WORK && day_bit > 4) continue;
            if(a->rep == ALARM_REP_CUSTOM && !(a->days & (1u << day_bit))) continue;

            const int32_t amin = (int32_t)a->hh * 60 + a->mm;

            if(now == (amin + 1439) % 1440 &&
               (alarm_warn_tick == 0 || (uint32_t)(lv_tick_get() - alarm_warn_tick) > 90000)) {
                alarm_warn_tick = lv_tick_get();
                speaker_toast("闹钟即将响铃");
            }

            if(now == amin && lv_scr_act() != scr_alarm_ring &&
               (alarm_last_fire_tick == 0 || (uint32_t)(lv_tick_get() - alarm_last_fire_tick) > 90000)) {
                /* 通话中不打断通话，记下待响闹钟，挂断后补响 */
                if(get_call_status() != BT_CALL_HANGUP ||
                   audio_focus_top() == AUDIO_FOCUS_CALL) {
                    if(alarm_pending_after_call < 0) {
                        alarm_pending_after_call = (int8_t)i;
                        printf("[ALARM] call active, defer idx=%d\n", i);
                    }
                    break;
                }
                alarm_last_fire_tick = lv_tick_get();
                alarm_ring_idx = (uint8_t)i;
                if(a->rep == ALARM_REP_NONE) {      /* 不重复：响一次自动关 */
                    a->on = false;
                    alarm_save_cfg();
                    alarm_list_refresh();
                }
                alarm_ring_open();
                break;
            }
        }
    }

    speaker_statusbar_refresh();
}

/* ---------------- 三套表盘：切换 + 页码点 ---------------- */

static void face_dots_refresh(void)
{
    for(int i = 0; i < FACE_CNT; i++) {
        if(clock_dot[i] == NULL) continue;
        lv_obj_set_style_bg_color(clock_dot[i],
                                  (i == face_idx) ? C_WHITE : C_HL, 0);
        lv_obj_set_style_bg_opa(clock_dot[i], (i == face_idx) ? LV_OPA_COVER : 170, 0);
    }
}

static void face_show(int8_t idx, bool anim)
{
    if(ai_bg_current() != AI_BG_OFF) return;    /* 背景模式下不显示/切换表盘 */
    if(idx < 0) idx = FACE_CNT - 1;
    if(idx >= FACE_CNT) idx = 0;
    if(idx == face_idx && !anim) return;

    lv_obj_t * old = clock_face[face_idx];
    lv_obj_t * nw  = clock_face[idx];
    face_idx = idx;
    face_dots_refresh();
    clock_seconds_refresh(clock_current_sec());
    if(nw == NULL) return;

    /* 先把所有表盘上的旧动画停掉，并把非当前表盘立即隐藏/复位：
       原来对整个 296x240 表盘做 transform_zoom 224→256 + 旧表盘淡出，
       每帧整屏 layer 缩放混合 + 两张表盘全屏重绘，实测只有 ~10fps。 */
    for(int i = 0; i < FACE_CNT; i++) {
        lv_obj_t * f = clock_face[i];
        if(f == NULL) continue;
        lv_anim_del(f, clock_fade_exec);
        if(lv_obj_get_style_transform_zoom(f, 0) != 256)
            lv_obj_set_style_transform_zoom(f, 256, 0);
        if(lv_obj_get_style_translate_y(f, 0) != 0)
            lv_obj_set_style_translate_y(f, 0, 0);
        if(i != idx) {
            if(!lv_obj_has_flag(f, LV_OBJ_FLAG_HIDDEN))
                lv_obj_add_flag(f, LV_OBJ_FLAG_HIDDEN);
            if(lv_obj_get_style_opa(f, 0) != LV_OPA_COVER)
                lv_obj_set_style_opa(f, LV_OPA_COVER, 0);
        }
    }

    lv_obj_clear_flag(nw, LV_OBJ_FLAG_HIDDEN);

    if(!anim || old == NULL || old == nw) {
        lv_obj_set_style_opa(nw, LV_OPA_COVER, 0);
        return;
    }

    /* 只对新表盘做一个短淡入（无 layer、旧表盘已隐藏，单屏重绘） */
    lv_obj_set_style_opa(nw, LV_OPA_TRANSP, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, nw);
    lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_time(&a, 140);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, clock_fade_exec);
    lv_anim_start(&a);
}

/* 手势切页后，手指可能还按在屏幕上：LVGL 在动画结束后会按新屏幕重新
   命中并补发 PRESSED，抬手就变成 CLICKED，出现「还没看清 App 页就点进
   某个图标」。这里让当前这次触摸一直等到抬手再释放，抬手时不产生点击。 */
static void gesture_wait_release(lv_event_t * e)
{
    if(lv_event_get_code(e) != LV_EVENT_GESTURE) return;
    lv_indev_t * indev = lv_event_get_indev(e);
    if(indev) lv_indev_wait_release(indev);
}

static void clock_gesture_cb(lv_event_t * e)
{
    gesture_wait_release(e);
    lv_indev_t * indev = lv_event_get_indev(e);
    if(indev == NULL) return;

    switch(lv_indev_get_gesture_dir(indev)) {
    case LV_DIR_LEFT:
        face_show((int8_t)(face_idx + 1), true);
        break;
    case LV_DIR_RIGHT:
        face_show((int8_t)(face_idx - 1), true);
        break;
    case LV_DIR_TOP:
        /* 整个 App 画幅从屏幕下方上滑出来 */
        lv_scr_load_anim(scr_apps, LV_SCR_LOAD_ANIM_OVER_TOP, 240, 0, false);
        break;
    case LV_DIR_BOTTOM:
        /* 下滑呼出控制中心已移除：容易误触且基本不用，不再响应下滑 */
        break;
    default:
        break;
    }
}

static void clock_click_cb(lv_event_t * e)
{
    (void)e;
    /* 音量调节只在音乐播放页响应，表盘轻点不再弹出音量浮层 */
}

/* ---------------- 通用圆弧（充电页使用） ---------------- */
static lv_obj_t * make_ring(lv_obj_t * parent, lv_coord_t size, lv_coord_t cx, lv_coord_t cy,
                            uint32_t color)
{
    lv_obj_t * a = lv_arc_create(parent);
    lv_obj_remove_style_all(a);
    lv_obj_set_size(a, size, size);
    lv_obj_set_pos(a, cx - size / 2, cy - size / 2);

    lv_obj_set_style_arc_width(a, 12, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, 12, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, lv_color_hex(color), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(a, 42, LV_PART_MAIN);
    lv_obj_set_style_arc_color(a, lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(a, 255, LV_PART_INDICATOR);

    /* 圆环不要端点的旋钮 */
    lv_obj_set_style_pad_all(a, 0, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_border_opa(a, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_clear_flag(a, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    lv_arc_set_rotation(a, 270);     /* 0° 放到 12 点，顺时针生长 */
    lv_arc_set_bg_angles(a, 0, 359);
    lv_arc_set_angles(a, 0, 0);
    return a;
}

/* ---------------- 表盘容器 ---------------- */
static lv_obj_t * make_face(void)
{
    lv_obj_t * f = lv_obj_create(scr_clock);
    lv_obj_remove_style_all(f);
    lv_obj_set_size(f, 296, 240);
    lv_obj_set_pos(f, 0, 0);
    lv_obj_set_style_bg_opa(f, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(f, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_transform_pivot_x(f, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(f, lv_pct(50), 0);
    return f;
}

/* 背景动画开启时隐藏表盘数字/指针/日期和页点，避免和 AI 表情画面重叠看不清；
 * 选“原表盘”时按原逻辑显示当前表盘。 */
static void clock_bg_visibility_refresh(void)
{
    bool bg_on = (ai_bg_current() != AI_BG_OFF);
    for(int i = 0; i < FACE_CNT; i++) {
        if(clock_face[i]) {
            if(bg_on || i != face_idx)
                lv_obj_add_flag(clock_face[i], LV_OBJ_FLAG_HIDDEN);
            else
                lv_obj_clear_flag(clock_face[i], LV_OBJ_FLAG_HIDDEN);
        }
        if(clock_dot[i]) {
            if(bg_on) lv_obj_add_flag(clock_dot[i], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_clear_flag(clock_dot[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if(clock_bg_time_lbl) {
        if(bg_on) lv_obj_clear_flag(clock_bg_time_lbl, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(clock_bg_time_lbl, LV_OBJ_FLAG_HIDDEN);
    }
}

static void clock_loaded_cb(lv_event_t * e)
{
    (void)e;
    clock_alive = true;

    /* 这里原来对整张表盘（296x240）做 opa+transform_zoom 弹入，
       会每帧申请整屏 layer 再缩放混合，返回表盘必卡一段；
       转场动画交给各入口的 lv_scr_load_anim 即可。 */
    lv_obj_t * f = clock_face[face_idx];
    if(f) {
        lv_obj_set_style_opa(f, LV_OPA_COVER, 0);
        lv_obj_set_style_transform_zoom(f, 256, 0);
        lv_obj_set_style_translate_y(f, 0, 0);
    }

    clock_refresh();
    clock_seconds_refresh(clock_current_sec());
    clock_bg_visibility_refresh();
    /* 只有主页可见且未息屏时才播放背景动画，离开主页/息屏立即暂停 */
    if(!screen_off) ai_bg_resume();
}

static void clock_unloaded_cb(lv_event_t * e)
{
    (void)e;
    ai_bg_pause();
}

/* 未读小红点：静态投影（原来做无限呼吸动画，会让主表盘持续整屏重绘） */
static void notif_dot_cb(lv_event_t * e)
{
    lv_indev_t * indev = lv_event_get_indev(e);
    /* 从红点起手滑动时 LVGL 仍会补发 CLICKED，不挡掉就会误开通知中心 */
    if(indev && lv_indev_get_gesture_dir(indev) != LV_DIR_NONE) return;
    notif_open();
}

static void build_clock_screen(void)
{
    scr_clock = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_clock);
    lv_obj_set_style_bg_color(scr_clock, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_clock, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_clock, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_clock, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_clock, clock_click_cb,   LV_EVENT_CLICKED,        NULL);
    lv_obj_add_event_cb(scr_clock, clock_gesture_cb, LV_EVENT_GESTURE,        NULL);
    lv_obj_add_event_cb(scr_clock, clock_loaded_cb,  LV_EVENT_SCREEN_LOADED,  NULL);
    lv_obj_add_event_cb(scr_clock, clock_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);

    /* 背景动画必须最先创建，作为 scr_clock 第一个子对象垫在所有表盘控件下面，
       原有数字/指针/日期/状态栏/页点/未读红点全部保持在上层不变 */
    ai_bg_init(scr_clock);

    for(int i = 0; i < FACE_CNT; i++) {
        clock_face[i] = make_face();
        clock_time[i] = lv_label_create(clock_face[i]);
        lv_obj_set_style_text_color(clock_time[i], C_WHITE, 0);
        lv_label_set_text(clock_time[i], "10:09");

        clock_date[i] = lv_label_create(clock_face[i]);
        lv_obj_set_style_text_font(clock_date[i], &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(clock_date[i], C_ORANGE, 0);
        lv_label_set_text(clock_date[i], "12月12日 周六");

        if(i > 0) lv_obj_add_flag(clock_face[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* --- 表盘 1：纯数字（大时间 + 日期） --- */
    lv_obj_set_style_text_font(clock_time[0], &lv_font_montserrat_48, 0);
    lv_obj_align(clock_time[0], LV_ALIGN_CENTER, 0, -20);
    lv_obj_align(clock_date[0], LV_ALIGN_CENTER, 0, 32);

    /* --- 表盘 2：双行数字（上小时 / 下分钟）+ 竖向秒条 --- */
    lv_obj_set_style_text_font(clock_time[1], &lv_font_montserrat_48, 0);
    lv_obj_align(clock_time[1], LV_ALIGN_TOP_MID, -54, 40);
    lv_obj_align(clock_date[1], LV_ALIGN_BOTTOM_MID, 0, -34);
    lv_obj_set_style_text_color(clock_date[1], C_SUB, 0);

    face4_m = lv_label_create(clock_face[1]);
    lv_obj_set_style_text_font(face4_m, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(face4_m, lv_color_hex(0x64D2FF), 0);
    lv_label_set_text(face4_m, "09");
    lv_obj_align(face4_m, LV_ALIGN_TOP_MID, -54, 106);

    lv_obj_t * sbar_bg = lv_obj_create(clock_face[1]);
    lv_obj_remove_style_all(sbar_bg);
    lv_obj_set_size(sbar_bg, 8, 96);
    lv_obj_set_pos(sbar_bg, 222, 76);
    lv_obj_set_style_radius(sbar_bg, 4, 0);
    lv_obj_set_style_bg_color(sbar_bg, C_HL, 0);
    lv_obj_set_style_bg_opa(sbar_bg, LV_OPA_COVER, 0);
    lv_obj_clear_flag(sbar_bg, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    face4_sec_fill = lv_obj_create(clock_face[1]);
    lv_obj_remove_style_all(face4_sec_fill);
    lv_obj_set_size(face4_sec_fill, 8, 8);
    lv_obj_set_pos(face4_sec_fill, 222, 164);
    lv_obj_set_style_radius(face4_sec_fill, 4, 0);
    lv_obj_set_style_bg_color(face4_sec_fill, lv_color_hex(0x64D2FF), 0);
    lv_obj_set_style_bg_opa(face4_sec_fill, LV_OPA_COVER, 0);
    lv_obj_clear_flag(face4_sec_fill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * sec_txt = lv_label_create(clock_face[1]);
    lv_obj_set_style_text_font(sec_txt, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sec_txt, C_SUB, 0);
    lv_label_set_text(sec_txt, "SEC");
    lv_obj_set_pos(sec_txt, 209, 180);

    /* --- 表盘 3：指针盘（12 刻度 + 时 / 分 / 秒针） --- */
#define F5_CX      148
#define F5_CY      118
#define F5_R        72
#define F5_OX      (F5_CX - F5_R)
#define F5_OY      (F5_CY - F5_R)
    for(int k = 0; k < 12; k++) {
        float ang = (float)k * 30.0f * 3.14159265f / 180.0f;
        face5_tick_pts[k][0].x = (lv_coord_t)(F5_R + (F5_R - 12) * sinf(ang));
        face5_tick_pts[k][0].y = (lv_coord_t)(F5_R - (F5_R - 12) * cosf(ang));
        face5_tick_pts[k][1].x = (lv_coord_t)(F5_R + (F5_R - 4) * sinf(ang));
        face5_tick_pts[k][1].y = (lv_coord_t)(F5_R - (F5_R - 4) * cosf(ang));

        lv_obj_t * tk = lv_line_create(clock_face[2]);
        lv_obj_set_pos(tk, F5_OX, F5_OY);
        lv_line_set_points(tk, face5_tick_pts[k], 2);
        lv_obj_set_style_line_color(tk, C_WHITE, 0);
        lv_obj_set_style_line_width(tk, (k % 3 == 0) ? 3 : 1, 0);
        lv_obj_set_style_line_opa(tk, (k % 3 == 0) ? 220 : 110, 0);
        lv_obj_set_style_line_rounded(tk, true, 0);
        lv_obj_clear_flag(tk, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }

    face5_hour = lv_line_create(clock_face[2]);
    lv_obj_set_pos(face5_hour, F5_OX, F5_OY);
    lv_obj_set_style_line_color(face5_hour, C_WHITE, 0);
    lv_obj_set_style_line_width(face5_hour, 6, 0);
    lv_obj_set_style_line_rounded(face5_hour, true, 0);
    lv_obj_clear_flag(face5_hour, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    face5_min = lv_line_create(clock_face[2]);
    lv_obj_set_pos(face5_min, F5_OX, F5_OY);
    lv_obj_set_style_line_color(face5_min, C_WHITE, 0);
    lv_obj_set_style_line_width(face5_min, 4, 0);
    lv_obj_set_style_line_rounded(face5_min, true, 0);
    lv_obj_clear_flag(face5_min, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    face5_sec = lv_line_create(clock_face[2]);
    lv_obj_set_pos(face5_sec, F5_OX, F5_OY);
    lv_obj_set_style_line_color(face5_sec, lv_color_hex(0xFF9F0A), 0);
    lv_obj_set_style_line_width(face5_sec, 2, 0);
    lv_obj_set_style_line_rounded(face5_sec, true, 0);
    lv_obj_clear_flag(face5_sec, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t * f5_dot = lv_obj_create(clock_face[2]);
    lv_obj_remove_style_all(f5_dot);
    lv_obj_set_size(f5_dot, 10, 10);
    lv_obj_set_pos(f5_dot, F5_CX - 5, F5_CY - 5);
    lv_obj_set_style_radius(f5_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(f5_dot, C_WHITE, 0);
    lv_obj_set_style_bg_opa(f5_dot, LV_OPA_COVER, 0);
    lv_obj_clear_flag(f5_dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    /* 指针表盘的日期放底部，大时间标签隐藏 */
    lv_obj_add_flag(clock_time[2], LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(clock_date[2], LV_ALIGN_BOTTOM_MID, 0, -22);
    lv_obj_set_style_text_color(clock_date[2], C_SUB, 0);

    clock_analog_update(clk_base_min, 0);

    /* --- 页码点 --- */
    for(int i = 0; i < FACE_CNT; i++) {
        clock_dot[i] = lv_obj_create(scr_clock);
        lv_obj_remove_style_all(clock_dot[i]);
        lv_obj_set_size(clock_dot[i], 6, 6);
        lv_obj_set_pos(clock_dot[i], 131 + i * 14, 226);
        lv_obj_set_style_radius(clock_dot[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(clock_dot[i], C_HL, 0);
        lv_obj_set_style_bg_opa(clock_dot[i], 170, 0);
        lv_obj_clear_flag(clock_dot[i], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    }

    face_idx = 0;
    face_dots_refresh();

    /* --- 顶部未读红点：点它进通知中心 --- */
    notif_dot = lv_obj_create(scr_clock);
    lv_obj_remove_style_all(notif_dot);
    lv_obj_set_size(notif_dot, 9, 9);
    lv_obj_align(notif_dot, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_style_radius(notif_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(notif_dot, lv_color_hex(0xFF453A), 0);
    lv_obj_set_style_bg_opa(notif_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_color(notif_dot, lv_color_hex(0xFF453A), 0);
    lv_obj_set_style_shadow_width(notif_dot, 12, 0);
    lv_obj_set_style_shadow_opa(notif_dot, 110, 0);
    lv_obj_clear_flag(notif_dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(notif_dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(notif_dot, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_ext_click_area(notif_dot, 14);
    lv_obj_add_event_cb(notif_dot, notif_dot_cb, LV_EVENT_CLICKED, NULL);

    /* --- 主页小闹钟图标（有开启的闹钟才显示）
     * 挂在屏幕而不是表盘 1 上：三套表盘切换时都要能看到闹钟状态。
     * 放在左上角与状态栏同一行，避免和右侧 WiFi/蓝牙/Mic/电量挤在一起。 --- */
    clock_alarm_ic = lv_label_create(scr_clock);
    lv_obj_set_style_text_font(clock_alarm_ic, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(clock_alarm_ic, UI_ORANGE, 0);
    lv_label_set_text(clock_alarm_ic, LV_SYMBOL_BELL);
    lv_obj_align(clock_alarm_ic, LV_ALIGN_TOP_LEFT, UI_SAFE_LR, 12);

    /* --- 顶部状态栏：WiFi / 蓝牙 / Mic / 电量 --- */
    speaker_statusbar(scr_clock);

    /* --- AI 背景模式下的顶部数字时间（表盘隐藏时仍能看到时间） --- */
    clock_bg_time_lbl = lv_label_create(scr_clock);
    lv_obj_set_style_text_font(clock_bg_time_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(clock_bg_time_lbl, C_WHITE, 0);
    lv_label_set_text(clock_bg_time_lbl, "--:--");
    lv_obj_align(clock_bg_time_lbl, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_add_flag(clock_bg_time_lbl, LV_OBJ_FLAG_HIDDEN);

    clock_base_tick = lv_tick_get();
    clock_refresh();
    clock_bg_visibility_refresh();
    lv_timer_create(clock_tick_cb, 1000, NULL);
}

/**********************
 *   2.5 转场动效（圆形放大 / 息屏渐暗）
 **********************/
/* 覆盖全屏需要的最短半径是屏幕对角线 381，取直径 800 保证任何图标位置都盖得住 */
#define ZOOM_D 800

static void zoom_opa_exec(void * var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void zoom_scale_exec(void * var, int32_t v)
{
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, (lv_coord_t)v, 0);
}

static void zoom_ovl_del(void)
{
    if(zoom_ovl) {
        lv_obj_del(zoom_ovl);
        zoom_ovl = NULL;
    }
}

static void zoom_ovl_del_ready(lv_anim_t * a)
{
    (void)a;
    zoom_ovl_del();
}

/* 第二段：圆已铺满全屏 → 执行目标动作 → 淡出并回收遮罩 */
static void zoom_cover_ready(lv_anim_t * a)
{
    (void)a;
    void (*act)(void) = zoom_action;
    zoom_action = NULL;
    if(act) act();

    if(zoom_ovl) {
        lv_anim_t b;
        lv_anim_init(&b);
        lv_anim_set_var(&b, zoom_ovl);
        lv_anim_set_values(&b, 255, 0);
        lv_anim_set_time(&b, 280);
        lv_anim_set_delay(&b, 120);
        lv_anim_set_exec_cb(&b, zoom_opa_exec);
        lv_anim_set_ready_cb(&b, zoom_ovl_del_ready);
        lv_anim_start(&b);
    }
}

/* 原 Apple Watch 打开 App 的整屏圆形放大动画（800x800 transform_zoom layer，
   每帧创建大 layer + 逐像素缩放混合，点应用明显掉帧），改为直接执行动作。 */
static void zoom_reveal(lv_obj_t * from, uint32_t color, void (*action)(void))
{
    (void)from;
    (void)color;
    if(action) action();
}

/* App 打开动作表（供圆形放大转场调用） */
static void act_settings(void)  { lv_scr_load_anim(scr_settings, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false); }
static void act_photos(void)    { photos_open(); }
static void act_sd_files(void)  { sd_files_open(); }
static void act_sw(void)        { sw_open(); }
static void act_phone(void)     { phone_open(); }
static void act_network(void)
{
    wifi_from_settings = 0;
    wifi_refresh();
    wifi_scan_start();
    lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}
static void act_pair(void)
{
    bt_from_settings = 0;
    bt_refresh();
    lv_scr_load_anim(scr_bt, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}
static void act_music(void)
{
    /* 用户上次选过蓝牙且已连接：进蓝牙音源 */
    if(mus_pref_bt && bt_paired) {
        music_enter(UI_SRC_BT);
        return;
    }
    /* 默认优先 SD 卡本地音乐；蓝牙连接不再自动抢占音源 */
    if(sd_media_ready()) {
        int cnt = sd_media_music_count();
        if(cnt <= 0 && !sd_music_active()) cnt = sd_media_scan_music();
        if(cnt > 0) {
            music_enter(UI_SRC_SD);
            return;
        }
    }
    /* SD 卡没有歌且蓝牙已连接：进蓝牙音源 */
    if(bt_paired) {
        music_enter(UI_SRC_BT);
        return;
    }
    pair_from_settings = 0;
    pair_wait_tap = 0;
    lv_scr_load_anim(scr_pair, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
    toast_show("连接");
}
static void act_charge(void)    { charge_open(); }
static void act_alarm(void)     { alarm_from_settings = 0; alarm_open(); }

/**********************
 *   3. 应用（蜂窝网格）
 **********************/
/* 打开指定应用（网格和轮盘共用） */
static void app_open_id(uint8_t id)
{
    if(id >= APP_CNT) return;

    const uint32_t c = apps[id].c1;

    switch(apps[id].action) {
    case 1:
        zoom_reveal(NULL, c, act_settings);
        break;
    case 2:
        zoom_reveal(NULL, c, act_network);
        break;
    case 3:
        zoom_reveal(NULL, c, watch_ui_ai_open);
        break;
    case 5:
        zoom_reveal(NULL, c, act_music);
        break;
    case 6:
        zoom_reveal(NULL, c, act_pair);
        break;
    case 8:
        zoom_reveal(NULL, c, act_charge);
        break;
    case 9:
        zoom_reveal(NULL, c, act_alarm);
        break;
    case 10:
        zoom_reveal(NULL, c, act_photos);
        break;
    case 12:
        zoom_reveal(NULL, c, act_sw);
        break;
    case 13:
        zoom_reveal(NULL, c, act_phone);
        break;
    case 14:
        zoom_reveal(NULL, c, act_sd_files);
        break;
    default:
        toast_show("开发中");
        break;
    }
}

/* 应用点击（轮盘列表项） */
/* 应用点击（仅轮盘列表项绑定；网格点击走 app_grid_click_cb） */
static void app_click_real_cb(lv_event_t * e)
{
    const uint8_t id = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(id >= APP_CNT) return;
    if(!g_apps_ready) return;
    if(wheel_apps.click_guard || wheel_apps.drag > UI_TAP_SLOP) return;
    /* 列表视图只响应中间高亮项：上下未选中的行点下去容易误触，
       必须先滑到中间高亮后才能点击进入 */
    int32_t center = (wheel_apps.pos + wheel_apps.pitch / 2) / wheel_apps.pitch;
    if((int32_t)id != center) return;

    app_open_id(id);
}

/* 蜂窝网格点击：统一由 scr_apps 处理，不依赖每个快照 lv_img 的点击事件，
   按落点反查当前可见图标，避免图片控件的 hit-test/事件绑定差异导致整页点不动 */
static void app_grid_click_cb(lv_event_t * e)
{
    if(g_mode != APPS_MODE_GRID || !g_apps_ready) return;
    if(g_click_guard || g_moved > UI_TAP_SLOP) return;

    lv_indev_t * indev = lv_event_get_indev(e);
    if(indev == NULL) indev = lv_indev_get_act();
    if(indev == NULL) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    for(uint8_t i = 0; i < APP_CNT; i++) {
        grid_item_t *it = &g_gi[i];
        if(it->obj == NULL || it->hid) continue;
        if(p.x >= it->lx && p.x < it->lx + GRID_ICON &&
           p.y >= it->ly && p.y < it->ly + GRID_ICON) {
            app_open_id(i);
            return;
        }
    }
}

/* 自绘秒表图标（LVGL 内置符号里没有秒表）：圆环表盘 + 顶部按键 + 指针 */
static void make_stopwatch_glyph(lv_obj_t * parent, lv_coord_t s)
{
    lv_coord_t stem_h = (s >= 24) ? 4 : 3;
    lv_coord_t ch = s + stem_h + 1;

    lv_obj_t * g = lv_obj_create(parent);
    lv_obj_remove_style_all(g);
    lv_obj_set_size(g, s, ch);
    lv_obj_align(g, LV_ALIGN_CENTER, 0, 1);
    lv_obj_clear_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * stem = lv_obj_create(g);
    lv_obj_remove_style_all(stem);
    lv_obj_set_size(stem, s / 3, stem_h);
    lv_obj_set_pos(stem, (s - s / 3) / 2, 0);
    lv_obj_set_style_radius(stem, 2, 0);
    lv_obj_set_style_bg_color(stem, C_WHITE, 0);
    lv_obj_set_style_bg_opa(stem, LV_OPA_COVER, 0);
    lv_obj_clear_flag(stem, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * dial = lv_obj_create(g);
    lv_obj_remove_style_all(dial);
    lv_obj_set_size(dial, s, s);
    lv_obj_set_pos(dial, 0, stem_h + 1);
    lv_obj_set_style_radius(dial, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dial, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(dial, (s >= 24) ? 3 : 2, 0);
    lv_obj_set_style_border_color(dial, C_WHITE, 0);
    lv_obj_set_style_border_opa(dial, LV_OPA_COVER, 0);
    lv_obj_clear_flag(dial, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_coord_t hand_h = s * 5 / 14;
    if(hand_h < 4) hand_h = 4;
    lv_coord_t hand_w = (s >= 24) ? 3 : 2;
    lv_obj_t * hand = lv_obj_create(dial);
    lv_obj_remove_style_all(hand);
    lv_obj_set_size(hand, hand_w, hand_h);
    lv_obj_set_style_radius(hand, hand_w / 2, 0);
    lv_obj_set_style_bg_color(hand, C_WHITE, 0);
    lv_obj_set_style_bg_opa(hand, LV_OPA_COVER, 0);
    lv_obj_clear_flag(hand, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(hand, LV_ALIGN_CENTER, 0, -(hand_h - hand_w) / 2);

    lv_coord_t dot = (s >= 24) ? 6 : 4;
    lv_obj_t * hub = lv_obj_create(dial);
    lv_obj_remove_style_all(hub);
    lv_obj_set_size(hub, dot, dot);
    lv_obj_set_style_radius(hub, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(hub, C_WHITE, 0);
    lv_obj_set_style_bg_opa(hub, LV_OPA_COVER, 0);
    lv_obj_clear_flag(hub, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(hub);
}

static lv_obj_t * make_app_item(lv_obj_t * parent, const app_def_t * a, uint8_t id)
{
    lv_obj_t * it = lv_obj_create(parent);
    lv_obj_remove_style_all(it);
    lv_obj_set_size(it, GRID_ICON, GRID_ICON);
    lv_obj_set_style_radius(it, LV_RADIUS_CIRCLE, 0);

    /* 上亮下暗的双色渐变，比单色圆有体积感 */
    lv_obj_set_style_bg_color(it, lv_color_hex(a->c1), 0);
    lv_obj_set_style_bg_grad_color(it, lv_color_hex(a->c2), 0);
    lv_obj_set_style_bg_grad_dir(it, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(it, LV_OPA_COVER, 0);

    /* 1px 内亮边，像玻璃边缘压了一圈光 */
    lv_obj_set_style_border_width(it, 1, 0);
    lv_obj_set_style_border_color(it, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(it, 46, 0);

    /* 外发光：亮色往外散，黑底上才有亮晶晶的感觉 */
    lv_obj_set_style_shadow_width(it, 12, 0);
    lv_obj_set_style_shadow_color(it, lv_color_hex(a->c1), 0);
    lv_obj_set_style_shadow_opa(it, 78, 0);

    lv_obj_clear_flag(it, LV_OBJ_FLAG_SCROLLABLE);
    /* 网格点击统一由 scr_apps 的 CLICKED 反查落点处理（也用于快照失败保留原控件时） */
    lv_obj_clear_flag(it, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_transform_pivot_x(it, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(it, lv_pct(50), 0);

    /* 顶部高光：压扁的椭圆，模拟球面反光 */
    lv_obj_t * hl = lv_obj_create(it);
    lv_obj_remove_style_all(hl);
    lv_obj_set_size(hl, GRID_ICON * 58 / 100, GRID_ICON * 34 / 100);
    lv_obj_align(hl, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_style_radius(hl, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(hl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(hl, 34, 0);
    lv_obj_clear_flag(hl, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    if(a->action == 3) {
        /* 对话（豆包）：白色聊天气泡 + AI 字，区别于普通信封图标 */
        lv_obj_t * bubble = lv_obj_create(it);
        lv_obj_remove_style_all(bubble);
        lv_obj_set_size(bubble, 38, 29);
        lv_obj_align(bubble, LV_ALIGN_CENTER, 0, -2);
        lv_obj_set_style_radius(bubble, 11, 0);
        lv_obj_set_style_bg_color(bubble, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_opa(bubble, 242, 0);
        lv_obj_clear_flag(bubble, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t * tail = lv_obj_create(it);
        lv_obj_remove_style_all(tail);
        lv_obj_set_size(tail, 9, 9);
        lv_obj_set_pos(tail, 22, 39);
        lv_obj_set_style_radius(tail, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(tail, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_opa(tail, 242, 0);
        lv_obj_clear_flag(tail, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t * ai = lv_label_create(bubble);
        lv_obj_set_style_text_font(ai, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(ai, lv_color_hex(0x4B2FD6), 0);
        lv_label_set_text(ai, "AI");
        lv_obj_center(ai);
    }
    else if(a->action == 12) {
        make_stopwatch_glyph(it, 26);
    }
    else {
        /* 符号：28px 实心，60 的圆里留一圈呼吸感，宽字形也不会顶出去 */
        lv_obj_t * sym = lv_label_create(it);
        lv_obj_set_style_text_font(sym, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(sym, lv_color_hex(0xFFFFFF), 0);
        lv_label_set_text(sym, a->sym);
        lv_obj_align(sym, LV_ALIGN_CENTER, 0, 1);
    }

    return it;
}

/* ---------------- 网格：跟手拖动 + 焦点放大 ---------------- */
static lv_coord_t grid_toward(lv_coord_t v, lv_coord_t target, int32_t div)
{
    int32_t d = (int32_t)target - (int32_t)v;
    /* |d| < div 时 d/div 会截断成 0，之前阈值写成 |d|<2 漏掉 ±2，
       轨道会永远停在离目标 2px 的位置，g_anim_on 一直为真导致后续点击全被
       click_guard 吞掉、16ms 吸附定时器也一直不退出 */
    if(d > -div && d < div) return target;
    int32_t step = d / div;
    if(step == 0) step = (d > 0) ? 1 : -1;
    return (lv_coord_t)((int32_t)v + step);
}

static lv_coord_t grid_rubber(lv_coord_t v, lv_coord_t lo, lv_coord_t hi)
{
    if(v < lo) return (lv_coord_t)(lo + (v - lo) / 3);
    if(v > hi) return (lv_coord_t)(hi + (v - hi) / 3);
    return v;
}

/* ---------------- 统一按压反馈 ----------------
 * 按下缩到 94%，松手 ease_out 弹回原尺寸，模拟 watchOS 的实体按压感。
 * 走 transform_zoom，只能用在没被其它动画占用缩放的控件上
 * （设置项 / 轮盘项由 wheel_update 逐帧写 zoom，不能叠加）。 */
#define PRESS_ZOOM 240          /* 256 * 0.94 ≈ 241 */

static void press_zoom_exec(void * var, int32_t v)
{
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, (lv_coord_t)v, 0);
}

static void press_anim(lv_obj_t * obj, int32_t from, int32_t to, uint32_t time)
{
    lv_anim_del(obj, press_zoom_exec);
    lv_obj_set_style_transform_pivot_x(obj, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(obj, lv_pct(50), 0);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_time(&a, time);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, press_zoom_exec);
    lv_anim_start(&a);
}

static void press_down_cb(lv_event_t * e)
{
    press_anim(lv_event_get_current_target(e), 256, PRESS_ZOOM, 90);
}

static void press_up_cb(lv_event_t * e)
{
    press_anim(lv_event_get_current_target(e), PRESS_ZOOM, 256, 240);
}

static void press_feedback(lv_obj_t * obj)
{
    lv_obj_add_event_cb(obj, press_down_cb, LV_EVENT_PRESSED,   NULL);
    lv_obj_add_event_cb(obj, press_up_cb,   LV_EVENT_RELEASED,  NULL);
    lv_obj_add_event_cb(obj, press_up_cb,   LV_EVENT_PRESS_LOST, NULL);
}

/* 页点指示器：当前页亮白，其它页暗灰 */
static void grid_dots_refresh(void)
{
    for(uint8_t i = 0; i < GRID_PAGES; i++) {
        if(g_page_dots[i] == NULL) continue;
        lv_obj_set_style_bg_color(g_page_dots[i],
                                  (i == g_page) ? lv_color_hex(0xFFFFFF)
                                                : lv_color_hex(0x48484A), 0);
    }
}

/* 每一帧：整条横向轨道平移。图标尺寸恒定，不做球面缩放；
 * 只把"已经滑出屏幕"的项藏起来，避免相邻页的图标从屏边漏一条边。 */
static void grid_refresh(void)
{
    if(g_mode != APPS_MODE_GRID) return;

    for(uint8_t i = 0; i < APP_CNT; i++) {
        grid_item_t * it = &g_gi[i];
        if(it->obj == NULL) continue;

        int32_t tx = (int32_t)it->bx + (int32_t)g_off_x;
        int32_t ty = (int32_t)it->by;

        int32_t cur_x = it->lx;
        int32_t cur_y = it->ly;
        if(it->fresh || g_drag_on) {
            /* 拖动中跟手 1:1，不做缓动；缓动只用于松手后的吸附/翻页 */
            cur_x = tx;
            cur_y = ty;
            it->fresh = 0;
        }
        else {
            /* 缓动跟随，动画帧之间不至于硬瞬移 */
            int32_t ddx = tx - cur_x;
            int32_t ddy = ty - cur_y;
            if(ddx > 1 || ddx < -1) cur_x += ddx * 78 / 100; else cur_x = tx;
            if(ddy > 1 || ddy < -1) cur_y += ddy * 78 / 100; else cur_y = ty;
        }
        if(cur_x != (int32_t)it->lx || cur_y != (int32_t)it->ly) {
            lv_obj_set_pos(it->obj, (lv_coord_t)(cur_x - it->pad),
                           (lv_coord_t)(cur_y - it->pad));
            it->lx = (lv_coord_t)cur_x;
            it->ly = (lv_coord_t)cur_y;
        }

        /* 出屏即隐藏：圆角屏边缘绝不能出现被弧角切掉一半的图标。
           只有状态变化才调 add/clear，否则 25ms 定时器会每帧把所有
           图标标脏，整页 40Hz 重绘（实测把帧率压到 4~15fps） */
        const bool on = (cur_x > -(int32_t)GRID_ICON && cur_x < 296);
        uint8_t hid = on ? 0 : 1;
        if (it->hid != hid) {
            it->hid = hid;
            if (hid) lv_obj_add_flag(it->obj, LV_OBJ_FLAG_HIDDEN);
            else     lv_obj_clear_flag(it->obj, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void grid_press_cb(lv_event_t * e)
{
    if(g_mode != APPS_MODE_GRID) return;
    lv_indev_t * indev = lv_indev_get_act();
    if(!g_apps_ready) {
        /* 切屏动画期间按下的触摸：等抬手再释放，避免动画结束后 LVGL 补发
           CLICKED 误开图标（该类手势不产生点击） */
        if(indev == NULL) indev = lv_event_get_indev(e);
        if(indev) lv_indev_wait_release(indev);
        return;
    }
    if(indev == NULL) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    g_drag_on  = true;
    g_moved    = 0;
    g_vel_x    = 0;
    g_drag_x0  = p.x;
    g_drag_y0  = p.y;
    g_last_px  = p.x;
    g_off_x0   = g_off_x;
    if(g_anim_on) {
        /* 吸附动画中按下：这次手势只停住翻页、不开应用，并直接落到目标页 */
        g_click_guard = 1;
        g_anim_on = false;
        g_off_x = g_page_target;
        g_off_x0 = g_off_x;     /* 落位后拖动基准必须同步到目标页，否则会跳回半路 */

        if(grid_tick_tmr) {
            lv_timer_del(grid_tick_tmr);
            grid_tick_tmr = NULL;
        }
        for(uint8_t i = 0; i < APP_CNT; i++) {
            if(g_gi[i].obj) g_gi[i].fresh = 1;
        }
        grid_refresh();
    } else {
        g_click_guard = 0;
    }
}

static void grid_pressing_cb(lv_event_t * e)
{
    if(!g_drag_on) return;
    if(g_mode != APPS_MODE_GRID) return;
    lv_indev_t * indev = lv_indev_get_act();
    if(indev == NULL) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    int32_t dx = (int32_t)p.x - (int32_t)g_drag_x0;
    int32_t ddy = (int32_t)p.y - (int32_t)g_drag_y0;
    int32_t adx = dx < 0 ? -dx : dx;
    int32_t ady = ddy < 0 ? -ddy : ddy;
    g_moved = (adx > ady) ? adx : ady;
    if(g_moved > UI_TAP_SLOP) g_click_guard = 1;

    /* 采样速度，松手后靠它判断"快速轻扫" */
    g_vel_x = (int32_t)p.x - (int32_t)g_last_px;
    g_last_px = p.x;

    /* 轨道偏移必须用带符号的 dx：之前误用了 abs 后的 ddx，
       左滑变成往正方向拉，g_off_x 永远到不了负值，第 2 页起翻不过去 */
    const lv_coord_t lo = (lv_coord_t)(-(int32_t)(GRID_PAGES - 1) * GRID_PAGE_W);
    g_off_x = grid_rubber((lv_coord_t)(g_off_x0 + dx), lo, 0);

    grid_refresh();
}

/* 松手：按位移/速度决定翻到哪一页，然后吸附过去 */
static void grid_released_cb(lv_event_t * e)
{
    if(!g_drag_on) return;
    g_drag_on = false;
    if(g_mode != APPS_MODE_GRID) return;

    /* 松手时按总位移兜底判滑动（触摸采样/最后一次 PRESSING 可能没覆盖到） */
    {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL) indev = lv_indev_get_act();
        if(indev) {
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            int32_t dx = (int32_t)p.x - (int32_t)g_drag_x0;
            int32_t dy = (int32_t)p.y - (int32_t)g_drag_y0;
            if(dx < 0) dx = -dx;
            if(dy < 0) dy = -dy;
            int32_t dm = (dx > dy) ? dx : dy;
            if(dm > g_moved) g_moved = dm;
        }
        if(g_moved > UI_TAP_SLOP) g_click_guard = 1;
    }

    const int32_t base  = -(int32_t)g_page * GRID_PAGE_W;
    const int32_t delta = (int32_t)g_off_x - base;

    int8_t dir = 0;
    if(delta < -GRID_SWIPE_MIN || g_vel_x < -26)      dir =  1;   /* 左滑 → 下一页 */
    else if(delta >  GRID_SWIPE_MIN || g_vel_x >  26)  dir = -1;   /* 右滑 → 上一页 */

    if(dir != 0) {
        int32_t np = (int32_t)g_page + dir;
        if(np < 0) np = 0;
        if(np > (int32_t)GRID_PAGES - 1) np = (int32_t)GRID_PAGES - 1;
        g_page = (uint8_t)np;
        grid_dots_refresh();
    }

    g_page_target = (lv_coord_t)(-(int32_t)g_page * GRID_PAGE_W);
    g_anim_on     = (g_off_x != g_page_target);
    if(g_anim_on) grid_tick_start();
}

static void grid_tick_start(void)
{
    if(grid_tick_tmr == NULL && scr_apps != NULL)
        grid_tick_tmr = lv_timer_create(grid_tick_cb, 16, NULL);
}

/* 松手后：把轨道吸附到当前页；吸附完成就删掉定时器，常态不再 40Hz 空转 */
static void grid_tick_cb(lv_timer_t * t)
{
    if(lv_scr_act() != scr_apps || g_mode != APPS_MODE_GRID) {
        grid_tick_tmr = NULL;
        lv_timer_del(t);
        return;
    }

    if(!g_drag_on && g_anim_on) {
        g_off_x = grid_toward(g_off_x, g_page_target, 3);
        if(g_off_x == g_page_target) {
            g_anim_on = false;
            /* 最后一帧强制落位：否则缓动残留会让 lx/ly 与实际图标差几像素，
               scr_apps 的点击命中判定就会偏 */
            for(uint8_t i = 0; i < APP_CNT; i++) {
                if(g_gi[i].obj) g_gi[i].fresh = 1;
            }
            grid_refresh();
            grid_tick_tmr = NULL;
            lv_timer_del(t);
            return;
        }
    } else if(!g_anim_on) {
        /* 防御：不再吸附时定时器必须退出，避免 16ms 空转 */
        grid_tick_tmr = NULL;
        lv_timer_del(t);
        return;
    }

    grid_refresh();
}

static void apps_back_cb(lv_event_t * e)
{
    lv_indev_t * indev = lv_event_get_indev(e);
    if(indev == NULL) return;
    /* 只有从屏幕左边缘起手、且真的滑远了才返回，避免和拖动打架 */
    if(lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    if(g_mode == APPS_MODE_GRID) {
        if(g_page > 0) return;              /* 不在首页：这一滑交给翻页处理 */
        /* LVGL 手势触发时位移才刚过 gesture_limit(50px)，原来这里又要求
           g_moved >= 60 基本永远不成立，导致首页右滑返回经常失效、只看到
           图标橡皮筋回弹（像“右滑往左跑”）。GESTURE 本身已保证滑动距离，
           这里不再重复判阈值。 */
    }
    /* 轮盘模式没有横向动作，右滑直接返回；
       旧代码用 wheel_apps.drag（只累计 |dy|）判断，纯横向右滑永远退不出去。 */

    g_apps_ready = 0;
    gesture_wait_release(e);
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 切到 App 页动画开始时立即禁点并归位到第 1 页：
   避免动画期间还露出上次停留的页/半拖动位置，结束时再跳一下 */
static void apps_load_start_cb(lv_event_t * e)
{
    (void)e;
    g_apps_ready = 0;
    g_page        = 0;
    g_off_x       = 0;
    g_page_target = 0;
    g_drag_on    = false;
    g_anim_on    = false;
    g_moved      = 0;
    g_vel_x      = 0;
    g_click_guard = 1;

    if(grid_tick_tmr) {
        lv_timer_del(grid_tick_tmr);
        grid_tick_tmr = NULL;
    }

    if(g_mode == APPS_MODE_GRID) {
        for(uint8_t i = 0; i < APP_CNT; i++) {
            if(g_gi[i].obj) g_gi[i].fresh = 1;
        }
        grid_refresh();
        grid_dots_refresh();
    }
    else {
        lv_anim_del(&wheel_apps, NULL);
        wheel_apps.pos = 0;
        wheel_apps.moving = 0;
        wheel_update(&wheel_apps);
    }
}

/* 每次进入 App 页（切屏动画结束）：开放点击 */
static void apps_loaded_cb(lv_event_t * e)
{
    (void)e;
    g_apps_ready  = 1;
    g_page        = 0;
    g_off_x       = 0;
    g_page_target = 0;
    g_anim_on     = false;
    g_drag_on     = false;
    g_moved       = 0;
    g_vel_x       = 0;
    g_click_guard = 0;

    if(grid_tick_tmr) {
        lv_timer_del(grid_tick_tmr);
        grid_tick_tmr = NULL;
    }

    if(g_mode == APPS_MODE_GRID) {
        for(uint8_t i = 0; i < APP_CNT; i++) {
            if(g_gi[i].obj) {
                g_gi[i].fresh = 1;
            }
        }
        grid_refresh();
        grid_dots_refresh();
    }
    else {
        wheel_update(&wheel_apps);
    }
}

/* 纯 ASCII 字符串判断：混有中文的名字不能用 montserrat（无中文字形，会乱码） */
static bool str_is_pure_ascii(const char * s)
{
    if(s == NULL) return true;
    while(*s) {
        if((u8)(*s) >= 0x80) return false;
        s++;
    }
    return true;
}

/* 轮盘里的一行：左边小圆图标 + 右边名字 */
static lv_obj_t * make_wheel_item(lv_obj_t * parent, const app_def_t * a, uint8_t id)
{
    lv_obj_t * it = lv_obj_create(parent);
    lv_obj_remove_style_all(it);
    lv_obj_set_size(it, APP_ITEM_W, APP_ITEM_H);
    lv_obj_set_style_radius(it, 15, 0);
    lv_obj_set_style_bg_color(it, C_ROW, 0);
    lv_obj_set_style_bg_opa(it, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(it, 1, 0);
    lv_obj_set_style_border_color(it, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(it, 14, 0);
    lv_obj_clear_flag(it, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(it, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(it, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_style_transform_pivot_x(it, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(it, lv_pct(50), 0);
    lv_obj_add_event_cb(it, app_click_real_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)id);

    /* 左侧小圆，和蜂窝同一套双色渐变 */
    lv_obj_t * ic = lv_obj_create(it);
    lv_obj_remove_style_all(ic);
    lv_obj_set_size(ic, 34, 34);
    lv_obj_set_pos(ic, 7, (APP_ITEM_H - 34) / 2);
    lv_obj_set_style_radius(ic, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ic, lv_color_hex(a->c1), 0);
    lv_obj_set_style_bg_grad_color(ic, lv_color_hex(a->c2), 0);
    lv_obj_set_style_bg_grad_dir(ic, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(ic, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ic, 1, 0);
    lv_obj_set_style_border_color(ic, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(ic, 40, 0);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_CLICKABLE);

    if(a->action == 12) {
        make_stopwatch_glyph(ic, 18);
    } else {
        lv_obj_t * sym = lv_label_create(ic);
        lv_obj_set_style_text_font(sym, (a->action == 3) ? &lv_font_montserrat_14
                                                         : &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(sym, C_WHITE, 0);
        lv_label_set_text(sym, (a->action == 3) ? "AI" : a->sym);
        lv_obj_center(sym);
    }

    lv_obj_t * tx = lv_label_create(it);
    /* 只要含非 ASCII（比如“SD卡”）就必须用带中文字形的 watch_20，
       不能只看首字节：首字节是 S/D 但后面带“卡”会被 montserrat 渲染成乱码 */
    lv_obj_set_style_text_font(tx, str_is_pure_ascii(a->name)
                                    ? &lv_font_montserrat_20 : &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(tx, C_WHITE, 0);
    lv_label_set_text(tx, a->name);
    lv_obj_align(tx, LV_ALIGN_LEFT_MID, 50, 0);

    return it;
}

/* 把网格图标离屏渲染成一张不透明 RGB565 位图并替换成 lv_img：
   滑动翻页时每帧只需整块 memcpy 贴图，不再重复绘制圆角渐变/阴影/字体。
   失败则保留原控件（不影响功能）。 */
static lv_obj_t * grid_snapshot_replace(uint8_t id, lv_obj_t * o)
{
    g_gi[id].snap = NULL;
    g_gi[id].pad  = 0;

    lv_img_dsc_t * dsc = lv_snapshot_take(o, LV_IMG_CF_TRUE_COLOR);
    if(dsc == NULL || dsc->data == NULL) {
        if(dsc) lv_snapshot_free(dsc);
        return o;
    }

    int16_t pad = (int16_t)(((int32_t)dsc->header.w - GRID_ICON) / 2);
    if(pad < 0) pad = 0;

    lv_obj_t * parent = lv_obj_get_parent(o);
    lv_obj_t * img = lv_img_create(parent);
    lv_img_set_src(img, dsc);
    lv_obj_set_size(img, dsc->header.w, dsc->header.h);
    lv_obj_set_pos(img, (lv_coord_t)(g_gi[id].bx - pad),
                        (lv_coord_t)(g_gi[id].by - pad));
    /* 快照图片只负责显示，点击由 scr_apps 统一按坐标判定 */
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_del(o);
    g_gi[id].snap = dsc;
    g_gi[id].pad  = pad;
    return img;
}

/* 应用当前风格：两套容器互斥显示 */
static void apps_apply_mode(void)
{
    if(g_mode == APPS_MODE_GRID) {
        if(g_wheel_box) lv_obj_add_flag(g_wheel_box, LV_OBJ_FLAG_HIDDEN);
        for(uint8_t i = 0; i < APP_CNT; i++) {
            if(g_gi[i].obj) lv_obj_clear_flag(g_gi[i].obj, LV_OBJ_FLAG_HIDDEN);
        }
        apps_loaded_cb(NULL);
    }
    else {
        for(uint8_t i = 0; i < APP_CNT; i++) {
            if(g_gi[i].obj) lv_obj_add_flag(g_gi[i].obj, LV_OBJ_FLAG_HIDDEN);
        }
        if(g_wheel_box) {
            lv_obj_clear_flag(g_wheel_box, LV_OBJ_FLAG_HIDDEN);
            wheel_apps.pos = 0;
            wheel_update(&wheel_apps);
        }
    }

    if(g_mode_btn) lv_obj_move_foreground(g_mode_btn);
}

static void apps_mode_btn_cb(lv_event_t * e)
{
    (void)e;
    g_mode = (g_mode == APPS_MODE_GRID) ? APPS_MODE_WHEEL : APPS_MODE_GRID;
    apps_apply_mode();
    toast_show(g_mode == APPS_MODE_GRID ? "蜂窝视图" : "列表视图");
}

static void build_apps_screen(void)
{
    scr_apps = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_apps);
    lv_obj_set_style_bg_color(scr_apps, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_apps, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_apps, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_apps, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_apps, grid_press_cb,    LV_EVENT_PRESSED,  NULL);
    lv_obj_add_event_cb(scr_apps, grid_pressing_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(scr_apps, grid_released_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(scr_apps, app_grid_click_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(scr_apps, apps_back_cb,     LV_EVENT_GESTURE,  NULL);
    lv_obj_add_event_cb(scr_apps, apps_load_start_cb, LV_EVENT_SCREEN_LOAD_START, NULL);
    lv_obj_add_event_cb(scr_apps, apps_loaded_cb,   LV_EVENT_SCREEN_LOADED, NULL);

    /* ---------- 风格一：轮盘列表（默认隐藏） ---------- */
    g_wheel_box = lv_obj_create(scr_apps);
    lv_obj_remove_style_all(g_wheel_box);
    lv_obj_set_size(g_wheel_box, 296, 240);
    lv_obj_align(g_wheel_box, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_opa(g_wheel_box, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(g_wheel_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g_wheel_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_wheel_box, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(g_wheel_box, LV_OBJ_FLAG_HIDDEN);

    for(uint8_t i = 0; i < APP_CNT; i++) make_wheel_item(g_wheel_box, &apps[i], i);

    wheel_init(&wheel_apps, g_wheel_box, APP_PITCH, APP_ITEM_H, APP_CNT,
               APP_ZOOM_MAX, APP_ZOOM_MIN, APP_OPA_MIN, 0x1C1C1E);
    wheel_apps.keep_fx = 1;         /* 应用轮盘保留环形缩放/淡出特效 */
    wheel_update(&wheel_apps);

    /* ---------- 风格二：6 格分页网格（3 列 × 2 行） ---------- */
    g_page        = 0;
    g_off_x       = 0;
    g_page_target = 0;
    g_anim_on     = false;

    for(uint8_t i = 0; i < APP_CNT; i++) {
        const uint8_t pg = (uint8_t)(i / GRID_PER_PAGE);
        const uint8_t k  = (uint8_t)(i % GRID_PER_PAGE);
        const uint8_t c  = (uint8_t)(k % 3);
        const uint8_t r  = (uint8_t)(k / 3);

        lv_obj_t * o = make_app_item(scr_apps, &apps[i], i);
        g_gi[i].obj   = o;
        /* bx 里已经含了页偏移，翻页时整条轨道加同一个 g_off_x 即可 */
        g_gi[i].bx    = (lv_coord_t)(pg * GRID_PAGE_W + GRID_X0 + c * GRID_PITCH_X);
        g_gi[i].by    = (lv_coord_t)(GRID_ROW0 + r * GRID_PITCH_Y);
        g_gi[i].lx    = g_gi[i].bx;
        g_gi[i].ly    = g_gi[i].by;
        g_gi[i].lz    = 256;
        g_gi[i].lo    = LV_OPA_COVER;
        g_gi[i].extra = 256;
        g_gi[i].fresh = 1;
        lv_obj_set_pos(o, g_gi[i].lx, g_gi[i].ly);
    }

    /* 布局完成后把每个图标预渲染成位图，横向翻页/切换时只贴图 */
    lv_obj_update_layout(scr_apps);
    for(uint8_t i = 0; i < APP_CNT; i++) {
        if(g_gi[i].obj) {
            g_gi[i].obj = grid_snapshot_replace(i, g_gi[i].obj);
        }
    }

    /* ---------- 底部页点：4 页 ---------- */
    for(uint8_t i = 0; i < GRID_PAGES; i++) {
        lv_obj_t * d = lv_obj_create(scr_apps);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 5, 5);
        lv_obj_set_pos(d, (lv_coord_t)(148 - (GRID_PAGES * 5 + (GRID_PAGES - 1) * 6) / 2
                                       + i * 11), 212);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, lv_color_hex(0x48484A), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        g_page_dots[i] = d;
    }
    grid_dots_refresh();

    /* ---------- 右上角：风格切换按钮 ----------
     * 圆角屏右上弧角（R≈44）会吃掉贴角区域，所以横向内缩到安全线。 */
    g_mode_btn = lv_obj_create(scr_apps);
    lv_obj_remove_style_all(g_mode_btn);
    lv_obj_set_size(g_mode_btn, 26, 26);
    lv_obj_align(g_mode_btn, LV_ALIGN_TOP_RIGHT, -UI_SAFE_LR, 8);
    lv_obj_set_style_radius(g_mode_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(g_mode_btn, lv_color_hex(0x1C1C1E), 0);
    lv_obj_set_style_bg_opa(g_mode_btn, 165, 0);
    lv_obj_set_style_border_width(g_mode_btn, 1, 0);
    lv_obj_set_style_border_color(g_mode_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(g_mode_btn, 46, 0);
    lv_obj_clear_flag(g_mode_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g_mode_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(g_mode_btn, 6);
    lv_obj_add_event_cb(g_mode_btn, apps_mode_btn_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * mi = lv_label_create(g_mode_btn);
    lv_obj_set_style_text_font(mi, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(mi, C_WHITE, 0);
    lv_label_set_text(mi, LV_SYMBOL_LOOP);
    lv_obj_center(mi);

    grid_refresh();
}

/**********************
 *   4. 设置页（轮盘）
 **********************/
/* 把运行态刷到设置页右侧取值（被闹钟/蓝牙/麦克风等修改后调用） */
static void settings_value_refresh(void)
{
    uint8_t n = 0;
    for(uint8_t i = 0; i < ALARM_CNT; i++) if(alarms[i].used) n++;

    if(set_val_lbl[0]) lv_label_set_text_fmt(set_val_lbl[0], "%d 个", n);

    if(set_val_lbl[1]) lv_label_set_text_fmt(set_val_lbl[1], "%d月", clk_month);

    if(set_val_lbl[2]) lv_label_set_text_fmt(set_val_lbl[2], "%d%%", ui_st.vol);

    if(set_val_lbl[3]) {
        lv_label_set_text(set_val_lbl[3], (ui_st.bt_ok && bt_switch_on) ? "已连接" : "未连接");
        lv_obj_set_style_text_color(set_val_lbl[3],
                                    (ui_st.bt_ok && bt_switch_on) ? UI_GREEN : C_SUB, 0);
    }
    if(set_val_lbl[4]) {
        lv_label_set_text(set_val_lbl[4], ui_st.wifi_ok ? "已连接" : "未连接");
        lv_obj_set_style_text_color(set_val_lbl[4], ui_st.wifi_ok ? UI_GREEN : C_SUB, 0);
    }
    if(set_val_lbl[5]) {
        lv_label_set_text(set_val_lbl[5], ui_st.mic_muted ? "已关闭" : "开启");
        lv_obj_set_style_text_color(set_val_lbl[5], ui_st.mic_muted ? UI_ORANGE : C_SUB, 0);
    }
    if(set_val_lbl[6]) {
        lv_label_set_text_fmt(set_val_lbl[6], "%u%%", (unsigned)bright_pct());
        lv_obj_set_style_text_color(set_val_lbl[6],
                                    (bright_pct() >= 100) ? UI_GREEN : C_SUB, 0);
    }
    if(set_val_lbl[7]) lv_label_set_text_fmt(set_val_lbl[7], "%d月%d日", clk_month, clk_day);

    {
        const char *cur = net_ota_get_current_version();
        char vbuf[24];
        lv_snprintf(vbuf, sizeof(vbuf), "v%s", (cur && cur[0]) ? cur : "--");
        if(set_val_lbl[8]) lv_label_set_text(set_val_lbl[8], vbuf);   /* 系统更新 */
        if(set_val_lbl[9]) lv_label_set_text(set_val_lbl[9], vbuf);   /* 关于本机 */
    }
}

/* 音量浮层（− / 滑条 / 手机侧 AVRCP）改动后由 ui_speaker.c 回调 */
void watch_ui_volume_changed(void)
{
    settings_value_refresh();
}

/* ---------- 恢复出厂设置 ----------
 * 清掉所有用户链接与配置后自动重启进入配网页：
 *   - Wi-Fi：保存的 SSID/密码、当前 STA 模式配置、PMK/BSS/扫描缓存、DHCP 缓存
 *   - 蓝牙：断开当前连接、删除经典蓝牙全部配对记录（linkkey/远端设备信息）、清空 BLE 绑定
 *   - 云端/语音：断开豆包/千问等实时会话，清除京东 botId 等持久化账号信息
 *   - 其它：音量恢复默认、本地音乐断点、单备份升级 URL；置“重新配网”标志
 * 不会清除：设备 MAC/UUID/SN、射频/XOSC/WiFi-PA 校准、当前固件版本。
 * 注意：7912AB 上 system_reset() 软复位会丢失 RTC 时间，重启后先进入配网页，
 * 联网成功由 NTP 重新校时。
 * 清理由独立线程完成（story_voice_suspend/蓝牙命令需要阻塞等待），最后带
 * OTA 复位保持标记软复位，避免电池供电下被当成冷启动掉电。 */

static volatile uint8_t factory_reset_busy;

/* 把 syscfg 配置项清零（按当前存储长度写 0）：消费者读到的就是空/无效数据 */
static void factory_clear_syscfg(u16 id, u16 max_len)
{
    u8 *buf = malloc(max_len);
    if(buf == NULL) return;
    int n = syscfg_read(id, buf, max_len);
    if(n > 0) {
        if(n > (int)max_len) n = (int)max_len;
        memset(buf, 0, (size_t)n);
        syscfg_write(id, buf, (u16)n);
    }
    free(buf);
}

static void factory_reset_task(void *priv)
{
    (void)priv;
    printf("[FACTORY_RESET] start\n");
    msleep(300);                 /* 让 UI 先显示“正在恢复出厂设置”提示 */

    /* 1. 断开云端语音会话与本地唤醒，停止占用 MIC/网络 */
    story_voice_stop_talk();
    story_voice_suspend();
    aisp_suspend();

    /* 2. Wi-Fi：删除已保存凭据 + 当前模式，清掉连接/扫描缓存 */
    wifi_clear_provision();
    {
        struct wifi_stored_sta_info info;
        memset(&info, 0, sizeof(info));
        for(int i = 0; i < NETWORK_SSID_INFO_CNT; i++) {
            syscfg_write(WIFI_STA_INFO_IDX_START + i, &info, sizeof(info));
        }
    }
    factory_clear_syscfg(WIFI_PMK_INFO, 64);
    factory_clear_syscfg(WIFI_BSS_TABLE, 2048);
    factory_clear_syscfg(WIFI_SCAN_INFO, 2048);
    factory_clear_syscfg(VM_STA_IPADDR_INDEX, 128);
    wifi_and_network_off();

    /* 3. 蓝牙：断开连接 -> 删除经典蓝牙全部配对记录 -> 清 BLE 绑定 */
    user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
    user_send_cmd_prepare(USER_CTRL_CONNECTION_CANCEL, 0, NULL);
    user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
    for(int i = 0; i < 20 && get_total_connect_dev() > 0; i++) {
        msleep(50);
    }
    user_send_cmd_prepare(USER_CTRL_DEL_ALL_REMOTE_INFO, 0, NULL);
    ble_list_clear_all();
    msleep(500);                 /* 等协议栈把配对表删除写入 VM */

    /* 4. 其它用户配置复位 */
    uint8_t vol = 45;
    syscfg_write(CFG_MUSIC_VOL, &vol, sizeof(vol));

    uint8_t bot_zero = 0;
    syscfg_write(CFG_JD_BOT_ID, &bot_zero, 1);

    factory_clear_syscfg(VM_HTTP_SINGLE_UPDATE_URL, 512);
    factory_clear_syscfg(VM_STORY_ALARM_INDEX, sizeof(alarm_cfg_t));
    factory_clear_syscfg(VM_UPG_INDEX, 64);
    for(u16 id = VM_FLASH_BREAKPOINT_INDEX; id <= VM_USB1_BREAKPOINT_INDEX; id++) {
        factory_clear_syscfg(id, 64);
    }

    /* 5. 下次开机直接进入配网页 */
    uint8_t reconfig = 1;
    syscfg_write(VM_STORY_WIFI_RECONFIG_INDEX, &reconfig, sizeof(reconfig));

    /* 6. 电源保持标记 + 软复位：
       板上 PB7 自锁在复位早期需要 warm 判定，复用 OTA 的 reboot 标记保证
       电池供电不会因为复位源识别不可靠而掉电 */
    u32 boot_flag = VM_STORY_OTA_REBOOT_MAGIC;
    syscfg_write(VM_STORY_OTA_REBOOT_INDEX, &boot_flag, sizeof(boot_flag));

    printf("[FACTORY_RESET] done, reboot\n");
    msleep(200);
    system_reset();
}

static void factory_reset_cb(void)
{
    if(factory_reset_busy) return;
    factory_reset_busy = 1;

    speaker_toast("正在恢复出厂设置，请稍候...");
    int pid = thread_fork("factory_reset", 15, 4 * 1024, 0, NULL,
                          factory_reset_task, NULL);
    if(pid < 0) {
        printf("[FACTORY_RESET] task fork fail %d\n", pid);
        factory_reset_busy = 0;
        speaker_toast("恢复出厂设置失败");
        return;
    }

    /* 线程创建成功后才停 UI 定时器/收音状态：fork 失败时不能留下半停状态 */
    wake_word_req = 0;
    if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
    ai_voice_stop();
    ai_kws_suspend();
    wifi_scan_stop();
    if(wifi_conn_tmr) {
        lv_timer_del(wifi_conn_tmr);
        wifi_conn_tmr = NULL;
    }
}

static void setting_item_cb(lv_event_t * e)
{
    const uint8_t id = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(id >= SET_CNT) return;
    if(wheel_set.click_guard || wheel_set.drag > UI_TAP_SLOP) return;

    switch(settings[id].action) {
    case 1:      /* 闹钟 */
        alarm_from_settings = 1;
        alarm_open();
        break;
    case 2:      /* 音量：唤出可调音量浮层（− / 滑条 / +） */
        speaker_volume_overlay();
        break;
    case 3:      /* 蓝牙子页 */
        bt_from_settings = 1;
        bt_refresh();
        lv_scr_load_anim(scr_bt, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
        break;
    case 4:      /* 无线网络 */
        wifi_from_settings = 1;
        wifi_refresh();
        wifi_scan_start();
        lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
        break;
    case 5:      /* 麦克风：切换静音 */
        ui_st.mic_muted = !ui_st.mic_muted;
        if(ui_st.mic_muted && ai_talking) {
            story_voice_stop_talk();
            ai_talking = 0;
        }
        if(ui_st.mic_muted) {
            ai_kws_suspend();               /* 静音时停 KWS，避免后台仍收音 */
        } else if(lv_scr_act() != scr_ai || ai_state == AI_IDLE) {
            ai_kws_resume();
        }
        settings_value_refresh();
        speaker_statusbar_refresh();
        toast_show(ui_st.mic_muted ? "麦克风已关闭" : "麦克风已开启");
        break;
    case 6:      /* 亮度：弹出进度条浮层调光（10%~100% 共 10 挡） */
        brightness_overlay_show();
        break;
    case 7:      /* 关于本机 */
        lv_scr_load_anim(scr_about, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
        break;
    case 8:      /* 恢复出厂 */
        speaker_confirm("恢复出厂设置", "确定要清除 Wi-Fi、蓝牙配对和所有设置并重启？\n此操作不可撤销", factory_reset_cb);
        break;
    case 9:      /* 日期与时间 */
        lv_scr_load_anim(scr_datetime, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
        break;
    case 10:     /* 系统更新 */
        ota_open();
        break;
    case 11:     /* 日历 */
        calendar_open();
        break;
    default:
        toast_show(settings[id].name);
        break;
    }
}

static void make_set_item(lv_obj_t * parent, const setting_def_t * s, uint8_t id)
{
    lv_obj_t * it = lv_obj_create(parent);
    lv_obj_remove_style_all(it);
    lv_obj_set_size(it, SET_ITEM_W, SET_ITEM_H);
    lv_obj_set_style_radius(it, 14, 0);
    lv_obj_set_style_bg_color(it, C_ROW, 0);
    lv_obj_set_style_bg_opa(it, LV_OPA_COVER, 0);
    lv_obj_clear_flag(it, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(it, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(it, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_style_transform_pivot_x(it, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(it, lv_pct(50), 0);
    lv_obj_add_event_cb(it, setting_item_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)id);

    lv_obj_t * ic = lv_obj_create(it);
    lv_obj_remove_style_all(ic);
    lv_obj_set_size(ic, 26, 26);
    lv_obj_set_pos(ic, 7, (SET_ITEM_H - 26) / 2);
    lv_obj_set_style_radius(ic, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ic, lv_color_hex(s->color), 0);
    lv_obj_set_style_bg_opa(ic, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * sym = lv_label_create(ic);
    lv_obj_set_style_text_font(sym, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sym, C_WHITE, 0);
    lv_label_set_text(sym, s->sym);
    lv_obj_center(sym);

    lv_obj_t * tx = lv_label_create(it);
    lv_obj_set_style_text_font(tx, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(tx, C_WHITE, 0);
    lv_label_set_text(tx, s->name);
    lv_obj_align(tx, LV_ALIGN_LEFT_MID, 40, 0);

    lv_obj_t * vl = lv_label_create(it);
    lv_obj_set_style_text_font(vl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(vl, C_SUB, 0);
    lv_label_set_text(vl, s->value);
    lv_obj_align(vl, LV_ALIGN_RIGHT_MID, -10, 0);
    if(id < 16) set_val_lbl[id] = vl;
}

static void settings_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(scr_apps, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void settings_loaded_cb(lv_event_t * e)
{
    (void)e;
    settings_value_refresh();
    speaker_statusbar_refresh();
}

static void build_settings_screen(void)
{
    scr_settings = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_settings);
    lv_obj_set_style_bg_color(scr_settings, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_settings, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_settings, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_settings, settings_back_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(scr_settings, settings_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);

    /* 顶部：返回 + 标题 */
    lv_obj_t * back = lv_label_create(scr_settings);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 8);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 10);
    lv_obj_add_event_cb(back, settings_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_settings);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "设置");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    /* 轮盘：y 48..240，给顶部返回键留出独立区域，避免轮盘项盖住返回键 */
    lv_obj_t * cont = lv_obj_create(scr_settings);
    lv_obj_remove_style_all(cont);
    lv_obj_set_size(cont, 296, 192);
    lv_obj_align(cont, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(cont, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(cont, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(cont, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(cont, LV_OBJ_FLAG_EVENT_BUBBLE);

    for(uint8_t i = 0; i < SET_CNT; i++) make_set_item(cont, &settings[i], i);

    wheel_init(&wheel_set, cont, SET_PITCH, SET_ITEM_H, SET_CNT,
               SET_ZOOM_MAX, SET_ZOOM_MIN, SET_OPA_MIN, 0x3A3A3C);
    wheel_set.plain = 1;            /* 设置页改为纯垂直菜单：线性滚动，不做缩放 */
    wheel_update(&wheel_set);

    /* 返回键永远在最上层，防止轮盘项/内容盖住点击 */
    lv_obj_move_foreground(back);
}

/**********************
 *   4.1 日期与时间设置
 **********************/
static int dt_year, dt_month, dt_day, dt_hour, dt_min;
static lv_obj_t * dt_net_btn_lbl;
static volatile u8 dt_net_state;        /* 0=无结果 2=成功 3=失败 */
static u8 dt_net_syncing;               /* 1=正在网络同步 */
static uint32_t dt_net_start_tick;

static void dt_refresh_labels(void)
{
    if(dt_val_lbl[0]) lv_label_set_text_fmt(dt_val_lbl[0], "%d", dt_year);
    if(dt_val_lbl[1]) lv_label_set_text_fmt(dt_val_lbl[1], "%d", dt_month);
    if(dt_val_lbl[2]) lv_label_set_text_fmt(dt_val_lbl[2], "%d", dt_day);
    if(dt_val_lbl[3]) lv_label_set_text_fmt(dt_val_lbl[3], "%02d", dt_hour);
    if(dt_val_lbl[4]) lv_label_set_text_fmt(dt_val_lbl[4], "%02d", dt_min);
}

/* 进页面时从当前表盘时间同步一份编辑值；
   点“确定”前只改编辑值，不改系统时钟，返回/右滑视为放弃修改。 */
static void dt_sync(void)
{
    int32_t total = clk_base_min + (int32_t)((lv_tick_get() - clock_base_tick) / 60000);
    total %= 24 * 60;
    if(total < 0) total += 24 * 60;
    dt_year  = clk_year;
    dt_month = clk_month;
    dt_day   = clk_day;
    dt_hour  = (int)(total / 60);
    dt_min   = (int)(total % 60);
    dt_refresh_labels();
}

static void dt_update_net_btn(void)
{
    if(dt_net_btn_lbl)
        lv_label_set_text(dt_net_btn_lbl, dt_net_syncing ? "同步中..." : "网络同步");
}

static void dt_ntp_worker(void * priv)
{
    (void)priv;
    struct sys_time st;
    bool ok = clock_ntp_query(&st, 1, 2500);
    if(ok) ok = clock_rtc_write(&st);
    if(ok) {
        printf("[CLOCK] manual NTP sync ok: %04d-%02d-%02d %02d:%02d:%02d\n",
               st.year, st.month, st.day, st.hour, st.min, st.sec);
        (void)time(NULL);
        dt_net_state = 2;
    } else {
        printf("[CLOCK] manual NTP sync fail\n");
        dt_net_state = 3;
    }
}

static void dt_net_poll_cb(lv_timer_t * t)
{
    if(dt_net_state == 0) {
        if((uint32_t)(lv_tick_get() - dt_net_start_tick) > 15000) {
            lv_timer_del(t);
            dt_net_syncing = 0;
            dt_update_net_btn();
            toast_show("同步超时，请检查网络");
        }
        return;
    }

    u8 res = dt_net_state;
    dt_net_state = 0;
    lv_timer_del(t);
    dt_net_syncing = 0;
    dt_update_net_btn();

    if(res == 2) {
        clock_poll_rtc();
        dt_sync();              /* 网络同步后把编辑页数值也刷成最新时间 */
        toast_show("网络时间已同步");
    } else {
        toast_show("同步失败，请检查网络");
    }
}

static void dt_net_btn_cb(lv_event_t * e)
{
    (void)e;
    if(dt_net_syncing) return;
    if(wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
        toast_show("请先连接 WiFi");
        return;
    }

    dt_net_syncing = 1;
    dt_net_state = 0;
    dt_net_start_tick = lv_tick_get();
    dt_update_net_btn();
    if(thread_fork("dt_ntp", 8, 3 * 1024, 0, NULL, dt_ntp_worker, NULL) != 0) {
        dt_net_syncing = 0;
        dt_update_net_btn();
        toast_show("同步启动失败");
        return;
    }
    lv_timer_create(dt_net_poll_cb, 100, NULL);
}

static void dt_loaded_cb(lv_event_t * e)
{
    (void)e;
    dt_sync();
    dt_update_net_btn();
}

static void dt_shift(int field, int dir);

static void dt_btn_cb(lv_event_t * e)
{
    const uint8_t v = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    dt_shift(v >> 1, (v & 1) ? 1 : -1);
}

static void dt_shift(int field, int dir)
{
    switch(field) {
    case 0:
        dt_year += dir;
        if(dt_year < 2025) dt_year = 2025;   /* 与 RTC / NTP 有效年份下限一致 */
        if(dt_year > 2099) dt_year = 2099;
        break;
    case 1:
        dt_month += dir;
        if(dt_month < 1) dt_month = 12;
        if(dt_month > 12) dt_month = 1;
        break;
    case 2:
        dt_day += dir;
        if(dt_day < 1) dt_day = days_in_month(dt_year, dt_month);
        if(dt_day > days_in_month(dt_year, dt_month)) dt_day = 1;
        break;
    case 3:
        dt_hour = (dt_hour + dir + 24) % 24;
        break;
    case 4:
        dt_min = (dt_min + dir + 60) % 60;
        break;
    default:
        return;
    }

    /* 年/月改了，日可能越界 */
    if(dt_day > days_in_month(dt_year, dt_month))
        dt_day = days_in_month(dt_year, dt_month);
    dt_refresh_labels();
}

/* 点“确定”才真正把编辑值写入系统时钟 + RTC，并给出成功反馈 */
static void dt_confirm_cb(lv_event_t * e)
{
    (void)e;

    if(dt_day > days_in_month(dt_year, dt_month))
        dt_day = days_in_month(dt_year, dt_month);

    clk_year  = dt_year;
    clk_month = dt_month;
    clk_day   = dt_day;
    clk_wday  = calc_wday(clk_year, clk_month, clk_day);
    clk_base_min = (int32_t)dt_hour * 60 + dt_min;
    clock_base_tick = lv_tick_get();
    clock_last_min = clk_base_min;
    clock_save_rtc();               /* 写回 RTC，重启/掉电后保留 */

    clock_refresh();
    clock_seconds_refresh(clock_current_sec());
    settings_value_refresh();

    toast_show("日期时间已更新");
    lv_scr_load_anim(scr_settings, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static lv_obj_t * dt_make_btn(lv_obj_t * parent, int field, int dir)
{
    lv_obj_t * b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 26, 26);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, C_HL, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 6);
    lv_obj_add_event_cb(b, dt_btn_cb, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)((field << 1) | (dir > 0 ? 1 : 0)));
    press_feedback(b);

    lv_obj_t * s = lv_label_create(b);
    lv_obj_set_style_text_font(s, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s, C_WHITE, 0);
    lv_label_set_text(s, dir > 0 ? LV_SYMBOL_PLUS : LV_SYMBOL_MINUS);
    lv_obj_center(s);
    return b;
}

static void datetime_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(scr_settings, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void build_datetime_screen(void)
{
    static const char * const names[5] = { "年", "月", "日", "时", "分" };

    scr_datetime = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_datetime);
    lv_obj_set_style_bg_color(scr_datetime, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_datetime, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_datetime, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_datetime, datetime_back_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(scr_datetime, dt_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);

    lv_obj_t * back = lv_label_create(scr_datetime);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 16);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, datetime_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_datetime);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "日期与时间");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    for(int i = 0; i < 5; i++) {
        lv_obj_t * row = lv_obj_create(scr_datetime);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 246, 28);
        lv_obj_set_pos(row, 25, 40 + i * 31);
        lv_obj_set_style_radius(row, 12, 0);
        lv_obj_set_style_bg_color(row, C_ROW, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t * nm = lv_label_create(row);
        lv_obj_set_style_text_font(nm, &lv_font_watch_20, 0);
        lv_obj_set_style_text_color(nm, C_SUB, 0);
        lv_label_set_text(nm, names[i]);
        lv_obj_align(nm, LV_ALIGN_LEFT_MID, 14, 0);

        dt_val_lbl[i] = lv_label_create(row);
        lv_obj_set_style_text_font(dt_val_lbl[i], &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(dt_val_lbl[i], C_WHITE, 0);
        lv_label_set_text(dt_val_lbl[i], "--");
        lv_obj_align(dt_val_lbl[i], LV_ALIGN_LEFT_MID, 78, 0);

        lv_obj_t * minus = dt_make_btn(row, i, -1);
        lv_obj_align(minus, LV_ALIGN_RIGHT_MID, -46, 0);
        lv_obj_t * plus = dt_make_btn(row, i, 1);
        lv_obj_align(plus, LV_ALIGN_RIGHT_MID, -10, 0);
    }

    /* 底部左侧：网络同步按钮（联网时向 NTP 服务器取时间并写入 RTC） */
    lv_obj_t * net = lv_obj_create(scr_datetime);
    lv_obj_remove_style_all(net);
    lv_obj_set_size(net, 116, 28);
    lv_obj_align(net, LV_ALIGN_BOTTOM_MID, -52, -4);
    lv_obj_set_style_radius(net, 14, 0);
    lv_obj_set_style_bg_color(net, C_HL, 0);
    lv_obj_set_style_bg_opa(net, LV_OPA_COVER, 0);
    lv_obj_clear_flag(net, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(net, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(net, 6);
    lv_obj_add_event_cb(net, dt_net_btn_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(net);

    lv_obj_t * netl = lv_label_create(net);
    lv_obj_set_style_text_font(netl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(netl, C_WHITE, 0);
    lv_label_set_text(netl, "网络同步");
    lv_obj_center(netl);
    dt_net_btn_lbl = netl;

    /* 底部右侧：“确定”按钮：点击后提交并返回设置页，同时弹出“日期时间已更新”提示 */
    lv_obj_t * ok = lv_obj_create(scr_datetime);
    lv_obj_remove_style_all(ok);
    lv_obj_set_size(ok, 96, 28);
    lv_obj_align(ok, LV_ALIGN_BOTTOM_MID, 62, -4);
    lv_obj_set_style_radius(ok, 14, 0);
    lv_obj_set_style_bg_color(ok, C_ACCENT, 0);
    lv_obj_set_style_bg_opa(ok, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ok, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ok, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(ok, 6);
    lv_obj_add_event_cb(ok, dt_confirm_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(ok);

    lv_obj_t * okl = lv_label_create(ok);
    lv_obj_set_style_text_font(okl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(okl, C_WHITE, 0);
    lv_label_set_text(okl, "确定");
    lv_obj_center(okl);

    dt_sync();
}

/**********************
 *   4.1.1 日历（查看 + 设日期）
 **********************/
#define CAL_X0       22
#define CAL_Y0       78
#define CAL_CW       34
#define CAL_CH       20
#define CAL_PITCH_X  36
#define CAL_PITCH_Y  22
#define CAL_ROWS     6
#define CAL_COLS     7
#define CAL_CELLS    (CAL_ROWS * CAL_COLS)

static void cal_refresh(void)
{
    if(cal_month_lbl == NULL) return;

    lv_label_set_text_fmt(cal_month_lbl, "%d年%d月", cal_year, cal_month);

    const int first_wday = calc_wday(cal_year, cal_month, 1);   /* 0=周日 */
    const int dim = days_in_month(cal_year, cal_month);
    const bool clock_month = (cal_year == clk_year && cal_month == clk_month);

    for(int i = 0; i < CAL_CELLS; i++) {
        const int day = i - first_wday + 1;

        if(day < 1 || day > dim) {
            lv_obj_add_flag(cal_cell[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(cal_cell[i], LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text_fmt(cal_day_lbl[i], "%d", day);

        const bool selected = clock_month && day == clk_day;
        lv_obj_set_style_bg_opa(cal_cell[i], selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(cal_cell[i], C_ACCENT, 0);

        const int col = i % CAL_COLS;
        lv_color_t tc = C_WHITE;
        if(!selected && (col == 0 || col == 6)) tc = C_ORANGE;   /* 周末 */
        lv_obj_set_style_text_color(cal_day_lbl[i], tc, 0);
    }
}

static void cal_shift_month(int dir)
{
    cal_month += dir;
    if(cal_month < 1)  { cal_month = 12; cal_year--; }
    if(cal_month > 12) { cal_month = 1;  cal_year++; }
    if(cal_year < 2025) cal_year = 2025;
    if(cal_year > 2099) cal_year = 2099;
    cal_refresh();
}

static void cal_prev_cb(lv_event_t * e) { (void)e; cal_shift_month(-1); }
static void cal_next_cb(lv_event_t * e) { (void)e; cal_shift_month(1); }

static void cal_today_cb(lv_event_t * e)
{
    (void)e;
    cal_year  = clk_year;
    cal_month = clk_month;
    cal_refresh();
}

/* 点某一天：直接把它设为当前日期，时间保持不变 */
static void cal_day_cb(lv_event_t * e)
{
    const int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if(idx < 0 || idx >= CAL_CELLS) return;

    const int first_wday = calc_wday(cal_year, cal_month, 1);
    const int day = idx - first_wday + 1;
    if(day < 1 || day > days_in_month(cal_year, cal_month)) return;

    int32_t total = clk_base_min + (int32_t)((lv_tick_get() - clock_base_tick) / 60000);
    total %= 24 * 60;
    if(total < 0) total += 24 * 60;

    clk_year  = cal_year;
    clk_month = cal_month;
    clk_day   = day;
    clk_wday  = calc_wday(clk_year, clk_month, clk_day);
    clk_base_min    = total;              /* 保留当前时分，秒从 0 走 */
    clock_base_tick = lv_tick_get();
    clock_save_rtc();

    clock_refresh();
    settings_value_refresh();
    cal_refresh();
    toast_show("日期已更新");
}

static void calendar_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(scr_settings, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void calendar_open(void)
{
    if(scr_calendar == NULL) return;
    cal_year  = clk_year;
    cal_month = clk_month;
    cal_refresh();
    lv_scr_load_anim(scr_calendar, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void build_calendar_screen(void)
{
    static const char * const wd[7] = { "日", "一", "二", "三", "四", "五", "六" };

    scr_calendar = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_calendar);
    lv_obj_set_style_bg_color(scr_calendar, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_calendar, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_calendar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_calendar, calendar_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr_calendar);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 12);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, calendar_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_calendar);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "日历");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 2);

    cal_month_lbl = lv_label_create(scr_calendar);
    lv_obj_set_style_text_font(cal_month_lbl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(cal_month_lbl, C_WHITE, 0);
    lv_label_set_text(cal_month_lbl, "2026年12月");
    lv_obj_align(cal_month_lbl, LV_ALIGN_TOP_MID, 0, 30);

    /* 星期表头 */
    for(int c = 0; c < CAL_COLS; c++) {
        lv_obj_t * l = lv_label_create(scr_calendar);
        lv_obj_set_style_text_font(l, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(l, (c == 0 || c == 6) ? C_ORANGE : C_SUB, 0);
        lv_label_set_text(l, wd[c]);
        lv_obj_set_pos(l, CAL_X0 + c * CAL_PITCH_X, 56);
        lv_obj_set_width(l, CAL_CW);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }

    /* 6 × 7 日期格 */
    for(int i = 0; i < CAL_CELLS; i++) {
        const int r = i / CAL_COLS;
        const int c = i % CAL_COLS;

        lv_obj_t * cell = lv_obj_create(scr_calendar);
        lv_obj_remove_style_all(cell);
        lv_obj_set_size(cell, CAL_CW, CAL_CH);
        lv_obj_set_pos(cell, CAL_X0 + c * CAL_PITCH_X, CAL_Y0 + r * CAL_PITCH_Y);
        lv_obj_set_style_radius(cell, 6, 0);
        lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(cell, C_ACCENT, 0);
        lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(cell, cal_day_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t * day = lv_label_create(cell);
        lv_obj_set_style_text_font(day, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(day, C_WHITE, 0);
        lv_label_set_text(day, "");
        lv_obj_center(day);

        cal_cell[i] = cell;
        cal_day_lbl[i] = day;
    }

    /* 底部：上个月 / 今天 / 下个月 */
    lv_obj_t * nav = lv_obj_create(scr_calendar);
    lv_obj_remove_style_all(nav);
    lv_obj_set_size(nav, 132, 22);
    lv_obj_align(nav, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_clear_flag(nav, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(nav, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * prev = lv_obj_create(nav);
    lv_obj_remove_style_all(prev);
    lv_obj_set_size(prev, 34, 22);
    lv_obj_set_pos(prev, 0, 0);
    lv_obj_set_style_radius(prev, 11, 0);
    lv_obj_set_style_bg_color(prev, C_ROW, 0);
    lv_obj_set_style_bg_opa(prev, LV_OPA_COVER, 0);
    lv_obj_clear_flag(prev, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(prev, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(prev, 4);
    lv_obj_add_event_cb(prev, cal_prev_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(prev);
    lv_obj_t * pl = lv_label_create(prev);
    lv_obj_set_style_text_font(pl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(pl, C_ACCENT, 0);
    lv_label_set_text(pl, LV_SYMBOL_LEFT);
    lv_obj_center(pl);

    lv_obj_t * today = lv_obj_create(nav);
    lv_obj_remove_style_all(today);
    lv_obj_set_size(today, 48, 22);
    lv_obj_set_pos(today, 42, 0);
    lv_obj_set_style_radius(today, 11, 0);
    lv_obj_set_style_bg_color(today, C_ROW, 0);
    lv_obj_set_style_bg_opa(today, LV_OPA_COVER, 0);
    lv_obj_clear_flag(today, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(today, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(today, cal_today_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(today);
    lv_obj_t * tl = lv_label_create(today);
    lv_obj_set_style_text_font(tl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(tl, C_ACCENT, 0);
    lv_label_set_text(tl, "今天");
    lv_obj_center(tl);

    lv_obj_t * next = lv_obj_create(nav);
    lv_obj_remove_style_all(next);
    lv_obj_set_size(next, 34, 22);
    lv_obj_set_pos(next, 98, 0);
    lv_obj_set_style_radius(next, 11, 0);
    lv_obj_set_style_bg_color(next, C_ROW, 0);
    lv_obj_set_style_bg_opa(next, LV_OPA_COVER, 0);
    lv_obj_clear_flag(next, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(next, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(next, 4);
    lv_obj_add_event_cb(next, cal_next_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(next);
    lv_obj_t * nl = lv_label_create(next);
    lv_obj_set_style_text_font(nl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(nl, C_ACCENT, 0);
    lv_label_set_text(nl, LV_SYMBOL_RIGHT);
    lv_obj_center(nl);

    cal_year  = clk_year;
    cal_month = clk_month;
    cal_refresh();
}

/**********************
 *   4.2 系统升级（OTA，双备份网络升级）
 **********************/
enum {
    OTA_STEP_IDLE = 0,       /* 待检查 */
    OTA_STEP_CHECKING = 1,   /* 检查更新中 */
    OTA_STEP_AVAILABLE = 2,  /* 有新版本 */
    OTA_STEP_DOWNLOADING = 3,/* 下载/写入中 */
    OTA_STEP_DONE = 4,       /* 成功，等待自动重启 */
    OTA_STEP_FAIL = 5,       /* 检查或升级失败 */
    OTA_STEP_LATEST = 6,     /* 已是最新版本 */
};

static void ota_set_btn(const char * txt)
{
    if(ota_btn_lbl) lv_label_set_text(ota_btn_lbl, txt);
}

static void ota_format_cur_version(char * buf, int size)
{
    const char * v = net_ota_get_current_version();
    lv_snprintf(buf, size, "v%s", (v && v[0]) ? v : "--");
}

static void ota_set_fail_msg(int code, uint8_t stage)
{
    ota_fail_stage = stage;
    switch(code) {
    case -1:
        /* 检查阶段 -1=已有升级任务在跑；下载阶段 -1=get_update_data 网络/断流失败 */
        lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg),
                    stage == 0 ? "正在升级中" : "下载失败，请检查网络");
        break;
    case -2: lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "请先连接网络"); break;
    case -3: lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "升级地址错误"); break;
    case -4: lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "启动升级失败"); break;
    case -6: lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "检查更新失败"); break;
    case -7: lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "本机版本未配置"); break;
    case -8: lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "检查更新失败"); break;
    case -9: lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "请先检查更新"); break;
    case -10: lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "界面资源区地址异常"); break;
    case -11: lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "界面资源区地址未对齐"); break;
    default:
        if(stage == 0)
            lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "检查更新失败");
        else
            lv_snprintf(ota_fail_msg, sizeof(ota_fail_msg), "升级失败(%d)", code);
        break;
    }
}

/* 统一视觉：当前版本行 + 新版本行 + 状态行 + 按钮；图标/进度条随状态变色 */
static void ota_state_apply(void)
{
    uint32_t c1 = 0x0A84FF, c2 = 0x0050E6;
    const char * sym = LV_SYMBOL_DOWNLOAD;
    char cur[24];
    char new_ver[32];

    ota_format_cur_version(cur, sizeof(cur));
    if(ota_cur_lbl) lv_label_set_text_fmt(ota_cur_lbl, "当前版本 %s", cur);

    if(ota_server_ver[0]) lv_snprintf(new_ver, sizeof(new_ver), "新版本 v%s", ota_server_ver);
    else                  lv_snprintf(new_ver, sizeof(new_ver), "最新版本 --");

    switch(ota_step) {
    default:
    case OTA_STEP_IDLE:
        if(ota_ver_lbl) {
            lv_label_set_text(ota_ver_lbl, "最新版本 --");
            lv_obj_set_style_text_color(ota_ver_lbl, C_SUB, 0);
        }
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "点击检查更新");
        ota_set_btn("检查更新");
        if(ota_prog) {
            lv_bar_set_value(ota_prog, 0, LV_ANIM_OFF);
            lv_obj_set_style_bg_color(ota_prog, C_ACCENT, LV_PART_INDICATOR);
        }
        break;
    case OTA_STEP_CHECKING:
        if(ota_ver_lbl) {
            lv_label_set_text(ota_ver_lbl, "正在检查更新…");
            lv_obj_set_style_text_color(ota_ver_lbl, C_SUB, 0);
        }
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "请稍候…");
        ota_set_btn("检查中");
        if(ota_prog) {
            lv_bar_set_value(ota_prog, 0, LV_ANIM_OFF);
            lv_obj_set_style_bg_color(ota_prog, C_ACCENT, LV_PART_INDICATOR);
        }
        break;
    case OTA_STEP_AVAILABLE:
        if(ota_ui_only) {
            if(ota_ver_lbl) {
                lv_label_set_text(ota_ver_lbl, "发现新内容");
                lv_obj_set_style_text_color(ota_ver_lbl, C_WHITE, 0);
            }
            if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "有新内容可更新");
        } else {
            if(ota_ver_lbl) {
                lv_label_set_text(ota_ver_lbl, new_ver);
                lv_obj_set_style_text_color(ota_ver_lbl, C_WHITE, 0);
            }
            if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "发现新版本，建议更新");
        }
        ota_set_btn("下载更新");
        if(ota_prog) {
            lv_bar_set_value(ota_prog, 0, LV_ANIM_OFF);
            lv_obj_set_style_bg_color(ota_prog, C_ACCENT, LV_PART_INDICATOR);
        }
        break;
    case OTA_STEP_DOWNLOADING:
        if(ota_ver_lbl) {
            lv_label_set_text(ota_ver_lbl, ota_ui_only ? "发现新内容" : new_ver);
            lv_obj_set_style_text_color(ota_ver_lbl, C_WHITE, 0);
        }
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "准备中…");
        ota_set_btn("准备中");
        if(ota_prog) {
            lv_bar_set_value(ota_prog, 0, LV_ANIM_OFF);
            lv_obj_set_style_bg_color(ota_prog, C_ACCENT, LV_PART_INDICATOR);
        }
        break;
    case OTA_STEP_DONE:
        c1 = 0x32D74B; c2 = 0x1E9E36; sym = LV_SYMBOL_OK;
        if(ota_ver_lbl) {
            lv_label_set_text(ota_ver_lbl, ota_ui_only ? "内容更新完成" : new_ver);
            lv_obj_set_style_text_color(ota_ver_lbl, C_WHITE, 0);
        }
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "升级完成，正在重启…");
        ota_set_btn("正在重启");
        if(ota_prog) {
            lv_bar_set_value(ota_prog, 100, LV_ANIM_OFF);
            lv_obj_set_style_bg_color(ota_prog, UI_GREEN, LV_PART_INDICATOR);
        }
        break;
    case OTA_STEP_LATEST:
        c1 = 0x32D74B; c2 = 0x1E9E36; sym = LV_SYMBOL_OK;
        if(ota_ver_lbl) {
            lv_label_set_text(ota_ver_lbl, "已是最新版本");
            lv_obj_set_style_text_color(ota_ver_lbl, UI_GREEN, 0);
        }
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "当前已是最新版本");
        ota_set_btn("重新检查");
        if(ota_prog) {
            lv_bar_set_value(ota_prog, 100, LV_ANIM_OFF);
            lv_obj_set_style_bg_color(ota_prog, UI_GREEN, LV_PART_INDICATOR);
        }
        break;
    case OTA_STEP_FAIL:
        c1 = 0xFF453A; c2 = 0xC22A20; sym = LV_SYMBOL_CLOSE;
        if(ota_ver_lbl) {
            if(ota_server_ver[0]) {
                lv_label_set_text(ota_ver_lbl, new_ver);
                lv_obj_set_style_text_color(ota_ver_lbl, C_WHITE, 0);
            } else {
                lv_label_set_text(ota_ver_lbl, "最新版本 --");
                lv_obj_set_style_text_color(ota_ver_lbl, C_SUB, 0);
            }
        }
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl,
                                            ota_fail_msg[0] ? ota_fail_msg : "升级失败，请检查网络后重试");
        ota_set_btn("重试");
        if(ota_prog) lv_obj_set_style_bg_color(ota_prog, UI_RED, LV_PART_INDICATOR);
        break;
    }

    if(ota_icon) {
        lv_obj_set_style_bg_color(ota_icon, lv_color_hex(c1), 0);
        lv_obj_set_style_bg_grad_color(ota_icon, lv_color_hex(c2), 0);
    }
    if(ota_icon_sym) lv_label_set_text(ota_icon_sym, sym);
    /* 状态切换后整屏重绘一次，避免旧状态文字残留与新文字叠在一起 */
    if(scr_ota) lv_obj_invalidate(scr_ota);
}

static void ota_poll_cb(lv_timer_t * t)
{
    (void)t;

    if(ota_step == OTA_STEP_CHECKING) {
        u8 st = NET_OTA_CHECK_IDLE;
        int err = 0;
        char srv[16] = { 0 };

        net_ota_get_check_status(&st, &err, srv, sizeof(srv));
        if(st == NET_OTA_CHECK_BUSY) return;
        if(srv[0]) {
            /* 版本号只取数字，防止解析带出换行/url 等内容挤到界面 */
            int vi = 0;
            while(vi < (int)sizeof(ota_server_ver) - 1 &&
                  srv[vi] >= '0' && srv[vi] <= '9') {
                ota_server_ver[vi] = srv[vi];
                vi++;
            }
            ota_server_ver[vi] = 0;
        }
        if(st == NET_OTA_CHECK_AVAILABLE) {
            ota_check_retry = 0;
            ota_checked = 1;
            ota_ui_only = 0;
            ota_auto_pending = 0;
            ota_step = OTA_STEP_AVAILABLE;
            ota_state_apply();
        } else if(st == NET_OTA_CHECK_AVAILABLE_UI) {
            ota_check_retry = 0;
            ota_checked = 1;
            ota_ui_only = 1;
            ota_step = OTA_STEP_AVAILABLE;
            ota_state_apply();
            if(ota_auto_pending) {
                ota_auto_pending = 0;
                printf("WATCH_UI: auto download ui resource\n");
                ota_begin_download();
            }
        } else if(st == NET_OTA_CHECK_SAME || st == NET_OTA_CHECK_OLDER) {
            ota_check_retry = 0;
            ota_checked = 0;
            ota_auto_pending = 0;
            ota_step = OTA_STEP_LATEST;
            ota_state_apply();
            wifi_lp_sleep_ota_unlock();
        } else if(st == NET_OTA_CHECK_FAIL) {
            ota_checked = 0;
            if(!ota_check_retry) {
                /* 偶发网络/HTTPS 失败：自动再试一次，避免误报“检查更新失败” */
                ota_check_retry = 1;
                net_ota_check_reset();
                ota_begin_check();
                return;
            }
            ota_auto_pending = 0;
            ota_set_fail_msg(err, 0);
            ota_step = OTA_STEP_FAIL;
            ota_state_apply();
            wifi_lp_sleep_ota_unlock();
        }
    } else if(ota_step == OTA_STEP_DOWNLOADING) {
        u8 st = NET_OTA_STATE_IDLE;
        u8 pct = 0;
        int err = 0;

        net_ota_update_get_status(&st, &pct, &err);
        if(st == NET_OTA_STATE_DOWNLOADING) {
            int p = (int)pct;
            if(p < 0) p = 0;
            if(p > 99) p = 99;
            if(p != ota_pct_shown) {
                ota_pct_shown = p;
                if(p <= 0) {
                    /* 还没收到首块有效数据：显示准备中，不要停在 0%/1% 让人以为卡住 */
                    if(ota_prog) lv_bar_set_value(ota_prog, 0, LV_ANIM_OFF);
                    if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "准备中…");
                    ota_set_btn("准备中");
                } else {
                    if(ota_prog) lv_bar_set_value(ota_prog, p, LV_ANIM_OFF);
                    if(ota_state_lbl) {
                        if(ota_ui_only)
                            lv_label_set_text_fmt(ota_state_lbl, "正在更新内容 %d%%", p);
                        else
                            lv_label_set_text_fmt(ota_state_lbl, "正在下载 %d%%", p);
                    }
                    ota_set_btn(ota_ui_only ? "更新中" : "下载中");
                }
            }
        } else if(st == NET_OTA_STATE_DONE) {
            ota_step = OTA_STEP_DONE;
            ota_state_apply();
        } else if(st == NET_OTA_STATE_SAME) {
            ota_step = OTA_STEP_LATEST;
            net_ota_update_reset();
            ota_state_apply();
            wifi_lp_sleep_ota_unlock();
        } else if(st == NET_OTA_STATE_FAIL) {
            ota_set_fail_msg(err, 1);
            ota_step = OTA_STEP_FAIL;
            net_ota_update_reset();
            ota_state_apply();
            wifi_lp_sleep_ota_unlock();
        }
    }
}

/* 升级期间暂停/关停其它占网络/射频/CPU/音频的业务，避免抢带宽：
   - 云端语音 agent（WS/PCM）、本地 KWS 编码器
   - WiFi 扫描
   - 杰理服务器 MAC 分配任务（会重试 HTTPS，成功后还会重启 STA）
   hard=0（检查更新阶段）：只暂停蓝牙 A2DP / SD 本地播放，退出升级页后恢复
   hard=1（下载阶段）：其它功能全部关停，退出后不自动续播：
   - 停掉全部音乐（蓝牙 / SD），释放音频解码器与音频焦点
   - 停来电铃声
   - 关闭蓝牙（断开手机连接 + 停寻呼/扫描/自动回连），释放与 WiFi 的共射频 */
static void ota_pause_background(int hard)
{
    wifi_lp_sleep_ota_lock();   /* 下载/检查期间禁止 WiFi PSM 休眠，防止断流 */
    story_voice_stop_talk();
    story_voice_suspend();
    ai_kws_suspend();
    wifi_scan_stop();
    server_assign_macaddr_pause(1);

    if(!hard) {
        if(ui_st.src == UI_SRC_BT && mus_playing && get_total_connect_dev() > 0) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PAUSE, 0, NULL);
            mus_playing = false;
            if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PLAY);
            ota_bt_paused = 1;
        } else if(ui_st.src == UI_SRC_SD && sd_music_is_playing()) {
            sd_music_set_playing(0);
            mus_playing = false;
            if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PLAY);
            ota_sd_paused = 1;
        }
        return;
    }

    /* 下载阶段：其它功能全部关停 */
    call_ringtone_stop();
    music_stop_all();           /* 停蓝牙/SD 音乐，关 A2DP 通道，释放解码器与音频焦点 */
    ota_bt_paused = 0;
    ota_sd_paused = 0;
    if(bt_switch_on && bt_vm_ready && !ota_bt_off) {
        ota_bt_off = 1;
        bt_connection_disable();    /* 断开手机并关闭射频，避免 BT 与 WiFi 共射频抢带宽 */
        printf("WATCH_UI: ota download, bt off\n");
    }
}

static void ota_resume_background(void)
{
    wifi_lp_sleep_ota_unlock();
    server_assign_macaddr_pause(0);
    if(ota_bt_paused) {
        ota_bt_paused = 0;
        if(get_total_connect_dev() > 0) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PLAY, 0, NULL);
            mus_playing = true;
            if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PAUSE);
        }
    }
    if(ota_sd_paused) {
        ota_sd_paused = 0;
        if(ui_st.src == UI_SRC_SD && sd_music_active()) {
            sd_music_set_playing(1);
            mus_playing = sd_music_is_playing() ? true : false;
            if(mus_play_sym) lv_label_set_text(mus_play_sym, mus_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        }
    }
    if(ota_bt_off) {
        ota_bt_off = 0;
        if(bt_switch_on && bt_vm_ready) {
            printf("WATCH_UI: ota resume, bt on\n");
            bt_connection_enable();
        }
    }
}

static int ota_step_busy(void)
{
    return ota_step == OTA_STEP_CHECKING || ota_step == OTA_STEP_DOWNLOADING ||
           ota_step == OTA_STEP_DONE || net_ota_update_busy();
}

static void ota_begin_check(void)
{
    int ret;

    ota_pause_background(0);
    ret = net_ota_check_latest();
    if(ret != 0) {
        ota_auto_pending = 0;
        ota_set_fail_msg(ret, 0);
        ota_step = OTA_STEP_FAIL;
        ota_state_apply();
        wifi_lp_sleep_ota_unlock();
        return;
    }
    ota_server_ver[0] = 0;
    ota_checked = 0;
    ota_ui_only = 0;
    ota_step = OTA_STEP_CHECKING;
    ota_state_apply();
}

static void ota_begin_download(void)
{
    int ret;

    ota_pause_background(1);
    ret = net_ota_update_download();
    if(ret != 0) {
        ota_set_fail_msg(ret, 1);
        ota_step = OTA_STEP_FAIL;
        ota_state_apply();
        wifi_lp_sleep_ota_unlock();
        return;
    }
    ota_pct_shown = -1;
    ota_step = OTA_STEP_DOWNLOADING;
    ota_state_apply();
}

static void ota_open(void)
{
    if(!net_ota_update_busy() && ota_step != OTA_STEP_CHECKING && ota_step != OTA_STEP_DOWNLOADING) {
        net_ota_update_reset();
        net_ota_check_reset();
        ota_step = OTA_STEP_IDLE;
        ota_server_ver[0] = 0;
        ota_fail_msg[0] = 0;
        ota_fail_stage = 0;
        ota_checked = 0;
        ota_check_retry = 0;
        ota_pct_shown = -1;
        ota_ui_only = 0;
        ota_state_apply();
    }
    lv_scr_load_anim(scr_ota, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

/* OTA 升到新固件后首次联网：UIPACKRES 不在网络 OTA 包里，自动进升级页检查并补下
   界面资源（仅当清单 ui_crc 与本机不一致时才会真正下载，全量烧录的设备无动作）。 */
static void ota_auto_after_upgrade(void)
{
    static uint8_t done;
    if(done) return;
    if(!ui_st.wifi_ok) return;
    if(lv_scr_act() != scr_clock) return;
    if(!net_ota_was_just_upgraded()) {
        done = 1;
        return;
    }
    done = 1;
    printf("WATCH_UI: just upgraded, auto check ui resource\n");
    ota_auto_pending = 1;
    ota_open();
    ota_begin_check();
}

static void ota_btn_cb(lv_event_t * e)
{
    (void)e;

    switch(ota_step) {
    case OTA_STEP_IDLE:
    case OTA_STEP_LATEST:
        if(!ui_st.wifi_ok) {
            speaker_toast("请先连接网络");
            return;
        }
        ota_begin_check();
        break;
    case OTA_STEP_AVAILABLE:
        ota_begin_download();
        break;
    case OTA_STEP_FAIL:
        if(ota_fail_stage == 1 && ota_checked &&
           (ota_server_ver[0] || ota_ui_only)) {
            ota_begin_download();
        } else {
            if(!ui_st.wifi_ok) {
                speaker_toast("请先连接网络");
                return;
            }
            ota_check_retry = 0;
            ota_begin_check();
        }
        break;
    default:
        break;          /* 检查中/下载中/重启中：忽略连点 */
    }
}

static void ota_back_cb(lv_event_t * e)
{
    /* 检查/下载/等待重启过程中不许退出 */
    if(ota_step == OTA_STEP_CHECKING || ota_step == OTA_STEP_DOWNLOADING ||
       ota_step == OTA_STEP_DONE || net_ota_update_busy()) return;
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    if(ai_kws_suspended) ai_kws_resume();
    ota_resume_background();
    gesture_wait_release(e);
    lv_scr_load_anim(scr_settings, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void build_ota_screen(void)
{
    scr_ota = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_ota);
    lv_obj_set_style_bg_color(scr_ota, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_ota, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_ota, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_ota, ota_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr_ota);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 20);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, ota_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_ota);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "系统更新");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    /* 手表图标 + 当前版本 */
    lv_obj_t * ic = lv_obj_create(scr_ota);
    lv_obj_remove_style_all(ic);
    lv_obj_set_size(ic, 54, 54);
    lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, 32);
    lv_obj_set_style_radius(ic, 16, 0);
    lv_obj_set_style_bg_color(ic, lv_color_hex(0x0A84FF), 0);
    lv_obj_set_style_bg_grad_color(ic, lv_color_hex(0x0050E6), 0);
    lv_obj_set_style_bg_grad_dir(ic, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(ic, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_CLICKABLE);
    ota_icon = ic;                      /* 挂全局，供 ota_state_apply() 三态换色 */

    lv_obj_t * is = lv_label_create(ic);
    lv_obj_set_style_text_font(is, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(is, C_WHITE, 0);
    lv_label_set_text(is, LV_SYMBOL_DOWNLOAD);
    lv_obj_center(is);
    ota_icon_sym = is;                  /* 挂全局，供 ota_state_apply() 换符号 */

    ota_cur_lbl = lv_label_create(scr_ota);
    lv_obj_set_style_text_font(ota_cur_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(ota_cur_lbl, C_SUB, 0);
    lv_label_set_text(ota_cur_lbl, "当前版本 --");
    lv_obj_align(ota_cur_lbl, LV_ALIGN_TOP_MID, 0, 92);

    ota_ver_lbl = lv_label_create(scr_ota);
    lv_obj_set_style_text_font(ota_ver_lbl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(ota_ver_lbl, C_SUB, 0);
    lv_label_set_text(ota_ver_lbl, "最新版本 --");
    lv_obj_align(ota_ver_lbl, LV_ALIGN_TOP_MID, 0, 114);

    ota_prog = lv_bar_create(scr_ota);
    lv_obj_set_size(ota_prog, 210, 6);
    lv_obj_align(ota_prog, LV_ALIGN_TOP_MID, 0, 144);
    lv_bar_set_range(ota_prog, 0, 100);
    lv_obj_set_style_bg_color(ota_prog, C_HL, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ota_prog, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(ota_prog, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(ota_prog, C_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ota_prog, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(ota_prog, 3, LV_PART_INDICATOR);

    ota_state_lbl = lv_label_create(scr_ota);
    lv_obj_set_style_text_font(ota_state_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(ota_state_lbl, C_SUB, 0);
    lv_label_set_text(ota_state_lbl, "点击检查更新");
    lv_obj_align(ota_state_lbl, LV_ALIGN_TOP_MID, 0, 158);

    lv_obj_t * btn = lv_obj_create(scr_ota);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, 170, 36);
    lv_obj_align(btn, LV_ALIGN_BOTTOM_MID, 0, -14);
    lv_obj_set_style_radius(btn, 18, 0);
    lv_obj_set_style_bg_color(btn, C_ACCENT, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(btn, 4);
    lv_obj_add_event_cb(btn, ota_btn_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(btn);

    ota_btn_lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(ota_btn_lbl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(ota_btn_lbl, C_WHITE, 0);
    lv_label_set_text(ota_btn_lbl, "检查更新");
    lv_obj_center(ota_btn_lbl);

    ota_step = OTA_STEP_IDLE;
    ota_state_apply();                  /* 归位初始态 */
    ota_poll_tmr = lv_timer_create(ota_poll_cb, 100, NULL);
}

/* 柔和光斑：两层叠出边缘渐隐，模拟模糊 */
static void make_glow(lv_obj_t * parent, int32_t x, int32_t y, lv_coord_t d,
                      uint32_t c1, uint32_t c2, lv_opa_t opa)
{
    lv_obj_t * outer = lv_obj_create(parent);
    lv_obj_remove_style_all(outer);
    lv_obj_set_size(outer, d, d);
    lv_obj_set_pos(outer, x, y);
    lv_obj_set_style_radius(outer, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(outer, lv_color_hex(c2), 0);
    lv_obj_set_style_bg_opa(outer, (lv_opa_t)(opa / 3), 0);
    lv_obj_clear_flag(outer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(outer, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * inner = lv_obj_create(parent);
    lv_obj_remove_style_all(inner);
    lv_obj_set_size(inner, d * 3 / 4, d * 3 / 4);
    lv_obj_set_pos(inner, x + d / 8, y + d / 8);
    lv_obj_set_style_radius(inner, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(inner, lv_color_hex(c1), 0);
    lv_obj_set_style_bg_grad_color(inner, lv_color_hex(c2), 0);
    lv_obj_set_style_bg_grad_dir(inner, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(inner, opa, 0);
    lv_obj_clear_flag(inner, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(inner, LV_OBJ_FLAG_CLICKABLE);
}

/**********************
 *   5. 蓝牙配对（配好才放行音乐）
 **********************/
static void pair_ring_zoom_cb(void * var, int32_t v)
{
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, (lv_coord_t)v, 0);
}

static void pair_ring_opa_cb(void * var, int32_t v)
{
    lv_obj_set_style_border_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void pair_breath_cb(void * var, int32_t v)
{
    lv_obj_set_style_border_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void music_open(void)
{
    if(scr_music == NULL) return;
    lv_scr_load_anim(scr_music, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

/* 音源切换：右上角标签 / 标题 / 来源行 */
static void mus_source_apply(void)
{
    if(ui_st.src == UI_SRC_SD) {
        if(mus_src_tag) {
            lv_label_set_text(mus_src_tag, "音源:SD卡");
            lv_obj_set_style_text_color(mus_src_tag, C_ORANGE, 0);
        }
        if(mus_ttl) lv_label_set_text(mus_ttl, "SD 音乐");
        if(mus_song_lbl) {
            const char *nm = sd_music_current_name();
            lv_label_set_text(mus_song_lbl, (nm && nm[0]) ? nm : "SD 音乐");
        }
        if(mus_artist) {
            int cnt = sd_media_music_count();
            int idx = sd_music_current_index();
            if(cnt > 0 && idx >= 0) {
                lv_label_set_text_fmt(mus_artist, "SD卡 · %d/%d", idx + 1, cnt);
            } else {
                lv_label_set_text(mus_artist, "SD卡");
            }
        }
        return;
    }

    const bool bt = (ui_st.src == UI_SRC_BT);

    if(mus_src_tag) {
        lv_label_set_text(mus_src_tag, bt ? "音源:蓝牙" : "音源:在线");
        lv_obj_set_style_text_color(mus_src_tag, bt ? UI_BLUE : UI_ACCENT, 0);
    }
    if(mus_ttl)    lv_label_set_text(mus_ttl, bt ? "蓝牙音乐" : "在线音乐");
    if(mus_song_lbl) {
        lv_label_set_text(mus_song_lbl,
                          bt ? (bt_music_title[0] ? bt_music_title : "蓝牙音乐")
                             : "在线音乐");
    }
    if(mus_artist) {
        if(bt) {
            if(bt_music_artist[0])      lv_label_set_text(mus_artist, bt_music_artist);
            else if(bt_remote_name[0])  lv_label_set_text_fmt(mus_artist, "来自 %s", bt_remote_name);
            else                        lv_label_set_text(mus_artist, "蓝牙音乐");
        } else {
            lv_label_set_text(mus_artist, "在线音乐");
        }
    }
}

/* 控制区 3s 后自动隐藏，点播放页任意空白处重新唤出 */
static void mus_ctrl_hide_cb(lv_timer_t * t)
{
    lv_timer_del(t);
    mus_ctrl_tmr = NULL;
    if(mus_ctrl) lv_obj_add_flag(mus_ctrl, LV_OBJ_FLAG_HIDDEN);
}

static void mus_ctrl_show(void)
{
    if(mus_ctrl == NULL) return;
    lv_obj_clear_flag(mus_ctrl, LV_OBJ_FLAG_HIDDEN);
    if(mus_ctrl_tmr) lv_timer_del(mus_ctrl_tmr);
    mus_ctrl_tmr = lv_timer_create(mus_ctrl_hide_cb, 3000, NULL);
}

static void mus_tap_cb(lv_event_t * e)
{
    (void)e;
    mus_ctrl_show();
}

/* 进入播放页：蓝牙源直接进；在线源离线时拒绝；SD 卡读 music/ 下 mp3 */
static void music_enter(ui_src_t src)
{
    if(src == UI_SRC_ONLINE && !ui_st.wifi_ok) {
        speaker_toast("网络不可用，请检查 Wi-Fi");
        return;
    }

    ui_src_t old = ui_st.src;
    u8 bt_ch_was_on = bt_music_channel_enabled();

    if(src == UI_SRC_SD) {
        if(!sd_media_ready()) {
            speaker_toast("SD 卡请稍等");
            return;
        }
        if(!sd_music_active()) {
            /* 每次进入都重新扫描 music/（插拔卡/换卡后列表可能已变化） */
            int cnt = sd_media_scan_music();
            if(cnt <= 0) {
                speaker_toast("未找到音乐");
                return;
            }
        }
        /* 先尝试打开/启动 SD 播放，成功后才暂停蓝牙并切音源，避免切换失败把蓝牙停在暂停态；
           切走时记住的曲目号优先，不再每次都从第一首开始 */
        if(!sd_music_active()) {
            int idx = (sd_last_music_idx >= 0) ? sd_last_music_idx : 0;
            if(sd_music_play(idx) != 0) {
                speaker_toast("播放失败");
                return;
            }
        } else if(old != UI_SRC_SD && !sd_music_is_playing()) {
            sd_music_set_playing(1);
        }
        if(sd_music_current_index() >= 0) {
            sd_last_music_idx = sd_music_current_index();
        }
        if(old != UI_SRC_SD) {
            bt_music_set_channel(0);      /* 选 SD 音源：关闭蓝牙音频通道，避免 A2DP 抢占 */
            ui_st.src = UI_SRC_SD;
            sd_music_set_volume(ui_st.vol);
        }
        mus_playing = sd_music_is_playing() ? true : false;
        mus_total = sd_music_duration();
        mus_pos = sd_music_position();
        if(mus_play_sym) {
            lv_label_set_text(mus_play_sym, mus_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        }
        mus_source_apply();
        speaker_statusbar_refresh();
        music_open();
        mus_ctrl_show();
        mus_refresh();
        music_focus_sync();
        return;
    }

    if(old == UI_SRC_SD && sd_music_active()) {
        int idx = sd_music_current_index();
        if(idx >= 0) sd_last_music_idx = idx;
        sd_music_stop();
        mus_playing = false;
    }
    /* 只有明确进入蓝牙音源才允许 A2DP 解码输出；其它音源关闭蓝牙通道 */
    if(src == UI_SRC_BT) {
        bt_music_set_channel(1);
    } else {
        bt_music_set_channel(0);
    }
    ui_st.src = src;
    mus_source_apply();
    speaker_statusbar_refresh();
    music_open();
    mus_ctrl_show();

    if(src == UI_SRC_BT) {
        /* 先用已有的缓存同步刷新，再主动拉一次手机侧歌曲信息和进度 */
        mus_total = (bt_music_total_ms >= 1000) ? (int32_t)(bt_music_total_ms / 1000) : 0;
        mus_bt_pos_valid = 0;
        mus_bt_disp_pos = -1;
        mus_cmd_pending = 0;
        mus_meta_poll_tick = lv_tick_get();
        mus_refresh();
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_GET_MUSIC_INFO, 0, NULL);
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_GET_PLAY_TIME, 0, NULL);
        /* 刚从其它通道切到蓝牙：同步置乐观播放态；
           真正的 AVRCP PLAY 由 bt_music_channel_apply() 在 app_core 里补发，
           保证晚于未选蓝牙时可能残留的 PAUSE，避免切过来概率性没声音 */
        if(!bt_ch_was_on && get_total_connect_dev() > 0) {
            mus_cmd_pending = 1;
            mus_cmd_target  = 1;
            mus_cmd_tick    = lv_tick_get();
            mus_playing = true;
            if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PAUSE);
        }
        mus_bt_sync();
        if(mus_sync_tmr == NULL)
            mus_sync_tmr = lv_timer_create(mus_sync_cb, 100, NULL);
    } else {
        mus_pos = 0;
        mus_total = MUS_LEN;
        mus_refresh();
    }
    music_focus_sync();
}

/* 蓝牙连接状态变化（配对 / 设置页 / 手机侧断开时调用） */
void watch_ui_bt_state(bool connected)
{
    ui_st.bt_ok = connected;
    speaker_statusbar_refresh();

    /* 蓝牙源播放中被断开：停止音乐焦点并自动回待机主页 */
    if(!connected && ui_st.src == UI_SRC_BT) {
        bt_music_set_channel(0);    /* 断开后撤销蓝牙通道，重连不自动抢音频 */
        mus_playing = false;
        music_focus_paused = 0;
        if(music_focus_held) {
            music_focus_held = 0;
            audio_focus_release(AUDIO_FOCUS_MUSIC);
        }
        if(lv_scr_act() == scr_music) {
            lv_scr_load(scr_clock);
        }
    }
    /* 解除配对/OTA 下载关蓝牙导致的断开不要弹“蓝牙已断开” */
    if(!bt_unpair_busy && !ota_bt_off) {
        speaker_toast(connected ? "蓝牙已连接" : "蓝牙已断开");
    }
}

/* AI 点播在线音乐（等 AI 对话页接入后调用） */
void watch_ui_play_online(void)
{
    music_enter(UI_SRC_ONLINE);
}

/* AI 唤醒 ducking：播放音量压到 30%，对话结束恢复 */
void watch_ui_music_duck(bool on)
{
    if(on) {
        if(bt_call_active()) return;    /* 通话中不压低/改动音乐音量 */
        if(!mus_ducking) {
            mus_vol_save = ui_st.vol ? ui_st.vol : 45;
            mus_ducking = true;
        }
        uint8_t v = (uint8_t)((uint32_t)mus_vol_save * 30U / 100U);
        ui_st.vol = (v < 5U) ? 5U : v;
    } else if(mus_ducking) {
        ui_st.vol = mus_vol_save;
        mus_ducking = false;
    }
    if(ui_st.src == UI_SRC_BT) {
        bt_music_set_volume(ui_st.vol);     /* 蓝牙音源把压低后的音量同步给手机 */
    } else if(ui_st.src == UI_SRC_SD) {
        sd_music_set_volume(ui_st.vol);     /* SD 本地播放器同步压低后的音量 */
    }
}

/* ---------------- 音频焦点：音乐暂停/恢复/压低 ---------------- */
static int music_is_playing_now(void)
{
    if(ui_st.src == UI_SRC_SD) {
        return sd_music_is_playing();
    }
    if(!mus_playing) {
        return 0;
    }
    if(ui_st.src == UI_SRC_BT &&
       (get_total_connect_dev() <= 0 || !bt_music_channel_enabled())) {
        return 0;
    }
    return 1;
}

static int music_focus_active(void)
{
    return music_focus_held || music_focus_paused || music_is_playing_now();
}

/* 高优先级（闹钟等）抢占时暂停正在播放的音乐；若手机侧在闹钟期间又播放，会再次暂停 */
static void music_pause_for_focus(void)
{
    int playing = music_is_playing_now();

    if(playing) {
        if(ui_st.src == UI_SRC_BT) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PAUSE, 0, NULL);
            mus_cmd_pending = 1;
            mus_cmd_target  = 0;
            mus_cmd_tick    = lv_tick_get();
        } else if(ui_st.src == UI_SRC_SD) {
            sd_music_set_playing(0);
        }
        /* 在线：无真实播放器 */
        printf("[AUDIO_FOCUS] pause music\n");
    }

    if(!music_focus_paused) {
        music_focus_paused = 1;
        if(!music_focus_held) {
            music_focus_held = 1;
            audio_focus_request(AUDIO_FOCUS_MUSIC);
        }
    }
    if(mus_playing) {
        mus_playing = false;
        if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PLAY);
    }
}

/* 强制停掉全部音乐（蓝牙 / SD），用于 AI 抢占 / OTA 下载等高优先级场景：
   蓝牙同时关掉 A2DP 通道并暂停手机，防止退出 AI 前又自动续播；
   SD 直接释放 dec server，避免占用 DAC/音路影响 MIC 收音；
   停下后不自动恢复播放，由用户重新点播放。 */
static void music_stop_all(void)
{
    int active = sd_music_active() || sd_music_is_playing() ||
                 bt_music_channel_enabled() || mus_playing ||
                 music_focus_held || mus_ducking;

    if(!active) {
        return;
    }

    if(sd_music_active()) {
        int idx = sd_music_current_index();
        if(idx >= 0) sd_last_music_idx = idx;
    }
    sd_music_release();

    if(bt_music_channel_enabled() || (ui_st.src == UI_SRC_BT && mus_playing)) {
        if(get_total_connect_dev() > 0) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PAUSE, 0, NULL);
            mus_cmd_pending = 1;
            mus_cmd_target  = 0;
            mus_cmd_tick    = lv_tick_get();
        }
        bt_music_set_channel(0);
    }

    if(mus_ducking) {
        watch_ui_music_duck(false);
    }
    mus_playing = false;
    music_focus_paused = 0;
    if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PLAY);
    if(music_focus_held) {
        music_focus_held = 0;
        audio_focus_release(AUDIO_FOCUS_MUSIC);
    }
    printf("[AUDIO_FOCUS] stop all music\n");
}

/* 高优先级释放后恢复被暂停的音乐；若此时还有 AI 焦点，随后会被压低音量 */
static void music_resume_from_focus(void)
{
    if(!music_focus_paused) {
        return;
    }
    music_focus_paused = 0;

    if(power_key_is_user_off()) {
        if(music_focus_held) {
            music_focus_held = 0;
            audio_focus_release(AUDIO_FOCUS_MUSIC);
        }
        return;
    }
    music_focus_grace_until = lv_tick_get() + 1500;

    if(ui_st.src == UI_SRC_BT) {
        if(get_total_connect_dev() > 0 && bt_music_channel_enabled()) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PLAY, 0, NULL);
            mus_cmd_pending = 1;
            mus_cmd_target  = 1;
            mus_cmd_tick    = lv_tick_get();
            mus_bt_pos_tick = lv_tick_get();
            mus_playing = true;
            if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PAUSE);
            printf("[AUDIO_FOCUS] resume music (BT)\n");
        } else {
            mus_playing = false;
            if(music_focus_held) {
                music_focus_held = 0;
                audio_focus_release(AUDIO_FOCUS_MUSIC);
            }
        }
    } else if(ui_st.src == UI_SRC_SD) {
        if(sd_music_active()) {
            sd_music_set_playing(1);
            mus_playing = sd_music_is_playing() ? true : false;
            if(mus_play_sym) {
                lv_label_set_text(mus_play_sym, mus_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
            }
            printf("[AUDIO_FOCUS] resume music (SD)\n");
        } else {
            mus_playing = false;
            if(music_focus_held) {
                music_focus_held = 0;
                audio_focus_release(AUDIO_FOCUS_MUSIC);
            }
        }
    } else {
        mus_playing = true;
        printf("[AUDIO_FOCUS] resume music\n");
    }
}

/* 根据当前是否在播同步 MUSIC 焦点；AI 占用焦点时音乐必须停止 */
static void music_focus_sync(void)
{
    audio_focus_owner_t top = audio_focus_top();

    if(top == AUDIO_FOCUS_ALARM || top == AUDIO_FOCUS_CALL) {
        if(music_is_playing_now()) {
            music_pause_for_focus();
        }
        return;
    }
    if(top == AUDIO_FOCUS_AI) {
        music_stop_all();
        return;
    }
    if(music_focus_paused) {
        return;
    }

    if(music_is_playing_now()) {
        if(!music_focus_held) {
            music_focus_held = 1;
            audio_focus_request(AUDIO_FOCUS_MUSIC);
        }
    } else if(music_focus_held) {
        if((int32_t)(music_focus_grace_until - lv_tick_get()) < 0) {
            music_focus_held = 0;
            audio_focus_release(AUDIO_FOCUS_MUSIC);
        }
    }
}

static void watch_ui_audio_focus_cb(audio_focus_owner_t top,
                                    audio_focus_owner_t old, void *priv)
{
    (void)priv;
    printf("[AUDIO_FOCUS] %d -> %d\n", (int)old, (int)top);

    if(top == AUDIO_FOCUS_CALL) {
        /* 来电/通话最高优先级：打断闹钟、停 AI/麦、暂停音乐 */
        alarm_abort_for_call();
        ai_preempt_for_call();
        music_pause_for_focus();
        return;
    }
    if(top == AUDIO_FOCUS_ALARM) {
        ai_preempt_for_alarm();
        music_pause_for_focus();
        return;
    }
    if((old == AUDIO_FOCUS_ALARM || old == AUDIO_FOCUS_CALL) &&
       top != AUDIO_FOCUS_AI &&
       !(old == AUDIO_FOCUS_CALL && alarm_pending_after_call >= 0)) {
        music_resume_from_focus();
    }
    if(old == AUDIO_FOCUS_CALL && top != AUDIO_FOCUS_ALARM) {
        ai_kws_resume();
    }
    if(top == AUDIO_FOCUS_AI) {
        music_stop_all();
    } else if(mus_ducking) {
        watch_ui_music_duck(false);
    }
}

/* 来电抢占正在响的闹钟：停声、清稍后响定时器、释放 ALARM 焦点（CALL 仍为最高） */
static void alarm_abort_for_call(void)
{
    if(!alarm_ringing && lv_scr_act() != scr_alarm_ring) {
        return;
    }
    alarm_sound_stop();
    alarm_ringing = 0;
    if(alarm_snooze_tmr) {
        lv_timer_del(alarm_snooze_tmr);
        alarm_snooze_tmr = NULL;
    }
    if(call_prev_scr == NULL || call_prev_scr == scr_alarm_ring) {
        lv_obj_t * prev = alarm_ring_prev;
        if(prev == scr_boot) prev = NULL;
        call_prev_scr = prev;
    }
    alarm_ring_prev = NULL;
    audio_focus_release(AUDIO_FOCUS_ALARM);
    printf("[CALL] preempt alarm\n");
}

/* 本地来电铃声：手机不走带内铃声时才播，避免双重响铃 */
static void call_ringtone_start(void)
{
    if(call_ringing) {
        return;
    }
    if(bt_music_is_inband_ringtone()) {
        printf("[CALL] inband ringtone, skip local ring\n");
        return;
    }
    u8 vol = mus_ducking ? mus_vol_save : ui_st.vol;
    if(vol < 30) vol = 30;
    if(alarm_sound_play(ALARM_SOUND_RING_CALL, vol) == 0) {
        call_ringing = 1;
        printf("[CALL] local ringtone start\n");
    }
}

static void call_ringtone_stop(void)
{
    if(call_ringing) {
        alarm_sound_stop();
        call_ringing = 0;
        printf("[CALL] local ringtone stop\n");
    }
}

/* 开机延时打开经典蓝牙：等 WiFi 任务里的 btstack_init 完成 */
static void bt_enable_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);
    bt_vm_ready = 1;
    if(screen_off) {
        /* 息屏期间不打开蓝牙；唤醒时按 bt_off_by_screen 恢复 */
        if(bt_switch_on) bt_off_by_screen = 1;
    } else if(ota_step_busy()) {
        /* OTA 下载期间不打开蓝牙，避免和 WiFi 抢射频；退出升级页/失败后再恢复 */
        if(bt_switch_on) ota_bt_off = 1;
    } else {
        bt_connection_enable();
    }
    bt_refresh();
}

static const char *bt_local_name_text(void)
{
    /* bt_get_local_name() 每次都读 VM(CFG_BT_MAC_ADDR)，按键不存在会打
       “key_mac no crc” 日志；这里算一次缓存，避免 500ms 轮询刷屏。 */
    static char cache[32];
    if (!cache[0]) {
        const char * n = bt_get_local_name();
        snprintf(cache, sizeof(cache), "%s", (n && n[0]) ? n : "SmartBox");
    }
    return cache;
}

/* 查询 VM 远端设备库是否有有效配对记录（配对过但当前未连接也能查到） */
static void bt_paired_state_refresh(void)
{
    bd_addr_t mac;
    if(!bt_vm_ready) {          /* btstack 还没初始化完时不能碰远端库 */
        bt_dev_paired = 0;
        return;
    }
    u8 idx = (u8)(get_remote_dev_info_index() & 1);
    bool found = false;

    memset(mac, 0, sizeof(mac));
    if(restore_remote_device_info_opt(mac, 1, idx)) {
        found = true;
    } else {
        memset(mac, 0, sizeof(mac));
        if(restore_remote_device_info_opt(mac, 1, (u8)(idx ^ 1))) found = true;
    }
    if(found) {
        memcpy(bt_dev_mac, mac, 6);
        bt_dev_paired = 1;
    } else {
        memset(bt_dev_mac, 0, sizeof(bt_dev_mac));
        bt_dev_paired = 0;
    }
}

static void bt_obj_hide(lv_obj_t * o, bool hide)
{
    if(o == NULL) return;
    bool cur = lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) != 0;
    if(cur == hide) return;
    if(hide) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    else     lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
}

/* 蓝牙子页：有配对设备才显示“已配对设备”卡片 + 取消配对按钮 */
static void bt_paired_ui_refresh(void)
{
    static int8_t sub_style = -1;
    bool conn = bt_switch_on && (get_total_connect_dev() > 0);
    bool has = bt_switch_on && (bt_dev_paired || conn);

    bt_obj_hide(bt_paired_title_lbl, !has);
    bt_obj_hide(bt_paired_card, !has);
    bt_obj_hide(bt_unpair_btn, !has);
    if(!has || bt_paired_name_lbl == NULL || bt_paired_sub_lbl == NULL) return;

    char macs[20];
    snprintf(macs, sizeof(macs), "%02X:%02X:%02X:%02X:%02X:%02X",
             bt_dev_mac[0], bt_dev_mac[1], bt_dev_mac[2],
             bt_dev_mac[3], bt_dev_mac[4], bt_dev_mac[5]);
    const char * nm;
    /* 断线后仍保留上次连接的设备名（bt_music 不再在断开时清空），
       显示“已配对 · 未连接”时也优先用名字，没有再退回 MAC */
    if(bt_remote_name[0])  nm = bt_remote_name;
    else                   nm = macs;

    label_set_text_if_changed(bt_paired_name_lbl, nm);
    label_set_text_if_changed(bt_paired_sub_lbl, conn ? "已连接" : "已配对 · 未连接");
    int8_t ns = conn ? 1 : 0;
    if(ns != sub_style) {
        sub_style = ns;
        lv_obj_set_style_text_color(bt_paired_sub_lbl, conn ? UI_GREEN : C_SUB, 0);
    }
}

/* 配对页 / 蓝牙子页上显示“本机蓝牙名称”和“已连接设备”文字；
   用 change 比较，500ms 轮询不会反复标脏 UI。 */
static void bt_status_text_refresh(void)
{
    bool conn = (get_total_connect_dev() > 0);
    char buf[96];

    if(pair_name_lbl) label_set_text_if_changed(pair_name_lbl, bt_local_name_text());
    if(pair_state_lbl) {
        if(conn && bt_remote_name[0]) snprintf(buf, sizeof(buf), "已连接：%s", bt_remote_name);
        else snprintf(buf, sizeof(buf), "%s", conn ? "已连接" : "等待手机连接");
        label_set_text_if_changed(pair_state_lbl, buf);
    }

    if(bt_local_name_lbl) label_set_text_if_changed(bt_local_name_lbl, bt_local_name_text());
    if(bt_local_sub_lbl) {
        /* 本机名称卡片只作为“进入配对”入口，不再显示手机连接态；
           连接/配对状态统一由下面的“已配对设备”卡片展示，避免看起来像两台设备 */
        if(!bt_switch_on) snprintf(buf, sizeof(buf), "蓝牙已关闭");
        else if(conn || bt_dev_paired) snprintf(buf, sizeof(buf), "点击名称进入配对");
        else snprintf(buf, sizeof(buf), "未配对 · 点击名称配对");
        label_set_text_if_changed(bt_local_sub_lbl, buf);
    }

    bt_paired_ui_refresh();
}

/* 直接清空 VM 里经典蓝牙远端设备库（CFG_REMOTE_DB_00..19，每项 32 字节记录）。
   btstack 的 USER_CTRL_DEL_ALL_REMOTE_INFO 内部只删它认定的那个库索引，
   这里把两套库索引的记录都写成 0xFF 兜底，保证删干净。 */
static int bt_wipe_classic_remote_db_vm(void)
{
    u8 buf[32];
    int wiped = 0;
    for(u16 id = CFG_REMOTE_DB_00; id <= CFG_REMOTE_DB_19; id++) {
        int n = syscfg_read(id, buf, sizeof(buf));
        if(n <= 0) continue;
        memset(buf, 0xFF, sizeof(buf));
        if(syscfg_write(id, buf, sizeof(buf)) > 0) wiped++;
    }
    return wiped;
}

/* 设备侧解除配对：关可发现/可连接 -> 断开连接 -> 删除经典蓝牙全部配对记录 -> 清 BLE 绑定。
 * 协议栈断开/写 VM 需要等待，放工作线程；完成后由 bt_status_poll_cb 收尾。
 * 注意：手机端“已配对”记录由手机维护，设备无法远程删除；手机必须先
 * 忽略/取消配对再重新搜索，否则会拿旧 linkkey 回连失败（握手失败）。 */
static void bt_unpair_task(void * priv)
{
    (void)priv;
    printf("[BT_UNPAIR] start conn=%d\n", get_total_connect_dev());

    /* 清理期间先关闭可发现/可连接，防止手机断开后立刻用旧 linkkey 回连 */
    user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_DISABLE, 0, NULL);
    user_send_cmd_prepare(USER_CTRL_WRITE_CONN_DISABLE, 0, NULL);
    msleep(30);
    user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
    user_send_cmd_prepare(USER_CTRL_CONNECTION_CANCEL, 0, NULL);
    user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
    int waited = 0;
    while(get_total_connect_dev() > 0 && waited < 3000) {
        msleep(50);
        waited += 50;
    }
    if(get_total_connect_dev() > 0) {
        printf("[BT_UNPAIR] still connected after %dms, retry disconnect\n", waited);
        user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
        for(int i = 0; i < 40 && get_total_connect_dev() > 0; i++) {
            msleep(50);
        }
    }
    printf("[BT_UNPAIR] disconnect conn=%d waited=%dms\n",
           get_total_connect_dev(), waited);

    /* 1. 协议栈全量删库（USER_CTRL 命令经 runloop 异步执行） */
    user_send_cmd_prepare(USER_CTRL_DEL_ALL_REMOTE_INFO, 0, NULL);
    msleep(150);

    /* 2. 直接清 VM 远端库记录：不依赖协议栈内部索引 */
    int vm_wiped = bt_wipe_classic_remote_db_vm();

    /* 3. 再按协议栈实际库索引逐条删，覆盖其它缓存/记录 */
    int extra_del = 0;
    for(int i = 0; i < 12; i++) {
        u8 r = delete_last_device_from_vm();
        if(r == 0) break;
        extra_del++;
        msleep(20);
    }

    /* 4. 清 BLE 绑定 */
    ble_list_clear_all();
    msleep(50);

    /* 5. VM 已清空，重新读一遍刷新 RAM 里的远端设备记录/回连索引 */
    get_remote_device_info_from_vm();

    /* 6. 回读校验：两个库索引都应无有效记录 */
    bd_addr_t tmp_addr;
    memset(tmp_addr, 0, sizeof(tmp_addr));
    u8 left0 = restore_remote_device_info_opt(tmp_addr, 1, 0);
    memset(tmp_addr, 0, sizeof(tmp_addr));
    u8 left1 = restore_remote_device_info_opt(tmp_addr, 1, 1);
    if(left0 || left1) {
        printf("[BT_UNPAIR] retry wipe left0=%u left1=%u\n",
               (unsigned)left0, (unsigned)left1);
        vm_wiped += bt_wipe_classic_remote_db_vm();
        user_send_cmd_prepare(USER_CTRL_DEL_ALL_REMOTE_INFO, 0, NULL);
        msleep(120);
        for(int i = 0; i < 12; i++) {
            if(delete_last_device_from_vm() == 0) break;
            msleep(20);
        }
        get_remote_device_info_from_vm();
        memset(tmp_addr, 0, sizeof(tmp_addr));
        left0 = restore_remote_device_info_opt(tmp_addr, 1, 0);
        memset(tmp_addr, 0, sizeof(tmp_addr));
        left1 = restore_remote_device_info_opt(tmp_addr, 1, 1);
    }

    /* 7. 清理期间若手机又连回来，再断一次并复查 */
    if(get_total_connect_dev() > 0) {
        printf("[BT_UNPAIR] reconnected during wipe, disconnect again\n");
        user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
        for(int i = 0; i < 40 && get_total_connect_dev() > 0; i++) {
            msleep(50);
        }
        vm_wiped += bt_wipe_classic_remote_db_vm();
        get_remote_device_info_from_vm();
        memset(tmp_addr, 0, sizeof(tmp_addr));
        left0 = restore_remote_device_info_opt(tmp_addr, 1, 0);
        memset(tmp_addr, 0, sizeof(tmp_addr));
        left1 = restore_remote_device_info_opt(tmp_addr, 1, 1);
    }

    printf("[BT_UNPAIR] done conn=%d vm_wiped=%d extra_del=%d left=%u/%u\n",
           get_total_connect_dev(), vm_wiped, extra_del,
           (unsigned)left0, (unsigned)left1);
    bt_unpair_left = (u8)(left0 | left1);
    bt_unpair_done = 1;
}

static void bt_unpair_confirm_cb(void)
{
    if(bt_unpair_busy) return;
    if(!bt_switch_on) {
        speaker_toast("请先开启蓝牙");
        return;
    }
    bt_unpair_busy = 1;
    bt_unpair_done = 0;
    speaker_toast("正在取消配对...");

    if(thread_fork("bt_unpair", 15, 6 * 1024, 0, NULL,
                   bt_unpair_task, NULL) != 0) {
        printf("[BT_UNPAIR] task fork fail\n");
        bt_unpair_busy = 0;
        speaker_toast("取消配对失败");
    }
}

static void bt_unpair_btn_cb(lv_event_t * e)
{
    (void)e;
    if(bt_unpair_busy) {
        speaker_toast("正在取消配对...");
        return;
    }
    if(!bt_switch_on) {
        speaker_toast("请先开启蓝牙");
        return;
    }
    speaker_confirm("取消蓝牙配对",
                    "清除本机配对记录并断开连接\n手机蓝牙里需「忽略此设备」再重新搜索",
                    bt_unpair_confirm_cb);
}

/* 真实蓝牙连接状态：手机配对/回连后自动跳播放页 */
static void bt_status_poll_cb(lv_timer_t * t)
{
    (void)t;
    static uint8_t poll_div;
    bool connected = (get_total_connect_dev() > 0);

    /* 解除配对完成：连接态归零 -> 重新进入配对模式并打开配对页 */
    if(bt_unpair_busy && bt_unpair_done) {
        bt_unpair_busy = 0;
        bt_unpair_done = 0;
        bt_connected_prev = false;
        bt_paired = false;
        bt_conn_idx = 0xFF;
        pair_busy = false;
        bt_remote_name[0] = 0;
        {
            extern void bt_forget_last_remote(void);
            bt_forget_last_remote();    /* 清唤醒回连保存的手机地址 */
        }
        ui_st.bt_ok = false;
        if(pair_state_lbl) {
            lv_obj_set_style_text_color(pair_state_lbl, C_SUB, 0);
        }
        if(pair_card) {
            lv_anim_del(pair_card, pair_breath_cb);
            lv_obj_set_style_border_color(pair_card, C_HL, 0);
            lv_obj_set_style_border_opa(pair_card, 60, 0);
        }
        if(bt_switch_on) {
            pair_wait_tap = 1;
            speaker_toast("已取消配对\n请在手机蓝牙中忽略本机后重新搜索");
            if(lv_scr_act() == scr_bt && scr_pair) {
                /* 配对已删，返回直接回上一级（设置/应用列表），不回蓝牙子页 */
                pair_from_settings = bt_from_settings ? 1 : 0;
                lv_scr_load_anim(scr_pair, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
                /* 配对页加载回调看到 pair_wait_tap 不会自动开可发现，
                   等用户点“本机蓝牙”卡片再进入配对模式 */
            } else {
                pair_wait_tap = 0;
                bt_enter_pairing_mode();
            }
        } else {
            speaker_toast("已取消配对");
        }
        printf("[BT_UNPAIR] ui done left=%u\n", (unsigned)bt_unpair_left);
        bt_status_text_refresh();
        bt_refresh();
        settings_value_refresh();
        connected = (get_total_connect_dev() > 0);
    }

    mus_bt_sync();      /* 250ms：播放页平滑同步 AVRCP 状态/歌名/进度/音量 */
    mus_sd_sync();      /* 250ms：SD 本地音乐进度/自动下一首 */
    music_focus_sync(); /* 后台蓝牙播放/暂停也要同步给音频焦点 */
    /* 配对页/蓝牙页文字保持原 500ms 节奏，避免无谓的 snprintf/比较翻倍 */
    if ((++poll_div & 1) == 0) {
        bt_status_text_refresh();   /* 远端设备名可能稍后到，文字变了才刷 */
    }

    if(connected == bt_connected_prev) {
        return;
    }
    bt_connected_prev = connected;
    bt_paired = connected;
    bt_conn_idx = connected ? 0 : 0xFF;
    pair_busy = false;

    if(pair_state_lbl) {
        lv_obj_set_style_text_color(pair_state_lbl,
                                    connected ? lv_color_hex(0x30D158) : C_SUB, 0);
    }
    if(pair_card) {
        lv_anim_del(pair_card, pair_breath_cb);
        lv_obj_set_style_border_color(pair_card,
                                      connected ? lv_color_hex(0x30D158) : C_HL, 0);
        lv_obj_set_style_border_opa(pair_card, connected ? 160 : 60, 0);
    }

    watch_ui_bt_state(connected);
    bt_refresh();
    settings_value_refresh();
    /* 注意：蓝牙连上后不再自动切到播放页/蓝牙音源，
       由用户在播放界面的“音源:蓝牙/SD卡”选项里显式选择。 */
}

/* 连接成功：变绿 + 气泡提示（不自动切蓝牙音源） */
static void pair_done_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);
    bt_paired = true;
    pair_busy = false;
    ui_st.bt_ok = true;
    speaker_statusbar_refresh();
    bt_status_text_refresh();

    if(pair_state_lbl) {
        lv_obj_set_style_text_color(pair_state_lbl, lv_color_hex(0x30D158), 0);
    }
    if(pair_card) {
        lv_anim_del(pair_card, pair_breath_cb);
        lv_obj_set_style_border_color(pair_card, lv_color_hex(0x30D158), 0);
        lv_obj_set_style_border_opa(pair_card, 160, 0);
    }
    settings_value_refresh();
    bt_refresh();
    if(bt_remote_name[0]) {
        char tbuf[96];
        snprintf(tbuf, sizeof(tbuf), "已连接：%s", bt_remote_name);
        toast_show(tbuf);
    } else {
        toast_show("蓝牙已连接");
    }
}

static void pair_card_cb(lv_event_t * e)
{
    (void)e;

    if(get_total_connect_dev() > 0) { mus_src_select(UI_SRC_BT); return; }  /* 用户主动点：选蓝牙音源 */

    /* 打开可发现可连接，手机蓝牙里会看到本机名称 */
    pair_wait_tap = 0;
    bt_enter_pairing_mode();
    if(pair_hint_lbl) lv_label_set_text(pair_hint_lbl, "手机蓝牙搜索本机连接");
    bt_status_text_refresh();
    speaker_toast("请在手机蓝牙里搜索本机蓝牙连接");
}

static void pair_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    lv_obj_t * dst = (pair_from_settings == 1) ? scr_settings
                   : (pair_from_settings == 2) ? scr_bt : scr_apps;
    gesture_wait_release(e);
    lv_scr_load_anim(dst, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void pair_loaded_cb(lv_event_t * e)
{
    (void)e;
    if(!pair_wait_tap) {
        bt_enter_pairing_mode();       /* 一进配对页就进入可发现+可连接 */
    }
    bt_status_text_refresh();
    if(pair_hint_lbl) {
        lv_label_set_text(pair_hint_lbl,
                          pair_wait_tap ? "手机忽略旧配对后点此开启配对"
                                        : "手机蓝牙搜索本机连接");
    }
    if(pair_state_lbl) {
        bool conn = (get_total_connect_dev() > 0);
        lv_obj_set_style_text_color(pair_state_lbl,
                                    conn ? lv_color_hex(0x30D158) : C_SUB, 0);
    }
}

static void build_pair_screen(void)
{
    scr_pair = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_pair);
    lv_obj_set_style_bg_color(scr_pair, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_pair, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_pair, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_pair, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_pair, pair_back_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(scr_pair, pair_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);

    lv_obj_t * ttl = lv_label_create(scr_pair);
    lv_obj_set_style_text_font(ttl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(ttl, C_WHITE, 0);
    lv_label_set_text(ttl, "蓝牙音频");
    lv_obj_align(ttl, LV_ALIGN_TOP_MID, 0, 8);

    /* 左上角返回（触屏可点，手势也能滑） */
    lv_obj_t * back = lv_label_create(scr_pair);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 20);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, pair_back_cb, LV_EVENT_CLICKED, NULL);

    /* 雷达：两圈错相位向外扩散，中心一颗蓝牙球 */
    for(int i = 0; i < 2; i++) {
        lv_obj_t * r = lv_obj_create(scr_pair);
        lv_obj_remove_style_all(r);
        lv_obj_set_size(r, 96, 96);
        lv_obj_set_pos(r, 148 - 48, 82 - 48);
        lv_obj_set_style_radius(r, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, C_ACCENT, 0);
        lv_obj_set_style_border_opa(r, 120, 0);
        lv_obj_set_style_transform_pivot_x(r, lv_pct(50), 0);
        lv_obj_set_style_transform_pivot_y(r, lv_pct(50), 0);
        lv_obj_clear_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, r);
        lv_anim_set_exec_cb(&a, pair_ring_zoom_cb);
        lv_anim_set_values(&a, 130, 226);
        lv_anim_set_time(&a, 1500);
        lv_anim_set_playback_time(&a, 1500);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_delay(&a, (uint32_t)i * 750);
        lv_anim_start(&a);

        lv_anim_t b;
        lv_anim_init(&b);
        lv_anim_set_var(&b, r);
        lv_anim_set_exec_cb(&b, pair_ring_opa_cb);
        lv_anim_set_values(&b, 190, 0);
        lv_anim_set_time(&b, 1500);
        lv_anim_set_playback_time(&b, 1500);
        lv_anim_set_repeat_count(&b, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_delay(&b, (uint32_t)i * 750);
        lv_anim_start(&b);
    }

    lv_obj_t * ball = lv_obj_create(scr_pair);
    lv_obj_remove_style_all(ball);
    lv_obj_set_size(ball, 60, 60);
    lv_obj_set_pos(ball, 148 - 30, 82 - 30);
    lv_obj_set_style_radius(ball, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ball, lv_color_hex(0x5AC8FA), 0);
    lv_obj_set_style_bg_grad_color(ball, lv_color_hex(0x0A62D6), 0);
    lv_obj_set_style_bg_grad_dir(ball, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(ball, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ball, 1, 0);
    lv_obj_set_style_border_color(ball, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(ball, 60, 0);
    lv_obj_set_style_shadow_color(ball, C_ACCENT, 0);
    lv_obj_set_style_shadow_width(ball, 20, 0);
    lv_obj_set_style_shadow_opa(ball, 110, 0);
    lv_obj_clear_flag(ball, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(ball, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * bs = lv_label_create(ball);
    lv_obj_set_style_text_font(bs, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(bs, C_WHITE, 0);
    lv_label_set_text(bs, LV_SYMBOL_BLUETOOTH);
    lv_obj_center(bs);

    pair_state_lbl = lv_label_create(scr_pair);
    lv_obj_set_style_text_font(pair_state_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(pair_state_lbl, C_SUB, 0);
    lv_label_set_text(pair_state_lbl, "等待手机连接");
    lv_obj_align(pair_state_lbl, LV_ALIGN_TOP_MID, 0, 126);

    /* 本机蓝牙名称卡片：手机蓝牙里搜到的就是这个名字 */
    pair_card = lv_obj_create(scr_pair);
    lv_obj_remove_style_all(pair_card);
    lv_obj_set_size(pair_card, 236, 50);
    lv_obj_align(pair_card, LV_ALIGN_TOP_MID, 0, 148);
    lv_obj_set_style_radius(pair_card, 16, 0);
    lv_obj_set_style_bg_color(pair_card, C_ROW, 0);
    lv_obj_set_style_bg_opa(pair_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pair_card, 1, 0);
    lv_obj_set_style_border_color(pair_card, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(pair_card, 26, 0);
    lv_obj_clear_flag(pair_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(pair_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(pair_card, pair_card_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(pair_card);

    lv_obj_t * ci = lv_obj_create(pair_card);
    lv_obj_remove_style_all(ci);
    lv_obj_set_size(ci, 34, 34);
    lv_obj_set_pos(ci, 8, 8);
    lv_obj_set_style_radius(ci, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ci, lv_color_hex(0x8FDDFF), 0);
    lv_obj_set_style_bg_grad_color(ci, lv_color_hex(0x2085CC), 0);
    lv_obj_set_style_bg_grad_dir(ci, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(ci, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ci, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(ci, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * cis = lv_label_create(ci);
    lv_obj_set_style_text_font(cis, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(cis, C_WHITE, 0);
    lv_label_set_text(cis, LV_SYMBOL_BLUETOOTH);
    lv_obj_center(cis);

    pair_name_lbl = lv_label_create(pair_card);
    lv_obj_set_style_text_font(pair_name_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(pair_name_lbl, C_WHITE, 0);
    lv_label_set_text(pair_name_lbl, bt_local_name_text());
    lv_obj_align(pair_name_lbl, LV_ALIGN_LEFT_MID, 50, -7);

    lv_obj_t * cs = lv_label_create(pair_card);
    lv_obj_set_style_text_font(cs, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(cs, C_SUB, 0);
    lv_label_set_text(cs, "点击开启配对");
    lv_obj_align(cs, LV_ALIGN_LEFT_MID, 50, 10);

    lv_obj_t * hint = lv_label_create(scr_pair);
    lv_obj_set_style_text_font(hint, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x5A5A5E), 0);
    lv_label_set_text(hint, "手机蓝牙搜索本机连接");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -8);
    pair_hint_lbl = hint;
}

/**********************
 *   5.1 蓝牙设置子页
 **********************/
static void bt_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    lv_obj_t * dst = bt_from_settings ? scr_settings : scr_apps;
    gesture_wait_release(e);
    lv_scr_load_anim(dst, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 刷新蓝牙子页文本/开关态 */
static void bt_ui_style(void)
{
    if(bt_state_lbl) {
        label_set_text_if_changed(bt_state_lbl, bt_switch_on ? "蓝牙已开启" : "蓝牙已关闭");
        lv_obj_set_style_text_color(bt_state_lbl, bt_switch_on ? UI_GREEN : C_SUB, 0);
    }
    bt_status_text_refresh();
    if(bt_local_sub_lbl) {
        lv_obj_set_style_text_color(bt_local_sub_lbl, C_SUB, 0);
    }
}

static void bt_refresh(void)
{
    bt_paired_state_refresh();      /* 进入蓝牙页/状态变化时查一次 VM 配对记录 */
    bt_ui_style();
    if(bt_switch) {
        if(bt_switch_on) lv_obj_add_state(bt_switch, LV_STATE_CHECKED);
        else             lv_obj_clear_state(bt_switch, LV_STATE_CHECKED);
    }
    speaker_statusbar_refresh();
    settings_value_refresh();
}

static void bt_switch_cb(lv_event_t * e)
{
    bt_switch_on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    if(bt_switch_on) bt_connection_enable();
    else             bt_connection_disable();
    ui_st.bt_ok = bt_switch_on && (get_total_connect_dev() > 0);
    speaker_toast(bt_switch_on ? "蓝牙已开启" : "蓝牙已关闭");
    bt_refresh();
}

static void bt_pair_cb(lv_event_t * e)
{
    (void)e;
    pair_from_settings = 2;              /* 配完返回蓝牙子页 */
    pair_wait_tap = 0;

    /* 立刻可发现+可连接，手机端搜索本机蓝牙名称配对 */
    bt_enter_pairing_mode();

    bt_connected_prev = (get_total_connect_dev() > 0);
    bt_paired = bt_connected_prev;
    pair_busy = !bt_paired;
    bt_status_text_refresh();
    if(pair_state_lbl) {
        lv_obj_set_style_text_color(pair_state_lbl,
                                    bt_paired ? lv_color_hex(0x30D158) : C_SUB, 0);
    }
    speaker_toast("请在手机蓝牙里搜索本机蓝牙连接");
    if(scr_pair) lv_scr_load_anim(scr_pair, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void build_bt_screen(void)
{
    scr_bt = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_bt);
    lv_obj_set_style_bg_color(scr_bt, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_bt, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_bt, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_bt, bt_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr_bt);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    /* 参考 WiFi 页：返回键上移，和下方开关卡片错开，避免被卡片盖住 */
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 8);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 10);
    lv_obj_add_event_cb(back, bt_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_bt);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "蓝牙");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 4);

    speaker_statusbar(scr_bt);

    /* 总开关卡片 */
    lv_obj_t * swc = lv_obj_create(scr_bt);
    lv_obj_remove_style_all(swc);
    lv_obj_set_size(swc, 246, 32);
    lv_obj_set_pos(swc, 25, 38);
    lv_obj_set_style_radius(swc, 12, 0);
    lv_obj_set_style_bg_color(swc, C_ROW, 0);
    lv_obj_set_style_bg_opa(swc, LV_OPA_COVER, 0);
    lv_obj_clear_flag(swc, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t * swl = lv_label_create(swc);
    lv_obj_set_style_text_font(swl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(swl, C_WHITE, 0);
    lv_label_set_text(swl, "蓝牙");
    lv_obj_align(swl, LV_ALIGN_LEFT_MID, 12, 0);

    bt_state_lbl = lv_label_create(swc);
    lv_obj_set_style_text_font(bt_state_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(bt_state_lbl, UI_GREEN, 0);
    lv_label_set_text(bt_state_lbl, "蓝牙已开启");
    lv_obj_align(bt_state_lbl, LV_ALIGN_LEFT_MID, 74, 1);

    bt_switch = alarm_make_switch(swc);
    lv_obj_align(bt_switch, LV_ALIGN_RIGHT_MID, -10, 0);
    lv_obj_add_event_cb(bt_switch, bt_switch_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* 本机蓝牙名称：手机蓝牙里会搜到这个名字 */
    lv_obj_t * sec = lv_label_create(scr_bt);
    lv_obj_set_style_text_font(sec, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(sec, C_SUB, 0);
    lv_label_set_text(sec, "本机蓝牙");
    lv_obj_align(sec, LV_ALIGN_TOP_LEFT, 33, 74);

    lv_obj_t * card = lv_obj_create(scr_bt);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 246, 48);
    lv_obj_set_pos(card, 25, 92);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_bg_color(card, C_ROW, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, bt_pair_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(card);

    lv_obj_t * ic = lv_obj_create(card);
    lv_obj_remove_style_all(ic);
    lv_obj_set_size(ic, 30, 30);
    lv_obj_set_pos(ic, 8, 9);
    lv_obj_set_style_radius(ic, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ic, lv_color_hex(0x8FDDFF), 0);
    lv_obj_set_style_bg_grad_color(ic, lv_color_hex(0x2085CC), 0);
    lv_obj_set_style_bg_grad_dir(ic, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(ic, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * is = lv_label_create(ic);
    lv_obj_set_style_text_font(is, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(is, C_WHITE, 0);
    lv_label_set_text(is, LV_SYMBOL_BLUETOOTH);
    lv_obj_center(is);

    bt_local_name_lbl = lv_label_create(card);
    lv_obj_set_style_text_font(bt_local_name_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(bt_local_name_lbl, C_WHITE, 0);
    lv_label_set_text(bt_local_name_lbl, bt_local_name_text());
    lv_obj_align(bt_local_name_lbl, LV_ALIGN_LEFT_MID, 46, -8);

    bt_local_sub_lbl = lv_label_create(card);
    lv_obj_set_style_text_font(bt_local_sub_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(bt_local_sub_lbl, C_SUB, 0);
    lv_label_set_text(bt_local_sub_lbl, "等待手机连接");
    lv_obj_align(bt_local_sub_lbl, LV_ALIGN_LEFT_MID, 46, 10);

    /* 已配对设备：和上面的“本机蓝牙”分成两个明确的区块，
       只有存在真实配对记录/连接时才显示；无配对时隐藏，
       进入配对模式直接点上面的“本机蓝牙”名称卡片即可 */
    bt_paired_title_lbl = lv_label_create(scr_bt);
    lv_obj_set_style_text_font(bt_paired_title_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(bt_paired_title_lbl, C_SUB, 0);
    lv_label_set_text(bt_paired_title_lbl, "已配对设备");
    lv_obj_align(bt_paired_title_lbl, LV_ALIGN_TOP_LEFT, 33, 144);
    lv_obj_add_flag(bt_paired_title_lbl, LV_OBJ_FLAG_HIDDEN);

    bt_paired_card = lv_obj_create(scr_bt);
    lv_obj_remove_style_all(bt_paired_card);
    lv_obj_set_size(bt_paired_card, 246, 42);
    lv_obj_set_pos(bt_paired_card, 25, 162);
    lv_obj_set_style_radius(bt_paired_card, 12, 0);
    lv_obj_set_style_bg_color(bt_paired_card, C_ROW, 0);
    lv_obj_set_style_bg_opa(bt_paired_card, LV_OPA_COVER, 0);
    lv_obj_clear_flag(bt_paired_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bt_paired_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(bt_paired_card, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t * pic = lv_obj_create(bt_paired_card);
    lv_obj_remove_style_all(pic);
    lv_obj_set_size(pic, 28, 28);
    lv_obj_set_pos(pic, 8, 7);
    lv_obj_set_style_radius(pic, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(pic, lv_color_hex(0x30D158), 0);
    lv_obj_set_style_bg_grad_color(pic, lv_color_hex(0x1B8E3E), 0);
    lv_obj_set_style_bg_grad_dir(pic, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(pic, LV_OPA_COVER, 0);
    lv_obj_clear_flag(pic, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * pis = lv_label_create(pic);
    lv_obj_set_style_text_font(pis, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(pis, C_WHITE, 0);
    lv_label_set_text(pis, LV_SYMBOL_CALL);
    lv_obj_center(pis);

    bt_paired_name_lbl = lv_label_create(bt_paired_card);
    lv_obj_set_style_text_font(bt_paired_name_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(bt_paired_name_lbl, C_WHITE, 0);
    lv_obj_set_width(bt_paired_name_lbl, 182);
    lv_label_set_long_mode(bt_paired_name_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(bt_paired_name_lbl, "");
    lv_obj_align(bt_paired_name_lbl, LV_ALIGN_LEFT_MID, 44, -8);

    bt_paired_sub_lbl = lv_label_create(bt_paired_card);
    lv_obj_set_style_text_font(bt_paired_sub_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(bt_paired_sub_lbl, C_SUB, 0);
    lv_label_set_text(bt_paired_sub_lbl, "已配对");
    lv_obj_align(bt_paired_sub_lbl, LV_ALIGN_LEFT_MID, 44, 9);

    /* 解除配对：只在存在已配对设备时显示（设备侧清掉配对记录并回到配对模式） */
    bt_unpair_btn = lv_obj_create(scr_bt);
    lv_obj_remove_style_all(bt_unpair_btn);
    lv_obj_set_size(bt_unpair_btn, 246, 26);
    lv_obj_set_pos(bt_unpair_btn, 25, 208);
    lv_obj_set_style_radius(bt_unpair_btn, 13, 0);
    lv_obj_set_style_bg_color(bt_unpair_btn, C_ROW, 0);
    lv_obj_set_style_bg_opa(bt_unpair_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bt_unpair_btn, 1, 0);
    lv_obj_set_style_border_color(bt_unpair_btn, UI_RED, 0);
    lv_obj_set_style_border_opa(bt_unpair_btn, 70, 0);
    lv_obj_clear_flag(bt_unpair_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(bt_unpair_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(bt_unpair_btn, bt_unpair_btn_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(bt_unpair_btn);
    lv_obj_add_flag(bt_unpair_btn, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t * ul = lv_label_create(bt_unpair_btn);
    lv_obj_set_style_text_font(ul, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(ul, UI_RED, 0);
    lv_label_set_text(ul, "取消配对");
    lv_obj_center(ul);

    bt_ui_style();
}

/**********************
 *   5.2 WiFi 列表 / 密码 / 连接态
 **********************/
static void wifi_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }

    lv_obj_t * dst;

    /* 重新配网期间挂起了 KWS：退出配网页要恢复，否则表盘上唤醒词失效 */
    if(ai_kws_suspended) ai_kws_resume();

    if(ai_open_pending) {
        /* 从「打开对话缺网 → 去配网」进来：退出配网回表盘 */
        ai_open_pending = 0;
        ai_wake_start = 0;
        dst = scr_clock;
    } else {
        dst = wifi_from_settings ? scr_settings : scr_apps;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(dst, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 已连接行显示时把扫描列表下移，未连接时列表直接贴在开关卡片下面 */
static void wifi_layout_refresh(void)
{
    const bool conn = ui_st.wifi_ok;
    /* 顶部栏 0..36，开关卡 40..78，已连接行 82..118，列表跟在后面 */
    const lv_coord_t list_y = conn ? 122 : 82;
    const lv_coord_t list_h = conn ? 108 : 148;

    if(wifi_conn_row) {
        if(conn) lv_obj_clear_flag(wifi_conn_row, LV_OBJ_FLAG_HIDDEN);
        else     lv_obj_add_flag(wifi_conn_row, LV_OBJ_FLAG_HIDDEN);
    }
    if(wifi_list) {
        lv_obj_set_pos(wifi_list, WIFI_LIST_X, list_y);
        lv_obj_set_size(wifi_list, WIFI_LIST_W, list_h);
    }
    if(wifi_scan_lbl) {
        lv_obj_set_pos(wifi_scan_lbl, 28, list_y + 4);
    }
}

static void wifi_scan_btn_cb(lv_event_t * e)
{
    (void)e;
    if(!wifi_is_on()) {
        speaker_toast("WiFi 未启动");
        return;
    }
    wifi_scan_start();
    speaker_toast("正在扫描");
}

static void wifi_switch_cb(lv_event_t * e)
{
    const bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);

    if (on) {
        wifi_on_pending = 1;
        wifi_and_network_on();
        speaker_toast("无线网络已开启");
        if(wifi_list && !wifi_scan_tmr) {
            wifi_scan_start();      /* 等 wifi_is_on 后自动发扫描 */
        }
    } else {
        wifi_on_pending = 0;
        wifi_scan_stop();
        if(wifi_conn_tmr) {
            lv_timer_del(wifi_conn_tmr);
            wifi_conn_tmr = NULL;
        }
        wifi_reconfig_active = 0;
        wifi_and_network_off();
        ui_st.wifi_ok = false;
        wifi_ap_cnt = 0;
        if(wifi_list) lv_obj_clean(wifi_list);
        speaker_toast("无线网络已关闭");
    }
    wifi_refresh();
    speaker_statusbar_refresh();
    settings_value_refresh();
}

/* 小锁：方体 + 上方的半圆弧 */
static void wifi_lock_make(lv_obj_t * parent, lv_coord_t x, lv_coord_t y)
{
    lv_obj_t * box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 10, 8);
    lv_obj_set_pos(box, x, y + 5);
    lv_obj_set_style_radius(box, 2, 0);
    lv_obj_set_style_bg_color(box, C_SUB, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * arc = lv_obj_create(parent);
    lv_obj_remove_style_all(arc);
    lv_obj_set_size(arc, 8, 8);
    lv_obj_set_pos(arc, x + 1, y + 1);
    lv_obj_set_style_radius(arc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(arc, 2, 0);
    lv_obj_set_style_border_color(arc, C_SUB, 0);
    lv_obj_set_style_border_side(arc, LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
}

static void wifi_conn_cb(lv_event_t * e)
{
    (void)e;
    speaker_toast("当前已连接");
}

static void wifi_ap_cb(lv_event_t * e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);

    if (idx < 0 || idx >= wifi_ap_cnt) return;
    const char *ssid = wifi_ap_ssid[idx];
    uint8_t auth = wifi_ap_auth[idx];

    /* 点当前已连接的热点：不重复弹密码页 */
    if (ui_st.wifi_ok && !strcmp(wifi_cur_ssid, ssid)) {
        speaker_toast("当前已连接");
        return;
    }

    wifi_cur_auth = auth;
    if (auth == WIFI_AUTH_MODE_OPEN) {
        /* 开放网络没有密码：清掉上一次残留密码，直接连接 */
        lv_snprintf(wifi_cur_ssid, sizeof(wifi_cur_ssid), "%s", ssid);
        memset(wifi_pass_buf, 0, sizeof(wifi_pass_buf));
        wifi_pass_len = 0;
        wifi_connect_start();
        return;
    }
    wifi_open_pass(ssid);
}

/* ---------------- WiFi 忘记网络 / 重新配网（参考安卓：长按网络） ---------------- */
static void wifi_lp_consume_release(lv_event_t * e)
{
    lv_indev_t * indev = lv_event_get_indev(e);
    if(indev == NULL) indev = lv_indev_get_act();
    if(indev) lv_indev_wait_release(indev);
}

static bool wifi_ssid_is_stored(const char * ssid)
{
    struct wifi_stored_sta_info stored[NETWORK_SSID_INFO_CNT];
    int n = wifi_get_stored_sta_info(stored);
    if(n > NETWORK_SSID_INFO_CNT) n = NETWORK_SSID_INFO_CNT;
    for(int i = 0; i < n; i++) {
        if(!strcmp((const char *)stored[i].ssid, ssid)) return true;
    }
    return false;
}

/* 忘记单个已保存的 WiFi；如果是当前连接则同时断开并标记重新配网 */
static void wifi_forget_ssid(const char * ssid)
{
    if(ssid == NULL || !ssid[0]) return;
    bool is_cur = (ui_st.wifi_ok && !strcmp(wifi_cur_ssid, ssid));
    printf("WATCH_UI: forget wifi [%s] cur=%d\n", ssid, (int)is_cur);

    wifi_del_stored_sta_info((char *)ssid);
    if(is_cur) {
        wifi_store_mode_info(SMP_CFG_MODE, "", "");
        wifi_reconfig_active = 1;
        ui_st.wifi_ok = false;
        wifi_cur_ssid[0] = '\0';
        memset(wifi_pass_buf, 0, sizeof(wifi_pass_buf));
        wifi_pass_len = 0;
        if(wifi_conn_tmr) {
            lv_timer_del(wifi_conn_tmr);
            wifi_conn_tmr = NULL;
        }
        uint8_t on = 1;
        syscfg_write(VM_STORY_WIFI_RECONFIG_INDEX, &on, sizeof(on));
    }

    speaker_statusbar_refresh();
    settings_value_refresh();
    wifi_refresh();
    if(is_cur) {
        if(!wifi_is_on() && !wifi_on_pending) {
            wifi_on_pending = 1;
            wifi_and_network_on();
        }
        wifi_scan_start();
        speaker_toast("已忘记网络，请重新选择");
    } else {
        speaker_toast("已忘记网络");
    }
}

/* 清除全部配网信息并重新扫描（原 AI 页「重新配网」逻辑挪到 WiFi 页） */
static void wifi_reconfig_all(void)
{
    printf("WATCH_UI: reconfig wifi requested\n");
    if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
    ai_voice_stop();
    if(ai_real) {
        story_voice_stop_talk();
        ai_talking = 0;
        story_voice_suspend();
        ai_session = 0;
    }
    ai_listen_beep = 0;
    ai_kws_suspend();
    ai_real = 0;
    ai_state = AI_IDLE;
    ai_preempted = 0;
    audio_focus_release(AUDIO_FOCUS_AI);
    ai_prev = NULL;
    ai_open_pending = 0;

    uint8_t on = 1;
    syscfg_write(VM_STORY_WIFI_RECONFIG_INDEX, &on, sizeof(on));
    wifi_clear_provision();

    wifi_reconfig_active = 1;
    ui_st.wifi_ok = false;
    wifi_st = 0;
    wifi_cur_ssid[0] = '\0';
    memset(wifi_pass_buf, 0, sizeof(wifi_pass_buf));
    wifi_pass_len = 0;
    if(wifi_conn_tmr) {
        lv_timer_del(wifi_conn_tmr);
        wifi_conn_tmr = NULL;
    }
    if(!wifi_is_on() && !wifi_on_pending) {
        wifi_on_pending = 1;
        wifi_and_network_on();
    }
    speaker_statusbar_refresh();
    settings_value_refresh();
    wifi_scan_start();
    wifi_refresh();
    speaker_toast("已清除配网，请重新选择网络");
}

static char wifi_forget_target[33];

static void wifi_forget_ok_cb(void)
{
    wifi_forget_ssid(wifi_forget_target);
}

static void wifi_reconfig_ok_cb(void)
{
    wifi_reconfig_all();
}

/* 已连接行长按：重新配网（清除全部保存的 WiFi） */
static void wifi_conn_long_cb(lv_event_t * e)
{
    wifi_lp_consume_release(e);
    speaker_confirm("重新配网", "将清除已保存的 WiFi 配置并断开，重新扫描选择网络？", wifi_reconfig_ok_cb);
}

/* 列表项长按：忘记该已保存网络；未保存的网络只提示 */
static void wifi_ap_long_cb(lv_event_t * e)
{
    wifi_lp_consume_release(e);
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if(idx < 0 || idx >= wifi_ap_cnt) return;
    const char *ssid = wifi_ap_ssid[idx];
    if(!wifi_ssid_is_stored(ssid) &&
       !(ui_st.wifi_ok && !strcmp(wifi_cur_ssid, ssid))) {
        speaker_toast("该网络未保存");
        return;
    }
    lv_snprintf(wifi_forget_target, sizeof(wifi_forget_target), "%s", ssid);
    char desc[96];
    lv_snprintf(desc, sizeof(desc), "忘记 %s 并删除保存的密码？", ssid);
    speaker_confirm("忘记网络", desc, wifi_forget_ok_cb);
}

/* ---------------- 真实 WiFi：扫描 / 连接 / 状态同步 ---------------- */

static uint8_t wifi_scan_req_sent;
static uint8_t wifi_scan_ticks;

static void wifi_scan_stop(void)
{
    if (wifi_scan_tmr) {
        lv_timer_del(wifi_scan_tmr);
        wifi_scan_tmr = NULL;
    }
}

static void wifi_list_update(void)
{
    if (!wifi_list) {
        return;
    }
    lv_obj_clean(wifi_list);
    for (uint8_t i = 0; i < wifi_ap_cnt; i++) {
        lv_obj_t *r = lv_obj_create(wifi_list);
        lv_obj_remove_style_all(r);
        lv_obj_set_pos(r, 0, i * WIFI_ROW_PITCH);
        lv_obj_set_size(r, WIFI_LIST_W, WIFI_ROW_H);
        lv_obj_set_style_radius(r, 14, 0);
        lv_obj_set_style_bg_color(r, C_ROW, 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(r, wifi_ap_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_add_event_cb(r, wifi_ap_long_cb, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);
        press_feedback(r);

        lv_obj_t *nm = lv_label_create(r);
        lv_obj_set_style_text_font(nm, &lv_font_music_16, 0);
        lv_obj_set_style_text_color(nm, C_WHITE, 0);
        lv_label_set_text(nm, wifi_ap_ssid[i]);
        lv_obj_set_width(nm, WIFI_LIST_W - 64);
        lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
        lv_obj_align(nm, LV_ALIGN_LEFT_MID, 14, 0);

        if (wifi_ap_auth[i] != WIFI_AUTH_MODE_OPEN)
            wifi_lock_make(r, WIFI_LIST_W - 40, (WIFI_ROW_H - 10) / 2);
        lv_obj_t *ar = lv_label_create(r);
        lv_obj_set_style_text_font(ar, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(ar, C_SUB, 0);
        lv_label_set_text(ar, LV_SYMBOL_RIGHT);
        lv_obj_align(ar, LV_ALIGN_RIGHT_MID, -10, 0);
    }
    if (wifi_scan_lbl) {
        if (wifi_ap_cnt > 0) lv_obj_add_flag(wifi_scan_lbl, LV_OBJ_FLAG_HIDDEN);
        else                 lv_obj_clear_flag(wifi_scan_lbl, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_scroll_to_y(wifi_list, 0, LV_ANIM_OFF);
}

/* 返回 1 表示这次拿到了结果（或已判定无结果），0 表示还要再等 */
static int wifi_scan_collect(void)
{
    u32 cnt = 0;
    struct wifi_scan_ssid_info *res = wifi_get_scan_result(&cnt);
    struct {
        char ssid[33];
        int  rssi;
        u8   auth;
    } tmp[32];
    int n = 0;

    if (!res) {
        if (wifi_scan_ticks >= 30) {
            wifi_ap_cnt = 0;
            wifi_list_update();
            if (wifi_scan_lbl) {
                lv_obj_clear_flag(wifi_scan_lbl, LV_OBJ_FLAG_HIDDEN);
                lv_label_set_text(wifi_scan_lbl, "未找到网络，点刷新重试");
            }
            return 1;
        }
        return 0;
    }

    for (u32 i = 0; i < cnt && n < (int)(sizeof(tmp) / sizeof(tmp[0])); i++) {
        if (res[i].ssid_len == 0 || res[i].ssid[0] == 0) {
            continue;
        }
        int dup = -1;
        for (int j = 0; j < n; j++) {
            if (!strcmp(tmp[j].ssid, res[i].ssid)) {
                dup = j;
                break;
            }
        }
        if (dup >= 0) {
            if (res[i].rssi > tmp[dup].rssi) {
                tmp[dup].rssi = res[i].rssi;
                tmp[dup].auth = (u8)res[i].auth_mode;
            }
            continue;
        }
        memset(&tmp[n], 0, sizeof(tmp[n]));
        strncpy(tmp[n].ssid, res[i].ssid, 32);
        tmp[n].rssi = res[i].rssi;
        tmp[n].auth = (u8)res[i].auth_mode;
        n++;
    }
    wifi_clear_scan_result();
    free(res);

    /* 按信号强度降序；移动整条记录（含 auth），否则认证方式会跟错 SSID */
    for (int i = 1; i < n; i++) {
        char ssid_mv[33];
        int  rssi_mv = tmp[i].rssi;
        u8   auth_mv = tmp[i].auth;

        memset(ssid_mv, 0, sizeof(ssid_mv));
        memcpy(ssid_mv, tmp[i].ssid, sizeof(ssid_mv));
        int j = i - 1;
        while (j >= 0 && tmp[j].rssi < rssi_mv) {
            tmp[j + 1] = tmp[j];
            j--;
        }
        memset(tmp[j + 1].ssid, 0, sizeof(tmp[j + 1].ssid));
        memcpy(tmp[j + 1].ssid, ssid_mv, sizeof(ssid_mv));
        tmp[j + 1].rssi = rssi_mv;
        tmp[j + 1].auth = auth_mv;
    }

    if (n > WIFI_AP_MAX) {
        n = WIFI_AP_MAX;
    }
    wifi_ap_cnt = (uint8_t)n;
    for (int i = 0; i < n; i++) {
        memset(wifi_ap_ssid[i], 0, sizeof(wifi_ap_ssid[i]));
        strncpy(wifi_ap_ssid[i], tmp[i].ssid, sizeof(wifi_ap_ssid[i]) - 1);
        wifi_ap_auth[i] = tmp[i].auth;
    }
    wifi_list_update();
    if (wifi_scan_lbl) {
        if (wifi_ap_cnt) {
            lv_obj_add_flag(wifi_scan_lbl, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(wifi_scan_lbl, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(wifi_scan_lbl, "未找到网络，点刷新重试");
        }
    }
    printf("WATCH_UI: scan %u ap, show %u\n", (unsigned)cnt, wifi_ap_cnt);
    return 1;
}

static void wifi_scan_poll_cb(lv_timer_t * t)
{
    (void)t;

    if (!wifi_scan_req_sent) {
        if (!wifi_is_on()) {
            if (++wifi_scan_ticks > 20) {
                wifi_scan_stop();
                if (wifi_scan_lbl) {
                    lv_obj_clear_flag(wifi_scan_lbl, LV_OBJ_FLAG_HIDDEN);
                    lv_label_set_text(wifi_scan_lbl, "WiFi 未启动");
                }
            }
            return;
        }
        wifi_clear_scan_result();
        /* 注意：wifi_scan_req() 返回 -1 表示 WiFi 正在扫描/连接中，
           按 SDK 说明只需等待结果，不能反复清结果、反复重发扫描请求。
           之前这里每 500ms 重试 + 清结果，会把已完成的扫描结果清掉，
           表现为 WiFi 列表永远扫不到东西。 */
        wifi_sta_scan_done_reset();
        int ret = wifi_scan_req();
        printf("WATCH_UI: scan req ret=%d\n", ret);
        wifi_scan_req_sent = 1;
        wifi_scan_ticks = 0;
        return;
    }

    wifi_scan_ticks++;
    /* 等 WIFI_EVENT_STA_SCAN_COMPLETED 扫描完成事件再取结果：
       固定 3s 时扫描可能只完成了一部分（列出 5 个左右），最多等 12s 兜底 */
    if (!wifi_sta_scan_done() && wifi_scan_ticks < 24) {
        return;
    }
    if (wifi_scan_collect()) {
        wifi_scan_stop();
    }
}

static void wifi_scan_start(void)
{
    wifi_scan_stop();
    wifi_scan_req_sent = 0;
    wifi_scan_ticks = 0;
    wifi_ap_cnt = 0;
    if (wifi_list) {
        lv_obj_clean(wifi_list);
    }
    wifi_layout_refresh();
    if (wifi_scan_lbl) {
        lv_obj_clear_flag(wifi_scan_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(wifi_scan_lbl, "正在扫描...");
    }
    wifi_scan_tmr = lv_timer_create(wifi_scan_poll_cb, 500, NULL);
}

static void wifi_conn_poll_cb(lv_timer_t * t)
{
    (void)t;
    enum wifi_sta_connect_state st = wifi_get_sta_connect_state();

    if (st == WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
        if (wifi_conn_tmr) {
            lv_timer_del(wifi_conn_tmr);
            wifi_conn_tmr = NULL;
        }
        wifi_st = 1;
        ui_st.wifi_ok = true;
        wifi_reconfig_active = 0;
        {
            u8 off = 0;
            syscfg_write(VM_STORY_WIFI_RECONFIG_INDEX, &off, sizeof(off));
        }
        wifi_state_apply();
        speaker_statusbar_refresh();
        return;
    }

    if (st == WIFI_STA_CONNECT_TIMEOUT_NOT_FOUND_SSID ||
        st == WIFI_STA_CONNECT_ASSOCIAT_FAIL ||
        st == WIFI_STA_CONNECT_ASSOCIAT_TIMEOUT ||
        st == WIFI_STA_NETWORK_STACK_DHCP_TIMEOUT ||
        lv_tick_get() - wifi_conn_t0 > 25000) {
        if (wifi_conn_tmr) {
            lv_timer_del(wifi_conn_tmr);
            wifi_conn_tmr = NULL;
        }
        if (st == WIFI_STA_CONNECT_TIMEOUT_NOT_FOUND_SSID) {
            wifi_st_err = "找不到该 Wi-Fi";
        } else if (st == WIFI_STA_CONNECT_ASSOCIAT_FAIL) {
            wifi_st_err = "密码错误或拒绝接入";
        } else if (st == WIFI_STA_CONNECT_ASSOCIAT_TIMEOUT) {
            wifi_st_err = "连接超时，请重试";
        } else if (st == WIFI_STA_NETWORK_STACK_DHCP_TIMEOUT) {
            wifi_st_err = "获取 IP 超时，请重试";
        } else {
            wifi_st_err = "连接失败，请重试";
        }
        wifi_st = 2;
        wifi_state_apply();
    }
}

/* 发起真实 STA 连接 */
static void wifi_connect_start(void)
{
    wifi_pass_editing = 0;
    wifi_st = 0;
    wifi_st_err = "请检查密码后重试";
    ui_st.wifi_ok = false;               /* 切换网络期间由连接轮询接管状态，避免旧连接状态串台 */
    speaker_statusbar_refresh();
    wifi_conn_t0 = lv_tick_get();
    wifi_state_apply();
    lv_scr_load_anim(scr_wifi_state, LV_SCR_LOAD_ANIM_FADE_ON, 200, 0, false);

    printf("WATCH_UI: connect [%s] auth=%u pwd_len=%u\n",
           wifi_cur_ssid, (unsigned)wifi_cur_auth, (unsigned)wifi_pass_len);
    wifi_sta_connect(wifi_cur_ssid, wifi_pass_buf, 1);

    if (wifi_conn_tmr) {
        lv_timer_del(wifi_conn_tmr);
    }
    wifi_conn_tmr = lv_timer_create(wifi_conn_poll_cb, 200, NULL);
}

/* 周期同步真实 WiFi 状态到状态栏 / 设置页 */
static void wifi_status_poll_cb(lv_timer_t * t)
{
    (void)t;
    bool on = (wifi_is_on() != 0);
    bool ok = (wifi_get_sta_connect_state() == WIFI_STA_NETWORK_STACK_DHCP_SUCC);

    /* 重新配网清掉旧配置后、新网络连上之前，旧链路即使还关联着也不算已配网 */
    if (wifi_reconfig_active) {
        ok = false;
    }

    if (on && wifi_on_pending) {
        wifi_on_pending = 0;
    }

    /* 正在切换/连接某个 AP 时，连接状态与目标 SSID 由 wifi_conn_poll_cb 管：
       这里若读到旧网络残留的 DHCP_SUCC，会把目标 SSID 覆盖回旧 SSID，重试时连错网 */
    if (wifi_conn_tmr == NULL && !wifi_pass_editing) {
        if (ok) {
            struct wifi_mode_info mi = {0};

            mi.mode = STA_MODE;
            wifi_get_mode_cur_info(&mi);
            if (mi.ssid && mi.ssid[0]) {
                strncpy(wifi_cur_ssid, mi.ssid, sizeof(wifi_cur_ssid) - 1);
            }
        }
    } else {
        ok = ui_st.wifi_ok;
    }

    bool changed = false;
    if (on != wifi_on_prev) {
        wifi_on_prev = on;
        changed = true;
        if (!on) {
            ui_st.wifi_ok = false;
        }
    }
    if (ok != ui_st.wifi_ok) {
        ui_st.wifi_ok = ok;
        changed = true;
    }
    if (changed) {
        speaker_statusbar_refresh();
        wifi_refresh();
        settings_value_refresh();
        if (ok && lv_scr_act() != scr_boot) kws_ensure_open();
    }
}

static void wifi_refresh(void)
{
    const bool on = (wifi_is_on() != 0) || wifi_on_pending;

    if(wifi_switch) {
        if(on) lv_obj_add_state(wifi_switch, LV_STATE_CHECKED);
        else   lv_obj_clear_state(wifi_switch, LV_STATE_CHECKED);
    }
    if(wifi_state_lbl) {
        lv_label_set_text(wifi_state_lbl,
                          on ? ((wifi_is_on() != 0) ? "已开启" : "开启中...") : "已关闭");
        lv_obj_set_style_text_color(wifi_state_lbl, on ? UI_GREEN : C_SUB, 0);
    }
    if(wifi_conn_name && wifi_cur_ssid[0]) {
        lv_label_set_text(wifi_conn_name, wifi_cur_ssid);
    }
    if(wifi_conn_sub) {
        lv_label_set_text(wifi_conn_sub, ui_st.wifi_ok ? "已连接" : "未连接");
        lv_obj_set_style_text_color(wifi_conn_sub, ui_st.wifi_ok ? UI_GREEN : C_SUB, 0);
    }
    wifi_layout_refresh();
    if(wifi_scan_lbl) {
        if(!on) {
            lv_obj_clear_flag(wifi_scan_lbl, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(wifi_scan_lbl, "WiFi 未启动");
        } else if(!wifi_scan_tmr && wifi_ap_cnt == 0) {
            lv_obj_clear_flag(wifi_scan_lbl, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(wifi_scan_lbl, "未找到网络，点刷新重试");
        }
    }
    speaker_statusbar_refresh();
    settings_value_refresh();
}

static void build_wifi_screen(void)
{
    scr_wifi = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_wifi);
    lv_obj_set_style_bg_color(scr_wifi, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_wifi, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_wifi, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_wifi, wifi_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr_wifi);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 8);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 10);
    lv_obj_add_event_cb(back, wifi_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_wifi);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "无线网络");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 4);

    speaker_statusbar(scr_wifi);

    /* 开关卡片（放大 + 内置刷新按钮，方便重新扫描） */
    lv_obj_t * swc = lv_obj_create(scr_wifi);
    lv_obj_remove_style_all(swc);
    lv_obj_set_size(swc, WIFI_LIST_W, 38);
    lv_obj_set_pos(swc, WIFI_LIST_X, 40);
    lv_obj_clear_flag(swc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(swc, 14, 0);
    lv_obj_set_style_bg_color(swc, C_ROW, 0);
    lv_obj_set_style_bg_opa(swc, LV_OPA_COVER, 0);
    lv_obj_clear_flag(swc, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t * swl = lv_label_create(swc);
    lv_obj_set_style_text_font(swl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(swl, C_WHITE, 0);
    lv_label_set_text(swl, "Wi-Fi");
    lv_obj_align(swl, LV_ALIGN_LEFT_MID, 14, 0);

    wifi_state_lbl = lv_label_create(swc);
    lv_obj_set_style_text_font(wifi_state_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(wifi_state_lbl, UI_GREEN, 0);
    lv_label_set_text(wifi_state_lbl, "已开启");
    lv_obj_align(wifi_state_lbl, LV_ALIGN_LEFT_MID, 76, 1);

    /* 刷新按钮：重新发起一次 WiFi 扫描 */
    lv_obj_t * rf = lv_obj_create(swc);
    lv_obj_remove_style_all(rf);
    lv_obj_set_size(rf, 52, 26);
    lv_obj_align(rf, LV_ALIGN_RIGHT_MID, -68, 0);
    lv_obj_set_style_radius(rf, 13, 0);
    lv_obj_set_style_bg_color(rf, C_ACCENT, 0);
    lv_obj_set_style_bg_opa(rf, LV_OPA_COVER, 0);
    lv_obj_clear_flag(rf, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(rf, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(rf, wifi_scan_btn_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(rf);

    lv_obj_t * rfl = lv_label_create(rf);
    lv_obj_set_style_text_font(rfl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(rfl, C_WHITE, 0);
    lv_label_set_text(rfl, "刷新");
    lv_obj_center(rfl);

    wifi_switch = alarm_make_switch(swc);
    lv_obj_set_size(wifi_switch, 50, 28);
    lv_obj_align(wifi_switch, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_add_event_cb(wifi_switch, wifi_switch_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* 已连接：只在真的连上时显示，位置紧贴开关卡片 */
    wifi_conn_row = lv_obj_create(scr_wifi);
    lv_obj_remove_style_all(wifi_conn_row);
    lv_obj_set_size(wifi_conn_row, WIFI_LIST_W, 36);
    lv_obj_set_pos(wifi_conn_row, WIFI_LIST_X, 82);
    lv_obj_set_style_radius(wifi_conn_row, 14, 0);
    lv_obj_set_style_bg_color(wifi_conn_row, C_ROW, 0);
    lv_obj_set_style_bg_opa(wifi_conn_row, LV_OPA_COVER, 0);
    lv_obj_clear_flag(wifi_conn_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(wifi_conn_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(wifi_conn_row, wifi_conn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(wifi_conn_row, wifi_conn_long_cb, LV_EVENT_LONG_PRESSED, NULL);
    press_feedback(wifi_conn_row);

    lv_obj_t * ck = lv_label_create(wifi_conn_row);
    lv_obj_set_style_text_font(ck, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(ck, UI_GREEN, 0);
    lv_label_set_text(ck, LV_SYMBOL_OK);
    lv_obj_align(ck, LV_ALIGN_LEFT_MID, 12, 0);

    lv_obj_t * cnm = lv_label_create(wifi_conn_row);
    lv_obj_set_style_text_font(cnm, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(cnm, C_WHITE, 0);
    lv_label_set_text(cnm, "");
    lv_obj_set_width(cnm, 160);
    lv_label_set_long_mode(cnm, LV_LABEL_LONG_DOT);
    lv_obj_align(cnm, LV_ALIGN_LEFT_MID, 38, 0);
    wifi_conn_name = cnm;

    lv_obj_t * csub = lv_label_create(wifi_conn_row);
    lv_obj_set_style_text_font(csub, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(csub, UI_GREEN, 0);
    lv_label_set_text(csub, "已连接");
    lv_obj_align(csub, LV_ALIGN_RIGHT_MID, -12, 0);
    wifi_conn_sub = csub;

    /* 扫描状态：列表为空时显示提示；有结果时隐藏，把空间全给列表 */
    wifi_scan_lbl = lv_label_create(scr_wifi);
    lv_obj_set_style_text_font(wifi_scan_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(wifi_scan_lbl, C_SUB, 0);
    lv_label_set_text(wifi_scan_lbl, "正在扫描...");

    wifi_list = lv_obj_create(scr_wifi);
    lv_obj_remove_style_all(wifi_list);
    lv_obj_set_pos(wifi_list, WIFI_LIST_X, 70);
    lv_obj_set_size(wifi_list, WIFI_LIST_W, 160);
    lv_obj_set_style_bg_opa(wifi_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(wifi_list, 0, 0);
    lv_obj_set_style_pad_all(wifi_list, 0, 0);
    lv_obj_set_scroll_dir(wifi_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(wifi_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_clear_flag(wifi_list, LV_OBJ_FLAG_SCROLL_ELASTIC);

    wifi_layout_refresh();
    wifi_refresh();
    lv_obj_move_foreground(back);
}

/* ---- 5.3 密码输入：大键软键盘（触摸，参考小屏触屏「放大键、少分页」做法） ----
 * 296×240 圆角屏布局（从上到下）：
 *   y=2..22    返回箭头(x=36) + SSID 标题(居中) + 右上「连接」胶囊
 *   y=24..50   密码条（左边掩码文本，末位明文；空时显示「输入密码」）
 *   y=54 起    4 行大键，键宽 52、行高 38、行距 42（面积约为旧版 3 倍）：
 *       r0  a b c d e            5 键
 *       r1  f g h i j            5 键
 *       r2   k l m                3 键（居中）
 *       r3  ⇧  N-Z  123  空格  ⌫  5 键（功能行）
 *   底行 y=180..218，屏底弧角在 y=218 处内边界约 x=6，整排都点得到。
 * 六层（每层都是 5/5/3，切层不移动键位）：
 *   0=字母 A–M，1=字母 N–Z，2=数字 + - _ .，3=常用符号，4=括号/引号，5=其余符号；
 *   3~5 覆盖全部 ASCII 可打印标点（WiFi 密码允许 0x20~0x7E）。 */

/* 键位几何：[行][列] */
static const lv_coord_t kb_x[4][10] = {
    {  10,  66, 122, 178, 234 },
    {  10,  66, 122, 178, 234 },
    {  66, 122, 178,   0,   0 },
    {  14,  60, 106, 152, 240 }
};
static const lv_coord_t kb_w[4][10] = {
    { 52, 52, 52, 52, 52 },
    { 52, 52, 52, 52, 52 },
    { 52, 52, 52,  0,  0 },
    { 44, 44, 44, 84, 42 }
};
/* 顶部栏加高后给键盘腾出的空间：4 行，行距 40，键高 36，末行贴底 */
#define KB_ROW_Y(r)     (72 + (int32_t)(r) * 40)
#define KB_H            36
#define KB_LAYER_CNT    6

/* 密码条渲染：0 位显示占位；其余前导 * 掩码，最后一位明文便于核对 */
static void wifi_text_refresh(void)
{
    if(wifi_pass_txt == NULL) return;

    if(wifi_pass_len == 0) {
        lv_label_set_text(wifi_pass_txt, "输入密码");
        lv_obj_set_style_text_color(wifi_pass_txt, C_SUB, 0);
        return;
    }

    char s[24];
    uint8_t n = wifi_pass_len;
    if(n > 20) n = 20;
    for(uint8_t i = 0; i + 1 < n; i++) s[i] = '*';
    s[n - 1] = wifi_pass_buf[wifi_pass_len - 1];
    s[n] = '\0';
    lv_label_set_text(wifi_pass_txt, s);
    lv_obj_set_style_text_color(wifi_pass_txt, C_WHITE, 0);
}

/* 每层键面：行 0/1 各 5 键，行 2 三键；每层 13 个字符。
   符号页覆盖完整 ASCII 标点（! " # $ % & ' ( ) * + , - . / : ; < = > ? @ [ \ ] ^ _ ` { | } ~） */
static const char * const kb_lay[KB_LAYER_CNT][3] = {
    { "abcde", "fghij", "klm" },     /* 0：字母 A–M */
    { "nopqr", "stuvw", "xyz" },     /* 1：字母 N–Z */
    { "12345", "67890", "-_." },     /* 2：数字 + 常用标点（@ 在功能行） */
    { "!@#$%", "^&*()", "-_=" },     /* 3：常用符号 */
    { "+[]{}", "|\\;:'", "\",." },   /* 4：括号 / 引号 / 标点 */
    { "<>/?~", "`+-=_", "@#%" }      /* 5：其余符号 */
};

/* 按当前层 / 大小写刷新所有按键文字 */
static void wifi_kb_apply(void)
{
    const char * const * L = kb_lay[wifi_kb_layer];

    for(uint8_t r = 0; r < 3; r++) {
        for(uint8_t c = 0; c < 5; c++) {
            lv_obj_t * l = wifi_kb_lbl[r][c];
            if(l == NULL) continue;
            char ch = L[r][c];
            if(ch == '\0') { lv_label_set_text(l, ""); continue; }
            if(wifi_kb_layer < 2 && wifi_kb_caps && ch >= 'a' && ch <= 'z')
                ch = (char)(ch - 'a' + 'A');
            char t[2] = { ch, '\0' };
            lv_label_set_text(l, t);
        }
    }

    /* 功能行：
     *   字母页：⇧ / a-m↔n-z（大小写跟随 ⇧ 状态）/ 123
     *   数字页：ABC / @ / #+=（进符号第 1 页）
     *   符号页：ABC / #+=（翻下一页）/ 123（回数字页） */
    if(wifi_kb_lbl[3][0]) {
        if(wifi_kb_layer >= 2) {
            lv_label_set_text(wifi_kb_lbl[3][0], "ABC");
            lv_obj_set_style_text_color(wifi_kb_lbl[3][0], C_WHITE, 0);
        } else {
            lv_label_set_text(wifi_kb_lbl[3][0], LV_SYMBOL_UP);
            lv_obj_set_style_text_color(wifi_kb_lbl[3][0],
                                        wifi_kb_caps ? C_ACCENT : C_WHITE, 0);
        }
    }
    if(wifi_kb_lbl[3][1]) {
        const char * s;
        if(wifi_kb_layer == 2)       s = "@";
        else if(wifi_kb_layer >= 3)  s = "#+=";
        else if(wifi_kb_layer == 0)  s = wifi_kb_caps ? "N-Z" : "n-z";
        else                         s = wifi_kb_caps ? "A-M" : "a-m";
        lv_label_set_text(wifi_kb_lbl[3][1], s);
    }
    if(wifi_kb_lbl[3][2]) {
        const char * s;
        if(wifi_kb_layer == 2)       s = "#+=";
        else if(wifi_kb_layer >= 3)  s = "123";
        else                         s = "123";
        lv_label_set_text(wifi_kb_lbl[3][2], s);
    }
    if(wifi_kb_lbl[3][3]) lv_label_set_text(wifi_kb_lbl[3][3], "空格");
    if(wifi_kb_lbl[3][4]) lv_label_set_text(wifi_kb_lbl[3][4], LV_SYMBOL_BACKSPACE);
}

/* 追加一个字符并刷新密码条 */
static void wifi_kb_put(char ch)
{
    if(wifi_pass_len < sizeof(wifi_pass_buf) - 1) {
        wifi_pass_buf[wifi_pass_len++] = ch;
        wifi_pass_buf[wifi_pass_len] = '\0';
    }
    wifi_text_refresh();
}

static void wifi_key_cb(lv_event_t * e)
{
    lv_obj_t * k = lv_event_get_current_target(e);
    int8_t row = -1, col = -1;

    for(uint8_t r = 0; r < 4 && row < 0; r++) {
        for(uint8_t c = 0; c < wifi_kb_cnt[r]; c++) {
            if(wifi_kb_key[r][c] == k) { row = (int8_t)r; col = (int8_t)c; break; }
        }
    }
    if(row < 0) return;

    if(row == 3) {
        if(col == 0) {                                          /* ⇧ / ABC */
            if(wifi_kb_layer >= 2) {
                wifi_kb_layer = 0;
                wifi_kb_caps  = 0;
                wifi_kb_apply();
            } else {
                wifi_kb_caps = wifi_kb_caps ? 0 : 1;
                wifi_kb_apply();
            }
        } else if(col == 1) {                                   /* 字母两页切换 / @ / 符号翻页 */
            if(wifi_kb_layer == 2) {
                wifi_kb_put('@');
            } else if(wifi_kb_layer >= 3) {
                wifi_kb_layer = (wifi_kb_layer >= KB_LAYER_CNT - 1) ? 3
                                                                    : (uint8_t)(wifi_kb_layer + 1);
                wifi_kb_caps  = 0;
                wifi_kb_apply();
            } else {
                wifi_kb_layer = wifi_kb_layer ? 0 : 1;
                wifi_kb_caps  = 0;
                wifi_kb_apply();
            }
        } else if(col == 2) {                                   /* 字母->数字 / 数字->符号页 / 符号->数字 */
            if(wifi_kb_layer >= 3) {
                wifi_kb_layer = 2;
                wifi_kb_caps  = 0;
            } else if(wifi_kb_layer == 2) {
                wifi_kb_layer = 3;
                wifi_kb_caps  = 0;
            } else {
                wifi_kb_layer = 2;
                wifi_kb_caps  = 0;
            }
            wifi_kb_apply();
        } else if(col == 3) {                                   /* 空格 */
            if(wifi_pass_len < sizeof(wifi_pass_buf) - 1) {
                wifi_pass_buf[wifi_pass_len++] = ' ';
                wifi_pass_buf[wifi_pass_len] = '\0';
            }
            wifi_text_refresh();
        } else {                                                /* ⌫ */
            if(wifi_pass_len > 0) wifi_pass_buf[--wifi_pass_len] = '\0';
            if(wifi_kb_caps) { wifi_kb_caps = 0; wifi_kb_apply(); }
            wifi_text_refresh();
        }
        return;
    }

    lv_obj_t * l = wifi_kb_lbl[row][col];
    const char * t = (l == NULL) ? NULL : lv_label_get_text(l);
    if(t == NULL || t[0] == '\0') return;

    if(wifi_pass_len < sizeof(wifi_pass_buf) - 1) {
        wifi_pass_buf[wifi_pass_len++] = t[0];
        wifi_pass_buf[wifi_pass_len] = '\0';
    }
    if(wifi_kb_caps) { wifi_kb_caps = 0; wifi_kb_apply(); }      /* 单次大写 */
    wifi_text_refresh();
}

static void wifi_pass_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    wifi_pass_editing = 0;
    lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 右上「连接」：少于 8 位只提示，不跳转 */
static void wifi_pass_connect_cb(lv_event_t * e)
{
    (void)e;
    /* WEP 允许 5/13 位 ASCII；WPA/WPA2/WPA3 至少 8 位 */
    const uint8_t min_len = (wifi_cur_auth == WIFI_AUTH_MODE_WEP) ? 5 : 8;
    if(wifi_pass_len < min_len) {
        speaker_toast(min_len == 5 ? "密码至少 5 位" : "密码至少 8 位");
        return;
    }
    wifi_pass_buf[wifi_pass_len] = '\0';
    wifi_connect_start();
}

static void wifi_open_pass(const char * ssid)
{
    wifi_pass_editing = 1;
    if(ssid) lv_snprintf(wifi_cur_ssid, sizeof(wifi_cur_ssid), "%s", ssid);
    memset(wifi_pass_buf, 0, sizeof(wifi_pass_buf));
    wifi_pass_len  = 0;
    wifi_kb_layer  = 0;
    wifi_kb_caps   = 0;
    if(wifi_pass_title) lv_label_set_text(wifi_pass_title, wifi_cur_ssid);
    wifi_text_refresh();
    wifi_kb_apply();
    lv_scr_load_anim(scr_wifi_pass, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void build_wifi_pass_screen(void)
{
    scr_wifi_pass = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_wifi_pass);
    lv_obj_set_style_bg_color(scr_wifi_pass, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_wifi_pass, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_wifi_pass, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_wifi_pass, wifi_pass_back_cb, LV_EVENT_GESTURE, NULL);

    /* 返回箭头：加大字号和点击区 */
    lv_obj_t * back = lv_label_create(scr_wifi_pass);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, UI_SAFE_LR, 8);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 18);
    lv_obj_add_event_cb(back, wifi_pass_back_cb, LV_EVENT_CLICKED, NULL);

    /* SSID 标题：加字号并限宽省略，避免和右侧「连接」按键重叠 */
    wifi_pass_title = lv_label_create(scr_wifi_pass);
    lv_obj_set_style_text_font(wifi_pass_title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(wifi_pass_title, C_WHITE, 0);
    lv_obj_set_width(wifi_pass_title, 104);
    lv_label_set_long_mode(wifi_pass_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(wifi_pass_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(wifi_pass_title, wifi_cur_ssid);
    lv_obj_align(wifi_pass_title, LV_ALIGN_TOP_MID, 0, 12);

    /* 密码显示条 */
    lv_obj_t * fld = lv_obj_create(scr_wifi_pass);
    lv_obj_remove_style_all(fld);
    lv_obj_set_pos(fld, 10, 40);
    lv_obj_set_size(fld, 276, 28);
    lv_obj_set_style_radius(fld, 10, 0);
    lv_obj_set_style_bg_color(fld, C_ROW, 0);
    lv_obj_set_style_bg_opa(fld, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(fld, 1, 0);
    lv_obj_set_style_border_color(fld, C_ACCENT, 0);
    lv_obj_set_style_border_opa(fld, 90, 0);
    lv_obj_clear_flag(fld, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    wifi_pass_fld = fld;

    wifi_pass_txt = lv_label_create(fld);
    lv_obj_set_style_text_font(wifi_pass_txt, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(wifi_pass_txt, C_SUB, 0);
    lv_label_set_text(wifi_pass_txt, "输入密码");
    lv_obj_align(wifi_pass_txt, LV_ALIGN_LEFT_MID, 12, 0);

    /* 右上「连接」胶囊：加大到 72x30，方便点按 */
    lv_obj_t * okb = lv_obj_create(scr_wifi_pass);
    lv_obj_remove_style_all(okb);
    lv_obj_set_size(okb, 72, 30);
    lv_obj_align(okb, LV_ALIGN_TOP_RIGHT, -20, 8);
    lv_obj_set_style_radius(okb, 15, 0);
    lv_obj_set_style_bg_color(okb, C_ACCENT, 0);
    lv_obj_set_style_bg_opa(okb, LV_OPA_COVER, 0);
    lv_obj_clear_flag(okb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(okb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(okb, 6);
    lv_obj_add_event_cb(okb, wifi_pass_connect_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(okb);

    lv_obj_t * okl = lv_label_create(okb);
    lv_obj_set_style_text_font(okl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(okl, lv_color_hex(0x101010), 0);
    lv_label_set_text(okl, "连接");
    lv_obj_center(okl);

    /* ---- 大键键盘：4 行，行 0/1 各 5 键、行 2 三键、行 3 功能键 ---- */
    static const uint8_t kb_cnt[4] = { 5, 5, 3, 5 };
    for(uint8_t r = 0; r < 4; r++) {
        wifi_kb_cnt[r] = kb_cnt[r];
        for(uint8_t c = 0; c < kb_cnt[r]; c++) {
            lv_obj_t * k = lv_obj_create(scr_wifi_pass);
            lv_obj_remove_style_all(k);
            lv_obj_set_pos(k, kb_x[r][c], KB_ROW_Y(r));
            lv_obj_set_size(k, kb_w[r][c], KB_H);
            lv_obj_set_style_radius(k, 10, 0);
            lv_obj_set_style_bg_color(k, C_ROW, 0);
            lv_obj_set_style_bg_opa(k, LV_OPA_COVER, 0);
            lv_obj_clear_flag(k, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(k, wifi_key_cb, LV_EVENT_CLICKED, NULL);
            press_feedback(k);

            lv_obj_t * kl = lv_label_create(k);
            lv_obj_set_style_text_font(kl, &lv_font_montserrat_20, 0);
            lv_obj_set_style_text_color(kl, C_WHITE, 0);
            lv_label_set_text(kl, "");
            lv_obj_center(kl);

            wifi_kb_key[r][c] = k;
            wifi_kb_lbl[r][c] = kl;
        }
    }
    /* 功能行：「空格」用中文字库，其余（⇧ ⌫ N-Z 123 @ # ABC）用 montserrat */
    for(uint8_t c = 0; c < 5; c++) {
        if(wifi_kb_lbl[3][c])
            lv_obj_set_style_text_font(wifi_kb_lbl[3][c],
                                       (c == 3) ? &lv_font_watch_14
                                                : &lv_font_montserrat_20, 0);
    }

    wifi_kb_apply();
    wifi_text_refresh();
    lv_obj_move_foreground(back);
}

/* ---- 5.4 连接中 / 成功 / 失败 ---- */
static void wifi_retry_cb(lv_event_t * e)
{
    (void)e;
    wifi_connect_start();
}

static void wifi_st_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void wifi_ok_home_cb(lv_timer_t * t)
{
    lv_timer_del(t);
    if(lv_scr_act() != scr_wifi_state) return;

    if(ai_open_pending) {
        /* 点对话缺网 → 配网成功后回到对话页 */
        ai_open_pending = 0;
        watch_ui_ai_open();
        return;
    }

    if(wifi_from_settings) {
        lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
    } else {
        /* 开机配网成功：直接进表盘，网络/语音后台开始工作 */
        lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_FADE_ON, 320, 0, false);
    }
}

static void wifi_state_apply(void)
{
    if(scr_wifi_state == NULL) return;

    if(wifi_st == 0) {
        lv_label_set_text(wifi_st_title, "正在连接 Wi-Fi");
        lv_label_set_text_fmt(wifi_st_sub, "%s", wifi_cur_ssid);
        lv_obj_set_style_bg_color(wifi_st_ring, UI_ACCENT, 0);
        lv_obj_add_flag(wifi_st_sym, LV_OBJ_FLAG_HIDDEN);
        if(wifi_st_spin) lv_obj_clear_flag(wifi_st_spin, LV_OBJ_FLAG_HIDDEN);
        if(wifi_st_btns) lv_obj_add_flag(wifi_st_btns, LV_OBJ_FLAG_HIDDEN);
    } else if(wifi_st == 1) {
        lv_label_set_text(wifi_st_title, "Wi-Fi 已连接");
        lv_label_set_text_fmt(wifi_st_sub, "%s", wifi_cur_ssid);
        lv_obj_set_style_bg_color(wifi_st_ring, UI_GREEN, 0);
        lv_obj_set_style_text_color(wifi_st_sym, UI_GREEN, 0);
        lv_label_set_text(wifi_st_sym, LV_SYMBOL_OK);
        lv_obj_clear_flag(wifi_st_sym, LV_OBJ_FLAG_HIDDEN);
        if(wifi_st_spin) lv_obj_add_flag(wifi_st_spin, LV_OBJ_FLAG_HIDDEN);
        if(wifi_st_btns) lv_obj_add_flag(wifi_st_btns, LV_OBJ_FLAG_HIDDEN);
        ui_st.wifi_ok = true;
        /* 2 秒后自动退回列表 */
        lv_timer_create(wifi_ok_home_cb, 2000, NULL);
        wifi_refresh();
    } else {
        lv_label_set_text(wifi_st_title, "无法连接 Wi-Fi");
        lv_label_set_text(wifi_st_sub, wifi_st_err);
        lv_obj_set_style_bg_color(wifi_st_ring, UI_RED, 0);
        lv_obj_set_style_text_color(wifi_st_sym, UI_RED, 0);
        lv_label_set_text(wifi_st_sym, LV_SYMBOL_CLOSE);
        lv_obj_clear_flag(wifi_st_sym, LV_OBJ_FLAG_HIDDEN);
        if(wifi_st_spin) lv_obj_add_flag(wifi_st_spin, LV_OBJ_FLAG_HIDDEN);
        if(wifi_st_btns) lv_obj_clear_flag(wifi_st_btns, LV_OBJ_FLAG_HIDDEN);
    }
}

static void build_wifi_state_screen(void)
{
    scr_wifi_state = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_wifi_state);
    lv_obj_set_style_bg_color(scr_wifi_state, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_wifi_state, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_wifi_state, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_wifi_state, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_wifi_state, wifi_st_back_cb, LV_EVENT_GESTURE, NULL);

    speaker_statusbar(scr_wifi_state);

    /* 圆形底座（浅色描边） */
    wifi_st_ring = lv_obj_create(scr_wifi_state);
    lv_obj_remove_style_all(wifi_st_ring);
    lv_obj_set_size(wifi_st_ring, 66, 66);
    lv_obj_align(wifi_st_ring, LV_ALIGN_TOP_MID, 0, 40);
    lv_obj_set_style_radius(wifi_st_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(wifi_st_ring, LV_OPA_20, 0);
    lv_obj_set_style_bg_color(wifi_st_ring, UI_ACCENT, 0);
    lv_obj_set_style_border_width(wifi_st_ring, 2, 0);
    lv_obj_set_style_border_color(wifi_st_ring, UI_ACCENT, 0);
    lv_obj_set_style_border_opa(wifi_st_ring, 120, 0);
    lv_obj_clear_flag(wifi_st_ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(wifi_st_ring, LV_OBJ_FLAG_CLICKABLE);

    wifi_st_sym = lv_label_create(wifi_st_ring);
    lv_obj_set_style_text_font(wifi_st_sym, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(wifi_st_sym, UI_GREEN, 0);
    lv_label_set_text(wifi_st_sym, LV_SYMBOL_OK);
    lv_obj_center(wifi_st_sym);

    /* 转圈（连接中） */
    wifi_st_spin = lv_spinner_create(wifi_st_ring, 1000, 60);
    lv_obj_set_size(wifi_st_spin, 44, 44);
    lv_obj_center(wifi_st_spin);
    lv_obj_set_style_arc_color(wifi_st_spin, UI_HL, LV_PART_MAIN);
    lv_obj_set_style_arc_width(wifi_st_spin, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_color(wifi_st_spin, UI_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(wifi_st_spin, 4, LV_PART_INDICATOR);
    lv_obj_clear_flag(wifi_st_spin, LV_OBJ_FLAG_CLICKABLE);

    wifi_st_title = lv_label_create(scr_wifi_state);
    lv_obj_set_style_text_font(wifi_st_title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(wifi_st_title, C_WHITE, 0);
    lv_label_set_text(wifi_st_title, "正在连接 Wi-Fi");
    lv_obj_align(wifi_st_title, LV_ALIGN_TOP_MID, 0, 118);

    wifi_st_sub = lv_label_create(scr_wifi_state);
    lv_obj_set_style_text_font(wifi_st_sub, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(wifi_st_sub, C_SUB, 0);
    lv_label_set_text(wifi_st_sub, wifi_cur_ssid);
    lv_obj_align(wifi_st_sub, LV_ALIGN_TOP_MID, 0, 148);

    /* 失败时出现：重试 / 返回 */
    wifi_st_btns = lv_obj_create(scr_wifi_state);
    lv_obj_remove_style_all(wifi_st_btns);
    lv_obj_set_size(wifi_st_btns, 246, 34);
    lv_obj_align(wifi_st_btns, LV_ALIGN_TOP_MID, 0, 184);
    lv_obj_set_style_bg_opa(wifi_st_btns, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(wifi_st_btns, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(wifi_st_btns, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t * rt = lv_obj_create(wifi_st_btns);
    lv_obj_remove_style_all(rt);
    lv_obj_set_size(rt, 118, 34);
    lv_obj_align(rt, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_radius(rt, 17, 0);
    lv_obj_set_style_bg_color(rt, C_ACCENT, 0);
    lv_obj_set_style_bg_opa(rt, LV_OPA_COVER, 0);
    lv_obj_clear_flag(rt, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(rt, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(rt, wifi_retry_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(rt);

    lv_obj_t * rtl = lv_label_create(rt);
    lv_obj_set_style_text_font(rtl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(rtl, C_WHITE, 0);
    lv_label_set_text(rtl, "重试");
    lv_obj_center(rtl);

    lv_obj_t * bk = lv_obj_create(wifi_st_btns);
    lv_obj_remove_style_all(bk);
    lv_obj_set_size(bk, 118, 34);
    lv_obj_align(bk, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_radius(bk, 17, 0);
    lv_obj_set_style_bg_color(bk, C_ROW, 0);
    lv_obj_set_style_bg_opa(bk, LV_OPA_COVER, 0);
    lv_obj_clear_flag(bk, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(bk, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(bk, wifi_st_back_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(bk);

    lv_obj_t * bkl = lv_label_create(bk);
    lv_obj_set_style_text_font(bkl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(bkl, C_WHITE, 0);
    lv_label_set_text(bkl, "返回");
    lv_obj_center(bkl);
}

/**********************
 *   5.5 关于本机
 **********************/
static void about_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(scr_settings, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void build_about_screen(void)
{
    scr_about = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_about);
    lv_obj_set_style_bg_color(scr_about, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_about, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_about, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_about, about_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr_about);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, about_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_about);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "关于本机");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    /* 设备图标 */
    lv_obj_t * orb = lv_obj_create(scr_about);
    lv_obj_remove_style_all(orb);
    lv_obj_set_size(orb, 56, 56);
    lv_obj_align(orb, LV_ALIGN_TOP_MID, 0, 40);
    lv_obj_set_style_radius(orb, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(orb, lv_color_hex(0x6AAEFF), 0);
    lv_obj_set_style_bg_grad_color(orb, lv_color_hex(0x0A62D6), 0);
    lv_obj_set_style_bg_grad_dir(orb, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(orb, LV_OPA_COVER, 0);
    lv_obj_clear_flag(orb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(orb, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * os = lv_label_create(orb);
    lv_obj_set_style_text_font(os, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(os, C_WHITE, 0);
    lv_label_set_text(os, LV_SYMBOL_AUDIO);
    lv_obj_center(os);

    lv_obj_t * nm = lv_label_create(scr_about);
    lv_obj_set_style_text_font(nm, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(nm, C_WHITE, 0);
    lv_label_set_text(nm, "AI 音箱");
    lv_obj_align(nm, LV_ALIGN_TOP_MID, 0, 104);

    /* 信息卡：设备名称 / 型号 / 系统版本 */
    static const char * k[3] = { "设备名称", "型号", "系统版本" };
    static const char * v[3] = { "客厅音箱", "AI Speaker 1", "v1.0.0" };
    const char * cur_ver = net_ota_get_current_version();
    char ver_buf[24];
    lv_snprintf(ver_buf, sizeof(ver_buf), "v%s", (cur_ver && cur_ver[0]) ? cur_ver : "--");
    lv_obj_t * card = lv_obj_create(scr_about);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 246, 90);
    lv_obj_align(card, LV_ALIGN_TOP_MID, 0, 136);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_bg_color(card, C_ROW, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    for(uint8_t i = 0; i < 3; i++) {
        lv_obj_t * kl = lv_label_create(card);
        lv_obj_set_style_text_font(kl, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(kl, C_SUB, 0);
        lv_label_set_text(kl, k[i]);
        lv_obj_align(kl, LV_ALIGN_TOP_LEFT, 14, 10 + i * 27);

        lv_obj_t * vl = lv_label_create(card);
        lv_obj_set_style_text_font(vl, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(vl, C_WHITE, 0);
        lv_label_set_text(vl, (i == 2) ? ver_buf : v[i]);
        lv_obj_align(vl, LV_ALIGN_TOP_RIGHT, -14, 10 + i * 27);
    }
}

/**********************
 *   6. 音乐播放
 **********************/
static void mus_time_update(void)
{
    if(mus_time == NULL) return;
    char buf[24];
    int32_t total = mus_total;
    int32_t pos = mus_pos;
    if(pos < 0) pos = 0;
    if(total <= 0) {
        if(ui_st.src == UI_SRC_BT) {
            if(mus_bt_pos_valid) {
                lv_snprintf(buf, sizeof(buf), "%d:%02d / --:--",
                            (int)(pos / 60), (int)(pos % 60));
                lv_label_set_text(mus_time, buf);
            } else {
                lv_label_set_text(mus_time, "--:--");
            }
            return;
        }
        if(ui_st.src == UI_SRC_SD) {
            lv_snprintf(buf, sizeof(buf), "%d:%02d / --:--",
                        (int)(pos / 60), (int)(pos % 60));
            lv_label_set_text(mus_time, buf);
            return;
        }
        total = MUS_LEN;                /* 在线试听占位总长 */
    }
    if(pos > total) pos = total;

    lv_snprintf(buf, sizeof(buf), "%d:%02d / %d:%02d",
                (int)(pos / 60), (int)(pos % 60),
                (int)(total / 60), (int)(total % 60));
    lv_label_set_text(mus_time, buf);
}

static void mus_refresh(void)
{
    int32_t total = mus_total;
    int32_t pos = mus_pos;

    if(mus_prog) {
        if(total > 0) {
            if(pos < 0) pos = 0;
            if(pos > total) pos = total;
            lv_bar_set_value(mus_prog, (int32_t)((int32_t)pos * 1000 / total), LV_ANIM_OFF);
        } else {
            lv_bar_set_value(mus_prog, 0, LV_ANIM_OFF);
        }
    }
    mus_time_update();
}

/* 切歌/播放命令发出后补拉一次 AVRCP 信息：不依赖手机主动通知 */
static void mus_bt_req_schedule(uint32_t delay);
static void mus_bt_req_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);
    mus_bt_req_tmr = NULL;
    if(ui_st.src == UI_SRC_BT && get_total_connect_dev() > 0) {
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_GET_MUSIC_INFO, 0, NULL);
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_GET_PLAY_TIME, 0, NULL);
    }
    if(mus_bt_req_retry) {
        mus_bt_req_retry = 0;
        mus_bt_req_schedule(1200);      /* 手机切歌后新曲信息可能晚到 */
    }
}

static void mus_bt_req_schedule(uint32_t delay)
{
    if(mus_bt_req_tmr) lv_timer_del(mus_bt_req_tmr);
    mus_bt_req_tmr = lv_timer_create(mus_bt_req_cb, delay, NULL);
}

static void mus_tick_cb(lv_timer_t * t)
{
    (void)t;
    if(lv_scr_act() != scr_music) return;
    if(ui_st.src == UI_SRC_BT) return;      /* 蓝牙进度由手机 AVRCP 上报 */
    if(ui_st.src == UI_SRC_SD) {
        mus_sd_sync();
        return;
    }
    if(!mus_playing) return;

    if(mus_total <= 0) mus_total = MUS_LEN;
    mus_pos++;
    if(mus_pos >= mus_total) mus_pos = 0;
    mus_refresh();
}

static void mus_play_cb(lv_event_t * e)
{
    (void)e;

    bool target = !mus_playing;
    if(ui_st.src == UI_SRC_BT) {
        /* 息屏时可能已关闭蓝牙音频通道；重新播放前先恢复，否则手机 A2DP 推流会被当无通道丢弃 */
        if(target && !bt_music_channel_enabled()) {
            bt_music_set_channel(1);
        }
        /* 发送 AVRCP 播放/暂停给手机 */
        user_send_cmd_prepare(target ? USER_CTRL_AVCTP_OPID_PLAY
                                     : USER_CTRL_AVCTP_OPID_PAUSE,
                              0, NULL);
        /* 乐观更新图标并短暂等待手机状态回传，避免旧状态把图标闪回去 */
        mus_cmd_pending = 1;
        mus_cmd_target  = target ? 1 : 0;
        mus_cmd_tick    = lv_tick_get();
        mus_bt_pos_tick = lv_tick_get();
        mus_bt_req_schedule(350);
    }
    if(ui_st.src == UI_SRC_SD) {
        if(target && !sd_music_active()) {
            /* 停止后重新播放：优先接着上次曲目（息屏停播会记下 sd_last_music_idx） */
            int idx = (sd_last_music_idx >= 0) ? sd_last_music_idx : 0;
            if(sd_music_play(idx) == 0) {
                mus_playing = sd_music_is_playing() ? true : false;
                mus_total = sd_music_duration();
                mus_pos = sd_music_position();
                mus_source_apply();
                mus_refresh();
            } else {
                toast_show("播放失败");
            }
        } else if(sd_music_set_playing(target ? 1 : 0) == 0) {
            mus_playing = target;
        }
    } else {
        mus_playing = target;
    }
    music_focus_sync();
    if(mus_play_sym) {
        lv_label_set_text(mus_play_sym, mus_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }
}

static void mus_skip_cb(lv_event_t * e)
{
    const int8_t dir = (int8_t)(intptr_t)lv_event_get_user_data(e);

    if(ui_st.src == UI_SRC_BT) {
        /* AVRCP 上一首/下一首，随后补拉新曲信息 */
        user_send_cmd_prepare((dir > 0) ? USER_CTRL_AVCTP_OPID_NEXT
                                        : USER_CTRL_AVCTP_OPID_PREV,
                              0, NULL);
        mus_bt_req_retry = 1;
        mus_bt_req_schedule(500);
        return;
    }

    if(ui_st.src == UI_SRC_SD) {
        int ret = (dir > 0) ? sd_music_next() : sd_music_prev();
        if(ret == 0) {
            mus_playing = sd_music_is_playing() ? true : false;
            mus_total = sd_music_duration();
            mus_pos = sd_music_position();
            if(mus_play_sym) {
                lv_label_set_text(mus_play_sym, mus_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
            }
            mus_source_apply();
            mus_refresh();
            music_focus_sync();
        } else {
            toast_show("播放失败");
        }
        return;
    }

    if(mus_total <= 0) mus_total = MUS_LEN;
    mus_pos += (dir > 0) ? 38 : -38;
    if(mus_pos < 0) mus_pos = 0;
    if(mus_pos >= mus_total) mus_pos = 0;
    mus_refresh();
    (void)dir;
}

/* 播放页音量键：唤起可调音量浮层并直接加减 */
static void mus_vol_cb(lv_event_t * e)
{
    const int8_t d = (int8_t)(intptr_t)lv_event_get_user_data(e);

    speaker_volume_step(d);
    mus_ctrl_show();
}

/* 播放页同步蓝牙真实状态：播放态/歌名/歌手/进度/音量（100ms/250ms 轮询调用） */
static void mus_sync_cb(lv_timer_t * t)
{
    if(lv_scr_act() != scr_music || ui_st.src != UI_SRC_BT) {
        mus_sync_tmr = NULL;
        lv_timer_del(t);
        return;
    }
    mus_bt_sync();
}

static void mus_bt_sync(void)
{
    if(ui_st.src != UI_SRC_BT) return;

    bool playing = (get_bt_connect_status() == BT_STATUS_PLAYING_MUSIC);
    uint32_t now = lv_tick_get();

    /* UI 兜底：只要在蓝牙播放页且已连接，定时主动拉一次 AVRCP 元数据；
       手机侧切歌通知丢失/驱动轮询状态异常时也能在 2s 内刷新歌名与歌手行。 */
    if(get_total_connect_dev() > 0 &&
       (uint32_t)(now - mus_meta_poll_tick) >= 2000) {
        mus_meta_poll_tick = now;
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_GET_MUSIC_INFO, 0, NULL);
    }

    /* 刚点过播放/暂停：短时间内以用户操作为准，等手机状态跟上 */
    if(mus_cmd_pending) {
        if(playing == (bool)mus_cmd_target) {
            mus_cmd_pending = 0;
        } else if((uint32_t)(now - mus_cmd_tick) < 1500) {
            playing = (bool)mus_cmd_target;    /* 手机尚未回报，保持乐观显示不闪回 */
        } else {
            mus_cmd_pending = 0;
        }
    }

    static bool prev_playing;
    if(playing != prev_playing) {
        if(playing) {
            mus_bt_pos_tick = now;             /* 恢复播放：从已上报位置继续外推 */
        } else if(mus_bt_pos_valid) {
            /* 暂停：把已外推的进度固化到基准，避免显示时间回跳 */
            mus_bt_pos_raw += (uint32_t)(now - mus_bt_pos_tick);
            mus_bt_pos_tick = now;
        }
        prev_playing = playing;
    }
    if(playing != mus_playing) {
        mus_playing = playing;
        music_focus_sync();
        if(mus_play_sym) {
            lv_label_set_text(mus_play_sym, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        }
    }

    const char * song_title = bt_music_title[0] ? bt_music_title : "蓝牙音乐";
    static char mus_last_song[64];
    bool song_changed = (strcmp(mus_last_song, song_title) != 0);
    if(song_changed) {
        snprintf(mus_last_song, sizeof(mus_last_song), "%s", song_title);
        /* 换歌/断开：作废上一首的位置和滑动窗口 */
        mus_bt_pos_valid = 0;
        mus_bt_pos_raw = 0;
        mus_bt_pos_tick = now;
        mus_bt_disp_pos = -1;
    }
    if(mus_song_lbl) {
        label_set_text_if_changed(mus_song_lbl, song_title);
    }
    if(mus_artist) {
        char abuf[64];
        if(bt_music_artist[0]) {
            snprintf(abuf, sizeof(abuf), "%s", bt_music_artist);
        } else if(bt_remote_name[0]) {
            snprintf(abuf, sizeof(abuf), "来自 %s", bt_remote_name);
        } else {
            snprintf(abuf, sizeof(abuf), "蓝牙音乐");
        }
        label_set_text_if_changed(mus_artist, abuf);
    }

    int32_t total_s = (bt_music_total_ms >= 1000) ? (int32_t)(bt_music_total_ms / 1000) : 0;
    if(total_s != mus_total) {
        /* 连接期间偶发拿到 0（属性未就绪）不把总时长清 0，否则进度条会瞬间归零 */
        if(total_s > 0 || get_total_connect_dev() == 0) {
            mus_total = total_s;
            mus_bt_disp_pos = -1;
        }
    }

    /* AVRCP 上报的位置 + 两次上报间隔本地外推，进度条/时间每秒平滑推进，
       不再等 800ms 轮询 + 500ms UI 轮询叠加造成的 1~2 秒跳变 */
    bool accept_pos = true;
    uint32_t total_ms = (mus_total > 0) ? (uint32_t)mus_total * 1000U : 0;
    if(total_ms > 0 && bt_music_pos_ms > total_ms + 2000U) {
        /* 手机偶尔回 0xFFFFFFFF/旧曲目位置等异常值：不要把它钳到满格，直接忽略本次上报 */
        accept_pos = false;
    }
    if(accept_pos && mus_bt_pos_valid && playing && !song_changed &&
       bt_music_pos_ms != mus_bt_pos_raw) {
        /* 正常播放时新上报应接近本地外推；跳变过大（偶发回总时长/0/旧位置）
           需要连续两次一致才接受，避免进度条闪到末尾或跳回开头 */
        static uint32_t jump_val;
        static uint8_t  jump_cnt;
        uint32_t expect = mus_bt_pos_raw + (uint32_t)(now - mus_bt_pos_tick);
        int32_t  diff = (int32_t)(bt_music_pos_ms - expect);
        if(diff > 5000 || diff < -5000) {
            int32_t jd = (int32_t)(bt_music_pos_ms - jump_val);
            if(jump_cnt > 0 && jd > -3000 && jd < 3000) {
                if(jump_cnt < 2) jump_cnt++;
            } else {
                jump_val = bt_music_pos_ms;
                jump_cnt = 1;
            }
            if(jump_cnt < 2) accept_pos = false;
        } else {
            jump_cnt = 0;
        }
    }
    if(accept_pos && (!mus_bt_pos_valid || bt_music_pos_ms != mus_bt_pos_raw)) {
        mus_bt_pos_raw = bt_music_pos_ms;
        mus_bt_pos_tick = now;
        mus_bt_pos_valid = 1;
    }
    uint32_t pos_ms = mus_bt_pos_raw;
    if(playing && mus_bt_pos_valid) {
        pos_ms += (uint32_t)(now - mus_bt_pos_tick);
    }
    if(total_ms > 0 && pos_ms > total_ms) {
        if(!accept_pos) {
            /* 位置上报仍停留在旧曲目/异常值：先归零等手机回报新曲目位置，
               不要钳到满格，避免切歌/暂停瞬间进度条闪满 */
            mus_bt_pos_raw = 0;
            mus_bt_pos_tick = now;
            mus_bt_pos_valid = 0;
            pos_ms = 0;
        } else {
            /* 正常播放到曲尾：停在末尾 */
            pos_ms = total_ms;
        }
    }
    int32_t pos_s = (int32_t)(pos_ms / 1000);
    if(pos_s != mus_bt_disp_pos) {
        mus_bt_disp_pos = pos_s;
        mus_pos = pos_s;
        mus_refresh();
    }

    /* 手机侧调音量同步回 UI（通话中不动音乐音量 ui_st.vol） */
    int v = get_app_music_volume();
    if(!bt_call_active() && v >= 0 && v <= 100 && v != ui_st.vol) {
        ui_st.vol = (uint8_t)v;
        speaker_volume_overlay();
        settings_value_refresh();
    }
}

/* SD 本地音乐状态同步：250ms 轮询 / 播放页 tick 调用 */
static void mus_sd_sync(void)
{
    if(ui_st.src != UI_SRC_SD) return;
    sd_music_poll();

    bool playing = sd_music_is_playing() ? true : false;
    if(playing != mus_playing) {
        mus_playing = playing;
        if(mus_play_sym) {
            lv_label_set_text(mus_play_sym, mus_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        }
        music_focus_sync();
    }

    int total = sd_music_duration();
    int pos = sd_music_position();
    if(total != mus_total || pos != mus_pos) {
        mus_total = total;
        mus_pos = pos;
        mus_refresh();
    }

    const char *nm = sd_music_current_name();
    if(mus_song_lbl) {
        label_set_text_if_changed(mus_song_lbl, (nm && nm[0]) ? nm : "SD 音乐");
    }
    if(mus_artist) {
        char abuf[64];
        int cnt = sd_media_music_count();
        int idx = sd_music_current_index();
        if(cnt > 0 && idx >= 0) {
            snprintf(abuf, sizeof(abuf), "SD卡 · %d/%d", idx + 1, cnt);
        } else {
            snprintf(abuf, sizeof(abuf), "SD卡");
        }
        label_set_text_if_changed(mus_artist, abuf);
    }
}

/* 音源选择：播放界面右上角“音源:xxx”点击在 SD卡 <-> 蓝牙 之间切换 */
static void mus_src_select(ui_src_t want)
{
    if(want == UI_SRC_BT) {
        if(get_total_connect_dev() <= 0) {
            speaker_toast("蓝牙未连接");
            return;
        }
        mus_pref_bt = 1;
        music_enter(UI_SRC_BT);
        toast_show("音源：蓝牙");
        return;
    }
    if(want == UI_SRC_SD) {
        if(!sd_media_ready()) {
            speaker_toast("SD 卡未就绪");
            return;
        }
        int cnt = sd_media_music_count();
        if(cnt <= 0 && !sd_music_active()) cnt = sd_media_scan_music();
        if(cnt <= 0) {
            speaker_toast("SD 卡无音乐");
            return;
        }
        mus_pref_bt = 0;
        music_enter(UI_SRC_SD);
        toast_show("音源：SD卡");
        return;
    }
}

static void mus_src_tag_cb(lv_event_t * e)
{
    (void)e;
    if(ui_st.src == UI_SRC_SD) {
        mus_src_select(UI_SRC_BT);
    } else if(ui_st.src == UI_SRC_BT) {
        mus_src_select(UI_SRC_SD);
    } else {
        mus_src_select(mus_pref_bt ? UI_SRC_BT : UI_SRC_SD);
    }
}

static void mus_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(scr_apps, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static lv_obj_t * make_mus_btn(lv_obj_t * parent, lv_coord_t x, lv_coord_t y,
                               lv_coord_t d, lv_obj_t ** sym_out, const char * sym,
                               lv_event_cb_t cb, void * ud)
{
    lv_obj_t * b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, d, d);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x2C2C2E), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(b, 26, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 4);
    if(cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    press_feedback(b);

    lv_obj_t * s = lv_label_create(b);
    lv_obj_set_style_text_font(s, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s, C_WHITE, 0);
    lv_label_set_text(s, sym);
    lv_obj_center(s);

    if(sym_out) *sym_out = s;
    return b;
}

/**********************
 *   6. 控制中心（表盘下滑呼出）
 **********************/
#define CC_BTN_D     76
#define CC_BTN_X0    58
#define CC_BTN_X1    162
#define CC_BTN_Y0    42
#define CC_BTN_Y1    126
#define CC_BTN_CNT   4

typedef struct {
    lv_obj_t * btn;
    lv_obj_t * sym;
    lv_obj_t * txt;
    const char * icon;
    const char * name;
    uint8_t    is_level;        /* 1 = 亮度档位按钮，点击循环档位 */
    uint8_t    on;
    uint8_t    idx;             /* 亮度档 0..9 */
} cc_btn_t;

static cc_btn_t cc_btns[CC_BTN_CNT];
static lv_obj_t * cc_batt_lbl;

/* 亮：蓝底 + 冷光投影；灭：深灰底 */
static void cc_style_refresh(cc_btn_t * b)
{
    if(b == NULL || b->btn == NULL) return;

    lv_obj_set_style_bg_color(b->btn, b->on ? C_ACCENT : lv_color_hex(0x2C2C2E), 0);
    lv_obj_set_style_bg_grad_color(b->btn, b->on ? lv_color_hex(0x0060DF) : lv_color_hex(0x1C1C1E), 0);
    lv_obj_set_style_shadow_opa(b->btn, b->on ? 110 : 0, 0);
}

static void cc_battery_refresh(void)
{
    if(cc_batt_lbl == NULL) return;

    const char * bsym;
    if(ui_st.batt_pct <= 8)       bsym = LV_SYMBOL_BATTERY_EMPTY;
    else if(ui_st.batt_pct <= 25) bsym = LV_SYMBOL_BATTERY_1;
    else if(ui_st.batt_pct <= 45) bsym = LV_SYMBOL_BATTERY_2;
    else if(ui_st.batt_pct <= 70) bsym = LV_SYMBOL_BATTERY_3;
    else                          bsym = LV_SYMBOL_BATTERY_FULL;

    lv_color_t col = ui_st.charging ? UI_GREEN
                   : (ui_st.batt_pct <= 20 ? UI_RED : UI_TEXT);
    lv_label_set_text_fmt(cc_batt_lbl, "%s %u%%", bsym, (unsigned)ui_st.batt_pct);
    lv_obj_set_style_text_color(cc_batt_lbl, col, 0);
}

/* 每次呼出控制中心前，把按钮亮态与真实业务状态对齐 */
static void cc_sync_state(void)
{
    if(cc_btns[0].btn == NULL) return;

    cc_btns[0].on = ((wifi_is_on() != 0) || wifi_on_pending) ? 1 : 0;   /* Wi-Fi */
    cc_btns[1].on = bt_switch_on ? 1 : 0;                              /* 蓝牙 */
    cc_btns[2].on = ui_st.mic_muted ? 1 : 0;                           /* 静音 */
    cc_btns[3].on = 1;                                                 /* 亮度常亮 */
    cc_btns[3].idx = bright_level;

    lv_label_set_text_fmt(cc_btns[3].txt, "%u%%", (unsigned)bright_pct());

    for(uint8_t i = 0; i < CC_BTN_CNT; i++) {
        cc_style_refresh(&cc_btns[i]);
    }
    cc_battery_refresh();
}

/* 亮度变化时同步控制中心亮度按钮上的百分比 */
static void cc_bright_refresh(void)
{
    if(cc_btns[3].btn == NULL) return;
    cc_btns[3].idx = bright_level;
    if(cc_btns[3].txt) {
        lv_label_set_text_fmt(cc_btns[3].txt, "%u%%", (unsigned)bright_pct());
    }
}

static void cc_btn_cb(lv_event_t * e)
{
    cc_btn_t * b = (cc_btn_t *)lv_event_get_user_data(e);
    if(b == NULL) return;

    if(b->is_level != 0) {
        brightness_overlay_show();
    }
    else if(b == &cc_btns[0]) {                     /* Wi-Fi 总开关 */
        const bool on = !((wifi_is_on() != 0) || wifi_on_pending);

        if(on) {
            wifi_on_pending = 1;
            wifi_and_network_on();
            speaker_toast("无线网络已开启");
        } else {
            wifi_on_pending = 0;
            wifi_scan_stop();
            if(wifi_conn_tmr) {
                lv_timer_del(wifi_conn_tmr);
                wifi_conn_tmr = NULL;
            }
            wifi_reconfig_active = 0;
            wifi_and_network_off();
            ui_st.wifi_ok = false;
            wifi_ap_cnt = 0;
            if(wifi_list) lv_obj_clean(wifi_list);
            speaker_toast("无线网络已关闭");
        }
        b->on = on ? 1 : 0;
        wifi_refresh();
        speaker_statusbar_refresh();
        settings_value_refresh();
    }
    else if(b == &cc_btns[1]) {                     /* 蓝牙总开关 */
        bt_switch_on = !bt_switch_on;
        if(bt_switch_on) bt_connection_enable();
        else             bt_connection_disable();

        ui_st.bt_ok = bt_switch_on && (get_total_connect_dev() > 0);
        b->on = bt_switch_on ? 1 : 0;
        bt_refresh();
        speaker_toast(bt_switch_on ? "蓝牙已开启" : "蓝牙已关闭");
    }
    else {                                          /* 麦克风静音 */
        ui_st.mic_muted = !ui_st.mic_muted;
        if(ui_st.mic_muted && ai_talking) {
            story_voice_stop_talk();
            ai_talking = 0;
        }
        if(ui_st.mic_muted) {
            ai_kws_suspend();               /* 静音时停 KWS，避免后台仍收音 */
        } else if(lv_scr_act() != scr_ai || ai_state == AI_IDLE) {
            ai_kws_resume();
        }
        b->on = ui_st.mic_muted ? 1 : 0;
        speaker_statusbar_refresh();
        settings_value_refresh();
        speaker_toast(ui_st.mic_muted ? "麦克风已关闭" : "麦克风已开启");
    }

    cc_style_refresh(b);
}

/* LVGL 8 对 transform_zoom=0 会除零（lv_draw_sw_transform: (256*256)/zoom），
   所以缩放动画最小值用 16，不能从 0 开始 */
#define CC_ZOOM_MIN 16

static void cc_zoom_exec(void * var, int32_t v)
{
    if(v < 1) v = 1;
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, (lv_coord_t)v, 0);
}

/* 弹入：四个圆钮按 55ms 错峰从最小尺寸放大到满尺寸 */
static void cc_pop_start_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);

    for(uint8_t i = 0; i < CC_BTN_CNT; i++) {
        lv_obj_t * b = cc_btns[i].btn;
        if(b == NULL) continue;

        lv_anim_del(b, cc_zoom_exec);
        lv_obj_set_style_transform_zoom(b, CC_ZOOM_MIN, 0);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, b);
        lv_anim_set_values(&a, CC_ZOOM_MIN, 256);
        lv_anim_set_time(&a, 320);
        lv_anim_set_delay(&a, (uint32_t)i * 55);
        lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
        lv_anim_set_exec_cb(&a, cc_zoom_exec);
        lv_anim_start(&a);
    }
}

static void cc_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL) return;
        lv_dir_t d = lv_indev_get_gesture_dir(indev);
        if(d != LV_DIR_TOP && d != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_OVER_TOP, 220, 0, false);
}

static void cc_open(void)
{
    if(scr_cc == NULL) return;

    /* 按钮状态以真实 WiFi / 蓝牙 / 麦克风 / 电量为准，不再只是图标 */
    cc_sync_state();

    /* 每次呼出都从最小尺寸放大，先归位避免闪一帧满尺寸 */
    for(uint8_t i = 0; i < CC_BTN_CNT; i++) {
        if(cc_btns[i].btn) lv_obj_set_style_transform_zoom(cc_btns[i].btn, CC_ZOOM_MIN, 0);
    }

    lv_scr_load_anim(scr_cc, LV_SCR_LOAD_ANIM_OVER_BOTTOM, 240, 0, false);
    lv_timer_create(cc_pop_start_cb, 40, NULL);
}

static lv_obj_t * make_cc_btn(lv_obj_t * parent, lv_coord_t x, lv_coord_t y,
                              cc_btn_t * b, const char * sym, const char * name,
                              uint8_t is_level)
{
    b->icon     = sym;
    b->name     = name;
    b->is_level = is_level;
    b->on       = 1;
    b->idx      = is_level ? 2 : 0;

    lv_obj_t * o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, CC_BTN_D, CC_BTN_D);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(o, 30, 0);
    lv_obj_set_style_shadow_color(o, C_ACCENT, 0);
    lv_obj_set_style_shadow_width(o, 18, 0);
    lv_obj_set_style_shadow_spread(o, 1, 0);
    lv_obj_set_style_transform_pivot_x(o, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(o, lv_pct(50), 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(o, 2);

    lv_obj_t * s = lv_label_create(o);
    lv_obj_set_style_text_font(s, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s, C_WHITE, 0);
    lv_label_set_text(s, sym);
    lv_obj_align(s, LV_ALIGN_TOP_MID, 0, 12);

    lv_obj_t * tx = lv_label_create(o);
    lv_obj_set_style_text_font(tx, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(tx, lv_color_hex(0xEDEDF0), 0);
    if(is_level) lv_label_set_text(tx, "100%");
    else         lv_label_set_text(tx, name);
    lv_obj_align(tx, LV_ALIGN_BOTTOM_MID, 0, -10);

    b->btn = o;
    b->sym = s;
    b->txt = tx;

    lv_obj_add_event_cb(o, cc_btn_cb, LV_EVENT_CLICKED, b);
    press_feedback(o);
    cc_style_refresh(b);

    return o;
}

static void build_cc_screen(void)
{
    scr_cc = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_cc);
    lv_obj_set_style_bg_color(scr_cc, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_cc, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_cc, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_cc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_cc, cc_back_cb, LV_EVENT_GESTURE, NULL);

    /* 背景两团冷暖光斑，避免纯黑发闷 */
    make_glow(scr_cc, -14, -30, 180, 0x0A84FF, 0x000000, 78);
    make_glow(scr_cc, 154, 136, 150, 0xBF5AF2, 0x000000, 58);

    lv_obj_t * back = lv_label_create(scr_cc);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 20);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, cc_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * ttl = lv_label_create(scr_cc);
    lv_obj_set_style_text_font(ttl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ttl, lv_color_hex(0xD8D8DE), 0);
    lv_label_set_text(ttl, "Control Center");
    lv_obj_align(ttl, LV_ALIGN_TOP_MID, 0, 8);

    /* 右上角电量：cc_sync_state() 会按真实电量刷新 */
    cc_batt_lbl = lv_label_create(scr_cc);
    lv_obj_set_style_text_font(cc_batt_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(cc_batt_lbl, UI_TEXT, 0);
    lv_label_set_text(cc_batt_lbl, LV_SYMBOL_BATTERY_3 " 62%");
    lv_obj_align(cc_batt_lbl, LV_ALIGN_TOP_RIGHT, -UI_SAFE_LR, 24);

    make_cc_btn(scr_cc, CC_BTN_X0, CC_BTN_Y0, &cc_btns[0], LV_SYMBOL_WIFI,      "Wi-Fi", 0);
    make_cc_btn(scr_cc, CC_BTN_X1, CC_BTN_Y0, &cc_btns[1], LV_SYMBOL_BLUETOOTH, "蓝牙",  0);
    make_cc_btn(scr_cc, CC_BTN_X0, CC_BTN_Y1, &cc_btns[2], LV_SYMBOL_MUTE,      "静音",  0);
    make_cc_btn(scr_cc, CC_BTN_X1, CC_BTN_Y1, &cc_btns[3], LV_SYMBOL_EYE_OPEN,  "亮度",  1);

    lv_obj_t * hint = lv_label_create(scr_cc);
    lv_obj_set_style_text_font(hint, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint, C_SUB, 0);
    lv_label_set_text(hint, "上滑关闭");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -4);

    cc_sync_state();
    bright_apply();          /* 在顶层先占位，亮度和 toast/音量浮层互不遮挡 */
}

/**********************
 *   7. 通知中心（点表盘顶部红点进入）
 **********************/
#define NOTIF_X      23
#define NOTIF_W     250
#define NOTIF_H      48
#define NOTIF_Y0     44
#define NOTIF_GAP    52

static const char *  notif_title[NOTIF_CNT] = { "对话", "电量" };
static const char *  notif_body[NOTIF_CNT]  = { "你好，在？", "电量已充满 100%" };
static const char *  notif_time[NOTIF_CNT]  = { "现在", "10分钟" };
static const char *  notif_icon[NOTIF_CNT]  = { "AI", LV_SYMBOL_BATTERY_FULL };
static const uint32_t notif_col[NOTIF_CNT]  = { 0x5AE07D, 0x30D158 };

/* 卡片入场：透明度 0→255，同时从下方 22px 处滑上来 */
static void notif_card_exec(void * var, int32_t v)
{
    lv_obj_t * o = (lv_obj_t *)var;
    lv_opa_t opa;

    if(v < 0)        opa = LV_OPA_TRANSP;
    else if(v > 255) opa = LV_OPA_COVER;
    else             opa = (lv_opa_t)v;

    lv_obj_set_style_opa(o, opa, 0);
    lv_obj_set_style_translate_y(o, (lv_coord_t)((256 - v) * 22 / 256), 0);
}

/* 未读数同步到通知中心计数和表盘红点：全部读完红点消失 */
static void notif_unread_refresh(void)
{
    uint8_t n = 0;
    for(uint8_t i = 0; i < NOTIF_CNT; i++) {
        if(!notif_read[i]) n++;
    }

    if(notif_cnt_lbl) {
        if(n > 0) lv_label_set_text_fmt(notif_cnt_lbl, "%u new", (unsigned)n);
        else      lv_label_set_text(notif_cnt_lbl, "已读完");
    }
    if(notif_dot) {
        if(n > 0) lv_obj_clear_flag(notif_dot, LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_add_flag(notif_dot, LV_OBJ_FLAG_HIDDEN);
    }
}

static void notif_card_cb(lv_event_t * e)
{
    const uint8_t i = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(i >= NOTIF_CNT) return;

    notif_read[i] = 1;
    if(notif_card[i]) lv_obj_add_flag(notif_card[i], LV_OBJ_FLAG_HIDDEN);
    notif_unread_refresh();
    toast_show("已读");
}

/* 三张卡按 70ms 错峰依次滑入；已读的不再出现 */
static void notif_pop_start_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);

    for(uint8_t i = 0; i < NOTIF_CNT; i++) {
        lv_obj_t * c = notif_card[i];
        if(c == NULL || notif_read[i]) continue;

        lv_anim_del(c, notif_card_exec);
        lv_obj_set_style_opa(c, LV_OPA_TRANSP, 0);
        lv_obj_set_style_translate_y(c, 22, 0);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, c);
        lv_anim_set_values(&a, 0, 256);
        lv_anim_set_time(&a, 300);
        lv_anim_set_delay(&a, (uint32_t)i * 70);
        lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
        lv_anim_set_exec_cb(&a, notif_card_exec);
        lv_anim_start(&a);
    }
}

static void notif_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL) return;
        lv_dir_t d = lv_indev_get_gesture_dir(indev);
        if(d != LV_DIR_RIGHT && d != LV_DIR_BOTTOM) return;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_OVER_BOTTOM, 220, 0, false);
}

static void notif_open(void)
{
    if(scr_notif == NULL) return;

    /* 归零入场态，避免先闪一帧终态；已读卡片保持隐藏 */
    for(uint8_t i = 0; i < NOTIF_CNT; i++) {
        if(notif_card[i] && !notif_read[i]) {
            lv_obj_clear_flag(notif_card[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_opa(notif_card[i], LV_OPA_TRANSP, 0);
            lv_obj_set_style_translate_y(notif_card[i], 22, 0);
        }
    }
    notif_unread_refresh();

    lv_scr_load_anim(scr_notif, LV_SCR_LOAD_ANIM_OVER_TOP, 240, 0, false);
    lv_timer_create(notif_pop_start_cb, 40, NULL);
}

static lv_obj_t * make_notif_card(uint8_t i)
{
    lv_obj_t * c = lv_obj_create(scr_notif);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, NOTIF_W, NOTIF_H);
    lv_obj_set_pos(c, NOTIF_X, NOTIF_Y0 + i * NOTIF_GAP);
    lv_obj_set_style_radius(c, 15, 0);
    lv_obj_set_style_bg_color(c, C_ROW, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(c, 18, 0);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(c, 2);

    /* 左侧应用图标圆 */
    lv_obj_t * ic = lv_obj_create(c);
    lv_obj_remove_style_all(ic);
    lv_obj_set_size(ic, 32, 32);
    lv_obj_set_pos(ic, 8, 8);
    lv_obj_set_style_radius(ic, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ic, lv_color_hex(notif_col[i]), 0);
    lv_obj_set_style_bg_opa(ic, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_color(ic, lv_color_hex(notif_col[i]), 0);
    lv_obj_set_style_shadow_width(ic, 12, 0);
    lv_obj_set_style_shadow_opa(ic, 70, 0);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * il = lv_label_create(ic);
    lv_obj_set_style_text_font(il, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(il, C_WHITE, 0);
    lv_label_set_text(il, notif_icon[i]);
    lv_obj_center(il);

    lv_obj_t * t = lv_label_create(c);
    lv_obj_set_style_text_font(t, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(t, C_WHITE, 0);
    lv_label_set_text(t, notif_title[i]);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 50, 5);

    lv_obj_t * b = lv_label_create(c);
    lv_obj_set_style_text_font(b, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(b, C_SUB, 0);
    lv_obj_set_width(b, 150);
    lv_label_set_long_mode(b, LV_LABEL_LONG_DOT);
    lv_label_set_text(b, notif_body[i]);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, 50, 24);

    lv_obj_t * tm = lv_label_create(c);
    lv_obj_set_style_text_font(tm, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(tm, C_SUB, 0);
    lv_label_set_text(tm, notif_time[i]);
    lv_obj_align(tm, LV_ALIGN_TOP_RIGHT, -10, 6);

    lv_obj_add_event_cb(c, notif_card_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
    press_feedback(c);
    return c;
}

static void build_notif_screen(void)
{
    scr_notif = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_notif);
    lv_obj_set_style_bg_color(scr_notif, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_notif, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_notif, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_notif, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_notif, notif_back_cb, LV_EVENT_GESTURE, NULL);

    /* 背景冷暖光斑 */
    make_glow(scr_notif, -26, 128, 170, 0xFF453A, 0x000000, 42);
    make_glow(scr_notif, 168, -34, 160, 0xBF5AF2, 0x000000, 36);

    lv_obj_t * back = lv_label_create(scr_notif);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 16);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, notif_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * ttl = lv_label_create(scr_notif);
    lv_obj_set_style_text_font(ttl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(ttl, lv_color_hex(0xD8D8DE), 0);
    lv_label_set_text(ttl, "通知");
    lv_obj_align(ttl, LV_ALIGN_TOP_MID, 0, 6);

    notif_cnt_lbl = lv_label_create(scr_notif);
    lv_obj_set_style_text_font(notif_cnt_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(notif_cnt_lbl, lv_color_hex(0xFF453A), 0);
    lv_label_set_text(notif_cnt_lbl, "2 new");
    lv_obj_align(notif_cnt_lbl, LV_ALIGN_TOP_RIGHT, -UI_SAFE_LR, 12);

    for(uint8_t i = 0; i < NOTIF_CNT; i++) {
        notif_card[i] = make_notif_card(i);
    }
    notif_unread_refresh();

    lv_obj_t * hint = lv_label_create(scr_notif);
    lv_obj_set_style_text_font(hint, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint, C_SUB, 0);
    lv_label_set_text(hint, "右滑返回");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -2);
}

/**********************
 *   10. 充电 / 低电量页
 **********************/
#define CHARGE_RING_D   150
#define CHARGE_CX       148
#define CHARGE_CY       118
#define CHARGE_GREEN    0x32D74B
#define CHARGE_RED      0xFF453A
#define CHARGE_FULL     100

static lv_obj_t * charge_ring;
static lv_obj_t * charge_bolt;
static lv_obj_t * charge_pct_lbl;
static lv_obj_t * charge_state_lbl;
static uint8_t    charge_pct = 62;
static bool       charge_low;
static bool       charge_charging;

/* 呼吸 / 闪烁共用：直接改对象整体透明度 */
static void charge_opa_exec(void * var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void charge_blink_start(void)
{
    if(charge_ring == NULL) return;
    lv_anim_del(charge_ring, charge_opa_exec);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, charge_ring);
    lv_anim_set_values(&a, 255, 90);
    lv_anim_set_time(&a, 700);
    lv_anim_set_playback_time(&a, 700);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a, charge_opa_exec);
    lv_anim_start(&a);
}

static void charge_blink_stop(void)
{
    if(charge_ring == NULL) return;
    lv_anim_del(charge_ring, charge_opa_exec);
    lv_obj_set_style_opa(charge_ring, LV_OPA_COVER, 0);
}

/* 按当前电量 / 是否低电量，统一刷新环、图标、数字、文案 */
static void charge_apply(void)
{
    const uint32_t c = charge_low ? CHARGE_RED : CHARGE_GREEN;

    if(charge_ring) {
        /* 轨道和进度一起变色：低电量时整圈都转红 */
        lv_obj_set_style_arc_color(charge_ring, lv_color_hex(c), LV_PART_MAIN);
        lv_obj_set_style_arc_color(charge_ring, lv_color_hex(c), LV_PART_INDICATOR);
        lv_obj_set_style_shadow_color(charge_ring, lv_color_hex(c), LV_PART_INDICATOR);
        lv_arc_set_end_angle(charge_ring, (uint16_t)(charge_pct * 359 / 100));
    }
    if(charge_bolt) {
        lv_label_set_text(charge_bolt, charge_charging ? LV_SYMBOL_CHARGE
                                    : (charge_low ? LV_SYMBOL_WARNING
                                                  : LV_SYMBOL_BATTERY_FULL));
        lv_obj_set_style_text_color(charge_bolt, lv_color_hex(c), 0);
    }
    if(charge_pct_lbl) {
        lv_label_set_text_fmt(charge_pct_lbl, "%u%%", (unsigned)charge_pct);
    }
    if(charge_state_lbl) {
        const char * state = charge_charging
                           ? (charge_pct >= CHARGE_FULL ? "已充满" : "充电中")
                           : (charge_low ? "低电量" : "电池");
        lv_label_set_text(charge_state_lbl, state);
        lv_obj_set_style_text_color(charge_state_lbl, lv_color_hex(c), 0);
    }
}

/* 电量页显示真实电池状态，不再自己从 62% 假充到 100% */
static void charge_sync(void)
{
    int p = sys_power_get_battery_persent();
    if(p < 0)   p = 0;
    if(p > 100) p = 100;

    const bool chg = (sys_power_is_charging() != 0);
    const bool low = (!chg && p <= 20);

    if((uint8_t)p == charge_pct && chg == charge_charging && low == charge_low) return;

    charge_pct      = (uint8_t)p;
    charge_charging = chg;
    charge_low      = low;
    charge_apply();

    if(charge_low) charge_blink_start();
    else           charge_blink_stop();
}

#if WATCH_SHOT
/* 演示 / 截图用：强制切到低电量视觉；正常路径不会调用 */
static void charge_set_low(bool low)
{
    charge_low      = low;
    charge_charging = false;
    charge_pct      = low ? 8 : 62;
    charge_apply();
    if(low) charge_blink_start();
    else    charge_blink_stop();
}
#endif

static void charge_poll_cb(lv_timer_t * t)
{
    (void)t;
    if(lv_scr_act() != scr_charge) return;
    charge_sync();
}

static void charge_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(scr_apps, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void charge_open(void)
{
    if(scr_charge == NULL) return;
    charge_sync();
    lv_scr_load_anim(scr_charge, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void build_charge_screen(void)
{
    scr_charge = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_charge);
    lv_obj_set_style_bg_color(scr_charge, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_charge, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_charge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_charge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_charge, charge_back_cb, LV_EVENT_GESTURE, NULL);

    /* 环后面一团绿色氛围光 */
    make_glow(scr_charge, CHARGE_CX - 95, CHARGE_CY - 95, 190, CHARGE_GREEN, 0x000000, 24);
    make_glow(scr_charge, -34, 152, 110, CHARGE_GREEN, 0x000000, 12);

    lv_obj_t * back = lv_label_create(scr_charge);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, charge_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * ttl = lv_label_create(scr_charge);
    lv_obj_set_style_text_font(ttl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(ttl, C_SUB, 0);
    lv_label_set_text(ttl, "电池");
    lv_obj_align(ttl, LV_ALIGN_TOP_MID, 0, 7);

    /* 电量环：细一点更像 watchOS 的充电环，带同色发光 */
    charge_ring = make_ring(scr_charge, CHARGE_RING_D, CHARGE_CX, CHARGE_CY, CHARGE_GREEN);
    lv_obj_set_style_arc_width(charge_ring, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_width(charge_ring, 8, LV_PART_INDICATOR);
    lv_obj_set_style_shadow_color(charge_ring, lv_color_hex(CHARGE_GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_shadow_width(charge_ring, 16, LV_PART_INDICATOR);
    lv_obj_set_style_shadow_opa(charge_ring, 110, LV_PART_INDICATOR);

    /* 环内的闪电 / 低电量警告图标（呼吸） */
    charge_bolt = lv_label_create(scr_charge);
    lv_obj_set_style_text_font(charge_bolt, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(charge_bolt, lv_color_hex(CHARGE_GREEN), 0);
    lv_label_set_text(charge_bolt, LV_SYMBOL_CHARGE);
    lv_obj_align(charge_bolt, LV_ALIGN_TOP_MID, 0, 55);

    charge_pct_lbl = lv_label_create(scr_charge);
    lv_obj_set_style_text_font(charge_pct_lbl, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(charge_pct_lbl, C_WHITE, 0);
    lv_obj_align(charge_pct_lbl, LV_ALIGN_TOP_MID, 0, 88);

    charge_state_lbl = lv_label_create(scr_charge);
    lv_obj_set_style_text_font(charge_state_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(charge_state_lbl, lv_color_hex(CHARGE_GREEN), 0);
    lv_obj_align(charge_state_lbl, LV_ALIGN_TOP_MID, 0, 133);

    lv_obj_t * hint = lv_label_create(scr_charge);
    lv_obj_set_style_text_font(hint, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint, C_SUB, 0);
    lv_label_set_text(hint, "右滑返回");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -12);

    /* 闪电图标呼吸：让环里一直有“在充电”的动感 */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, charge_bolt);
    lv_anim_set_values(&a, 255, 120);
    lv_anim_set_time(&a, 900);
    lv_anim_set_playback_time(&a, 900);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a, charge_opa_exec);
    lv_anim_start(&a);

    charge_sync();
    charge_poll_tmr = lv_timer_create(charge_poll_cb, 1000, NULL);
}

/**********************
 *   10. 相册 / 计时 / 电话
 **********************/
static lv_timer_t *sw_poll_tmr;
static lv_timer_t *phone_poll_tmr;

/* 子页面轮询定时器随页面生命周期创建/销毁，避免常驻 LVGL 定时器空转 */
static void simple_poll_stop(void)
{
    if(sw_poll_tmr)    { lv_timer_del(sw_poll_tmr);    sw_poll_tmr = NULL; }
    if(phone_poll_tmr) { lv_timer_del(phone_poll_tmr); phone_poll_tmr = NULL; }
}

static void simple_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    simple_poll_stop();
    lv_scr_load_anim(scr_apps, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static lv_obj_t * simple_screen_create(const char * title)
{
    lv_obj_t * scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, C_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, simple_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, simple_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * ttl = lv_label_create(scr);
    lv_obj_set_style_text_font(ttl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(ttl, C_SUB, 0);
    /* 标题限宽居中，避免长标题与左上返回按钮重叠 */
    lv_obj_set_width(ttl, UI_W - 2 * 68);
    lv_label_set_long_mode(ttl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(ttl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(ttl, title);
    lv_obj_align(ttl, LV_ALIGN_TOP_MID, 0, 7);
    return scr;
}

static lv_obj_t * simple_pill_btn(lv_obj_t * parent, const char * txt,
                                  lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h,
                                  lv_event_cb_t cb, lv_obj_t ** lbl_out)
{
    lv_obj_t * b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, h / 2, 0);
    lv_obj_set_style_bg_color(b, C_ROW, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(b, 20, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 4);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    press_feedback(b);

    lv_obj_t * l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(l, C_WHITE, 0);
    lv_label_set_text(l, txt);
    lv_obj_center(l);
    if(lbl_out) *lbl_out = l;
    return b;
}

/* ---------------- 10.1 相册（只展示 SD 卡 photo/ 里的图片） ----------------
 * 相册页只显示 SD 卡 photo/ 目录下的图片（JPG/PNG/BMP/GIF，GIF 做背景时为动图）。
 * 点图片进入全屏预览，预览页可「设为背景」；顶部「原表盘」恢复默认表盘。
 * SD 卡目录/文件列表放在单独的「SD卡」App（10.1.3）。 */
#define PHOTO_CARD_W   122
#define PHOTO_CARD_H   92
#define PHOTO_ROW_PITCH 100
#define PHOTO_LIST_TOP  46                          /* 顶部栏（返回键/标题）下沿，列表不要盖住 */
#define PHOTO_LIST_H    (UI_H - PHOTO_LIST_TOP - 2) /* 列表可视高度 192 */

static lv_obj_t *photo_scroll;
static lv_obj_t *photo_content;
static lv_obj_t *photo_dyn_card[SD_MEDIA_MAX_PHOTOS];
static uint8_t   photo_dyn_cnt;
static lv_obj_t *photo_sd_hint;

/* 全屏预览页 */
static lv_obj_t *scr_photo_view;
static lv_obj_t *photo_view_img;
static lv_obj_t *photo_view_title;
static lv_obj_t *photo_view_bg_btn;
static lv_color_t *photo_fb;
static lv_img_dsc_t photo_view_dsc;
static volatile int photo_view_idx = -1;
static volatile uint8_t photo_view_path_mode; /* 1=从「SD卡」文件列表进入的任意路径预览 */
static char    photo_view_rel[128];       /* 路径模式：相对 storage/sd0/C 的路径 */
static volatile uint8_t photo_view_kind;
static lv_obj_t *photo_view_back_scr;     /* 预览返回的屏幕（相册 / SD卡文件列表） */
static lv_obj_t *photo_view_loading;      /* 预览页「正在加载...」 */
static volatile uint8_t  photo_view_img_ready;    /* photo_fb 有可显示的一帧（EXIF 预览或高清） */
static volatile uint8_t  photo_view_full_ready;   /* 高清整图解码完成 */
static volatile uint8_t  photo_view_full_failed;  /* 高清整图解码失败（有 EXIF 预览时仍可设背景） */
static volatile uint32_t photo_view_req_id;
static uint32_t  photo_view_applied_id;

/* 相册缩略图槽位（后台线程解码，UI 轮询挂到卡片上） */
#define PHOTO_THUMB_W 122
#define PHOTO_THUMB_H 92
static lv_obj_t *photo_icon_lbl[SD_MEDIA_MAX_PHOTOS];
static lv_obj_t *photo_thumb_img[SD_MEDIA_MAX_PHOTOS];
static lv_img_dsc_t photo_thumb_dsc[SD_MEDIA_MAX_PHOTOS];
static lv_color_t *photo_thumb_buf[SD_MEDIA_MAX_PHOTOS];
static volatile uint8_t photo_thumb_state[SD_MEDIA_MAX_PHOTOS]; /* 0无 1待解码 2就绪 3失败 4已显示 */
static uint32_t photo_thumb_size[SD_MEDIA_MAX_PHOTOS];
static uint8_t  photo_thumb_kind[SD_MEDIA_MAX_PHOTOS];
static volatile uint32_t photo_thumb_gen;
static uint8_t  photo_workers_started;

/* 预览高清解码请求邮箱（单后台线程顺序解码，新请求覆盖旧请求，避免卡 LVGL） */
static volatile uint32_t pd_req_id;
static volatile uint32_t pd_done_id;
static volatile uint8_t  pd_done_ok;
static volatile uint8_t  pd_req_mode;      /* 0=相册 idx，1=SD卡文件列表相对路径 */
static volatile int      pd_req_idx;
static char              pd_req_rel[256];
static lv_color_t       *pd_work_buf;

static const char *photo_kind_tag(uint8_t kind);
static int photo_preview_from_thumb(int idx);
static void photo_thumb_backfill_from_fb(int idx, const lv_color_t *src_fb);

/* 相册缩略图/预览解码/EXIF 预取共用同一把锁：底层 FAT/VFS 设备缓存不是
   多任务安全的，两个线程同时从 SD 读不同大图会把读缓冲互相冲掉，导致
   读到的文件头不是 JPEG/PNG（unknown format）。同一时刻只允许一路解码。 */
static OS_MUTEX photo_dec_lock;
static u8 photo_dec_lock_ready;

static void photo_dec_lock_init(void)
{
    if (photo_dec_lock_ready) return;
    os_mutex_create(&photo_dec_lock);
    __asm_csync();
    photo_dec_lock_ready = 1;
}

static void photo_dec_lock_pend(void)
{
    photo_dec_lock_init();
    os_mutex_pend(&photo_dec_lock, 0);
}

static void photo_dec_lock_post(void)
{
    os_mutex_post(&photo_dec_lock);
}

static void photo_thumb_worker_task(void *p)
{
    (void)p;
    while (1) {
        if (screen_off || !sd_media_is_accessible()) {
            os_time_dly(10);    /* 息屏/断电/reprobe 期间不开始新的 SD 解码，就绪后继续 */
            continue;
        }
        uint8_t did = 0;
        int preview_wait = 0;
        for (int i = 0; i < SD_MEDIA_MAX_PHOTOS; i++) {
            if (photo_thumb_state[i] != 1) continue;
            /* 浏览器刚打开的这张图正在后台解高清，缩略图让路，高清完成会回填缩略图 */
            if (photo_view_req_id && !photo_view_path_mode &&
                !photo_view_full_ready && !photo_view_full_failed &&
                photo_view_idx == i) {
                preview_wait = 1;
                break;
            }
            did = 1;
            uint32_t gen = photo_thumb_gen;
            lv_color_t *buf = photo_thumb_buf[i];
            if (!buf) {
                if (gen == photo_thumb_gen && photo_thumb_state[i] == 1) photo_thumb_state[i] = 3;
                continue;
            }
            photo_dec_lock_pend();
            if (screen_off || !sd_media_is_accessible()) {
                /* 等锁期间已息屏断电/reprobe：不碰 SD，保留 state=1 唤醒后重试 */
                photo_dec_lock_post();
                break;
            }
            int ok = -1;
            /* JPEG 优先用 EXIF 内嵌小图，只读文件头 + 几 KB 小图 */
            int exret = sd_media_photo_decode_exif_thumb_idx(i, buf, PHOTO_THUMB_W, PHOTO_THUMB_H);
            if (exret == 0) {
                ok = 0;
            } else {
                /* 无 EXIF 小图：小文件才整图降采样，超大图留给预览页按需解码 */
                uint8_t kind = photo_thumb_kind[i];
                uint32_t sz = photo_thumb_size[i];
                int allow = 0;
                if (kind == SD_MEDIA_KIND_BMP) allow = 1;
                else if (kind == SD_MEDIA_KIND_JPG) allow = (sz <= 4u * 1024u * 1024u);
                else if (kind == SD_MEDIA_KIND_PNG || kind == SD_MEDIA_KIND_GIF) allow = (sz <= 4u * 1024u * 1024u);
                if (allow) {
                    void *fh = sd_media_photo_open_idx(i);
                    if (fh) {
                        if (sd_media_photo_decode_fh(fh, buf, PHOTO_THUMB_W, PHOTO_THUMB_H) == 0) ok = 0;
                        sd_media_photo_close_fh(fh);
                    }
                }
            }
            photo_dec_lock_post();
            if (photo_thumb_kind[i] == SD_MEDIA_KIND_JPG) {
                printf("[SD_IMG] thumb jpg idx=%d exif=%d sz=%u ok=%d\n",
                       i, exret, (unsigned)photo_thumb_size[i], ok);
            }
            if (gen == photo_thumb_gen && photo_thumb_state[i] == 1) {
                __asm_csync();
                photo_thumb_state[i] = (ok == 0) ? 2 : 3;
            }
        }
        if (!did) os_time_dly(preview_wait ? 2 : 5);
    }
}

static void photo_dec_worker_task(void *p)
{
    (void)p;
    uint32_t served = 0;
    while (1) {
        if (screen_off || !sd_media_is_accessible()) {
            os_time_dly(10);    /* 息屏/断电/reprobe 期间不开始新的 SD 解码，就绪后继续 */
            continue;
        }
        uint32_t id = pd_req_id;
        if (id == served || id == 0) {
            os_time_dly(2);
            continue;
        }
        uint8_t mode = pd_req_mode;
        int idx = pd_req_idx;
        char rel[sizeof(pd_req_rel)];
        memcpy(rel, pd_req_rel, sizeof(rel));
        rel[sizeof(rel) - 1] = 0;

        photo_dec_lock_pend();
        if (screen_off || !sd_media_is_accessible()) {
            photo_dec_lock_post();
            continue;
        }
        void *fh = (mode == 1) ? sd_media_photo_open_path(rel)
                               : sd_media_photo_open_idx(idx);
        int ok = -1;
        if (fh) {
            if (!pd_work_buf) {
                pd_work_buf = (lv_color_t *)malloc((size_t)UI_W * UI_H * sizeof(lv_color_t));
            }
            if (pd_work_buf) ok = sd_media_photo_decode_fh(fh, pd_work_buf, UI_W, UI_H);
            sd_media_photo_close_fh(fh);
        } else {
            printf("[SD_IMG] preview open fail mode=%u idx=%d rel=%s\n", (unsigned)mode, idx, rel);
        }
        photo_dec_lock_post();
        served = id;
        if (pd_req_id == id) {
            pd_done_ok = (ok == 0) ? 1 : 0;
            __asm_csync();
            pd_done_id = id;
        }
    }
}

static void photo_workers_start(void)
{
    if (photo_workers_started) return;
    photo_dec_lock_init();
    photo_workers_started = 1;
    thread_fork("photo_thumb", 15, 6144, 0, NULL, photo_thumb_worker_task, NULL);
    thread_fork("photo_dec", 12, 6144, 0, NULL, photo_dec_worker_task, NULL);
}

static void photo_view_show_fb(void)
{
    if (scr_photo_view == NULL || photo_fb == NULL) return;
    photo_view_dsc.header.always_zero = 0;
    photo_view_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    photo_view_dsc.header.w = UI_W;
    photo_view_dsc.header.h = UI_H;
    photo_view_dsc.data_size = (uint32_t)UI_W * UI_H * sizeof(lv_color_t);
    photo_view_dsc.data = (const uint8_t *)photo_fb;
    lv_img_set_src(photo_view_img, &photo_view_dsc);
    lv_obj_clear_flag(photo_view_img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(photo_view_img);
    if (photo_view_loading) lv_obj_add_flag(photo_view_loading, LV_OBJ_FLAG_HIDDEN);
}

static void photo_view_cancel(void)
{
    photo_view_req_id = 0;
    photo_view_img_ready = 0;
    photo_view_full_ready = 0;
    photo_view_full_failed = 0;
}

static void photo_view_unloaded_cb(lv_event_t * e)
{
    (void)e;
    photo_view_cancel();
}

static void photo_view_enter(uint8_t kind, const char *name)
{
    if (scr_photo_view == NULL) return;
    photo_view_img_ready = 0;
    photo_view_full_ready = 0;
    photo_view_full_failed = 0;
    photo_view_applied_id = 0;
    lv_obj_add_flag(photo_view_img, LV_OBJ_FLAG_HIDDEN);
    if (photo_view_loading) {
        lv_obj_clear_flag(photo_view_loading, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(photo_view_loading, "正在加载...");
    }
    if (photo_view_title) {
        char tbuf[SD_MEDIA_NAME_LEN + 8];
        snprintf(tbuf, sizeof(tbuf), "[%s] %s", photo_kind_tag(kind),
                 (name && name[0]) ? name : "图片");
        lv_label_set_text(photo_view_title, tbuf);
    }
    if (lv_scr_act() != scr_photo_view) {
        lv_scr_load_anim(scr_photo_view, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
    }
}

static void photo_view_request(uint8_t mode, int idx, const char *rel)
{
    pd_req_mode = mode;
    pd_req_idx = idx;
    if (rel) {
        strncpy(pd_req_rel, rel, sizeof(pd_req_rel) - 1);
        pd_req_rel[sizeof(pd_req_rel) - 1] = 0;
    } else {
        pd_req_rel[0] = 0;
    }
    uint32_t id = pd_req_id + 1;
    if (id == 0) id = 1;
    __asm_csync();
    pd_req_id = id;
    photo_view_req_id = id;
}

static void photo_async_poll_cb(lv_timer_t * t)
{
    (void)t;
    /* 相册缩略图：就绪后挂到卡片 */
    for (u8 i = 0; i < photo_dyn_cnt; i++) {
        if (photo_thumb_state[i] != 2) continue;
        lv_obj_t *img = photo_thumb_img[i];
        lv_color_t *buf = photo_thumb_buf[i];
        if (!img || !buf) {
            photo_thumb_state[i] = 3;
            continue;
        }
        lv_img_dsc_t *d = &photo_thumb_dsc[i];
        d->header.always_zero = 0;
        d->header.cf = LV_IMG_CF_TRUE_COLOR;
        d->header.w = PHOTO_THUMB_W;
        d->header.h = PHOTO_THUMB_H;
        d->data_size = (uint32_t)PHOTO_THUMB_W * PHOTO_THUMB_H * sizeof(lv_color_t);
        d->data = (const uint8_t *)buf;
        lv_img_set_src(img, d);
        lv_obj_clear_flag(img, LV_OBJ_FLAG_HIDDEN);
        if (photo_icon_lbl[i]) lv_obj_add_flag(photo_icon_lbl[i], LV_OBJ_FLAG_HIDDEN);
        photo_thumb_state[i] = 4;
    }

    /* 预览还在等整图：当前图片缩略图刚生成可先上屏，避免空等 */
    if (photo_view_req_id && !photo_view_img_ready && !photo_view_path_mode &&
        photo_view_idx >= 0 && photo_view_idx < SD_MEDIA_MAX_PHOTOS &&
        (photo_thumb_state[photo_view_idx] == 2 || photo_thumb_state[photo_view_idx] == 4)) {
        if (photo_preview_from_thumb(photo_view_idx) == 0) {
            photo_view_img_ready = 1;
            if (lv_scr_act() == scr_photo_view) photo_view_show_fb();
        }
    }

    /* 预览页高清解码结果：只接受当前请求 */
    if (!photo_view_req_id || pd_req_id != photo_view_req_id) return;
    uint32_t done = pd_done_id;
    __asm_csync();
    if (done != photo_view_req_id || done == photo_view_applied_id) return;
    photo_view_applied_id = done;
    if (pd_done_ok && pd_work_buf && photo_fb) {
        memcpy(photo_fb, pd_work_buf, (size_t)UI_W * UI_H * sizeof(lv_color_t));
        if (!photo_view_path_mode && photo_view_idx >= 0 &&
            photo_view_idx < SD_MEDIA_MAX_PHOTOS &&
            photo_view_idx < photo_dyn_cnt && photo_thumb_buf[photo_view_idx]) {
            photo_thumb_backfill_from_fb(photo_view_idx, pd_work_buf);
            photo_thumb_state[photo_view_idx] = 2;
        }
        photo_view_img_ready = 1;
        photo_view_full_ready = 1;
        if (lv_scr_act() == scr_photo_view) {
            photo_view_show_fb();
        }
    } else {
        photo_view_full_failed = 1;
        if (!photo_view_img_ready) {
            if (photo_view_loading) lv_label_set_text(photo_view_loading, "图片加载失败");
            toast_show("图片加载失败");
        }
    }
}

static lv_color_t *photo_fb_ensure(void)
{
    if(photo_fb == NULL) {
        photo_fb = (lv_color_t *)malloc((size_t)UI_W * UI_H * sizeof(lv_color_t));
    }
    return photo_fb;
}

static const char *photo_kind_tag(uint8_t kind)
{
    switch(kind) {
    case SD_MEDIA_KIND_JPG: return "JPG";
    case SD_MEDIA_KIND_PNG: return "PNG";
    case SD_MEDIA_KIND_BMP: return "BMP";
    case SD_MEDIA_KIND_GIF: return "GIF";
    default: return "IMG";
    }
}

static void photos_refresh(void)
{
    char selkey[SD_MEDIA_NAME_LEN] = {0};
    bool sd_sel = false;
    if (ai_bg_current() == AI_BG_SD &&
        syscfg_read(VM_STORY_BG_SD_INDEX, selkey, sizeof(selkey)) > 0) {
        selkey[sizeof(selkey) - 1] = 0;
        sd_sel = true;
    }
    const char *selbase = strrchr(selkey, '/');
    selbase = selbase ? (selbase + 1) : selkey;
    for (u8 i = 0; i < photo_dyn_cnt; i++) {
        if (photo_dyn_card[i] == NULL) continue;
        const sd_media_file_t *f = sd_media_photo_get(i);
        bool sel = sd_sel && f && (strcmp(selkey, f->key) == 0 ||
                                   strcmp(selbase, f->key) == 0);
        lv_obj_set_style_border_opa(photo_dyn_card[i], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void photos_reset_face_cb(lv_event_t * e)
{
    (void)e;
    if (ai_bg_select(AI_BG_OFF) != 0) {
        toast_show("设置失败");
        return;
    }
    clock_bg_visibility_refresh();
    toast_show("设置成功");
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 把第 idx 张图片设为表盘背景：GIF 优先走动图，失败则用预览首帧静态图 */
static int photos_apply_background(int idx, const sd_media_file_t *f, bool persist)
{
    if (f == NULL) return -1;
    const char *key = persist ? f->key : NULL;

    if (f->kind == SD_MEDIA_KIND_GIF) {
        uint8_t *buf = NULL;
        uint32_t sz = 0;
        if (sd_media_photo_read_raw(idx, &buf, &sz, 1536u * 1024u) == 0) {
            if (ai_bg_set_gif_data(buf, sz, key) == 0) {
                return 0;
            }
            free(buf);
        }
    }
    if (photo_fb == NULL) return -1;
    return ai_bg_set_static_image(photo_fb, key);
}

/* ---------------- 10.1.1 SD 图片全屏预览 ---------------- */
static lv_obj_t *scr_sdfiles;              /* 定义在 10.1.3，预览页返回/设背景要用 */

static void photo_view_back_cb(lv_event_t * e)
{
    (void)e;
    photo_view_cancel();
    lv_obj_t * back = photo_view_back_scr ? photo_view_back_scr : scr_photos;
    lv_scr_load_anim(back, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static int photos_apply_background_path(const char *rel, uint8_t kind, bool persist)
{
    if (rel == NULL || rel[0] == 0 || kind == SD_MEDIA_KIND_UNKNOWN) return -1;
    if (kind == SD_MEDIA_KIND_GIF) {
        uint8_t *buf = NULL;
        uint32_t sz = 0;
        if (sd_media_photo_read_raw_path(rel, &buf, &sz, 1536u * 1024u) == 0) {
            if (ai_bg_set_gif_data(buf, sz, persist ? rel : NULL) == 0) {
                return 0;
            }
            free(buf);
        }
    }
    if (photo_fb == NULL) return -1;
    return ai_bg_set_static_image(photo_fb, persist ? rel : NULL);
}

static void photo_view_setbg_cb(lv_event_t * e)
{
    (void)e;
    if (!photo_view_img_ready || (!photo_view_full_ready && !photo_view_full_failed)) {
        toast_show("请稍候");       /* 高清图仍在后台解码 */
        return;
    }
    int ret;
    if (photo_view_path_mode) {
        ret = photos_apply_background_path(photo_view_rel, photo_view_kind, true);
    } else {
        if (photo_view_idx < 0 || photo_fb == NULL) return;
        const sd_media_file_t *f = sd_media_photo_get(photo_view_idx);
        if (f == NULL) return;
        ret = photos_apply_background(photo_view_idx, f, true);
    }
    if (ret != 0) {
        toast_show("设置失败");
        return;
    }
    photo_view_cancel();
    clock_bg_visibility_refresh();
    toast_show("已设为桌面");
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void photos_view_open(int idx);

static void photo_view_gesture_cb(lv_event_t * e)
{
    if (lv_event_get_code(e) != LV_EVENT_GESTURE) return;
    lv_indev_t * indev = lv_event_get_indev(e);
    if (indev == NULL) return;
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir == LV_DIR_RIGHT) {
        gesture_wait_release(e);
        photo_view_back_cb(e);
    } else if (dir == LV_DIR_LEFT && !photo_view_path_mode) {
        int next = photo_view_idx + 1;
        if (next >= 0 && next < sd_media_photo_count()) {
            gesture_wait_release(e);
            photos_view_open(next);
        }
    }
}

/* 高清预览解码完成后反向缩略图回填：大图也有列表预览，且避免重复解码 */
static void photo_thumb_backfill_from_fb(int idx, const lv_color_t *src_fb)
{
    if (idx < 0 || idx >= SD_MEDIA_MAX_PHOTOS || !src_fb) return;
    lv_color_t *dst = photo_thumb_buf[idx];
    if (!dst) return;
    int sw = UI_W, sh = UI_H;
    int dw = PHOTO_THUMB_W, dh = PHOTO_THUMB_H;
    int crop_x = 0, crop_y = 0, crop_w = sw, crop_h = sh;
    if ((long long)sw * dh >= (long long)sh * dw) {
        crop_h = sh;
        crop_w = (int)(((long long)sh * dw) / dh);
        if (crop_w < 1) crop_w = 1;
        if (crop_w > sw) crop_w = sw;
        crop_x = (sw - crop_w) / 2;
    } else {
        crop_w = sw;
        crop_h = (int)(((long long)sw * dh) / dw);
        if (crop_h < 1) crop_h = 1;
        if (crop_h > sh) crop_h = sh;
        crop_y = (sh - crop_h) / 2;
    }
    for (int dy = 0; dy < dh; dy++) {
        int sy = crop_y + (int)(((long long)dy * crop_h) / dh);
        const lv_color_t *srow = src_fb + (u32)sy * sw;
        lv_color_t *drow = dst + (u32)dy * dw;
        for (int dx = 0; dx < dw; dx++) {
            int sx = crop_x + (int)(((long long)dx * crop_w) / dw);
            drow[dx] = srow[sx];
        }
    }
}

/* 相册已缓存的缩略图 -> 先上屏当临时预览（避免等整图解码，画面先出来） */
static int photo_preview_from_thumb(int idx)
{
    if (!photo_fb || idx < 0 || idx >= SD_MEDIA_MAX_PHOTOS) return -1;
    lv_color_t *src = photo_thumb_buf[idx];
    if (!src) return -1;
    if (photo_thumb_state[idx] != 2 && photo_thumb_state[idx] != 4) return -1;

    int sw = PHOTO_THUMB_W, sh = PHOTO_THUMB_H;
    int dw = UI_W, dh = UI_H;
    int crop_x = 0, crop_y = 0, crop_w = sw, crop_h = sh;
    if ((long long)sw * dh >= (long long)sh * dw) {
        crop_h = sh;
        crop_w = (int)(((long long)sh * dw) / dh);
        if (crop_w < 1) crop_w = 1;
        if (crop_w > sw) crop_w = sw;
        crop_x = (sw - crop_w) / 2;
    } else {
        crop_w = sw;
        crop_h = (int)(((long long)sw * dh) / dw);
        if (crop_h < 1) crop_h = 1;
        if (crop_h > sh) crop_h = sh;
        crop_y = (sh - crop_h) / 2;
    }
    for (int dy = 0; dy < dh; dy++) {
        int sy = crop_y + (int)(((long long)dy * crop_h) / dh);
        const lv_color_t *srow = src + (u32)sy * sw;
        lv_color_t *drow = photo_fb + (u32)dy * dw;
        for (int dx = 0; dx < dw; dx++) {
            int sx = crop_x + (int)(((long long)dx * crop_w) / dw);
            drow[dx] = srow[sx];
        }
    }
    return 0;
}

static void photos_view_open(int idx)
{
    if (scr_photo_view == NULL) return;
    const sd_media_file_t *f = sd_media_photo_get(idx);
    if (f == NULL) return;
    lv_color_t *fb = photo_fb_ensure();
    if (fb == NULL) {
        toast_show("内存错误");
        return;
    }
    photo_workers_start();
    photo_view_cancel();

    photo_view_path_mode = 0;
    photo_view_idx = idx;
    photo_view_back_scr = scr_photos;
    photo_view_kind = f->kind;

    photo_view_enter(f->kind, f->name);

    /* JPEG 先用 EXIF 内嵌小图秒开预览（几 ms），高清整图随后在后台解码替换 */
    if (f->kind == SD_MEDIA_KIND_JPG) {
        int exret = -1;
        if (os_mutex_accept(&photo_dec_lock) == 0) {
            exret = sd_media_photo_decode_exif_thumb_idx(idx, fb, UI_W, UI_H);
            photo_dec_lock_post();
        }
        printf("[SD_IMG] preview exif idx=%d name=%s ret=%d\n", idx, f->key, exret);
        if (exret == 0) {
            photo_view_img_ready = 1;
            photo_view_show_fb();
        }
    }
    if (!photo_view_img_ready && photo_preview_from_thumb(idx) == 0) {
        photo_view_img_ready = 1;
        photo_view_show_fb();
    }
    /* 相册列表按 idx 走同一份扫描句柄（加锁保护，避免长文件名/子目录路径问题） */
    photo_view_request(0, idx, NULL);
}

/* 「SD卡」文件列表点击图片：按相对路径解码预览 */
static void photos_view_open_path(const char *rel_path)
{
    if (scr_photo_view == NULL || rel_path == NULL || rel_path[0] == 0) return;
    uint8_t kind = sd_media_path_image_kind(rel_path);
    if (kind == SD_MEDIA_KIND_UNKNOWN) {
        toast_show("不支持的图片");
        return;
    }
    lv_color_t *fb = photo_fb_ensure();
    if (fb == NULL) {
        toast_show("内存错误");
        return;
    }
    photo_workers_start();
    photo_view_cancel();

    photo_view_path_mode = 1;
    photo_view_idx = -1;
    photo_view_kind = kind;
    strncpy(photo_view_rel, rel_path, sizeof(photo_view_rel) - 1);
    photo_view_rel[sizeof(photo_view_rel) - 1] = 0;
    photo_view_back_scr = scr_sdfiles;

    const char *base = strrchr(rel_path, '/');
    base = base ? (base + 1) : rel_path;
    photo_view_enter(kind, base);

    if (kind == SD_MEDIA_KIND_JPG && os_mutex_accept(&photo_dec_lock) == 0) {
        int exret = sd_media_photo_decode_exif_thumb_path(rel_path, fb, UI_W, UI_H);
        photo_dec_lock_post();
        printf("[SD_IMG] preview exif path %s ret=%d\n", rel_path, exret);
        if (exret == 0) {
            photo_view_img_ready = 1;
            photo_view_show_fb();
        }
    }
    photo_view_request(1, -1, rel_path);
}

static void photos_sd_card_cb(lv_event_t * e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    photos_view_open(idx);
}

static void photos_sd_clear(void)
{
    photo_thumb_gen++;
    for (uint8_t i = 0; i < SD_MEDIA_MAX_PHOTOS; i++) {
        photo_thumb_img[i] = NULL;
        photo_icon_lbl[i] = NULL;
        photo_thumb_state[i] = 0;
    }
    for (uint8_t i = 0; i < photo_dyn_cnt; i++) {
        if (photo_dyn_card[i]) {
            lv_obj_del(photo_dyn_card[i]);
            photo_dyn_card[i] = NULL;
        }
    }
    photo_dyn_cnt = 0;
    if (photo_sd_hint) {
        lv_obj_del(photo_sd_hint);
        photo_sd_hint = NULL;
    }
}

static void photos_sd_rebuild(void)
{
    if (photo_content == NULL) return;
    photo_workers_start();
    photos_sd_clear();

    int n = 0;
    const char *hint = NULL;
    if (!sd_media_ready()) {
        hint = "SD 卡请稍等";
    } else {
        n = sd_media_scan_photos();
        if (n <= 0) {
            hint = "将图片放入 SD 卡 photo 文件夹";
        }
    }

    static const lv_coord_t xs[2] = { 20, 154 };
    for (int i = 0; i < n && photo_dyn_cnt < SD_MEDIA_MAX_PHOTOS; i++) {
        const sd_media_file_t *f = sd_media_photo_get(i);
        if (f == NULL) break;
        int slot = i;
        lv_obj_t * card = lv_obj_create(photo_content);
        lv_obj_remove_style_all(card);
        lv_obj_set_size(card, PHOTO_CARD_W, PHOTO_CARD_H);
        lv_obj_set_pos(card, xs[slot % 2], 4 + (slot / 2) * PHOTO_ROW_PITCH);
        lv_obj_set_style_radius(card, UI_R_CARD, 0);
        lv_obj_set_style_bg_color(card, C_ROW, 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(card, 2, 0);
        lv_obj_set_style_border_color(card, C_ORANGE, 0);
        lv_obj_set_style_border_opa(card, LV_OPA_TRANSP, 0);
        lv_obj_set_style_clip_corner(card, true, 0);   /* 缩略图按圆角裁切 */
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, photos_sd_card_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        press_feedback(card);

        lv_obj_t * ic = lv_label_create(card);
        lv_obj_set_style_text_font(ic, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(ic, f->kind == SD_MEDIA_KIND_GIF ? C_ORANGE : C_SUB, 0);
        lv_label_set_text(ic, f->kind == SD_MEDIA_KIND_GIF ? LV_SYMBOL_PLAY : LV_SYMBOL_IMAGE);
        lv_obj_center(ic);
        photo_icon_lbl[slot] = ic;

        /* 缩略图铺满卡片；解码完成后由 photo_async_poll_cb 显示 */
        lv_obj_t * timg = lv_img_create(card);
        lv_obj_set_size(timg, PHOTO_THUMB_W, PHOTO_THUMB_H);
        lv_obj_set_pos(timg, 0, 0);
        lv_obj_clear_flag(timg, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(timg, LV_OBJ_FLAG_HIDDEN);
        photo_thumb_img[slot] = timg;
        if (photo_thumb_buf[slot] == NULL) {
            photo_thumb_buf[slot] = (lv_color_t *)malloc((size_t)PHOTO_THUMB_W * PHOTO_THUMB_H * sizeof(lv_color_t));
        }
        photo_thumb_size[slot] = f->size;
        photo_thumb_kind[slot] = f->kind;
        __asm_csync();
        photo_thumb_state[slot] = photo_thumb_buf[slot] ? 1 : 3;

        lv_obj_t * tag = lv_label_create(card);
        lv_obj_set_style_text_font(tag, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(tag, f->kind == SD_MEDIA_KIND_GIF ? C_ORANGE : C_SUB, 0);
        lv_label_set_text(tag, photo_kind_tag(f->kind));
        lv_obj_align(tag, LV_ALIGN_TOP_RIGHT, -6, 4);

        /* 底部固定高度文件名条（半透明遮底）：单行省略，长文件名不再盖住缩略图 */
        lv_obj_t * bar = lv_obj_create(card);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, PHOTO_CARD_W, 20);
        lv_obj_set_pos(bar, 0, PHOTO_CARD_H - 20);
        lv_obj_set_style_bg_color(bar, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(bar, 150, 0);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t * name = lv_label_create(bar);
        lv_obj_set_style_text_font(name, &lv_font_music_16, 0);
        lv_obj_set_style_text_color(name, C_WHITE, 0);
        lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_size(name, PHOTO_CARD_W - 8, 18);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_label_set_text(name, f->name[0] ? f->name : "图片");
        lv_obj_set_pos(name, 4, 1);

        photo_dyn_card[photo_dyn_cnt++] = card;
    }

    if (hint) {
        photo_sd_hint = lv_label_create(photo_content);
        lv_obj_set_style_text_font(photo_sd_hint, &lv_font_music_16, 0);
        lv_obj_set_style_text_color(photo_sd_hint, C_SUB, 0);
        lv_obj_set_width(photo_sd_hint, 240);
        lv_obj_set_style_text_align(photo_sd_hint, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(photo_sd_hint, hint);
        lv_obj_set_pos(photo_sd_hint, 28, 84);
    }

    int rows = (photo_dyn_cnt + 1) / 2;
    int h = rows * PHOTO_ROW_PITCH + 10;
    if (h < PHOTO_LIST_H) h = PHOTO_LIST_H;
    lv_obj_set_height(photo_content, h);
    photos_refresh();
}

static void photos_open(void)
{
    if(scr_photos == NULL) return;
    photos_sd_rebuild();
    lv_obj_scroll_to_y(photo_scroll, 0, LV_ANIM_OFF);
    lv_scr_load_anim(scr_photos, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void build_photos_screen(void)
{
    scr_photos = simple_screen_create("相册");

    /* 右上角：恢复原表盘（相册只展示 SD 卡图片，内置主题入口移到此处收口） */
    lv_obj_t * reset = lv_label_create(scr_photos);
    lv_obj_set_style_text_font(reset, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(reset, C_ACCENT, 0);
    lv_label_set_text(reset, "原表盘");
    lv_obj_align(reset, LV_ALIGN_TOP_RIGHT, -UI_SAFE_LR, 5);
    lv_obj_add_flag(reset, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(reset, 12);
    lv_obj_add_event_cb(reset, photos_reset_face_cb, LV_EVENT_CLICKED, NULL);

    photo_scroll = lv_obj_create(scr_photos);
    lv_obj_remove_style_all(photo_scroll);
    lv_obj_set_pos(photo_scroll, 0, PHOTO_LIST_TOP);
    lv_obj_set_size(photo_scroll, UI_W, PHOTO_LIST_H);
    lv_obj_set_style_bg_opa(photo_scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(photo_scroll, 0, 0);
    lv_obj_set_scroll_dir(photo_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(photo_scroll, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(photo_scroll, LV_OBJ_FLAG_SCROLLABLE);

    photo_content = lv_obj_create(photo_scroll);
    lv_obj_remove_style_all(photo_content);
    lv_obj_set_pos(photo_content, 0, 0);
    lv_obj_set_size(photo_content, UI_W, PHOTO_LIST_H);
    lv_obj_clear_flag(photo_content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(photo_content, LV_OBJ_FLAG_CLICKABLE);
}

static void build_photo_view_screen(void)
{
    scr_photo_view = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_photo_view);
    lv_obj_set_style_bg_color(scr_photo_view, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_photo_view, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_photo_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_photo_view, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_photo_view, photo_view_gesture_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(scr_photo_view, photo_view_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);

    photo_view_img = lv_img_create(scr_photo_view);
    lv_obj_set_pos(photo_view_img, 0, 0);
    lv_obj_clear_flag(photo_view_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(photo_view_img, LV_OBJ_FLAG_SCROLLABLE);

    photo_view_loading = lv_label_create(scr_photo_view);
    lv_obj_set_style_text_font(photo_view_loading, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(photo_view_loading, C_SUB, 0);
    lv_label_set_text(photo_view_loading, "正在加载...");
    lv_obj_center(photo_view_loading);

    lv_obj_t * top = lv_obj_create(scr_photo_view);
    lv_obj_remove_style_all(top);
    lv_obj_set_size(top, UI_W, 30);
    lv_obj_set_pos(top, 0, 0);
    lv_obj_set_style_bg_color(top, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(top, 130, 0);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * back = lv_label_create(top);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_pos(back, 36, 0);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, photo_view_back_cb, LV_EVENT_CLICKED, NULL);

    photo_view_title = lv_label_create(top);
    lv_obj_set_style_text_font(photo_view_title, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(photo_view_title, C_WHITE, 0);
    lv_obj_set_size(photo_view_title, 150, 18);   /* 避开左上返回按钮，固定单行省略 */
    lv_label_set_long_mode(photo_view_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(photo_view_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(photo_view_title, "");
    lv_obj_align(photo_view_title, LV_ALIGN_TOP_MID, 0, 6);

    photo_view_bg_btn = lv_obj_create(scr_photo_view);
    lv_obj_remove_style_all(photo_view_bg_btn);
    lv_obj_set_size(photo_view_bg_btn, 124, 34);
    lv_obj_set_pos(photo_view_bg_btn, (UI_W - 124) / 2, UI_H - 44);
    lv_obj_set_style_radius(photo_view_bg_btn, 17, 0);
    lv_obj_set_style_bg_color(photo_view_bg_btn, C_ROW, 0);
    lv_obj_set_style_bg_opa(photo_view_bg_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(photo_view_bg_btn, 1, 0);
    lv_obj_set_style_border_color(photo_view_bg_btn, C_ORANGE, 0);
    lv_obj_set_style_border_opa(photo_view_bg_btn, 170, 0);
    lv_obj_clear_flag(photo_view_bg_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(photo_view_bg_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(photo_view_bg_btn, photo_view_setbg_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(photo_view_bg_btn);

    lv_obj_t * blbl = lv_label_create(photo_view_bg_btn);
    lv_obj_set_style_text_font(blbl, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(blbl, C_WHITE, 0);
    lv_label_set_text(blbl, "设为背景");
    lv_obj_center(blbl);
}

/* 开机恢复 SD 背景：SD 卡 3s 后才上电，轮询到就绪后按 VM 文件名解码 */
static uint8_t     sd_bg_restore_tries;

static void sd_bg_restore_cb(lv_timer_t * t)
{
    if (!ai_bg_sd_pending()) {
        lv_timer_del(t);
        return;
    }
    /* 息屏期间不计数超时、不访问 SD；唤醒后继续恢复 */
    if (screen_off) return;
    if (!sd_media_ready()) {
        if (++sd_bg_restore_tries > 60) {
            printf("[BG] SD bg restore timeout\n");
            ai_bg_sd_fail();
            clock_bg_visibility_refresh();
            lv_timer_del(t);
        }
        return;
    }

    int ok = 0;
    char key[SD_MEDIA_NAME_LEN] = {0};
    int n = syscfg_read(VM_STORY_BG_SD_INDEX, key, sizeof(key));
    if (n > 0) {
        key[sizeof(key) - 1] = 0;
        if (strchr(key, '/')) {
            /* 「SD卡」文件列表里选的任意路径背景 */
            uint8_t kind = sd_media_path_image_kind(key);
            if (kind == SD_MEDIA_KIND_GIF) {
                uint8_t *buf = NULL;
                uint32_t sz = 0;
                if (sd_media_photo_read_raw_path(key, &buf, &sz, 1536u * 1024u) == 0) {
                    if (ai_bg_set_gif_data(buf, sz, NULL) == 0) {
                        ok = 1;
                    } else {
                        free(buf);
                    }
                }
            }
            if (!ok) {
                lv_color_t *fb = photo_fb_ensure();
                if (fb && sd_media_photo_decode_path(key, fb, UI_W, UI_H) == 0 &&
                    ai_bg_set_static_image(fb, NULL) == 0) {
                    ok = 1;
                }
            }
        } else {
            int cnt = sd_media_scan_photos();
            for (int i = 0; i < cnt; i++) {
                const sd_media_file_t *f = sd_media_photo_get(i);
                if (!f || strcmp(f->key, key) != 0) continue;

                if (f->kind == SD_MEDIA_KIND_GIF) {
                    uint8_t *buf = NULL;
                    uint32_t sz = 0;
                    if (sd_media_photo_read_raw(i, &buf, &sz, 1536u * 1024u) == 0) {
                        if (ai_bg_set_gif_data(buf, sz, NULL) == 0) {
                            ok = 1;
                        } else {
                            free(buf);
                        }
                    }
                }
                if (!ok) {
                    lv_color_t *fb = photo_fb_ensure();
                    if (fb && sd_media_photo_decode(i, fb, UI_W, UI_H) == 0 &&
                        ai_bg_set_static_image(fb, NULL) == 0) {
                        ok = 1;
                    }
                }
                break;
            }
        }
    }
    if (!ok) {
        printf("[BG] SD bg restore fail key=%s\n", key);
        ai_bg_sd_fail();
    }
    clock_bg_visibility_refresh();
    if (ok && lv_scr_act() == scr_clock) {
        ai_bg_resume();
    }
    lv_timer_del(t);
}

/* ---------------- 10.1.3 SD 卡文件列表 ----------------
 * 独立的「SD卡」App：显示 SD 卡根目录/子目录的目录和文件条目，可点进子目录。
 * 与相册/音乐 App 分开，方便确认卡里到底放了什么文件。 */
#define SDF_ROW_H       36
#define SDF_ROW_PITCH   42
#define SDF_LIST_W      256

#define SDF_ROW_MAX     SD_MEDIA_BROWSE_MAX

static lv_obj_t *sdf_scroll;
static lv_obj_t *sdf_content;
static lv_obj_t *sdf_title;
static char      sdf_path[96];      /* 相对 SD 卡根目录的路径，空=根目录 */
static sd_media_dir_entry_t sdf_entries[SDF_ROW_MAX];    /* UI 渲染用 */
static int       sdf_entries_n;

/* 目录扫描放到后台低优先级线程，LVGL 线程只做渲染（避免进/退目录时卡顿） */
static volatile u8  sdf_scan_req;            /* UI 递增的请求号 */
static volatile u8  sdf_scan_done;           /* 后台完成号 */
static volatile int sdf_scan_n = -1;         /* <0=无待取结果，>=0=结果条目数 */
static char         sdf_scan_path[96];
static sd_media_dir_entry_t sdf_scan_buf[SDF_ROW_MAX];
static u8           sdf_scan_started;
static volatile u8  sdf_scan_busy;           /* 1=正在 sd_media_browse，息屏断电 SD 前需等待 */
static lv_timer_t * sdf_poll_tmr;

static void sdf_scan_task(void *p)
{
    (void)p;
    u8 seen = 0;
    while (1) {
        /* 息屏时降到 500ms 轮询，避免 50ms 空转唤醒 */
        os_time_dly(screen_off ? 50 : 5);
        if (sdf_scan_req == seen) continue;
        if (screen_off || !sd_media_is_accessible()) continue;   /* 息屏/断电/reprobe 中，保留请求稍后重试 */
        seen = sdf_scan_req;
        char path[96];
        memcpy(path, sdf_scan_path, sizeof(path));
        sdf_scan_busy = 1;
        int n = sd_media_browse(path, sdf_scan_buf, SDF_ROW_MAX);
        sdf_scan_busy = 0;
        sdf_scan_n = n;
        sdf_scan_done = seen;
    }
}

static int sdf_join_path(char *out, int out_sz, const char *dir, const char *name)
{
    int dl = (int)strlen(dir);
    int nl = (int)strlen(name);
    int need = dl + (dl ? 1 : 0) + nl + 1;
    if (need > out_sz) return -1;
    if (dl) {
        memcpy(out, dir, (size_t)dl);
        out[dl] = '/';
        memcpy(out + dl + 1, name, (size_t)nl + 1);
    } else {
        memcpy(out, name, (size_t)nl + 1);
    }
    return 0;
}

static int sdf_ext_eq(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return (*a == 0 && *b == 0);
}

static int sdf_name_has_ext(const char *name, const char *ext)
{
    const char *dot = strrchr(name, '.');
    return dot && sdf_ext_eq(dot + 1, ext);
}

static void sdf_rebuild(void);
static lv_timer_t *sdf_nav_tmr;

static void sdf_nav_timer_cb(lv_timer_t * t)
{
    if (sdf_nav_tmr == t) sdf_nav_tmr = NULL;
    lv_timer_del(t);
    sdf_rebuild();
}

static void sdf_back_cb(lv_event_t * e)
{
    if (lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if (indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    if (sdf_path[0]) {
        char *slash = strrchr(sdf_path, '/');
        if (slash) *slash = 0;
        else sdf_path[0] = 0;
        sdf_rebuild();
    } else {
        lv_scr_load_anim(scr_apps, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
    }
}

static void sdf_txt_open(const char *rel_path);

static void sdf_row_cb(lv_event_t * e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (sdf_nav_tmr) return;       /* 防连点：一次导航完成前忽略第二次点击 */
    if (idx < 0 || idx >= sdf_entries_n) return;
    const sd_media_dir_entry_t *en = &sdf_entries[idx];
    if (!en->name[0]) return;

    if (en->is_dir) {
        int len = (int)strlen(sdf_path);
        int nl = (int)strlen(en->name);
        if (len + (len ? 1 : 0) + nl >= (int)sizeof(sdf_path)) return;
        if (len) sdf_path[len++] = '/';
        memcpy(sdf_path + len, en->name, (size_t)nl + 1);
        if (sdf_nav_tmr) lv_timer_del(sdf_nav_tmr);
        sdf_nav_tmr = lv_timer_create(sdf_nav_timer_cb, 20, NULL);
        return;
    }

    char rel[160];
    if (sdf_join_path(rel, sizeof(rel), sdf_path, en->name) != 0) return;

    if (sd_media_path_image_kind(rel) != SD_MEDIA_KIND_UNKNOWN) {
        photos_view_open_path(rel);
        return;
    }
    if (sdf_name_has_ext(en->name, "mp3")) {
        if (sd_music_play_path(rel) != 0) {
            toast_show("播放失败");
            return;
        }
        music_enter(UI_SRC_SD);
        return;
    }
    if (sdf_name_has_ext(en->name, "txt")) {
        sdf_txt_open(rel);
        return;
    }
    toast_show("不支持的文件");
}

static void sdf_title_refresh(void)
{
    if (!sdf_title) return;
    if (sdf_path[0]) {
        lv_label_set_text_fmt(sdf_title, "SD卡/%s", sdf_path);
    } else {
        lv_label_set_text(sdf_title, "SD卡");
    }
}

static void sdf_render(int n, const char *hint)
{
    if (!sdf_content) return;
    lv_obj_clean(sdf_content);
    sdf_title_refresh();
    sdf_entries_n = (n > SDF_ROW_MAX) ? SDF_ROW_MAX : ((n < 0) ? 0 : n);

    for (int i = 0; i < sdf_entries_n; i++) {
        sd_media_dir_entry_t *en = &sdf_entries[i];
        lv_obj_t * row = lv_obj_create(sdf_content);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, SDF_LIST_W, SDF_ROW_H);
        lv_obj_set_pos(row, 0, i * SDF_ROW_PITCH);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_bg_color(row, C_ROW, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        const char *sym = LV_SYMBOL_DOWNLOAD;
        uint32_t icon_hex = 0x8E8E93;
        if (en->is_dir) {
            sym = LV_SYMBOL_DIRECTORY;
            icon_hex = 0xFFC94D;
        } else if (sdf_name_has_ext(en->name, "jpg") || sdf_name_has_ext(en->name, "jpeg") ||
                   sdf_name_has_ext(en->name, "png") || sdf_name_has_ext(en->name, "bmp") ||
                   sdf_name_has_ext(en->name, "gif")) {
            sym = LV_SYMBOL_IMAGE;
            icon_hex = 0x7BE87B;
        } else if (sdf_name_has_ext(en->name, "mp3")) {
            sym = LV_SYMBOL_AUDIO;
            icon_hex = 0xFF7A7A;
        } else if (sdf_name_has_ext(en->name, "txt")) {
            sym = LV_SYMBOL_LIST;
            icon_hex = 0x9AD0FF;
        }

        lv_obj_t * ic = lv_label_create(row);
        lv_obj_set_style_text_font(ic, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(ic, lv_color_hex(icon_hex), 0);
        lv_label_set_text(ic, sym);
        lv_obj_align(ic, LV_ALIGN_LEFT_MID, 8, 0);

        lv_obj_t * nm = lv_label_create(row);
        lv_obj_set_style_text_font(nm, &lv_font_music_16, 0);
        lv_obj_set_style_text_color(nm, C_WHITE, 0);
        lv_obj_set_size(nm, 170, 20);
        lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
        lv_label_set_text(nm, en->name);
        lv_obj_align(nm, LV_ALIGN_LEFT_MID, 38, 0);

        lv_obj_t * rt = lv_label_create(row);
        lv_obj_set_style_text_font(rt, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(rt, C_SUB, 0);
        if (en->is_dir) {
            lv_label_set_text(rt, LV_SYMBOL_RIGHT);
        } else {
            char extbuf[8] = {0};
            const char *dot = strrchr(en->name, '.');
            if (dot && dot[1]) {
                int k = 0;
                for (const char *q = dot + 1; *q && k < 5; q++) {
                    char c = *q;
                    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
                    else if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
                        k = 0;      /* 非 ASCII 扩展名不喂给 montserrat，避免乱码 */
                        break;
                    }
                    extbuf[k++] = c;
                }
                extbuf[k] = 0;
            }
            lv_label_set_text(rt, extbuf[0] ? extbuf : "FILE");
        }
        lv_obj_align(rt, LV_ALIGN_RIGHT_MID, -8, 0);

        bool clickable = en->is_dir ||
                         (sd_media_path_image_kind(en->name) != SD_MEDIA_KIND_UNKNOWN) ||
                         sdf_name_has_ext(en->name, "mp3") ||
                         sdf_name_has_ext(en->name, "txt");
        if (clickable) {
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(row, sdf_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
            press_feedback(row);
        }
    }

    if (hint) {
        lv_obj_t * l = lv_label_create(sdf_content);
        lv_obj_set_style_text_font(l, &lv_font_music_16, 0);
        lv_obj_set_style_text_color(l, C_SUB, 0);
        lv_obj_set_width(l, SDF_LIST_W - 20);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(l, hint);
        lv_obj_set_pos(l, 10, 84);
    }

    int h = sdf_entries_n * SDF_ROW_PITCH + 8;
    if (h < PHOTO_LIST_H) h = PHOTO_LIST_H;
    lv_obj_set_height(sdf_content, h);
    lv_obj_scroll_to_y(sdf_scroll, 0, LV_ANIM_OFF);
}

static void sdf_rebuild(void)
{
    if (!sdf_content) return;
    sdf_title_refresh();
    sdf_entries_n = 0;
    sdf_scan_n = -1;

    if (!sdf_scan_started) {
        sdf_scan_started = 1;
        thread_fork("sdf_scan", 3, 6 * 1024, 0, NULL, sdf_scan_task, NULL);
    }
    if (!sd_media_ready()) {
        sd_media_reprobe();
    }
    if (!sd_media_ready()) {
        sdf_render(0, "未检测到 SD 卡");
        return;
    }
    memcpy(sdf_scan_path, sdf_path, sizeof(sdf_scan_path));
    sdf_scan_req++;
    sdf_render(0, "加载中…");
}

static void sdf_poll_cb(lv_timer_t * t)
{
    (void)t;
    if (sdf_scan_n < 0 || sdf_scan_done != sdf_scan_req) return;
    int n = sdf_scan_n;
    sdf_scan_n = -1;
    if (n > SDF_ROW_MAX) n = SDF_ROW_MAX;
    memcpy(sdf_entries, sdf_scan_buf, sizeof(sdf_entries));
    sdf_render(n, (n <= 0) ? (sd_media_ready() ? "文件夹为空" : "未检测到 SD 卡") : NULL);
}

static void sd_files_open(void)
{
    if (scr_sdfiles == NULL) return;
    sdf_path[0] = 0;
    sdf_rebuild();
    lv_scr_load_anim(scr_sdfiles, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void build_sd_files_screen(void)
{
    scr_sdfiles = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_sdfiles);
    lv_obj_set_style_bg_color(scr_sdfiles, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_sdfiles, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_sdfiles, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_sdfiles, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_sdfiles, sdf_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr_sdfiles);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, sdf_back_cb, LV_EVENT_CLICKED, NULL);

    sdf_title = lv_label_create(scr_sdfiles);
    lv_obj_set_style_text_font(sdf_title, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(sdf_title, C_SUB, 0);
    /* 避开左上返回按钮及其点击热区：从 x=68 开始，太长省略 */
    lv_obj_set_size(sdf_title, UI_W - 68 - 14, 20);
    lv_label_set_long_mode(sdf_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(sdf_title, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_text(sdf_title, "SD卡");
    lv_obj_align(sdf_title, LV_ALIGN_TOP_LEFT, 68, 7);

    sdf_scroll = lv_obj_create(scr_sdfiles);
    lv_obj_remove_style_all(sdf_scroll);
    lv_obj_set_pos(sdf_scroll, 20, PHOTO_LIST_TOP);
    lv_obj_set_size(sdf_scroll, SDF_LIST_W, PHOTO_LIST_H);
    lv_obj_set_style_bg_opa(sdf_scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(sdf_scroll, 0, 0);
    lv_obj_set_scroll_dir(sdf_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(sdf_scroll, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(sdf_scroll, LV_OBJ_FLAG_SCROLLABLE);

    sdf_content = lv_obj_create(sdf_scroll);
    lv_obj_remove_style_all(sdf_content);
    lv_obj_set_pos(sdf_content, 0, 0);
    lv_obj_set_size(sdf_content, SDF_LIST_W, PHOTO_LIST_H);
    lv_obj_clear_flag(sdf_content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(sdf_content, LV_OBJ_FLAG_CLICKABLE);

    sdf_poll_tmr = lv_timer_create(sdf_poll_cb, 40, NULL);
    build_txt_view_screen();
}

/* ---- 10.1.3.1 TXT 文本查看器：SD卡文件列表点击 .txt 进入 ---- */
static lv_obj_t * scr_txtview;
static lv_obj_t * txtview_scroll;
static lv_obj_t * txtview_label;
static lv_obj_t * txtview_title;

static void txtview_back_cb(lv_event_t * e)
{
    if (lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if (indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    if (scr_sdfiles) lv_scr_load_anim(scr_sdfiles, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void build_txt_view_screen(void)
{
    scr_txtview = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_txtview);
    lv_obj_set_style_bg_color(scr_txtview, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_txtview, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_txtview, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_txtview, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_txtview, txtview_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * top = lv_obj_create(scr_txtview);
    lv_obj_remove_style_all(top);
    lv_obj_set_size(top, UI_W, 34);
    lv_obj_set_pos(top, 0, 0);
    lv_obj_set_style_bg_color(top, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(top, 150, 0);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * back = lv_label_create(top);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_pos(back, 36, 4);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, txtview_back_cb, LV_EVENT_CLICKED, NULL);

    txtview_title = lv_label_create(top);
    lv_obj_set_style_text_font(txtview_title, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(txtview_title, C_WHITE, 0);
    lv_obj_set_width(txtview_title, UI_W - 2 * 68);
    lv_label_set_long_mode(txtview_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(txtview_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(txtview_title, "文本");
    lv_obj_align(txtview_title, LV_ALIGN_TOP_MID, 0, 7);

    txtview_scroll = lv_obj_create(scr_txtview);
    lv_obj_remove_style_all(txtview_scroll);
    lv_obj_set_pos(txtview_scroll, 0, 34);
    lv_obj_set_size(txtview_scroll, UI_W, UI_H - 34);
    lv_obj_set_style_bg_opa(txtview_scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(txtview_scroll, 0, 0);
    lv_obj_set_scroll_dir(txtview_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(txtview_scroll, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(txtview_scroll, LV_OBJ_FLAG_SCROLLABLE);

    txtview_label = lv_label_create(txtview_scroll);
    lv_obj_set_style_text_font(txtview_label, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(txtview_label, C_WHITE, 0);
    lv_obj_set_style_text_line_space(txtview_label, 3, 0);
    lv_obj_set_width(txtview_label, UI_W - 24);
    lv_obj_set_pos(txtview_label, 12, 6);
    lv_label_set_long_mode(txtview_label, LV_LABEL_LONG_WRAP);
    lv_label_set_text(txtview_label, "");
}

static void sdf_txt_open(const char *rel_path)
{
    if (scr_txtview == NULL || rel_path == NULL) return;
    char *text = NULL;
    if (sd_media_read_text(rel_path, &text) != 0 || text == NULL) {
        toast_show("打开失败");
        return;
    }
    const char *base = strrchr(rel_path, '/');
    base = base ? (base + 1) : rel_path;
    if (txtview_title) lv_label_set_text(txtview_title, base);
    if (txtview_label) lv_label_set_text(txtview_label, text[0] ? text : "（空文件）");
    free(text);
    if (txtview_scroll) lv_obj_scroll_to_y(txtview_scroll, 0, LV_ANIM_OFF);
    lv_scr_load_anim(scr_txtview, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

/* SD 卡插拔轮询：卡拔出/插入后自动刷新当前 SD 相关页面（列表/相册） */
static void sd_status_poll_cb(lv_timer_t * t)
{
    (void)t;
    int ev = sd_media_poll();
    if (ev == 0) {
        /* 无卡检测脚：停留在 SD 页面且卡未就绪时，节流重探测，插卡后自动恢复 */
        if (!sd_media_ready() &&
            (lv_scr_act() == scr_sdfiles || lv_scr_act() == scr_photos ||
             lv_scr_act() == scr_photo_view)) {
            sd_media_reprobe();
        }
        return;
    }
    printf("WATCH_UI: SD card %s\n", (ev == 1) ? "removed" : "inserted");
    sdf_path[0] = 0;
    if (lv_scr_act() == scr_sdfiles) {
        sdf_rebuild();
    } else if (lv_scr_act() == scr_photos || lv_scr_act() == scr_photo_view) {
        /* 停在预览页时也要重建相册列表：否则 sd_media_photo_get/photo_count 为空，
           滑动切图和「设为背景」都会失效 */
        photos_sd_rebuild();
    }
    if (ev == 1 && ui_st.src == UI_SRC_SD) {
        if (mus_song_lbl) lv_label_set_text(mus_song_lbl, "SD 音乐");
        if (mus_artist) lv_label_set_text(mus_artist, "SD卡");
    }
}

/* ---------------- 10.2 计时（秒表） ---------------- */
static lv_obj_t * sw_time_lbl;
static lv_obj_t * sw_btn_lbl;
static uint32_t   sw_elapsed_ms;
static uint32_t   sw_start_tick;
static bool       sw_running;

static uint32_t sw_total_ms(void)
{
    return sw_elapsed_ms + (sw_running ? (uint32_t)(lv_tick_get() - sw_start_tick) : 0);
}

static void sw_refresh(void)
{
    if(sw_time_lbl == NULL) return;
    uint32_t ms = sw_total_ms();
    char buf[16];
    snprintf(buf, sizeof(buf), "%02u:%02u.%02u",
             (unsigned)((ms / 60000) % 100),
             (unsigned)((ms / 1000) % 60),
             (unsigned)((ms / 10) % 100));
    lv_label_set_text(sw_time_lbl, buf);
}

static void sw_tick_cb(lv_timer_t * t)
{
    if(lv_scr_act() != scr_sw) {
        sw_poll_tmr = NULL;
        lv_timer_del(t);
        return;
    }
    sw_refresh();
}

/* 只在秒表运行且停留在秒表页时挂 50ms 刷新定时器 */
static void sw_poll_set(bool on)
{
    if(on) {
        if(sw_poll_tmr == NULL && scr_sw != NULL)
            sw_poll_tmr = lv_timer_create(sw_tick_cb, 50, NULL);
    } else if(sw_poll_tmr) {
        lv_timer_del(sw_poll_tmr);
        sw_poll_tmr = NULL;
    }
}

static void sw_toggle_cb(lv_event_t * e)
{
    (void)e;
    if(sw_running) {
        sw_elapsed_ms += (uint32_t)(lv_tick_get() - sw_start_tick);
        sw_running = false;
        if(sw_btn_lbl) lv_label_set_text(sw_btn_lbl, "继续");
    } else {
        sw_start_tick = lv_tick_get();
        sw_running = true;
        if(sw_btn_lbl) lv_label_set_text(sw_btn_lbl, "暂停");
    }
    sw_poll_set(sw_running);
    sw_refresh();
}

static void sw_reset_cb(lv_event_t * e)
{
    (void)e;
    sw_running = false;
    sw_elapsed_ms = 0;
    sw_poll_set(false);
    if(sw_btn_lbl) lv_label_set_text(sw_btn_lbl, "开始");
    sw_refresh();
}

static void sw_open(void)
{
    if(scr_sw == NULL) return;
    sw_refresh();
    sw_poll_set(sw_running);
    lv_scr_load_anim(scr_sw, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void build_sw_screen(void)
{
    scr_sw = simple_screen_create("计时");
    make_glow(scr_sw, 68, 48, 160, 0x9A9AFF, 0x1F1F6F, 32);

    sw_time_lbl = lv_label_create(scr_sw);
    lv_obj_set_style_text_font(sw_time_lbl, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(sw_time_lbl, C_WHITE, 0);
    lv_label_set_text(sw_time_lbl, "00:00.00");
    lv_obj_align(sw_time_lbl, LV_ALIGN_TOP_MID, 0, 62);

    simple_pill_btn(scr_sw, "重置", 44, 172, 92, 40, sw_reset_cb, NULL);
    simple_pill_btn(scr_sw, "开始", 160, 172, 92, 40, sw_toggle_cb, &sw_btn_lbl);

    sw_refresh();
}

/* ---------------- 10.3 电话（蓝牙 HFP） ---------------- */
static lv_obj_t * phone_status_lbl;
static lv_obj_t * scr_phone_dial;
static lv_obj_t * scr_phone_log;
static lv_obj_t * scr_phone_book;

/* --- 拨号键盘 --- */
static char       phone_dial_num[24];
static lv_obj_t * phone_dial_num_lbl;

/* --- 通话记录 --- */
static lv_obj_t * phone_log_scroll;
static lv_obj_t * phone_log_content;
static lv_obj_t * phone_log_hint;
static u32        phone_log_ver = 0xFFFFFFFFu;

/* --- 电话簿 --- */
static lv_obj_t * phone_book_scroll;
static lv_obj_t * phone_book_content;
static lv_obj_t * phone_book_hint;
static lv_obj_t * phone_book_sync_lbl;
static u32        phone_book_ver = 0xFFFFFFFFu;
static u8         phone_book_was_syncing;

#define PHONE_ROW_H       40
#define PHONE_ROW_PITCH   46
#define PHONE_LIST_W      256
#define PHONE_LIST_TOP    PHOTO_LIST_TOP
#define PHONE_LIST_H      PHOTO_LIST_H
#define PHONE_ROW_W       (PHONE_LIST_W - 4)

static void phone_refresh(void)
{
    if(scr_phone == NULL || phone_status_lbl == NULL) return;

    const bool conn = (get_total_connect_dev() > 0);
    const u8 st = conn ? get_call_status() : BT_CALL_HANGUP;
    char status[64];

    if(!conn) {
        snprintf(status, sizeof(status), "未连接蓝牙");
    } else if(st == BT_CALL_INCOMING) {
        snprintf(status, sizeof(status), "来电");
    } else if(st == BT_CALL_ACTIVE || st == BT_CALL_OUTGOING || st == BT_CALL_ALERT) {
        snprintf(status, sizeof(status), "通话中");
    } else if(bt_remote_name[0]) {
        snprintf(status, sizeof(status), "蓝牙已连接：%s", bt_remote_name);
    } else {
        snprintf(status, sizeof(status), "蓝牙已连接");
    }
    if(strcmp(lv_label_get_text(phone_status_lbl), status) != 0)
        lv_label_set_text(phone_status_lbl, status);
}

static void phone_do_dial(const char * num)
{
    if(get_total_connect_dev() == 0) {
        toast_show("未连接蓝牙");
        return;
    }
    if(get_call_status() != BT_CALL_HANGUP) {
        toast_show("通话中");
        return;
    }
    int ret = bt_phone_dial(num);
    if(ret == 0) {
        toast_show("正在拨打");
    } else if(ret == -2) {
        toast_show("号码错误");
    } else if(ret == -4) {
        toast_show("通话中");
    } else if(ret == -1) {
        toast_show("未连接蓝牙");
    } else {
        toast_show("拨号失败");
    }
}

static void phone_sub_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    phone_refresh();
    lv_scr_load_anim(scr_phone, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static lv_obj_t * phone_sub_create(const char * title)
{
    lv_obj_t * scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, C_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, phone_sub_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, UI_SAFE_LR, 8);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 18);
    lv_obj_add_event_cb(back, phone_sub_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * ttl = lv_label_create(scr);
    lv_obj_set_style_text_font(ttl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(ttl, C_SUB, 0);
    lv_obj_set_width(ttl, UI_W - 2 * 68);
    lv_label_set_long_mode(ttl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(ttl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(ttl, title);
    lv_obj_align(ttl, LV_ALIGN_TOP_MID, 0, 7);
    return scr;
}

static lv_obj_t * phone_key_btn(lv_obj_t * parent, lv_coord_t x, lv_coord_t y,
                                lv_coord_t w, lv_coord_t h, const char * txt,
                                const lv_font_t * font, lv_event_cb_t cb, void * ud,
                                uint32_t bg)
{
    lv_obj_t * b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, (h / 2 > 10) ? 10 : h / 2, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 2);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    press_feedback(b);

    lv_obj_t * l = lv_label_create(b);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, C_WHITE, 0);
    lv_label_set_text(l, txt);
    lv_obj_center(l);
    return b;
}

/* ---- 拨号键盘 ---- */
static void phone_dial_lbl_refresh(void)
{
    if(phone_dial_num_lbl == NULL) return;
    if(phone_dial_num[0]) {
        lv_label_set_text(phone_dial_num_lbl, phone_dial_num);
        lv_obj_set_style_text_color(phone_dial_num_lbl, C_WHITE, 0);
    } else {
        lv_label_set_text(phone_dial_num_lbl, "输入号码");
        lv_obj_set_style_text_color(phone_dial_num_lbl, C_SUB, 0);
    }
}

static void phone_key_cb(lv_event_t * e)
{
    char c = (char)(intptr_t)lv_event_get_user_data(e);
    int len = (int)strlen(phone_dial_num);
    if(len >= (int)sizeof(phone_dial_num) - 1) return;
    phone_dial_num[len] = c;
    phone_dial_num[len + 1] = 0;
    phone_dial_lbl_refresh();
}

static void phone_dial_back_cb(lv_event_t * e)
{
    (void)e;
    int len = (int)strlen(phone_dial_num);
    if(len <= 0) return;
    phone_dial_num[len - 1] = 0;
    phone_dial_lbl_refresh();
}

static void phone_dial_call_cb(lv_event_t * e)
{
    (void)e;
    int len = (int)strlen(phone_dial_num);
    if(len == 0) {
        toast_show("请输入号码");
        return;
    }
    if(len < 3) {
        toast_show("号码太短");
        return;
    }
    phone_do_dial(phone_dial_num);
}

static void build_phone_dial_screen(void)
{
    /* 296x240 布局（参照 WiFi 密码大键键盘）：
     *   y=8..35    返回箭头 + 标题
     *   y=38..68   号码条(x=10..172) + 退格(178..222) + 拨打(228..288)
     *   y=74 起    3 列 × 4 行大键，键宽 88 / 键高 34 / 行距 38，铺满整屏 */
    scr_phone_dial = phone_sub_create("拨号");

    lv_obj_t * fld = lv_obj_create(scr_phone_dial);
    lv_obj_remove_style_all(fld);
    lv_obj_set_pos(fld, 10, 38);
    lv_obj_set_size(fld, 162, 30);
    lv_obj_set_style_radius(fld, 10, 0);
    lv_obj_set_style_bg_color(fld, C_ROW, 0);
    lv_obj_set_style_bg_opa(fld, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(fld, 1, 0);
    lv_obj_set_style_border_color(fld, C_ACCENT, 0);
    lv_obj_set_style_border_opa(fld, 90, 0);
    lv_obj_clear_flag(fld, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    phone_dial_num_lbl = lv_label_create(fld);
    lv_obj_set_style_text_font(phone_dial_num_lbl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(phone_dial_num_lbl, C_SUB, 0);
    lv_obj_set_width(phone_dial_num_lbl, 142);
    lv_label_set_long_mode(phone_dial_num_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(phone_dial_num_lbl, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_align(phone_dial_num_lbl, LV_ALIGN_LEFT_MID, 10, 0);
    lv_label_set_text(phone_dial_num_lbl, "输入号码");

    phone_key_btn(scr_phone_dial, 178, 38, 44, 30, LV_SYMBOL_BACKSPACE,
                  &lv_font_montserrat_20, phone_dial_back_cb, NULL, 0x1C1C1E);

    phone_key_btn(scr_phone_dial, 228, 38, 60, 30, "拨打",
                  &lv_font_watch_20, phone_dial_call_cb, NULL, 0x30D158);

    static const char * keys[4][3] = {
        { "1", "2", "3" },
        { "4", "5", "6" },
        { "7", "8", "9" },
        { "*", "0", "#" },
    };
    static const lv_coord_t kx[3] = { 10, 104, 198 };
    static const lv_coord_t ky[4] = { 74, 112, 150, 188 };
    for(int r = 0; r < 4; r++) {
        for(int c = 0; c < 3; c++) {
            phone_key_btn(scr_phone_dial, kx[c], ky[r], 88, 34, keys[r][c],
                          &lv_font_montserrat_24, phone_key_cb,
                          (void *)(intptr_t)keys[r][c][0], 0x1C1C1E);
        }
    }
}

/* ---- 通话记录 ---- */
static void phone_log_maybe_refresh(void);

static void phone_log_row_cb(lv_event_t * e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    char name[32] = {0}, num[24] = {0}, date[20] = {0};
    u8 dir = 0;
    if(bt_calllog_get(idx, name, sizeof(name), num, sizeof(num), &dir, date, sizeof(date)) == 0)
        phone_do_dial(num);
}

static void phone_log_clear_cb(lv_event_t * e)
{
    (void)e;
    bt_calllog_clear();
    phone_log_ver = 0xFFFFFFFFu;
    phone_log_maybe_refresh();
}

static void phone_log_rebuild(void)
{
    if(phone_log_content == NULL) return;
    lv_obj_clean(phone_log_content);
    phone_log_hint = NULL;
    phone_log_ver = bt_phone_version();

    int n = bt_calllog_count();
    if(n <= 0) {
        phone_log_hint = lv_label_create(phone_log_content);
        lv_obj_set_style_text_font(phone_log_hint, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(phone_log_hint, C_SUB, 0);
        lv_label_set_text(phone_log_hint, "暂无通话记录");
        lv_obj_align(phone_log_hint, LV_ALIGN_TOP_MID, 0, 70);
    }

    int shown = 0;
    for(int i = 0; i < n && shown < 40; i++) {
        char name[32] = {0}, num[24] = {0}, date[20] = {0};
        u8 dir = 0;
        if(bt_calllog_get(i, name, sizeof(name), num, sizeof(num), &dir, date, sizeof(date)) != 0)
            continue;
        if(num[0] == 0) continue;

        lv_obj_t * row = lv_obj_create(phone_log_content);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, PHONE_ROW_W, PHONE_ROW_H);
        lv_obj_set_pos(row, 2, shown * PHONE_ROW_PITCH);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_bg_color(row, C_ROW, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, phone_log_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        press_feedback(row);

        const char * tag = (dir == 1) ? "呼出" : ((dir == 2) ? "未接" : "来电");
        uint32_t tcol = (dir == 1) ? 0x30D158 : ((dir == 2) ? 0xFF453A : 0x8E8E93);
        lv_obj_t * tg = lv_label_create(row);
        lv_obj_set_style_text_font(tg, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(tg, lv_color_hex(tcol), 0);
        lv_label_set_text(tg, tag);
        lv_obj_align(tg, LV_ALIGN_LEFT_MID, 8, 0);

        lv_obj_t * l1 = lv_label_create(row);
        lv_obj_set_style_text_font(l1, &lv_font_music_16, 0);
        lv_obj_set_style_text_color(l1, C_WHITE, 0);
        lv_obj_set_width(l1, 154);
        lv_label_set_long_mode(l1, LV_LABEL_LONG_DOT);
        lv_label_set_text(l1, name[0] ? name : num);
        lv_obj_align(l1, LV_ALIGN_LEFT_MID, 44, -8);

        const char * l2;
        if(name[0]) l2 = num;
        else if(date[0]) l2 = date;
        else l2 = (dir == 2) ? "未接来电" : ((dir == 1) ? "呼出电话" : "来电");
        lv_obj_t * lb2 = lv_label_create(row);
        lv_obj_set_style_text_font(lb2, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(lb2, C_SUB, 0);
        lv_obj_set_width(lb2, 154);
        lv_label_set_long_mode(lb2, LV_LABEL_LONG_DOT);
        lv_label_set_text(lb2, l2);
        lv_obj_align(lb2, LV_ALIGN_LEFT_MID, 44, 10);

        lv_obj_t * ic = lv_label_create(row);
        lv_obj_set_style_text_font(ic, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(ic, lv_color_hex(0x30D158), 0);
        lv_label_set_text(ic, LV_SYMBOL_CALL);
        lv_obj_align(ic, LV_ALIGN_RIGHT_MID, -8, 0);
        shown++;
    }

    int h = (shown > 0) ? (shown * PHONE_ROW_PITCH + 8) : PHONE_LIST_H;
    if(h < PHONE_LIST_H) h = PHONE_LIST_H;
    lv_obj_set_height(phone_log_content, h);
}

static void phone_log_maybe_refresh(void)
{
    if(phone_log_content == NULL) return;
    if(bt_phonebook_is_syncing()) return;   /* 同步中先不反复重建 */
    if(phone_log_ver != bt_phone_version()) phone_log_rebuild();
}

static void build_phone_log_screen(void)
{
    scr_phone_log = phone_sub_create("通话记录");

    lv_obj_t * clr = lv_label_create(scr_phone_log);
    lv_obj_set_style_text_font(clr, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(clr, C_ORANGE, 0);
    lv_label_set_text(clr, "清空");
    lv_obj_align(clr, LV_ALIGN_TOP_RIGHT, -UI_SAFE_LR, 7);
    lv_obj_add_flag(clr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(clr, 12);
    lv_obj_add_event_cb(clr, phone_log_clear_cb, LV_EVENT_CLICKED, NULL);

    phone_log_scroll = lv_obj_create(scr_phone_log);
    lv_obj_remove_style_all(phone_log_scroll);
    lv_obj_set_pos(phone_log_scroll, 20, PHONE_LIST_TOP);
    lv_obj_set_size(phone_log_scroll, PHONE_LIST_W, PHONE_LIST_H);
    lv_obj_set_style_bg_opa(phone_log_scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(phone_log_scroll, 0, 0);
    lv_obj_set_scroll_dir(phone_log_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(phone_log_scroll, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(phone_log_scroll, LV_OBJ_FLAG_SCROLLABLE);

    phone_log_content = lv_obj_create(phone_log_scroll);
    lv_obj_remove_style_all(phone_log_content);
    lv_obj_set_pos(phone_log_content, 0, 0);
    lv_obj_set_size(phone_log_content, PHONE_LIST_W, PHONE_LIST_H);
    lv_obj_clear_flag(phone_log_content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(phone_log_content, LV_OBJ_FLAG_CLICKABLE);

    phone_log_rebuild();
}

/* ---- 电话簿 ---- */
static void phone_book_row_cb(lv_event_t * e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    char name[32] = {0}, num[24] = {0};
    if(bt_phonebook_get(idx, name, sizeof(name), num, sizeof(num)) == 0)
        phone_do_dial(num);
}

static void phone_book_status_refresh(void)
{
    if(phone_book_sync_lbl == NULL) return;
    int syncing = bt_phonebook_is_syncing();
    const char * txt = syncing ? "同步中" : "同步";
    if(strcmp(lv_label_get_text(phone_book_sync_lbl), txt) != 0)
        lv_label_set_text(phone_book_sync_lbl, txt);
    lv_obj_set_style_text_color(phone_book_sync_lbl, syncing ? C_SUB : C_ACCENT, 0);
}

static void phone_book_sync_cb(lv_event_t * e)
{
    (void)e;
    if(bt_phonebook_is_syncing()) return;
    if(get_total_connect_dev() <= 0) {
        toast_show("未连接蓝牙");
        return;
    }
    bt_phonebook_sync_request();
    phone_book_ver = 0xFFFFFFFFu;
    phone_book_status_refresh();
}

static void phone_book_rebuild(void)
{
    if(phone_book_content == NULL) return;
    lv_obj_clean(phone_book_content);
    phone_book_hint = NULL;
    phone_book_ver = bt_phone_version();

    int n = bt_phonebook_count();
    if(n <= 0) {
        phone_book_hint = lv_label_create(phone_book_content);
        lv_obj_set_style_text_font(phone_book_hint, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(phone_book_hint, C_SUB, 0);
        lv_obj_set_width(phone_book_hint, PHONE_ROW_W - 16);
        lv_obj_set_style_text_align(phone_book_hint, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(phone_book_hint, LV_LABEL_LONG_WRAP);
        lv_label_set_text(phone_book_hint,
                          bt_phonebook_is_syncing() ? "正在同步电话簿..." : "暂无联系人\n点右上角同步");
        lv_obj_align(phone_book_hint, LV_ALIGN_TOP_MID, 0, 58);
    }

    int shown = 0;
    for(int i = 0; i < n && shown < 60; i++) {
        char name[32] = {0}, num[24] = {0};
        if(bt_phonebook_get(i, name, sizeof(name), num, sizeof(num)) != 0) continue;
        if(num[0] == 0) continue;

        lv_obj_t * row = lv_obj_create(phone_book_content);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, PHONE_ROW_W, PHONE_ROW_H);
        lv_obj_set_pos(row, 2, shown * PHONE_ROW_PITCH);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_bg_color(row, C_ROW, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, phone_book_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        press_feedback(row);

        lv_obj_t * l1 = lv_label_create(row);
        lv_obj_set_style_text_font(l1, &lv_font_music_16, 0);
        lv_obj_set_style_text_color(l1, C_WHITE, 0);
        lv_obj_set_width(l1, 190);
        lv_label_set_long_mode(l1, LV_LABEL_LONG_DOT);
        lv_label_set_text(l1, name[0] ? name : num);
        lv_obj_align(l1, LV_ALIGN_LEFT_MID, 10, -8);

        lv_obj_t * l2 = lv_label_create(row);
        lv_obj_set_style_text_font(l2, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(l2, C_SUB, 0);
        lv_obj_set_width(l2, 190);
        lv_label_set_long_mode(l2, LV_LABEL_LONG_DOT);
        lv_label_set_text(l2, name[0] ? num : "");
        lv_obj_align(l2, LV_ALIGN_LEFT_MID, 10, 10);

        lv_obj_t * ic = lv_label_create(row);
        lv_obj_set_style_text_font(ic, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(ic, lv_color_hex(0x30D158), 0);
        lv_label_set_text(ic, LV_SYMBOL_CALL);
        lv_obj_align(ic, LV_ALIGN_RIGHT_MID, -8, 0);
        shown++;
    }

    int h = (shown > 0) ? (shown * PHONE_ROW_PITCH + 8) : PHONE_LIST_H;
    if(h < PHONE_LIST_H) h = PHONE_LIST_H;
    lv_obj_set_height(phone_book_content, h);
}

static void phone_book_maybe_refresh(void)
{
    phone_book_status_refresh();
    if(phone_book_content == NULL) return;
    int syncing = bt_phonebook_is_syncing();
    if(syncing) {
        phone_book_was_syncing = 1;
        /* 同步中仅更新空态提示 */
        if(phone_book_hint && bt_phonebook_count() == 0 &&
           strcmp(lv_label_get_text(phone_book_hint), "正在同步电话簿...") != 0) {
            lv_label_set_text(phone_book_hint, "正在同步电话簿...");
        }
        return;
    }
    if(phone_book_was_syncing || phone_book_ver != bt_phone_version()) {
        phone_book_was_syncing = 0;
        phone_book_rebuild();
    }
}

static void build_phone_book_screen(void)
{
    scr_phone_book = phone_sub_create("电话簿");

    phone_book_sync_lbl = lv_label_create(scr_phone_book);
    lv_obj_set_style_text_font(phone_book_sync_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(phone_book_sync_lbl, C_ACCENT, 0);
    lv_label_set_text(phone_book_sync_lbl, "同步");
    lv_obj_align(phone_book_sync_lbl, LV_ALIGN_TOP_RIGHT, -UI_SAFE_LR, 7);
    lv_obj_add_flag(phone_book_sync_lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(phone_book_sync_lbl, 12);
    lv_obj_add_event_cb(phone_book_sync_lbl, phone_book_sync_cb, LV_EVENT_CLICKED, NULL);

    phone_book_scroll = lv_obj_create(scr_phone_book);
    lv_obj_remove_style_all(phone_book_scroll);
    lv_obj_set_pos(phone_book_scroll, 20, PHONE_LIST_TOP);
    lv_obj_set_size(phone_book_scroll, PHONE_LIST_W, PHONE_LIST_H);
    lv_obj_set_style_bg_opa(phone_book_scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(phone_book_scroll, 0, 0);
    lv_obj_set_scroll_dir(phone_book_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(phone_book_scroll, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(phone_book_scroll, LV_OBJ_FLAG_SCROLLABLE);

    phone_book_content = lv_obj_create(phone_book_scroll);
    lv_obj_remove_style_all(phone_book_content);
    lv_obj_set_pos(phone_book_content, 0, 0);
    lv_obj_set_size(phone_book_content, PHONE_LIST_W, PHONE_LIST_H);
    lv_obj_clear_flag(phone_book_content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(phone_book_content, LV_OBJ_FLAG_CLICKABLE);

    phone_book_rebuild();
}

static void phone_screens_refresh(lv_obj_t * scr)
{
    phone_refresh();
    if(scr == scr_phone_dial) {
        phone_dial_lbl_refresh();
    } else if(scr == scr_phone_log) {
        phone_log_ver = 0xFFFFFFFFu;
        phone_log_maybe_refresh();
    } else if(scr == scr_phone_book) {
        phone_book_ver = 0xFFFFFFFFu;
        phone_book_was_syncing = 1;
        phone_book_maybe_refresh();
    }
}

static void phone_poll_cb(lv_timer_t * t)
{
    lv_obj_t * act = lv_scr_act();
    if(act != scr_phone && act != scr_phone_dial && act != scr_phone_log &&
       act != scr_phone_book && act != scr_call) {
        phone_poll_tmr = NULL;
        lv_timer_del(t);
        return;
    }
    if(act == scr_phone) {
        phone_refresh();
    } else if(act == scr_phone_log) {
        phone_log_maybe_refresh();
    } else if(act == scr_phone_book) {
        phone_book_maybe_refresh();
    }
}

static void phone_open(void)
{
    if(scr_phone == NULL) return;
    phone_refresh();
    phone_log_ver = 0xFFFFFFFFu;
    phone_book_ver = 0xFFFFFFFFu;
    if(phone_poll_tmr == NULL)
        phone_poll_tmr = lv_timer_create(phone_poll_cb, 500, NULL);
    if(get_total_connect_dev() > 0 && bt_phonebook_count() == 0 && !bt_phonebook_is_syncing()) {
        bt_phonebook_sync_request();
    }
    lv_scr_load_anim(scr_phone, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void phone_nav_dial_cb(lv_event_t * e)
{
    (void)e;
    phone_dial_lbl_refresh();
    if(scr_phone_dial) lv_scr_load_anim(scr_phone_dial, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void phone_nav_log_cb(lv_event_t * e)
{
    (void)e;
    phone_log_ver = 0xFFFFFFFFu;
    phone_log_maybe_refresh();
    if(scr_phone_log) lv_scr_load_anim(scr_phone_log, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void phone_nav_book_cb(lv_event_t * e)
{
    (void)e;
    phone_book_ver = 0xFFFFFFFFu;
    phone_book_maybe_refresh();
    if(scr_phone_book) lv_scr_load_anim(scr_phone_book, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void build_phone_screen(void)
{
    scr_phone = simple_screen_create("电话");
    make_glow(scr_phone, 82, 38, 132, 0x30D158, 0x0F4F22, 40);

    phone_status_lbl = lv_label_create(scr_phone);
    lv_obj_set_style_text_font(phone_status_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(phone_status_lbl, C_SUB, 0);
    lv_label_set_text(phone_status_lbl, "未连接蓝牙");
    lv_obj_align(phone_status_lbl, LV_ALIGN_TOP_MID, 0, 44);

    simple_pill_btn(scr_phone, "拨号键盘", 68, 76, 160, 34, phone_nav_dial_cb, NULL);
    simple_pill_btn(scr_phone, "通话记录", 68, 118, 160, 34, phone_nav_log_cb, NULL);
    simple_pill_btn(scr_phone, "电话簿", 68, 160, 160, 34, phone_nav_book_cb, NULL);

    lv_obj_t * hint = lv_label_create(scr_phone);
    lv_obj_set_style_text_font(hint, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint, C_SUB, 0);
    lv_label_set_text(hint, "连接蓝牙可通话");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -12);

    build_phone_dial_screen();
    build_phone_log_screen();
    build_phone_book_screen();

    phone_refresh();
}

/* ---------------- 10.4 来电 / HFP 通话全屏页 ---------------- */
static void call_answer_cb(lv_event_t * e)
{
    (void)e;
    if(get_call_status() == BT_CALL_INCOMING) {
        user_send_cmd_prepare(USER_CTRL_HFP_CALL_ANSWER, 0, NULL);
    }
}

static void call_hangup_cb(lv_event_t * e)
{
    (void)e;
    if(get_call_status() != BT_CALL_HANGUP) {
        user_send_cmd_prepare(USER_CTRL_HFP_CALL_HANGUP, 0, NULL);
    }
}

static void call_ui_refresh(void)
{
    if(scr_call == NULL) return;

    u8 st = (get_total_connect_dev() > 0) ? get_call_status() : BT_CALL_HANGUP;
    if(st == BT_CALL_HANGUP) return;

    const bool incoming = (st == BT_CALL_INCOMING);
    const char *state = "来电";
    if(st == BT_CALL_OUTGOING) state = "正在连接";
    else if(st == BT_CALL_ACTIVE || st == BT_CALL_ALERT) state = "通话中";
    if(call_state_lbl) label_set_text_if_changed(call_state_lbl, state);

    const char *num = bt_music_get_income_phone_num();
    if(num == NULL || num[0] == '\0') num = "未知号码";
    if(call_num_lbl) {
        char disp[64];
        char cname[32] = {0};
        if(num[0] != '\0' &&
           bt_phonebook_lookup_name(num, cname, sizeof(cname)) == 0 && cname[0]) {
            snprintf(disp, sizeof(disp), "%s", cname);
        } else {
            snprintf(disp, sizeof(disp), "%s", num);
        }
        label_set_text_if_changed(call_num_lbl, disp);
    }

    if(call_answer_btn) {
        if(incoming) lv_obj_clear_flag(call_answer_btn, LV_OBJ_FLAG_HIDDEN);
        else         lv_obj_add_flag(call_answer_btn, LV_OBJ_FLAG_HIDDEN);
    }
    if(call_reject_lbl) label_set_text_if_changed(call_reject_lbl, incoming ? "拒绝" : "断开");
    if(call_reject_btn) {
        if(incoming) lv_obj_align(call_reject_btn, LV_ALIGN_BOTTOM_LEFT, 36, -18);
        else         lv_obj_align(call_reject_btn, LV_ALIGN_BOTTOM_MID, 0, -18);
    }
}

static void call_screen_show(void)
{
    if(scr_call == NULL) return;
    call_ui_refresh();
    if(lv_scr_act() != scr_call) {
        /* 来电要立刻显示并配合息屏首帧亮屏，直接切屏不做转场动画 */
        lv_scr_load(scr_call);
    }
}

static void call_screen_hide(uint8_t animated)
{
    if(lv_scr_act() != scr_call) {
        call_prev_scr = NULL;
        return;
    }
    lv_obj_t * dst = scr_clock;
    if(call_prev_scr && lv_obj_is_valid(call_prev_scr)) dst = call_prev_scr;
    call_prev_scr = NULL;
    if(dst == scr_phone || dst == scr_phone_dial || dst == scr_phone_log || dst == scr_phone_book)
        phone_screens_refresh(dst);
    if(animated) lv_scr_load_anim(dst, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
    else         lv_scr_load(dst);
}

static void build_call_screen(void)
{
    scr_call = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_call);
    lv_obj_set_style_bg_color(scr_call, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_call, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_call, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_call, LV_OBJ_FLAG_CLICKABLE);

    make_glow(scr_call, 148 - 70, 82 - 70, 140, 0x30D158, 0x0F4F22, 20);
    speaker_statusbar(scr_call);

    call_title_lbl = lv_label_create(scr_call);
    lv_obj_set_style_text_font(call_title_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(call_title_lbl, C_SUB, 0);
    lv_label_set_text(call_title_lbl, "蓝牙通话");
    lv_obj_align(call_title_lbl, LV_ALIGN_TOP_MID, 0, 8);

    call_state_lbl = lv_label_create(scr_call);
    lv_obj_set_style_text_font(call_state_lbl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(call_state_lbl, C_WHITE, 0);
    lv_label_set_text(call_state_lbl, "来电");
    lv_obj_align(call_state_lbl, LV_ALIGN_TOP_MID, 0, 48);

    call_num_lbl = lv_label_create(scr_call);
    /* 中文字体（含 ASCII 数字），避免“未知号码”用 montserrat 字库显示成乱码方框 */
    lv_obj_set_style_text_font(call_num_lbl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(call_num_lbl, C_SUB, 0);
    lv_obj_set_width(call_num_lbl, UI_W - 60);
    lv_label_set_long_mode(call_num_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(call_num_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(call_num_lbl, "未知号码");
    lv_obj_align(call_num_lbl, LV_ALIGN_TOP_MID, 0, 92);

    call_reject_btn = simple_pill_btn(scr_call, "拒绝", 0, 0, 100, 32,
                                      call_hangup_cb, &call_reject_lbl);
    lv_obj_set_style_bg_color(call_reject_btn, lv_color_hex(0xFF453A), 0);
    lv_obj_set_style_border_width(call_reject_btn, 0, 0);
    lv_obj_align(call_reject_btn, LV_ALIGN_BOTTOM_LEFT, 36, -18);

    call_answer_btn = simple_pill_btn(scr_call, "接听", 0, 0, 100, 32,
                                      call_answer_cb, &call_answer_lbl);
    lv_obj_set_style_bg_color(call_answer_btn, lv_color_hex(0x30D158), 0);
    lv_obj_set_style_border_width(call_answer_btn, 0, 0);
    lv_obj_align(call_answer_btn, LV_ALIGN_BOTTOM_RIGHT, -36, -18);
}

static void call_poll_cb(lv_timer_t * t)
{
    (void)t;
    /* 用户已关机（USB 供电）时按无通话处理：不亮屏、不响铃 */
    u8 st = (get_total_connect_dev() > 0 && !power_key_is_user_off())
                ? get_call_status() : BT_CALL_HANGUP;

    if(st == call_last_status) {
        if(st != BT_CALL_HANGUP && lv_scr_act() == scr_call) {
            call_ui_refresh();
        }
        return;
    }

    u8 old = call_last_status;
    call_last_status = st;
    printf("[CALL] status %u -> %u\n", (unsigned)old, (unsigned)st);

    if(st == BT_CALL_HANGUP) {
        call_ringtone_stop();
        if(audio_focus_has(AUDIO_FOCUS_CALL)) {
            audio_focus_release(AUDIO_FOCUS_CALL);
        }
        int pending = alarm_pending_after_call;
        alarm_pending_after_call = -1;
        if(pending >= 0) {
            /* 通话结束，补响通话期间被推迟的闹钟 */
            call_screen_hide(0);
            alarm_ring_idx = (uint8_t)pending;
            alarm_t *a = &alarms[alarm_ring_idx];
            if(a->rep == ALARM_REP_NONE) {
                a->on = false;
                alarm_save_cfg();
                alarm_list_refresh();
            }
            alarm_last_fire_tick = lv_tick_get();
            alarm_ring_open();
        } else {
            call_screen_hide(1);
        }
        return;
    }

    /* 进入来电/拨号/通话态：记录返回页，点亮屏幕，获取 CALL 焦点 */
    if(old == BT_CALL_HANGUP) {
        if(lv_scr_act() == scr_alarm_ring) {
            call_prev_scr = alarm_ring_prev;
            if(call_prev_scr == scr_boot) call_prev_scr = NULL;
        } else if(lv_scr_act() != scr_call) {
            call_prev_scr = lv_scr_act();
            if(call_prev_scr == scr_boot) call_prev_scr = NULL;
        }
    }
    watch_ui_screen_wake();

    if(st == BT_CALL_INCOMING) {
        audio_focus_request(AUDIO_FOCUS_CALL);
        if(audio_focus_top() == AUDIO_FOCUS_CALL) {
            call_ringtone_start();
        }
        call_screen_show();
    } else {
        call_ringtone_stop();
        audio_focus_request(AUDIO_FOCUS_CALL);
        call_screen_show();
    }
}

/**********************
 *   11. 闹钟：列表 / 编辑 / 铃声 / 响铃
 **********************/
#define ALARM_WHEEL_PITCH 36

/* 开关统一样式：把 default 主题的外观全部覆盖掉，避免 grow 过渡与默认配色 */
static lv_obj_t * alarm_make_switch(lv_obj_t * parent)
{
    lv_obj_t * sw = lv_switch_create(parent);
    lv_obj_set_size(sw, 42, 24);
    lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, C_HL, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(sw, C_HL, LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(sw, LV_GRAD_DIR_NONE, LV_PART_MAIN);
    lv_obj_set_style_border_width(sw, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(sw, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, lv_color_hex(0x30D158), LV_PART_MAIN | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_CHECKED);
    lv_obj_set_style_pad_all(sw, 3, LV_PART_MAIN);

    lv_obj_set_style_bg_color(sw, C_WHITE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_color(sw, C_WHITE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(sw, LV_GRAD_DIR_NONE, LV_PART_INDICATOR);
    lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_border_width(sw, 0, LV_PART_INDICATOR);
    lv_obj_set_style_shadow_width(sw, 0, LV_PART_INDICATOR);
    return sw;
}

/* ---------------- 11.1 闹钟列表 ---------------- */
static void alarm_list_refresh(void)
{
    bool any = false;

    for(uint8_t i = 0; i < ALARM_CNT; i++) {
        if(alarm_row[i] == NULL) continue;
        if(alarms[i].used) {
            lv_obj_clear_flag(alarm_row[i], LV_OBJ_FLAG_HIDDEN);
            if(alarm_row_time[i])
                lv_label_set_text_fmt(alarm_row_time[i], "%02d:%02d", alarms[i].hh, alarms[i].mm);
            if(alarm_row_sub[i])
                lv_label_set_text_fmt(alarm_row_sub[i], "%s · %s",
                                      alarm_rep_names[alarms[i].rep], ring_names[alarms[i].ring]);
            if(alarm_row_sw[i]) {
                if(alarms[i].on) lv_obj_add_state(alarm_row_sw[i], LV_STATE_CHECKED);
                else             lv_obj_clear_state(alarm_row_sw[i], LV_STATE_CHECKED);
            }
            if(alarms[i].on) any = true;
        }
        else {
            lv_obj_add_flag(alarm_row[i], LV_OBJ_FLAG_HIDDEN);
        }
    }

    ui_st.alarm_on = any;
    settings_value_refresh();
    speaker_statusbar_refresh();
}

static void alarm_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    lv_obj_t * dst = alarm_from_settings ? scr_settings : scr_apps;
    gesture_wait_release(e);
    lv_scr_load_anim(dst, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void alarm_row_cb(lv_event_t * e)
{
    alarm_edit_open((uint8_t)(uintptr_t)lv_event_get_user_data(e));
}

static void alarm_row_sw_cb(lv_event_t * e)
{
    const uint8_t i = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(i >= ALARM_CNT) return;
    alarms[i].on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    alarm_save_cfg();

    /* 必须整体刷新：ui_st.alarm_on / 设置页计数 / 表盘小闹钟图标
     * 都依赖「是否还有开启的闹钟」，只改这一行会留下旧状态。 */
    alarm_list_refresh();
    speaker_statusbar_refresh();
    toast_show(alarms[i].on ? "闹钟已开启" : "闹钟已关闭");
}

static void alarm_add_cb(lv_event_t * e)
{
    (void)e;
    alarm_edit_open(ALARM_CNT);
}

static void build_alarm_list_screen(void)
{
    scr_alarm = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_alarm);
    lv_obj_set_style_bg_color(scr_alarm, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_alarm, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_alarm, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_alarm, alarm_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr_alarm);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, alarm_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_alarm);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "闹钟");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    speaker_statusbar(scr_alarm);

    for(uint8_t i = 0; i < ALARM_CNT; i++) {
        lv_obj_t * row = lv_obj_create(scr_alarm);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 246, 40);
        lv_obj_set_pos(row, 25, 38 + i * 43);
        lv_obj_set_style_radius(row, 12, 0);
        lv_obj_set_style_bg_color(row, C_ROW, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, alarm_row_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        alarm_row[i] = row;

        alarm_row_time[i] = lv_label_create(row);
        lv_obj_set_style_text_font(alarm_row_time[i], &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(alarm_row_time[i], C_WHITE, 0);
        lv_label_set_text(alarm_row_time[i], "--:--");
        lv_obj_align(alarm_row_time[i], LV_ALIGN_LEFT_MID, 12, -6);

        alarm_row_sub[i] = lv_label_create(row);
        lv_obj_set_style_text_font(alarm_row_sub[i], &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(alarm_row_sub[i], C_SUB, 0);
        lv_label_set_text(alarm_row_sub[i], "--");
        lv_obj_align(alarm_row_sub[i], LV_ALIGN_LEFT_MID, 12, 11);

        alarm_row_sw[i] = alarm_make_switch(row);
        lv_obj_align(alarm_row_sw[i], LV_ALIGN_RIGHT_MID, -9, 0);
        lv_obj_add_event_cb(alarm_row_sw[i], alarm_row_sw_cb, LV_EVENT_VALUE_CHANGED,
                            (void *)(uintptr_t)i);
    }

    /* 新增闹钟 */
    alarm_add_row = lv_obj_create(scr_alarm);
    lv_obj_remove_style_all(alarm_add_row);
    lv_obj_set_size(alarm_add_row, 246, 26);
    lv_obj_set_pos(alarm_add_row, 25, 210);
    lv_obj_set_style_radius(alarm_add_row, 12, 0);
    lv_obj_set_style_bg_color(alarm_add_row, C_ROW, 0);
    lv_obj_set_style_bg_opa(alarm_add_row, LV_OPA_COVER, 0);
    lv_obj_clear_flag(alarm_add_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(alarm_add_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(alarm_add_row, alarm_add_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(alarm_add_row);

    lv_obj_t * plus = lv_label_create(alarm_add_row);
    lv_obj_set_style_text_font(plus, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(plus, C_ACCENT, 0);
    lv_label_set_text(plus, LV_SYMBOL_PLUS);
    lv_obj_align(plus, LV_ALIGN_LEFT_MID, 96, 0);

    lv_obj_t * add_tx = lv_label_create(alarm_add_row);
    lv_obj_set_style_text_font(add_tx, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(add_tx, C_ACCENT, 0);
    lv_label_set_text(add_tx, "新增闹钟");
    lv_obj_align(add_tx, LV_ALIGN_LEFT_MID, 112, 0);

    alarm_list_refresh();
}

static void alarm_open(void)
{
    if(scr_alarm == NULL) return;
    alarm_list_refresh();
    lv_scr_load_anim(scr_alarm, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

/* ---------------- 11.2 闹钟编辑 ---------------- */
static void alarm_day_style(void)
{
    for(uint8_t i = 0; i < 7; i++) {
        if(alarm_day_chip[i] == NULL) continue;
        const bool on = (ed_days >> i) & 1;
        lv_obj_set_style_bg_color(alarm_day_chip[i], on ? C_ACCENT : C_ROW, 0);
        lv_obj_set_style_bg_opa(alarm_day_chip[i], LV_OPA_COVER, 0);
        lv_obj_t * lb = lv_obj_get_child(alarm_day_chip[i], 0);
        if(lb) lv_obj_set_style_text_color(lb, on ? C_WHITE : C_SUB, 0);
    }
}

static void alarm_edit_sync(void)
{
    if(alarm_rep_val)  lv_label_set_text(alarm_rep_val, alarm_rep_names[ed_rep]);
    if(alarm_ring_val) lv_label_set_text(alarm_ring_val, ring_names[ed_ring]);
    if(alarm_edit_sw) {
        if(ed_on) lv_obj_add_state(alarm_edit_sw, LV_STATE_CHECKED);
        else      lv_obj_clear_state(alarm_edit_sw, LV_STATE_CHECKED);
    }
    if(alarm_day_row) {
        if(ed_rep == ALARM_REP_CUSTOM) lv_obj_clear_flag(alarm_day_row, LV_OBJ_FLAG_HIDDEN);
        else                          lv_obj_add_flag(alarm_day_row, LV_OBJ_FLAG_HIDDEN);
    }
    alarm_day_style();
}

static void alarm_edit_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    lv_scr_load_anim(scr_alarm, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void alarm_edit_sw_cb(lv_event_t * e)
{
    ed_on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
}

static void alarm_rep_cb(lv_event_t * e)
{
    (void)e;
    ed_rep = (uint8_t)((ed_rep + 1) % 4);
    if(ed_rep == ALARM_REP_CUSTOM && ed_days == 0) ed_days = 0x1F;
    alarm_edit_sync();
}

static void alarm_ring_row_cb(lv_event_t * e)
{
    (void)e;
    ring_open();
}

static void alarm_day_cb(lv_event_t * e)
{
    const uint8_t i = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(i >= 7) return;
    ed_days ^= (uint8_t)(1u << i);
    alarm_day_style();
}

static void alarm_save_cb(lv_event_t * e)
{
    (void)e;
    uint8_t hh = (uint8_t)((wheel_hh.pos + ALARM_WHEEL_PITCH / 2) / ALARM_WHEEL_PITCH);
    uint8_t mm = (uint8_t)((wheel_mm.pos + ALARM_WHEEL_PITCH / 2) / ALARM_WHEEL_PITCH);
    if(hh > 23) hh = 23;
    if(mm > 59) mm = 59;

    uint8_t slot = alarm_edit_idx;
    if(slot >= ALARM_CNT) {
        slot = ALARM_CNT;
        for(uint8_t i = 0; i < ALARM_CNT; i++) {
            if(!alarms[i].used) { slot = i; break; }
        }
        if(slot >= ALARM_CNT) { toast_show("闹钟已满"); return; }
    }

    alarms[slot].hh   = hh;
    alarms[slot].mm   = mm;
    alarms[slot].rep  = ed_rep;
    alarms[slot].ring = ed_ring;
    alarms[slot].days = ed_days;
    alarms[slot].used = true;
    alarms[slot].on   = ed_on;
    alarm_save_cfg();

    alarm_list_refresh();
    toast_show("闹钟已保存");
    lv_scr_load_anim(scr_alarm, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 滚轮：一列数字，中间项高亮 */
static void alarm_wheel_fill(lv_obj_t * cont, uint8_t cnt)
{
    for(uint8_t i = 0; i < cnt; i++) {
        lv_obj_t * it = lv_obj_create(cont);
        lv_obj_remove_style_all(it);
        lv_obj_set_size(it, 88, 34);
        lv_obj_set_style_radius(it, 12, 0);
        lv_obj_set_style_bg_color(it, C_BG, 0);
        lv_obj_set_style_bg_opa(it, LV_OPA_COVER, 0);
        lv_obj_clear_flag(it, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(it, LV_OBJ_FLAG_CLICKABLE);
        /* 缩放绕自身中心，避免小字被挤到左/上边 */
        lv_obj_set_style_transform_pivot_x(it, 44, 0);
        lv_obj_set_style_transform_pivot_y(it, 17, 0);

        lv_obj_t * lb = lv_label_create(it);
        lv_obj_set_style_text_font(lb, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(lb, C_WHITE, 0);
        lv_label_set_text_fmt(lb, "%02d", i);
        lv_obj_center(lb);
    }
}

static lv_obj_t * alarm_make_row(lv_obj_t * parent, lv_coord_t y, const char * name,
                                 void (*cb)(lv_event_t *))
{
    lv_obj_t * row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, 246, 30);
    lv_obj_set_pos(row, 25, y);
    lv_obj_set_style_radius(row, 12, 0);
    lv_obj_set_style_bg_color(row, C_ROW, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    if(cb) {
        lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, NULL);
        press_feedback(row);
    }

    lv_obj_t * nm = lv_label_create(row);
    lv_obj_set_style_text_font(nm, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(nm, C_SUB, 0);
    lv_label_set_text(nm, name);
    lv_obj_align(nm, LV_ALIGN_LEFT_MID, 14, 0);
    return row;
}

static void build_alarm_edit_screen(void)
{
    scr_alarm_edit = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_alarm_edit);
    lv_obj_set_style_bg_color(scr_alarm_edit, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_alarm_edit, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_alarm_edit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_alarm_edit, alarm_edit_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr_alarm_edit);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, alarm_edit_back_cb, LV_EVENT_CLICKED, NULL);

    alarm_edit_title = lv_label_create(scr_alarm_edit);
    lv_obj_set_style_text_font(alarm_edit_title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(alarm_edit_title, C_WHITE, 0);
    lv_label_set_text(alarm_edit_title, "编辑闹钟");
    lv_obj_align(alarm_edit_title, LV_ALIGN_TOP_MID, 0, 6);

    alarm_edit_sw = alarm_make_switch(scr_alarm_edit);
    lv_obj_align(alarm_edit_sw, LV_ALIGN_TOP_RIGHT, -30, 16);
    lv_obj_add_event_cb(alarm_edit_sw, alarm_edit_sw_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* 时 / 分 两组滚轮 */
    lv_obj_t * hcont = lv_obj_create(scr_alarm_edit);
    lv_obj_remove_style_all(hcont);
    lv_obj_set_size(hcont, 88, 84);
    lv_obj_set_pos(hcont, 44, 32);
    lv_obj_set_style_bg_opa(hcont, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(hcont, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hcont, LV_OBJ_FLAG_CLICKABLE);
    alarm_wheel_fill(hcont, 24);
    wheel_init(&wheel_hh, hcont, ALARM_WHEEL_PITCH, 34, 24, 290, 125, 85, 0x3A3A3C);
    wheel_hh.win = 1;
    wheel_update(&wheel_hh);

    lv_obj_t * mcont = lv_obj_create(scr_alarm_edit);
    lv_obj_remove_style_all(mcont);
    lv_obj_set_size(mcont, 88, 84);
    lv_obj_set_pos(mcont, 164, 32);
    lv_obj_set_style_bg_opa(mcont, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(mcont, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(mcont, LV_OBJ_FLAG_CLICKABLE);
    alarm_wheel_fill(mcont, 60);
    wheel_init(&wheel_mm, mcont, ALARM_WHEEL_PITCH, 34, 60, 290, 125, 85, 0x3A3A3C);
    wheel_mm.win = 1;
    wheel_update(&wheel_mm);

    lv_obj_t * colon = lv_label_create(scr_alarm_edit);
    lv_obj_set_style_text_font(colon, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(colon, C_SUB, 0);
    lv_label_set_text(colon, ":");
    lv_obj_align(colon, LV_ALIGN_TOP_MID, 0, 62);

    /* 重复 / 铃声 */
    lv_obj_t * rep = alarm_make_row(scr_alarm_edit, 120, "重复", alarm_rep_cb);
    alarm_rep_val = lv_label_create(rep);
    lv_obj_set_style_text_font(alarm_rep_val, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(alarm_rep_val, C_WHITE, 0);
    lv_label_set_text(alarm_rep_val, "不重复");
    lv_obj_align(alarm_rep_val, LV_ALIGN_RIGHT_MID, -14, 0);

    lv_obj_t * rr = alarm_make_row(scr_alarm_edit, 154, "铃声", alarm_ring_row_cb);
    alarm_ring_val = lv_label_create(rr);
    lv_obj_set_style_text_font(alarm_ring_val, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(alarm_ring_val, C_WHITE, 0);
    lv_label_set_text(alarm_ring_val, "经典");
    lv_obj_align(alarm_ring_val, LV_ALIGN_RIGHT_MID, -14, 0);

    /* 自定义星期：只在「重复 = 自定义」时出现 */
    alarm_day_row = lv_obj_create(scr_alarm_edit);
    lv_obj_remove_style_all(alarm_day_row);
    lv_obj_set_size(alarm_day_row, 246, 22);
    lv_obj_set_pos(alarm_day_row, 25, 186);
    lv_obj_set_style_bg_opa(alarm_day_row, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(alarm_day_row, LV_OBJ_FLAG_SCROLLABLE);

    for(uint8_t i = 0; i < 7; i++) {
        lv_obj_t * chip = lv_obj_create(alarm_day_row);
        lv_obj_remove_style_all(chip);
        lv_obj_set_size(chip, 32, 22);
        lv_obj_set_pos(chip, i * 35, 0);
        lv_obj_set_style_radius(chip, 11, 0);
        lv_obj_set_style_bg_color(chip, C_ROW, 0);
        lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
        lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(chip, alarm_day_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        alarm_day_chip[i] = chip;

        lv_obj_t * lb = lv_label_create(chip);
        lv_obj_set_style_text_font(lb, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(lb, C_SUB, 0);
        lv_label_set_text(lb, week_cn[i]);
        lv_obj_center(lb);
    }

    /* 存储 */
    lv_obj_t * save = lv_obj_create(scr_alarm_edit);
    lv_obj_remove_style_all(save);
    lv_obj_set_size(save, 96, 28);
    lv_obj_align(save, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(save, 14, 0);
    lv_obj_set_style_bg_color(save, C_ACCENT, 0);
    lv_obj_set_style_bg_opa(save, LV_OPA_COVER, 0);
    lv_obj_clear_flag(save, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(save, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(save, alarm_save_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(save);

    lv_obj_t * sv = lv_label_create(save);
    lv_obj_set_style_text_font(sv, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(sv, C_WHITE, 0);
    lv_label_set_text(sv, "存储");
    lv_obj_center(sv);
}

static void alarm_edit_open(uint8_t idx)
{
    if(scr_alarm_edit == NULL) return;

    alarm_edit_idx = idx;
    if(idx < ALARM_CNT) {
        ed_hh   = alarms[idx].hh;
        ed_mm   = alarms[idx].mm;
        ed_rep  = alarms[idx].rep;
        ed_ring = alarms[idx].ring;
        ed_days = alarms[idx].days;
        ed_on   = alarms[idx].on;
    }
    else {
        ed_hh   = 7;
        ed_mm   = 0;
        ed_rep  = ALARM_REP_NONE;
        ed_ring = 0;
        ed_days = 0x1F;
        ed_on   = true;
    }

    if(alarm_edit_title)
        lv_label_set_text(alarm_edit_title, idx < ALARM_CNT ? "编辑闹钟" : "新增闹钟");

    wheel_hh.pos = (int32_t)ed_hh * ALARM_WHEEL_PITCH;
    wheel_update(&wheel_hh);
    wheel_mm.pos = (int32_t)ed_mm * ALARM_WHEEL_PITCH;
    wheel_update(&wheel_mm);

    alarm_edit_sync();
    lv_scr_load_anim(scr_alarm_edit, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

/* ---------------- 11.3 闹钟铃声 ---------------- */
static void ring_check_style(void)
{
    for(uint8_t i = 0; i < 4; i++) {
        if(ring_check[i] == NULL) continue;
        if(i == ed_ring) lv_obj_clear_flag(ring_check[i], LV_OBJ_FLAG_HIDDEN);
        else             lv_obj_add_flag(ring_check[i], LV_OBJ_FLAG_HIDDEN);
    }
}

static void ring_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    alarm_edit_sync();
    gesture_wait_release(e);
    lv_scr_load_anim(scr_alarm_edit, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void ring_row_cb(lv_event_t * e)
{
    ed_ring = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(ed_ring > 3) ed_ring = 3;
    ring_check_style();
    toast_show(ring_names[ed_ring]);
}

static void build_ring_screen(void)
{
    scr_ring = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_ring);
    lv_obj_set_style_bg_color(scr_ring, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_ring, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_ring, ring_back_cb, LV_EVENT_GESTURE, NULL);

    lv_obj_t * back = lv_label_create(scr_ring);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, ring_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_ring);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "闹钟铃声");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    speaker_statusbar(scr_ring);

    for(uint8_t i = 0; i < 4; i++) {
        lv_obj_t * row = lv_obj_create(scr_ring);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 246, 38);
        lv_obj_set_pos(row, 25, 52 + i * 44);
        lv_obj_set_style_radius(row, 12, 0);
        lv_obj_set_style_bg_color(row, C_ROW, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, ring_row_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        press_feedback(row);

        lv_obj_t * nm = lv_label_create(row);
        lv_obj_set_style_text_font(nm, &lv_font_watch_20, 0);
        lv_obj_set_style_text_color(nm, C_WHITE, 0);
        lv_label_set_text(nm, ring_names[i]);
        lv_obj_align(nm, LV_ALIGN_LEFT_MID, 14, 0);

        ring_check[i] = lv_label_create(row);
        lv_obj_set_style_text_font(ring_check[i], &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(ring_check[i], C_ACCENT, 0);
        lv_label_set_text(ring_check[i], LV_SYMBOL_OK);
        lv_obj_align(ring_check[i], LV_ALIGN_RIGHT_MID, -14, 0);
        lv_obj_add_flag(ring_check[i], LV_OBJ_FLAG_HIDDEN);
    }

    ring_check_style();
}

static void ring_open(void)
{
    if(scr_ring == NULL) return;
    ring_check_style();
    lv_scr_load_anim(scr_ring, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

/* ---------------- 11.4 到点响铃 ---------------- */
static void alarm_ring_leave(void)
{
    alarm_sound_stop();
    alarm_ringing = 0;
    audio_focus_release(AUDIO_FOCUS_ALARM);
    if(alarm_snooze_tmr) {
        lv_timer_del(alarm_snooze_tmr);
        alarm_snooze_tmr = NULL;
    }
    lv_obj_t * dst = scr_clock;
    if(alarm_ring_prev && lv_obj_is_valid(alarm_ring_prev)) dst = alarm_ring_prev;
    alarm_ring_prev = NULL;
    lv_scr_load_anim(dst, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void alarm_ring_stop_cb(lv_event_t * e)
{
    gesture_wait_release(e);
    (void)e;
    alarm_ring_leave();
    toast_show("闹钟已停止");
}

static void alarm_snooze_fire_cb(lv_timer_t * t)
{
    /* lv_timer_create 默认是周期定时器，这里必须删掉自己，否则每 60s 永远重响 */
    lv_timer_del(t);
    alarm_snooze_tmr = NULL;
    alarm_ring_open();
}

static void alarm_ring_snooze_cb(lv_event_t * e)
{
    (void)e;
    alarm_ring_leave();
    alarm_snooze_tmr = lv_timer_create(alarm_snooze_fire_cb, 60000, NULL);
    toast_show("稍后再响");
}

static void alarm_ring_open(void)
{
    if(scr_alarm_ring == NULL) return;
    /* USB 供电下用户长按关机后不弹闹钟界面（否则黑屏且触摸被吞，无法操作） */
    if(power_key_is_user_off()) return;
    /* 通话中不打断通话：记下当前闹钟，挂断后补响 */
    if(get_call_status() != BT_CALL_HANGUP || audio_focus_top() == AUDIO_FOCUS_CALL) {
        alarm_pending_after_call = (int8_t)alarm_ring_idx;
        printf("[ALARM] call active, defer alarm idx=%d\n", alarm_ring_idx);
        return;
    }

    /* 闹钟到点/稍后再响：息屏状态下也自动点亮屏幕 */
    watch_ui_screen_wake();

    alarm_ring_prev = lv_scr_act();
    if(alarm_ring_prev == scr_boot) alarm_ring_prev = NULL;   /* 开机中响铃，结束后回表盘 */

    /* 闹钟最高优先级：获取音频焦点，自动停止 AI 播报/收音并暂停音乐 */
    audio_focus_request(AUDIO_FOCUS_ALARM);
    if(!music_focus_paused && mus_playing) {
        mus_playing = false;
        if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PLAY);
    }

    alarm_t * a = &alarms[alarm_ring_idx < ALARM_CNT ? alarm_ring_idx : 0];
    if(alarm_ring_time_lbl) lv_label_set_text_fmt(alarm_ring_time_lbl, "%02d:%02d", a->hh, a->mm);
    if(alarm_ring_sub_lbl)
        lv_label_set_text_fmt(alarm_ring_sub_lbl, "%s · %s", alarm_rep_names[a->rep], ring_names[a->ring]);

    /* 播放内置合成铃声（循环到停止/稍后再响）；音量用系统音量并保底 30，
       注意 AI duck 时 ui_st.vol 是压低后的值，闹钟要用 saved 的原始音量 */
    {
        u8 ring = (a->ring < 4) ? a->ring : 0;
        u8 vol  = mus_ducking ? mus_vol_save : ui_st.vol;
        if(vol < 30) vol = 30;
        alarm_ringing = 1;
        alarm_sound_play(ring, vol);
    }

    lv_scr_load_anim(scr_alarm_ring, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static void build_alarm_ring_screen(void)
{
    scr_alarm_ring = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_alarm_ring);
    lv_obj_set_style_bg_color(scr_alarm_ring, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_alarm_ring, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_alarm_ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_alarm_ring, alarm_ring_stop_cb, LV_EVENT_GESTURE, NULL);

    make_glow(scr_alarm_ring, 148 - 70, 96 - 70, 140, 0xFFD60A, 0x000000, 20);

    speaker_statusbar(scr_alarm_ring);

    alarm_ring_bell = lv_label_create(scr_alarm_ring);
    lv_obj_set_style_text_font(alarm_ring_bell, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(alarm_ring_bell, lv_color_hex(0xFFD60A), 0);
    lv_label_set_text(alarm_ring_bell, LV_SYMBOL_BELL);
    lv_obj_align(alarm_ring_bell, LV_ALIGN_TOP_MID, 0, 26);

    alarm_ring_time_lbl = lv_label_create(scr_alarm_ring);
    lv_obj_set_style_text_font(alarm_ring_time_lbl, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(alarm_ring_time_lbl, C_WHITE, 0);
    lv_label_set_text(alarm_ring_time_lbl, "07:30");
    lv_obj_align(alarm_ring_time_lbl, LV_ALIGN_TOP_MID, 0, 56);

    alarm_ring_sub_lbl = lv_label_create(scr_alarm_ring);
    lv_obj_set_style_text_font(alarm_ring_sub_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(alarm_ring_sub_lbl, C_SUB, 0);
    lv_label_set_text(alarm_ring_sub_lbl, "工作日 · 经典");
    lv_obj_align(alarm_ring_sub_lbl, LV_ALIGN_TOP_MID, 0, 120);

    /* 稍后再响 */
    lv_obj_t * snooze = lv_obj_create(scr_alarm_ring);
    lv_obj_remove_style_all(snooze);
    lv_obj_set_size(snooze, 108, 30);
    lv_obj_align(snooze, LV_ALIGN_BOTTOM_LEFT, 28, -16);
    lv_obj_set_style_radius(snooze, 15, 0);
    lv_obj_set_style_bg_color(snooze, C_ROW, 0);
    lv_obj_set_style_bg_opa(snooze, LV_OPA_COVER, 0);
    lv_obj_clear_flag(snooze, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(snooze, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(snooze, alarm_ring_snooze_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(snooze);

    lv_obj_t * sn_tx = lv_label_create(snooze);
    lv_obj_set_style_text_font(sn_tx, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(sn_tx, C_WHITE, 0);
    lv_label_set_text(sn_tx, "稍后再响");
    lv_obj_center(sn_tx);

    /* 停止 */
    lv_obj_t * stop = lv_obj_create(scr_alarm_ring);
    lv_obj_remove_style_all(stop);
    lv_obj_set_size(stop, 108, 30);
    lv_obj_align(stop, LV_ALIGN_BOTTOM_RIGHT, -28, -16);
    lv_obj_set_style_radius(stop, 15, 0);
    lv_obj_set_style_bg_color(stop, C_ACCENT, 0);
    lv_obj_set_style_bg_opa(stop, LV_OPA_COVER, 0);
    lv_obj_clear_flag(stop, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(stop, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(stop, alarm_ring_stop_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(stop);

    lv_obj_t * sp_tx = lv_label_create(stop);
    lv_obj_set_style_text_font(sp_tx, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(sp_tx, C_WHITE, 0);
    lv_label_set_text(sp_tx, "停止");
    lv_obj_center(sp_tx);

    /* 铃声图标轻微呼吸 */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, alarm_ring_bell);
    lv_anim_set_exec_cb(&a, charge_opa_exec);
    lv_anim_set_values(&a, 255, 120);
    lv_anim_set_time(&a, 900);
    lv_anim_set_playback_time(&a, 900);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&a);
}

/* ---------------- 12. 音乐播放 ---------------- */
static void build_music_screen(void)
{
    scr_music = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_music);
    lv_obj_set_style_bg_color(scr_music, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_music, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_music, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_music, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_music, mus_back_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(scr_music, mus_tap_cb, LV_EVENT_CLICKED, NULL);

    mus_ttl = lv_label_create(scr_music);
    lv_obj_set_style_text_font(mus_ttl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(mus_ttl, lv_color_hex(0xD8D8DE), 0);
    lv_label_set_text(mus_ttl, "蓝牙音乐");
    lv_obj_align(mus_ttl, LV_ALIGN_TOP_MID, 0, 6);

    /* 左上角返回（触屏可点，手势也能滑） */
    lv_obj_t * back = lv_label_create(scr_music);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 20);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, mus_back_cb, LV_EVENT_CLICKED, NULL);

    /* 顶部状态栏（WiFi / 蓝牙 / Mic / 电量） */
    speaker_statusbar(scr_music);

    /* 右上角音源选择：点按在 蓝牙 <-> SD卡 间切换，负责音频通道选择 */
    mus_src_tag = lv_label_create(scr_music);
    lv_obj_set_style_text_font(mus_src_tag, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(mus_src_tag, UI_BLUE, 0);
    lv_obj_set_style_bg_color(mus_src_tag, UI_CARD, 0);
    lv_obj_set_style_bg_opa(mus_src_tag, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(mus_src_tag, 8, 0);
    lv_obj_set_style_border_width(mus_src_tag, 1, 0);
    lv_obj_set_style_border_color(mus_src_tag, UI_HL, 0);
    lv_obj_set_style_border_opa(mus_src_tag, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(mus_src_tag, 6, 0);
    lv_obj_set_style_pad_ver(mus_src_tag, 2, 0);
    lv_label_set_text(mus_src_tag, "音源:蓝牙");
    /* 放到状态栏下方，避免和右上角状态栏的 Mic / 电量图标重叠 */
    lv_obj_align(mus_src_tag, LV_ALIGN_TOP_RIGHT, -UI_SAFE_LR, 30);
    /* 点音源选项切换：蓝牙 <-> SD 卡本地音乐 */
    lv_obj_add_flag(mus_src_tag, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(mus_src_tag, 12);
    lv_obj_add_event_cb(mus_src_tag, mus_src_tag_cb, LV_EVENT_CLICKED, NULL);

    /* 封面：渐变圆 + 外发光 + 轻微呼吸 */
    mus_cover = lv_obj_create(scr_music);
    lv_obj_remove_style_all(mus_cover);
    lv_obj_set_size(mus_cover, 84, 84);
    lv_obj_set_pos(mus_cover, 106, 26);
    lv_obj_set_style_radius(mus_cover, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(mus_cover, lv_color_hex(0xFF8A8A), 0);
    lv_obj_set_style_bg_grad_color(mus_cover, lv_color_hex(0xC4122F), 0);
    lv_obj_set_style_bg_grad_dir(mus_cover, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(mus_cover, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(mus_cover, 1, 0);
    lv_obj_set_style_border_color(mus_cover, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(mus_cover, 60, 0);
    lv_obj_set_style_shadow_color(mus_cover, lv_color_hex(0xFF375F), 0);
    lv_obj_set_style_shadow_width(mus_cover, 26, 0);
    lv_obj_set_style_shadow_opa(mus_cover, 90, 0);
    lv_obj_set_style_transform_pivot_x(mus_cover, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(mus_cover, lv_pct(50), 0);
    lv_obj_clear_flag(mus_cover, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(mus_cover, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * cs = lv_label_create(mus_cover);
    lv_obj_set_style_text_font(cs, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(cs, C_WHITE, 0);
    lv_label_set_text(cs, LV_SYMBOL_AUDIO);
    lv_obj_center(cs);

    /* 封面原来有 1.8s 无限缩放呼吸（transform_zoom 每帧整层重绘），
       播放页操作时时会一直和触摸抢帧；改成静态封面。 */

    lv_obj_t * name = lv_label_create(scr_music);
    lv_obj_set_style_text_font(name, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(name, C_WHITE, 0);
    lv_obj_set_width(name, 260);
    /* 歌名过长时跑马灯滚动显示完整标题，不再被省略号截断 */
    lv_label_set_long_mode(name, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(name, "蓝牙音乐");
    lv_obj_align(name, LV_ALIGN_TOP_MID, 0, 114);
    mus_song_lbl = name;

    mus_artist = lv_label_create(scr_music);
    lv_obj_set_style_text_font(mus_artist, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(mus_artist, C_SUB, 0);
    lv_obj_set_width(mus_artist, 260);
    lv_label_set_long_mode(mus_artist, LV_LABEL_LONG_DOT);
    lv_label_set_text(mus_artist, "蓝牙音乐");
    lv_obj_align(mus_artist, LV_ALIGN_TOP_MID, 0, 136);

    mus_prog = lv_bar_create(scr_music);
    lv_obj_set_pos(mus_prog, 58, 162);
    lv_obj_set_size(mus_prog, 180, 4);
    lv_bar_set_range(mus_prog, 0, 1000);
    lv_obj_set_style_bg_color(mus_prog, lv_color_hex(0x3A3A3C), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(mus_prog, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(mus_prog, 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(mus_prog, C_WHITE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(mus_prog, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(mus_prog, 2, LV_PART_INDICATOR);

    mus_time = lv_label_create(scr_music);
    lv_obj_set_style_text_font(mus_time, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(mus_time, C_SUB, 0);
    lv_label_set_text(mus_time, "--:--");
    lv_obj_align(mus_time, LV_ALIGN_TOP_MID, 0, 170);

    /* 控制区：3s 自动隐藏，触摸播放页任意空白处唤出 */
    mus_ctrl = lv_obj_create(scr_music);
    lv_obj_remove_style_all(mus_ctrl);
    lv_obj_set_size(mus_ctrl, UI_W, UI_H);
    lv_obj_set_pos(mus_ctrl, 0, 0);
    lv_obj_clear_flag(mus_ctrl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(mus_ctrl, LV_OBJ_FLAG_CLICKABLE);

    make_mus_btn(mus_ctrl, 49,  192, 34, NULL, LV_SYMBOL_MINUS, mus_vol_cb,  (void *)(intptr_t)-5);
    make_mus_btn(mus_ctrl, 89,  192, 34, NULL, LV_SYMBOL_PREV,  mus_skip_cb, (void *)(intptr_t)-1);
    make_mus_btn(mus_ctrl, 129, 190, 38, &mus_play_sym, LV_SYMBOL_PAUSE, mus_play_cb, NULL);
    make_mus_btn(mus_ctrl, 173, 192, 34, NULL, LV_SYMBOL_NEXT,  mus_skip_cb, (void *)(intptr_t)1);
    make_mus_btn(mus_ctrl, 213, 192, 34, NULL, LV_SYMBOL_PLUS,  mus_vol_cb,  (void *)(intptr_t)5);

    mus_source_apply();
    mus_refresh();
    mus_ctrl_show();
    mus_tick_tmr = lv_timer_create(mus_tick_cb, 1000, NULL);
}

/**********************
 *      AI 语音助手
 **********************/
static void ai_zoom_exec(void * var, int32_t v)
{
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, (lv_coord_t)v, 0);
}

static void ai_opa_exec(void * var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void ai_vis(lv_obj_t * o, bool on)
{
    if(o == NULL) return;
    if(on) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    else   lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void ai_auto_cb(lv_timer_t * t);
static void ai_kws_suspend(void);
static void ai_kws_resume(void);
static int  ai_start_talk_now(void);
static void ai_request_listen(uint8_t with_beep);

/* 一圈涟漪：从圆核向外扩散并淡出，无限循环 */
static void ai_ripple_start(lv_obj_t * r, uint32_t delay)
{
    lv_anim_t a;

    lv_anim_init(&a);
    lv_anim_set_var(&a, r);
    lv_anim_set_values(&a, 256, 690);
    lv_anim_set_time(&a, 2600);
    lv_anim_set_delay(&a, delay);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, ai_zoom_exec);
    lv_anim_start(&a);

    lv_anim_init(&a);
    lv_anim_set_var(&a, r);
    lv_anim_set_values(&a, 150, 6);
    lv_anim_set_time(&a, 2600);
    lv_anim_set_delay(&a, delay);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, ai_opa_exec);
    lv_anim_start(&a);
}

static void ai_dots_start(void)
{
    for(uint8_t i = 0; i < 3; i++) {
        if(ai_dot[i] == NULL) continue;

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, ai_dot[i]);
        lv_anim_set_values(&a, 60, 255);
        lv_anim_set_time(&a, 520);
        lv_anim_set_playback_time(&a, 520);
        lv_anim_set_delay(&a, i * 200);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_exec_cb(&a, ai_opa_exec);
        lv_anim_start(&a);
    }
}

/* AI 状态机：静止等待(AI_IDLE) -> 听(AI_LISTEN) -> 思考(AI_THINK) -> 回答(AI_REPLY) -> 静止 */
static void ai_set_state(uint8_t st)
{
    ai_state = st;

    for(uint8_t i = 0; i < 3; i++) {
        ai_vis(ai_ripple[i], st == AI_LISTEN);
        ai_vis(ai_dot[i],    st == AI_THINK);
    }
    ai_vis(ai_state_lbl, true);
    ai_vis(ai_reply_lbl, false);            /* 状态用下方文字显示，避免固定欢迎语误导 */

    if(ai_state_lbl) {
        const char *txt = (st == AI_IDLE)   ? "等待唤醒" :
                          (st == AI_LISTEN) ? "在听" :
                          (st == AI_THINK)  ? "思考中..." : "正在回答...";
        label_set_text_if_changed(ai_state_lbl, txt);
        lv_obj_set_style_text_color(ai_state_lbl,
                                    (st == AI_IDLE) ? C_SUB : lv_color_hex(ai_color), 0);
    }

    /* KWS 与云端/PCM 的启停由 ai_request_listen / ai_voice_back_to_idle /
       ai_close 显式控制，避免在 PCM/DAC 解码器还开着时恢复 KWS
       （本板在这种状态下 MIC ADC 会采到数字静音）。 */

    if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
    if(ai_real) return;                     /* 接真实语音时由 ai_voice_poll_cb 推进状态 */
    if(lv_scr_act() != scr_ai) return;      /* 不在对话页时只摆状态，不自动推进 */
    ai_auto_tmr = lv_timer_create(ai_auto_cb,
                                  (st == AI_LISTEN) ? 2800 :
                                  (st == AI_THINK)  ? 1800 : 4600, NULL);
}

static void ai_auto_cb(lv_timer_t * t)
{
    lv_timer_del(t);
    ai_auto_tmr = NULL;

    if(lv_scr_act() != scr_ai) return;      /* 已经离开对话页 */
    if(ai_state == AI_IDLE)        ai_set_state(AI_LISTEN);
    else if(ai_state == AI_LISTEN) ai_set_state(AI_THINK);
    else if(ai_state == AI_THINK)  ai_set_state(AI_REPLY);
    else                           ai_close();
}

/* ---- 真实语音 agent 接入 ---- */

/* UI 平台顺序：豆包 / 千问 → story_voice 平台枚举（京东暂屏蔽） */
static int ai_plat_to_sv(int p)
{
    if (p == 0) return STORY_VOICE_PLATFORM_VOLC;
    return STORY_VOICE_PLATFORM_QWEN;
}

static void ai_voice_stop(void)
{
    if (ai_poll_tmr) {
        lv_timer_del(ai_poll_tmr);
        ai_poll_tmr = NULL;
    }
    if (ai_talking) {
        story_voice_stop_talk();
        ai_talking = 0;
    }
}

static void ai_voice_poll_cb(lv_timer_t * t);

static void ai_poll_start(void)
{
    if (!ai_poll_tmr) {
        ai_poll_tmr = lv_timer_create(ai_voice_poll_cb, 150, NULL);
    }
}

/* 本地唤醒 KWS 和云端对话抢同一个 MIC0：开麦前先挂起，失败/退出时恢复。
   和旧豆包页 wf_stop_talk / wf_wake_poll 的做法保持一致。 */
static void ai_kws_suspend(void)
{
    /* app_kws_running=0 时 KWS 根本没打开，不能碰它的编码器。 */
    if(!app_kws_running) return;

    /* 注意：jlkws 在命中唤醒词时会先自己 aisp_suspend() 再回调，
       所以不能只看本地 flag，aisp_suspend() 本身幂等，直接调。 */
    aisp_suspend();
    if(!ai_kws_suspended) {
        ai_kws_suspended = 1;
#if CONFIG_STORY_KWS_LEVEL_LOG
        printf("WATCH_UI: kws suspend for talk\n");
#endif
    }
}

static void ai_kws_resume(void)
{
    /* OTA 检查/下载期间保持 KWS 挂起，不让焦点回调/轮询把它恢复出来 */
    if(ota_step_busy()) return;
    if(!app_kws_running) return;
    if(ui_st.mic_muted) return;

    /* 同理，唤醒可能已经被 jlkws 自己 suspend 过，本地 flag 未必置位；
       aisp_resume() 幂等，直接调即可。 */
    if(ai_kws_suspended) {
        ai_kws_suspended = 0;
#if CONFIG_STORY_KWS_LEVEL_LOG
        printf("WATCH_UI: kws resume\n");
#endif
    }
    /* 模型没就绪时不提前开编码器；就绪后由 aisp_task / wake_poll 恢复 */
    if(aisp_is_ready()) {
        aisp_resume();
    }
}

/* 进入 AI 页即激活云端 agent / 建立 WebSocket；静止等待时不打开 PCM/DAC
   播放器（由 agent 侧保证空闲关闭解码器，避免影响 KWS 采 MIC0）。 */
static void ai_voice_ensure_active(void)
{
    int plat = ai_plat_to_sv(ai_platform);

    story_voice_init();                     /* 已挂起时会自动 resume */
    if (story_voice_get_platform() != plat) {
        story_voice_select(plat);
    }
    ai_session = 1;
}

/* 一轮对话结束 / 回到静止等待：
   进入 AI 页面后云端保持连接，这里只停收音、恢复本地 KWS，不 suspend 云端。
   （退出页面才在 ai_voice_release() 里 story_voice_suspend() 断开。）
   agent 侧已保证空闲时关闭 PCM/DAC 解码器，否则本板 MIC ADC 会采到全零。 */
static void ai_voice_back_to_idle(void)
{
    if (ai_talking) {
        story_voice_stop_talk();
        ai_talking = 0;
    }
    ai_listen_beep = 0;
    ai_set_state(AI_IDLE);
    ai_kws_resume();
}

/* 闹钟抢占 AI：停止当前收音/播报并回到 idle，页面保留在闹钟后面 */
static void ai_preempt_for_alarm(void)
{
    if(!ai_real) {
        return;
    }
    if(ai_state == AI_IDLE && !ai_talking && !ai_listen_beep) {
        return;
    }
    if(ai_auto_tmr) {
        lv_timer_del(ai_auto_tmr);
        ai_auto_tmr = NULL;
    }
    if(ai_talking) {
        story_voice_stop_talk();        /* 录音中：结束采集 */
    } else {
        story_voice_interrupt();        /* 思考/回答中：停播放并取消云端响应 */
    }
    ai_talking = 0;
    ai_listen_beep = 0;
    ai_preempted = 1;
    ai_set_state(AI_IDLE);
    ai_kws_resume();
    printf("[AUDIO_FOCUS] preempt AI -> idle\n");
}

/* 来电/通话抢占 AI：停当前轮并挂起 KWS，避免和 SCO 通话抢占 MIC0 */
static void ai_preempt_for_call(void)
{
    if(ai_real && (ai_state != AI_IDLE || ai_talking || ai_listen_beep)) {
        if(ai_auto_tmr) {
            lv_timer_del(ai_auto_tmr);
            ai_auto_tmr = NULL;
        }
        if(ai_talking) {
            story_voice_stop_talk();
        } else {
            story_voice_interrupt();
        }
        ai_talking = 0;
        ai_listen_beep = 0;
        ai_preempted = 1;
        ai_set_state(AI_IDLE);
        printf("[AUDIO_FOCUS] preempt AI for call\n");
    }
    ai_kws_suspend();
}

/* 从静止等待进入「听」：挂起 KWS、激活云端 agent，就绪后自动开麦。
   with_beep=1（唤醒词触发）时开麦前先播本地“叮咚”提示音，和旧豆包页一致。 */
static void ai_request_listen(uint8_t with_beep)
{
    if(!ai_real || ai_state != AI_IDLE) return;

    ai_listen_beep = with_beep;
    ai_set_state(AI_LISTEN);
    if(ai_state_lbl) label_set_text_if_changed(ai_state_lbl, "连接中...");

    /* 云端收音和本地 KWS 抢 MIC0：先停 KWS 再连接/开麦 */
    if(audio_focus_top() == AUDIO_FOCUS_AI) {
        music_stop_all();    /* 进入收音前再兜底停掉任何残留音乐 */
    }
    ai_kws_suspend();

    ai_voice_ensure_active();
    ai_poll_start();

    if (story_voice_get_state() == STORY_VOICE_STATE_READY) {
        ai_start_talk_now();
    }
}

/* 尝试开麦：agent 就绪才成功。必须先停本地 KWS（占用 MIC0），
   否则云端会收到全零 PCM，日志表现为 audio_tokens=0 / 「没有听到你说话」。 */
static int ai_start_talk_now(void)
{
    if (story_voice_get_state() != STORY_VOICE_STATE_READY) {
        return -1;
    }
    if (ui_st.mic_muted) {
        return -1;
    }

    ai_kws_suspend();
    if(audio_focus_top() == AUDIO_FOCUS_AI) {
        music_stop_all();
    }
#if CONFIG_STORY_KWS_LEVEL_LOG
    printf("WATCH_UI: start talk (kws=%d suspended=%d beep=%d)\n",
           (int)app_kws_running, (int)ai_kws_suspended, (int)ai_listen_beep);
#endif
    int ret = ai_listen_beep ? story_voice_start_talk_beep() : story_voice_start_talk();
    if (ret == 0) {
        ai_listen_beep = 0;
        ai_talking = 1;
        if (ai_state_lbl) label_set_text_if_changed(ai_state_lbl, "在听");
        return 0;
    }
    return -1;
}

static void ai_voice_release(void)
{
    if (ai_real) {
        ai_talking = 0;
        /* 必须先挂起云端 agent（关掉它的 PCM/DAC 解码器），再恢复本地 KWS。
           否则 PCM 解码器常开时 MIC ADC 采到全零，KWS 会一直听不到唤醒词。
           story_voice_suspend() 内部先置 inactive 再 stop_talk，避免退出时
           还在 LISTEN 状态下触发一轮 commit。 */
        story_voice_suspend();
        ai_session = 0;
    }
    ai_voice_stop();
    ai_listen_beep = 0;
    ai_kws_resume();
    ai_real = 0;
}

/* ---------------- 底部对话字幕 ---------------- */

static int ai_utf8_len(const char *p)
{
    unsigned char c = (unsigned char)*p;

    if (c < 0x80) return 1;
    if ((c >> 5) == 0x6) return 2;
    if ((c >> 4) == 0xE) return 3;
    if ((c >> 3) == 0x1E) return 4;
    return 1;
}

static int ai_utf8_w(const char *p)
{
    return ((unsigned char)*p < 0x80) ? 9 : 16;
}

/* 字幕文本清洗：跳过非法 UTF-8 字节；字库没有的字符（emoji 等）替换为空格，
   避免显示成方块/乱码。lv_font_music_16 覆盖 ASCII + GB2312 全字库，
   fallback 覆盖日文假名/JIS 汉字/韩文/常用符号。 */
static void ai_text_sanitize(const char *src, char *dst, int dst_size)
{
    const char *p = src;
    lv_font_glyph_dsc_t g;
    int o = 0;

    if (!dst || dst_size <= 0) return;
    dst[0] = 0;
    if (!src) return;

    while (*p && o + 8 < dst_size) {
        unsigned char c = (unsigned char)*p;
        u32 cp;
        int n, i;

        if (c < 0x80) {
            cp = c; n = 1;
        } else if ((c >> 5) == 0x6) {
            cp = c & 0x1F; n = 2;
        } else if ((c >> 4) == 0xE) {
            cp = c & 0x0F; n = 3;
        } else if ((c >> 3) == 0x1E) {
            cp = c & 0x07; n = 4;
        } else {
            p++;
            continue;
        }
        for (i = 1; i < n; i++) {
            unsigned char cc = (unsigned char)p[i];
            if ((cc & 0xC0) != 0x80) break;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (i < n) {
            p++;        /* 非法序列：跳过这个字节 */
            continue;
        }
        p += n;
        if (cp == '\n' || cp == '\r' || cp == '\t' || cp == 0x3000) {
            dst[o++] = ' ';
            continue;
        }
        if (cp < 0x20) continue;
        if (cp != ' ') {
            if (!lv_font_get_glyph_dsc(&lv_font_music_16, &g, cp, 0) || g.is_placeholder) {
                dst[o++] = ' ';
                continue;
            }
        }
        if (o + n >= dst_size) break;
        memcpy(dst + o, p - n, (size_t)n);
        o += n;
    }
    dst[o] = 0;
}

/* 文本超过一行/两行宽度时只保留末尾（实时字幕滚动效果，保证看到的是最新内容） */
static void ai_fit_tail(const char *src, char *dst, int dst_size, int max_w)
{
    int total = 0;
    int skip = 0, acc = 0;
    const char *p = src;

    if (dst_size <= 0) return;
    if (!src || !src[0] || max_w <= 16) {
        dst[0] = 0;
        return;
    }
    while (*p) {
        total += ai_utf8_w(p);
        p += ai_utf8_len(p);
    }
    if (total <= max_w) {
        snprintf(dst, (size_t)dst_size, "%s", src);
        return;
    }
    skip = total - (max_w - 16);    /* 预留省略号宽度 */
    p = src;
    while (*p && acc < skip) {
        acc += ai_utf8_w(p);
        p += ai_utf8_len(p);
    }
    if (!*p) {
        p = src;
    }
    snprintf(dst, (size_t)dst_size, "…%s", p);
}

static int ai_text_has_visible(const char *s)
{
    while (*s) {
        if (*s != ' ') return 1;
        s++;
    }
    return 0;
}

static int ai_utf8_prefix_bytes(const char *s, int target)
{
    int i = 0;

    while (s[i] && i < target) {
        int n = ai_utf8_len(s + i);
        if (i + n > target) break;
        i += n;
    }
    return i;
}

static uint32_t ai_utf8_cp(const char *p, int n)
{
    uint32_t cp;
    unsigned char c = (unsigned char)p[0];

    if (n <= 1) return c;
    cp = c & ((n == 2) ? 0x1F : (n == 3) ? 0x0F : 0x07);
    for (int i = 1; i < n; i++) {
        cp = (cp << 6) | ((unsigned char)p[i] & 0x3F);
    }
    return cp;
}

static int ai_is_clause_sep(uint32_t cp)
{
    return cp == '!' || cp == '?' || cp == ',' || cp == ';' || cp == '\n' ||
           cp == 0x3002 || cp == 0xFF01 || cp == 0xFF1F || cp == 0xFF0C ||
           cp == 0xFF1B || cp == 0x3001;   /* 。！？，；、 */
}

static void ai_subtitle_refresh(void)
{
    /* LVGL 线程专用静态缓冲，避免占用 8KB LVGL 任务栈 */
    static char user[STORY_VOICE_SUB_USER_MAX];
    static char reply[STORY_VOICE_SUB_REPLY_MAX];
    static char san[STORY_VOICE_SUB_REPLY_MAX + 16];
    static char body[STORY_VOICE_SUB_REPLY_MAX + 16];
    static char uline[STORY_VOICE_SUB_USER_MAX + 32];
    static char rline[STORY_VOICE_SUB_REPLY_MAX + 48];
    uint32_t ver;
    int prog, show_user = 0, show_reply = 0;

    if(!ai_sub_box) return;
    ver = story_voice_subtitle_version();
    prog = story_voice_play_progress();
    if(prog < 0) prog = 0;
    if(prog > 1000) prog = 1000;
    if(ver == ai_sub_ver && prog == ai_sub_prog) return;
    ai_sub_ver = ver;
    ai_sub_prog = prog;

    user[0] = 0;
    reply[0] = 0;
    uline[0] = 0;
    rline[0] = 0;
    story_voice_subtitle_snapshot(user, sizeof(user), reply, sizeof(reply));

    if(user[0]) {
        ai_text_sanitize(user, san, sizeof(san));
        if(ai_text_has_visible(san)) {
            ai_fit_tail(san, body, sizeof(body), 262 - 40);   /* 预留“你：” */
            snprintf(uline, sizeof(uline), "你：%s", body);
            show_user = 1;
        }
    }
    if(reply[0]) {
        ai_text_sanitize(reply, san, sizeof(san));
        {
            int total = (int)strlen(san);

            if(total <= 0) {
                ai_reveal_bytes = 0;
            } else {
                int target;

                if(ai_reveal_bytes > total) ai_reveal_bytes = total;
                if(prog >= 1000) {
                    target = total;
                } else {
                    target = total * prog / 1000;
                }
                if(target > total) target = total;
                /* 只前进不后退：流式阶段音频总时长在变，播放百分比可能短暂回落，
                   旧实现会跟着倒退导致字幕反复闪烁 */
                if(target > ai_reveal_bytes) {
                    int cut = ai_utf8_prefix_bytes(san, target);
                    if(cut > ai_reveal_bytes) ai_reveal_bytes = cut;
                }
                if(prog >= 1000) ai_reveal_bytes = total;   /* 播完显示全文 */
                if(ai_reveal_bytes > total) ai_reveal_bytes = total;
            }

            if(ai_reveal_bytes > 0) {
                if(prog >= 1000 || ai_reveal_bytes >= total) {
                    /* 播完/空闲：显示完整回答的末尾两行 */
                    ai_fit_tail(san, body, sizeof(body), 262 * 2 - 56);
                    snprintf(rline, sizeof(rline), "%s：%s", ai_plat_name(), body);
                    show_reply = 1;
                } else {
                    /* 播报中：按分句只显示当前这一句（已露出的前缀），文字从左到右匀速增长，
                       说完整句后换下一句，不再整段左移/重排闪烁 */
                    int i = 0, seg_start = 0, prev_start = 0;
                    int cut_start;

                    san[ai_reveal_bytes] = 0;
                    while(i < ai_reveal_bytes) {
                        int n = ai_utf8_len(san + i);
                        uint32_t cp;

                        if(n <= 0 || i + n > ai_reveal_bytes) break;
                        cp = ai_utf8_cp(san + i, n);
                        i += n;
                        if(ai_is_clause_sep(cp)) {
                            prev_start = seg_start;
                            seg_start = i;
                        }
                    }
                    cut_start = (seg_start >= ai_reveal_bytes) ? prev_start : seg_start;
                    if(cut_start < 0 || cut_start > ai_reveal_bytes) cut_start = 0;
                    if(ai_text_has_visible(san + cut_start)) {
                        ai_fit_tail(san + cut_start, body, sizeof(body), 262 * 2 - 56);
                        snprintf(rline, sizeof(rline), "%s：%s", ai_plat_name(), body);
                        show_reply = 1;
                    }
                }
            }
        }
    } else {
        ai_reveal_bytes = 0;
    }

    if(!show_user && !show_reply) {
        /* 没有可显示的对话内容：回到唤醒提示空态 */
        ai_vis(ai_sub_user, false);
        ai_vis(ai_sub_reply, false);
        ai_vis(ai_wake_hint, true);
        lv_obj_set_style_bg_opa(ai_sub_box, LV_OPA_TRANSP, 0);
        return;
    }
    ai_vis(ai_wake_hint, false);
    lv_obj_set_style_bg_opa(ai_sub_box, LV_OPA_60, 0);

    if(show_user) {
        label_set_text_if_changed(ai_sub_user, uline);
        ai_vis(ai_sub_user, true);
        lv_obj_set_pos(ai_sub_user, 6, 1);
    } else {
        ai_vis(ai_sub_user, false);
    }
    if(show_reply) {
        label_set_text_if_changed(ai_sub_reply, rline);
        ai_vis(ai_sub_reply, true);
        lv_obj_set_pos(ai_sub_reply, 6, show_user ? 24 : 2);
    } else {
        ai_vis(ai_sub_reply, false);
    }
}

static void ai_voice_poll_cb(lv_timer_t * t)
{
    (void)t;
    ai_subtitle_refresh();
    if (!ai_real) {
        return;
    }
    if(audio_focus_top() == AUDIO_FOCUS_ALARM ||
       audio_focus_top() == AUDIO_FOCUS_CALL) {
        return;     /* 闹钟/通话期间不再推进 AI 状态 */
    }
    if(ai_preempted) {
        int st = story_voice_get_state();
        if(st == STORY_VOICE_STATE_IDLE || st == STORY_VOICE_STATE_READY ||
           st == STORY_VOICE_STATE_ERROR) {
            ai_preempted = 0;
            if(ai_state != AI_IDLE) ai_set_state(AI_IDLE);
            ai_kws_resume();
        } else {
            return;     /* 等 agent 真正停下当前轮，避免状态被拉回「在听/回答」 */
        }
    }

    switch (story_voice_get_state()) {
    case STORY_VOICE_STATE_CONNECTING:
    case STORY_VOICE_STATE_IDLE:
        ai_ready_talking_since = 0;
        if (ai_state == AI_LISTEN && !ai_talking && ai_state_lbl) {
            label_set_text_if_changed(ai_state_lbl, "连接中...");
        }
        break;
    case STORY_VOICE_STATE_READY:
        if (ai_state == AI_LISTEN) {
            if (!ai_talking) {
                ai_ready_talking_since = 0;
                /* 已请求收音且 agent 就绪：自动开麦进入「在听」 */
                if (ai_start_talk_now() == 0) {
#if CONFIG_STORY_KWS_LEVEL_LOG
                    printf("WATCH_UI: talk start (auto)\n");
#endif
                }
            } else {
                /* 已经开麦但一直没人说话：agent 静音超时取消了本轮，回静止等待。
                   注意：刚请求开麦（播提示音/关播放器/打开麦克风）期间 agent 也可能
                   短暂处于 READY，必须持续 READY >=400ms 才认定是真正的超时取消，
                   否则会把刚唤醒的会话立刻打回待机并和 KWS 抢麦克风。 */
                if (!ai_ready_talking_since) {
                    ai_ready_talking_since = lv_tick_get();
                } else if (lv_tick_get() - ai_ready_talking_since >= 400) {
                    ai_ready_talking_since = 0;
#if CONFIG_STORY_KWS_LEVEL_LOG
                    printf("WATCH_UI: listen timeout -> idle\n");
#endif
                    ai_voice_back_to_idle();
                }
            }
        } else if (ai_state == AI_THINK || ai_state == AI_REPLY) {
            ai_ready_talking_since = 0;
            /* 回答结束（或被打断）：回到静止等待，云端连接保留。
               不做自动连续收音（持续开麦会把环境噪音当成对话），改为一句一唤醒/点屏 */
#if CONFIG_STORY_KWS_LEVEL_LOG
            printf("WATCH_UI: answer done -> idle\n");
#endif
            ai_voice_back_to_idle();
        } else {
            ai_ready_talking_since = 0;
        }
        break;
    case STORY_VOICE_STATE_LISTEN:
        ai_ready_talking_since = 0;
        if (ai_state != AI_LISTEN) ai_set_state(AI_LISTEN);
        if (ai_state_lbl) label_set_text_if_changed(ai_state_lbl, "在听");
        if (!ai_talking) ai_talking = 1;
        break;
    case STORY_VOICE_STATE_THINKING:
        ai_ready_talking_since = 0;
        ai_talking = 0;
        if (ai_state != AI_THINK) ai_set_state(AI_THINK);
        break;
    case STORY_VOICE_STATE_SPEAKING:
        ai_ready_talking_since = 0;
        /* 唤醒提示音阶段对外也算 SPEAKING，但此时还在 LISTEN 等待开麦，
           不要切成“正在回答” */
        if (ai_state == AI_LISTEN && ai_talking) {
            break;
        }
        ai_talking = 0;
        if (ai_state != AI_REPLY) ai_set_state(AI_REPLY);
        break;
    case STORY_VOICE_STATE_ERROR:
        ai_ready_talking_since = 0;
        ai_talking = 0;
        if (ai_state != AI_IDLE) {
            speaker_toast("语音连接失败");
            ai_voice_back_to_idle();
        }
        break;
    default:
        break;
    }
}

static void ai_close(void)
{
    if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
    ai_voice_release();
    story_voice_subtitle_clear();
    ai_preempted = 0;
    audio_focus_release(AUDIO_FOCUS_AI);

    /* 退出对话页统一回到应用页（之前从配网自动进对话时 ai_prev 是 WiFi 页） */
    ai_prev = NULL;
    lv_scr_load_anim(scr_apps, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 对外入口：唤醒词 / 长按表盘 / 环形菜单「对话」 */
void watch_ui_ai_open(void)
{
    if(ota_step_busy()) return;     /* OTA 检查/下载期间不进入 AI 对话 */
    watch_ui_local_bubble_hide();
    local_wake_media_paused = 0;    /* 进 AI 对话不再恢复唤醒时暂停的音乐（AI 焦点会停掉音乐） */

    ai_wake_start = 0;

    if(get_call_status() != BT_CALL_HANGUP) {
        speaker_toast("通话中");
        return;
    }
    if(ui_st.mic_muted) {
        speaker_toast("麦克风已关闭");     /* 静音时不进收音 */
        return;
    }
    if(!ui_st.wifi_ok) {
        /* 用户点开对话但没连 WiFi：先弹配网页，连上后自动回到对话 */
        speaker_toast("请先连接网络");
        ai_open_pending = 1;
        wifi_from_settings = 0;
        if(!wifi_is_on() && !wifi_on_pending) {
            wifi_on_pending = 1;
            wifi_and_network_on();
        }
        wifi_refresh();
        wifi_scan_start();
        lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
        return;
    }
    ai_open_pending = 0;
    kws_ensure_open();

    ai_prev = lv_scr_act();
    if(ai_prev == scr_ai) ai_prev = scr_clock;

    /* 请求 AI 音频焦点：无论从哪页唤醒、哪种音乐源在播，都统一接管并停掉音乐 */
    music_focus_sync();
    audio_focus_request(AUDIO_FOCUS_AI);
    ai_preempted = 0;

    lv_scr_load(scr_ai);

    /* 进入对话页只建立云端连接，停在“等待唤醒”，不自动开麦收音：
       轻触屏幕或喊“小杰小杰”才开始一轮对话。退出页面由 ai_voice_release() 断开云端。 */
    ai_real = 1;
    ai_talking = 0;
    ai_session = 0;
    ai_listen_beep = 0;
    ai_wake_start = 0;
    story_voice_subtitle_clear();       /* 新一轮对话：字幕清空 */
    ai_set_state(AI_IDLE);
    ai_voice_ensure_active();
    ai_poll_start();
    speaker_statusbar_refresh();
}

static void ai_tap_cb(lv_event_t * e)
{
    (void)e;

    if (ai_real) {
        if (ai_state == AI_IDLE) {
            /* 静止等待时轻触屏幕 -> 开始一轮收音（触摸路径不播提示音） */
            ai_request_listen(0);
        } else if (ai_state == AI_LISTEN && ai_talking) {
            /* 收音中再点一下：结束采集，等云端回答 */
            story_voice_stop_talk();
            ai_talking = 0;
            ai_set_state(AI_THINK);
        } else if (ai_state == AI_THINK || ai_state == AI_REPLY) {
            /* 思考/回答中轻触屏幕：打断当前回答并立即重新收音 */
            ai_talking = 0;
            ai_listen_beep = 0;
            story_voice_interrupt();
            ai_set_state(AI_LISTEN);
            if(ai_state_lbl) label_set_text_if_changed(ai_state_lbl, "连接中...");
        }
        return;
    }

    /* 没接真实语音时的演示流程 */
    if(ai_state == AI_IDLE)        ai_set_state(AI_LISTEN);
    else if(ai_state == AI_LISTEN) ai_set_state(AI_THINK);
    else if(ai_state == AI_THINK)  ai_set_state(AI_REPLY);
    else                           ai_close();
}

/* 彻底清掉已保存的配网信息：
 * 1) 删除所有存过的 SSID（wifi_del_stored_sta_info 只在 STA 模式生效，必须先做）；
 * 2) 清掉当前模式/凭证记录（WIFI_INFO_IDX），否则重启后可能仍按旧 STA 配置回连。 */
static void wifi_clear_provision(void)
{
    struct wifi_stored_sta_info stored[NETWORK_SSID_INFO_CNT];
    int left;

    for(int round = 0; round < NETWORK_SSID_INFO_CNT + 2; round++) {
        int n = wifi_get_stored_sta_info(stored);
        if(n <= 0) break;
        if(n > NETWORK_SSID_INFO_CNT) n = NETWORK_SSID_INFO_CNT;
        for(int i = 0; i < n; i++) {
            printf("WATCH_UI: del stored [%s]\n", (char *)stored[i].ssid);
            wifi_del_stored_sta_info((char *)stored[i].ssid);
        }
    }

    left = wifi_get_stored_sta_info(stored);
    if(wifi_store_mode_info(SMP_CFG_MODE, "", "") != 0) {
        printf("WATCH_UI: clear wifi mode info fail\n");
    }
    printf("WATCH_UI: wifi provision cleared (left=%d)\n", left);
}

static void ai_gesture_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    gesture_wait_release(e);
    ai_close();
}

/* ---- AI 平台：豆包 / 千问（京东暂屏蔽） ---- */
typedef struct {
    const char * name;          /* 芯片文字 */
    const char * hello;         /* 切到该平台时的欢迎语 */
    uint32_t     c_light;       /* 圆核 / 涟漪 / 芯片边 亮色 */
    uint32_t     c_dark;        /* 圆核渐变下色 / 选中芯片底 */
} ai_plat_t;

static const ai_plat_t ai_plats[AI_PLATFORM_CNT] = {
    { "豆包", "你好，我是豆包",  0x0A84FF, 0x0551D0 },
    { "千问", "我是千问，请讲",  0x7B61FF, 0x4C31C8 },
};

static const char *ai_plat_name(void)
{
    return ai_plats[ai_platform].name;
}

/* 刷新芯片选中态 + 圆核配色 + 欢迎语 */
static void ai_plat_apply(void)
{
    const ai_plat_t * p = &ai_plats[ai_platform];

    if(ai_core) {
        lv_obj_set_style_bg_color(ai_core, lv_color_hex(p->c_light), 0);
        lv_obj_set_style_bg_grad_color(ai_core, lv_color_hex(p->c_dark), 0);
        lv_obj_set_style_shadow_color(ai_core, lv_color_hex(p->c_light), 0);
    }
    for(uint8_t i = 0; i < 3; i++)
        if(ai_ripple[i])
            lv_obj_set_style_border_color(ai_ripple[i], lv_color_hex(p->c_light), 0);

    ai_color = p->c_light;
    for(uint8_t i = 0; i < AI_PLATFORM_CNT; i++) {
        bool on = (i == ai_platform);

        if(ai_plat_pill[i]) {
            lv_obj_set_style_bg_color(ai_plat_pill[i],
                                      on ? lv_color_hex(ai_plats[i].c_dark) : C_ROW, 0);
            lv_obj_set_style_border_color(ai_plat_pill[i],
                                          on ? lv_color_hex(ai_plats[i].c_light) : C_HL, 0);
        }
        if(ai_plat_lbl[i])
            lv_obj_set_style_text_color(ai_plat_lbl[i], on ? C_WHITE : C_SUB, 0);
    }
    if(ai_state_lbl && ai_state != AI_IDLE)
        lv_obj_set_style_text_color(ai_state_lbl, lv_color_hex(p->c_light), 0);
    if(ai_reply_lbl) lv_label_set_text(ai_reply_lbl, p->hello);
}

static void ai_plat_cb(lv_event_t * e)
{
    /* scr_ai 自身挂了「轻触推进状态」，芯片点击不能再冒泡上去 */
    lv_event_stop_bubbling(e);

    uint8_t idx = (uint8_t)(intptr_t)lv_event_get_user_data(e);
    if(idx == ai_platform) return;

    ai_platform = idx;
    ai_plat_apply();

    if (ai_real) {
        /* 换平台后保持连接：停掉当前一轮，切到新平台并立即建立云端连接 */
        if (ai_talking) {
            story_voice_stop_talk();
            ai_talking = 0;
        }
        ai_listen_beep = 0;
        ai_set_state(AI_IDLE);
        ai_voice_ensure_active();
        ai_poll_start();
        ai_kws_resume();
    } else {
        ai_set_state(AI_IDLE);
    }
}

static void build_ai_screen(void)
{
    scr_ai = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_ai);
    lv_obj_set_style_bg_color(scr_ai, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_ai, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_ai, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_ai, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_ai, ai_tap_cb,     LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(scr_ai, ai_gesture_cb, LV_EVENT_GESTURE, NULL);

    /* 圆核身后的柔光 */
    make_glow(scr_ai, UI_W / 2 - 92, AI_CY - 92, 184, 0x0A84FF, 0x000000, 30);

    /* 左上角关闭（也可以右滑） */
    lv_obj_t * close = lv_label_create(scr_ai);
    lv_obj_set_style_text_font(close, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(close, C_SUB, 0);
    lv_label_set_text(close, LV_SYMBOL_CLOSE);
    lv_obj_align(close, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(close, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(close, 14);
    lv_obj_add_event_cb(close, ai_gesture_cb, LV_EVENT_CLICKED, NULL);

    /* 状态栏（WiFi / 蓝牙 / Mic / 电量） */
    speaker_statusbar(scr_ai);

    /* 平台芯片行：豆包 / 千问（京东暂屏蔽），点击即时切换 */
    for(uint8_t i = 0; i < AI_PLATFORM_CNT; i++) {
        lv_obj_t * p = lv_obj_create(scr_ai);
        lv_obj_remove_style_all(p);
        lv_obj_set_size(p, 92, 30);
        lv_obj_align(p, LV_ALIGN_TOP_MID, (lv_coord_t)((int32_t)i * 100 - 50), 34);
        lv_obj_set_style_radius(p, 15, 0);
        lv_obj_set_style_bg_color(p, C_ROW, 0);
        lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(p, 1, 0);
        lv_obj_set_style_border_color(p, C_HL, 0);
        lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(p, 4);
        lv_obj_add_event_cb(p, ai_plat_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        press_feedback(p);

        lv_obj_t * l = lv_label_create(p);
        /* watch_20 子集缺少「千/问」等字，动态中文统一用 GB2312 一级字库 music_16 */
        lv_obj_set_style_text_font(l, &lv_font_music_16, 0);
        lv_obj_set_style_text_color(l, C_SUB, 0);
        lv_label_set_text(l, ai_plats[i].name);
        lv_obj_center(l);

        ai_plat_pill[i] = p;
        ai_plat_lbl[i]  = l;
    }

    /* 三圈涟漪 */
    for(uint8_t i = 0; i < 3; i++) {
        lv_obj_t * r = lv_obj_create(scr_ai);
        lv_obj_remove_style_all(r);
        lv_obj_set_size(r, 76, 76);
        lv_obj_align(r, LV_ALIGN_TOP_MID, 0, AI_CY - 38);
        lv_obj_set_style_radius(r, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(r, 2, 0);
        lv_obj_set_style_border_color(r, UI_ACCENT, 0);
        lv_obj_set_style_border_opa(r, 170, 0);
        lv_obj_set_style_transform_pivot_x(r, lv_pct(50), 0);
        lv_obj_set_style_transform_pivot_y(r, lv_pct(50), 0);
        lv_obj_clear_flag(r, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        ai_ripple[i] = r;
        ai_ripple_start(r, i * 860);
    }

    /* 中心圆核：蓝色渐变球 + 三条声波 */
    ai_core = lv_obj_create(scr_ai);
    lv_obj_remove_style_all(ai_core);
    lv_obj_set_size(ai_core, AI_CORE_D, AI_CORE_D);
    lv_obj_align(ai_core, LV_ALIGN_TOP_MID, 0, AI_CY - AI_CORE_D / 2);
    lv_obj_set_style_radius(ai_core, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ai_core, lv_color_hex(0x0A84FF), 0);
    lv_obj_set_style_bg_grad_color(ai_core, lv_color_hex(0x0551D0), 0);
    lv_obj_set_style_bg_grad_dir(ai_core, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(ai_core, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_color(ai_core, lv_color_hex(0x0A84FF), 0);
    lv_obj_set_style_shadow_width(ai_core, 26, 0);
    lv_obj_set_style_shadow_opa(ai_core, 120, 0);
    lv_obj_set_style_transform_pivot_x(ai_core, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(ai_core, lv_pct(50), 0);
    lv_obj_clear_flag(ai_core, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    static const lv_coord_t bar_h[3] = { 16, 26, 16 };
    for(uint8_t i = 0; i < 3; i++) {
        lv_obj_t * b = lv_obj_create(ai_core);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, 4, bar_h[i]);
        lv_obj_set_style_radius(b, 2, 0);
        lv_obj_set_style_bg_color(b, C_WHITE, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_align(b, LV_ALIGN_CENTER, (lv_coord_t)(i * 8) - 8, 0);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }

    /* 圆核轻微呼吸，让等待也有生命感 */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, ai_core);
    lv_anim_set_values(&a, 250, 262);
    lv_anim_set_time(&a, 1400);
    lv_anim_set_playback_time(&a, 1400);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a, ai_zoom_exec);
    lv_anim_start(&a);

    /* 状态：等待唤醒 / 在听 / 思考中 / 正在回答 */
    ai_state_lbl = lv_label_create(scr_ai);
    lv_obj_set_style_text_font(ai_state_lbl, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(ai_state_lbl, C_SUB, 0);
    lv_label_set_text(ai_state_lbl, "等待唤醒");
    lv_obj_align(ai_state_lbl, LV_ALIGN_TOP_MID, 0, AI_CY + 30);

    /* 思考三点 */
    for(uint8_t i = 0; i < 3; i++) {
        lv_obj_t * d = lv_obj_create(scr_ai);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 8, 8);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, C_WHITE, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_align(d, LV_ALIGN_TOP_MID, (lv_coord_t)((int32_t)i * 20 - 20), AI_CY + 52);
        lv_obj_add_flag(d, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        ai_dot[i] = d;
    }
    ai_dots_start();

    /* 一句回复（不做聊天历史） */
    ai_reply_lbl = lv_label_create(scr_ai);
    lv_obj_set_style_text_font(ai_reply_lbl, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(ai_reply_lbl, C_WHITE, 0);
    lv_obj_set_style_text_align(ai_reply_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(ai_reply_lbl, 256);
    lv_label_set_long_mode(ai_reply_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(ai_reply_lbl, "你好，我在");
    lv_obj_align(ai_reply_lbl, LV_ALIGN_TOP_MID, 0, AI_CY + 34);
    lv_obj_add_flag(ai_reply_lbl, LV_OBJ_FLAG_HIDDEN);

    /* 底部对话字幕面板：用户识别 1 行 + AI 回答 2 行（流式）；空态显示唤醒提示 */
    ai_sub_box = lv_obj_create(scr_ai);
    lv_obj_remove_style_all(ai_sub_box);
    lv_obj_set_size(ai_sub_box, 280, 66);
    lv_obj_align(ai_sub_box, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_style_radius(ai_sub_box, 12, 0);
    lv_obj_set_style_bg_color(ai_sub_box, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(ai_sub_box, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(ai_sub_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    ai_sub_user = lv_label_create(ai_sub_box);
    lv_obj_set_style_text_font(ai_sub_user, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(ai_sub_user, lv_color_hex(0x9AC8FF), 0);
    lv_obj_set_width(ai_sub_user, 268);
    lv_label_set_long_mode(ai_sub_user, LV_LABEL_LONG_DOT);
    lv_label_set_text(ai_sub_user, "");
    lv_obj_set_pos(ai_sub_user, 6, 1);
    lv_obj_add_flag(ai_sub_user, LV_OBJ_FLAG_HIDDEN);

    ai_sub_reply = lv_label_create(ai_sub_box);
    lv_obj_set_style_text_font(ai_sub_reply, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(ai_sub_reply, C_WHITE, 0);
    lv_obj_set_width(ai_sub_reply, 268);
    lv_obj_set_height(ai_sub_reply, 42);
    lv_label_set_long_mode(ai_sub_reply, LV_LABEL_LONG_WRAP);
    lv_label_set_text(ai_sub_reply, "");
    lv_obj_set_pos(ai_sub_reply, 6, 2);
    lv_obj_add_flag(ai_sub_reply, LV_OBJ_FLAG_HIDDEN);

    /* 唤醒词提示（原豆包页也有类似提示）；用 GB2312 字库，避免缺字乱码。
       放在字幕面板里：没有对话内容时居中显示 */
    ai_wake_hint = lv_label_create(ai_sub_box);
    lv_obj_set_style_text_font(ai_wake_hint, &lv_font_music_16, 0);
    lv_obj_set_style_text_color(ai_wake_hint, C_SUB, 0);
    lv_label_set_text(ai_wake_hint, "说“小杰小杰”或轻触说话");
    lv_obj_set_width(ai_wake_hint, 268);
    lv_obj_set_style_text_align(ai_wake_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(ai_wake_hint, LV_LABEL_LONG_WRAP);
    lv_obj_align(ai_wake_hint, LV_ALIGN_CENTER, 0, 0);

    ai_plat_apply();
    ai_set_state(AI_IDLE);
}

/**********************
 *      屏幕切换
 **********************/
#if WATCH_SHOT
static void wshot_save(const char * path, lv_img_dsc_t * dsc)
{
    FILE * f = fopen(path, "wb");
    if(f == NULL) return;

    const int32_t w = dsc->header.w;
    const int32_t h = dsc->header.h;
    const int32_t row = (w * 3 + 3) & ~3;
    const int32_t size = row * h;
    const uint32_t off = 54;

    uint8_t head[54];
    memset(head, 0, sizeof(head));
    head[0] = 'B'; head[1] = 'M';
    memcpy(&head[2], &(uint32_t){off + size}, 4);
    memcpy(&head[10], &off, 4);
    memcpy(&head[14], &(uint32_t){40}, 4);
    memcpy(&head[18], &w, 4);
    memcpy(&head[22], &h, 4);
    memcpy(&head[26], &(uint16_t){1}, 2);
    memcpy(&head[28], &(uint16_t){24}, 2);
    memcpy(&head[34], &size, 4);
    fwrite(head, 1, 54, f);

    uint8_t * line = malloc(row);
    for(int32_t y = h - 1; y >= 0; y--) {
        memset(line, 0, row);
        for(int32_t x = 0; x < w; x++) {
            lv_color_t c = *((lv_color_t *)dsc->data + y * w + x);
            line[x * 3 + 0] = c.ch.blue * 255 / 31;
            line[x * 3 + 1] = c.ch.green * 255 / 63;
            line[x * 3 + 2] = c.ch.red * 255 / 31;
        }
        fwrite(line, 1, row, f);
    }
    free(line);
    fclose(f);
}

static void wshot(const char * path)
{
    lv_refr_now(NULL);
    lv_img_dsc_t * snap = lv_snapshot_take(lv_scr_act(), LV_IMG_CF_TRUE_COLOR);
    if(snap) {
        wshot_save(path, snap);
        lv_snapshot_free(snap);
    }
}

/* 转场遮罩挂在 layer_top 上，单独抓这一层 */
static void wshot_top(const char * path)
{
    lv_refr_now(NULL);
    lv_img_dsc_t * snap = lv_snapshot_take(lv_layer_top(), LV_IMG_CF_TRUE_COLOR);
    if(snap) {
        wshot_save(path, snap);
        lv_snapshot_free(snap);
    }
}

static void zoom_shot_cb(lv_timer_t * t)
{
    lv_timer_del(t);
    wshot_top("w15_zoom.bmp");
    exit(0);
}

/* 抓「页面 + 顶层浮层」合成图：把 layer_top 的孩子临时挂到当前屏再拍 */
static void wshot_all(const char * path)
{
    lv_obj_t * top = lv_layer_top();
    lv_obj_t * scr = lv_scr_act();
    lv_obj_t * tmp[24];
    uint32_t  n = 0;

    while(lv_obj_get_child_cnt(top) > 0 && n < 24) {
        lv_obj_t * c = lv_obj_get_child(top, 0);
        tmp[n++] = c;
        lv_obj_set_parent(c, scr);
    }

    wshot(path);

    for(uint32_t i = 0; i < n; i++) {
        if(lv_obj_get_parent(tmp[i]) == scr) lv_obj_set_parent(tmp[i], top);
    }
}

static void wdump(wheel_t * w, const char * path)
{
    FILE * f = fopen(path, "w");
    if(f == NULL) return;
    fprintf(f, "cont w=%d h=%d pos=%d max=%d pitch=%d item_h=%d cnt=%u\n",
            (int)lv_obj_get_width(w->cont), (int)lv_obj_get_height(w->cont),
            (int)w->pos, (int)w->max_pos, (int)w->pitch, (int)w->item_h, (unsigned)w->cnt);
    for(uint16_t i = 0; i < w->cnt; i++) {
        lv_obj_t * it = lv_obj_get_child(w->cont, i);
        if(it == NULL) { fprintf(f, "  [%u] NULL\n", (unsigned)i); continue; }
        fprintf(f, "  [%u] x=%d y=%d w=%d h=%d zoom=%d opa=%d childs=%u\n", (unsigned)i,
                (int)lv_obj_get_x(it), (int)lv_obj_get_y(it),
                (int)lv_obj_get_width(it), (int)lv_obj_get_height(it),
                (int)lv_obj_get_style_transform_zoom(it, 0),
                (int)lv_obj_get_style_opa(it, 0),
                (unsigned)lv_obj_get_child_cnt(it));
    }
    fclose(f);
}

static void wshot_cb(lv_timer_t * t)
{
    static int step;
    lv_timer_del(t);
    fprintf(stderr, "[wshot] step=%d\n", step); fflush(stderr);

    switch(step++) {
    case 0: wshot("w1_boot.bmp"); break;
    case 1:
        lv_scr_load(scr_clock);
        /* 弹入动画起点是全透明，截图前停掉动画并落到终态 */
        if(clock_face[face_idx]) {
            lv_anim_del(clock_face[face_idx], NULL);
            lv_obj_set_style_opa(clock_face[face_idx], LV_OPA_COVER, 0);
            lv_obj_set_style_transform_zoom(clock_face[face_idx], 256, 0);
        }
        wshot("w2_clock.bmp");
        break;
    case 2:
        lv_scr_load(scr_apps);
        wshot("w3_pop.bmp");                 /* 刚进来的那一帧：弹入起点 */
        break;
    case 3:
        wshot("w3_apps.bmp");                /* 弹入结束后的常态 */
        break;
    case 4:
        /* 左滑翻到第 2 页：截图前必须让轨道直接落位，
         * 否则单帧 lerp 只走 78%，两侧图标会被屏边切一半。 */
        g_page        = 1;
        g_off_x       = (lv_coord_t)(-GRID_PAGE_W);
        g_page_target = (lv_coord_t)(-GRID_PAGE_W);
        g_anim_on     = false;
        for(uint8_t i = 0; i < APP_CNT; i++) g_gi[i].fresh = 1;
        grid_refresh();
        grid_dots_refresh();
        wshot("w4_apps_p2.bmp");
        break;
    case 5:
        /* 点右上角按钮切到轮盘风格 */
        g_mode = APPS_MODE_WHEEL;
        apps_apply_mode();
        wshot("w5_wheel.bmp");
        break;
    case 6:
        wheel_apps.pos = APP_PITCH * 5;
        wheel_update(&wheel_apps);
        wshot("w6_wheel_mid.bmp");
        break;
    case 7:
        lv_scr_load(scr_pair);
        wshot("w7_pair.bmp");
        break;
    case 8:
        pair_done_cb(NULL);
        wshot("w8_pair_ok.bmp");
        break;
    case 9:
        lv_scr_load(scr_music);
        wshot("w9_music.bmp");
        break;
    case 10:
        /* 旧豆包对话页已删除，w10 不再生成（历史截图保留在 preview） */
        break;
    case 11:
        lv_scr_load(scr_datetime);
        dt_sync();
        wshot("w11_datetime.bmp");
        break;
    case 12:
        ota_step = 3;
        lv_bar_set_value(ota_prog, 62, LV_ANIM_OFF);
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "正在下载 62%");
        ota_set_btn("下载中");
        lv_scr_load(scr_ota);
        wshot("w12_ota.bmp");
        break;
    case 13:
    case 14:
        /* 活动环 / 轮廓秒弧表盘已删除，这两步只留空以保持后续编号不变 */
        break;
    case 15:
        lv_scr_load(scr_cc);
        /* 弹入动画起点是 0，截图前直接落到终态 */
        for(uint8_t i = 0; i < CC_BTN_CNT; i++) {
            if(cc_btns[i].btn) {
                lv_anim_del(cc_btns[i].btn, cc_zoom_exec);
                lv_obj_set_style_transform_zoom(cc_btns[i].btn, 256, 0);
            }
        }
        wshot("w16_cc.bmp");
        break;
    case 16:
        lv_scr_load(scr_notif);
        /* 入场动画起点是透明+下移，截图前直接落到终态 */
        for(uint8_t i = 0; i < NOTIF_CNT; i++) {
            if(notif_card[i]) {
                lv_anim_del(notif_card[i], notif_card_exec);
                lv_obj_set_style_opa(notif_card[i], LV_OPA_COVER, 0);
                lv_obj_set_style_translate_y(notif_card[i], 0, 0);
            }
        }
        wshot("w17_notif.bmp");
        break;
    case 17:
        /* 表盘选择器已删除（用户要求去掉这个鸡肋小界面），保留 case 序号 */
        break;
    case 18:
        /* 表盘 2：双行数字 + 竖向秒条 */
        /* 先载屏：SCREEN_LOADED 会把当前表盘 opa 归 0 起弹入动画，
         * 必须先落在 screen loaded 之后再切脸，否则截图落在全透明起点。 */
        lv_scr_load(scr_clock);
        face_show(1, false);
        wshot("w15_face_dual.bmp");
        /* 表盘 3：指针盘 */
        face_show(2, false);
        wshot("w15_face_analog.bmp");
        break;
    case 19:
        /* 充电中：62% 绿环 */
        lv_scr_load(scr_charge);
        charge_set_low(false);
        wshot("w20_charge.bmp");
        break;
    case 20:
        /* 低电量：8% 红环闪烁 */
        charge_set_low(true);
        wshot("w21_charge_low.bmp");
        break;
    case 21:
        /* 阶段 1 基础设施验收：状态栏 + 轻浮条 + 音量浮层 */
        lv_scr_load(scr_clock);
        ui_st.vol = 62;
        ui_st.batt_pct = 18;
        ui_st.mic_muted = true;
        ui_st.wifi_ok = true;
        ui_st.bt_ok = false;
        speaker_statusbar_refresh();
        speaker_toast("电量低，请充电");
        speaker_volume_overlay();
        wshot_all("w22_infra.bmp");
        break;
    case 22:
        /* 阻断确认弹窗 */
        speaker_confirm("恢复出厂设置", "确定要清除 Wi-Fi 和所有设置？\n此操作不可撤销", NULL);
        wshot_all("w23_confirm.bmp");
        break;
    case 23:
        /* 阶段 2 验收：待机主页（状态栏 + 小闹钟图标 + 正常电量） */
        speaker_dialog_close();
        ui_st.vol       = 62;
        ui_st.batt_pct  = 62;
        ui_st.charging  = false;
        ui_st.mic_muted = false;
        ui_st.wifi_ok   = true;
        ui_st.bt_ok     = true;
        ui_st.alarm_on  = true;
        speaker_statusbar_refresh();
        lv_scr_load(scr_clock);
        face_show(0, false);
        clock_refresh();
        wshot("w24_home.bmp");
        break;
    case 24:
        /* 阶段 2 验收：低电量红色电池 + 浮条 */
        ui_st.batt_pct = 12;
        speaker_statusbar_refresh();
        speaker_toast("电量低，请充电");
        wshot_all("w25_lowbat.bmp");
        break;
    case 25:
        /* 阶段 3 验收：蓝牙音乐页（右上【蓝牙】标签 + 状态栏 + 控制区） */
        ui_st.wifi_ok  = true;
        ui_st.bt_ok    = true;
        ui_st.batt_pct = 62;
        ui_st.charging = false;
        ui_st.mic_muted = false;
        mus_playing = true;
        music_enter(UI_SRC_BT);
        mus_total = MUS_LEN;
        mus_pos = 42;
        if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PAUSE);
        mus_refresh();
        mus_ctrl_show();
        wshot("w26_music_bt.bmp");
        break;
    case 26:
        /* 阶段 3 验收：在线音乐页（右上【在线】标签） */
        music_enter(UI_SRC_ONLINE);
        mus_total = MUS_LEN;
        mus_pos = 118;
        mus_refresh();
        mus_ctrl_show();
        wshot("w27_music_online.bmp");
        break;
    case 27:
        /* 阶段 4 验收：AI 收音（波纹扩散 + 「在听」） */
        ui_st.mic_muted = false;
        speaker_statusbar_refresh();
        lv_scr_load(scr_clock);
        watch_ui_ai_open();
        if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
        wshot("w28_ai_listen.bmp");
        /* 平台即时切换：千问（京东暂屏蔽） */
        ai_platform = 1;
        ai_plat_apply();
        ai_set_state(AI_LISTEN);
        if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
        wshot("w28c_ai_qwen.bmp");
        ai_platform = 0;
        ai_plat_apply();
        ai_set_state(AI_LISTEN);
        if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
        break;
    case 28:
        /* 阶段 4 验收：思考三点 */
        ai_set_state(AI_THINK);
        if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
        wshot("w29_ai_think.bmp");
        break;
    case 29:
        /* 阶段 4 验收：一句回复 */
        ai_set_state(AI_REPLY);
        if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
        wshot("w30_ai_reply.bmp");
        break;
    case 30:
        /* 阶段 4 验收：Mic 静音 → 只弹 toast，不进对话页 */
        if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
        ai_prev = NULL;
        ai_preempted = 0;
        ui_st.mic_muted = true;
        lv_scr_load(scr_clock);          /* 截图用直接切屏，避免转场动画干扰 */
        if(clock_face[face_idx]) {       /* 停掉表盘弹入动画，落到终态 */
            lv_anim_del(clock_face[face_idx], NULL);
            lv_obj_set_style_opa(clock_face[face_idx], LV_OPA_COVER, 0);
            lv_obj_set_style_transform_zoom(clock_face[face_idx], 256, 0);
        }
        speaker_statusbar_refresh();
        watch_ui_ai_open();              /* 静音态：只弹提示，不进入收音 */
        wshot_all("w31_ai_mute.bmp");
        break;
    case 31:
        /* 阶段 5 验收：闹钟列表（3 条 + 新增） */
        ui_st.mic_muted = false;             /* 清掉上一张的静音态 */
        speaker_statusbar_refresh();
        alarm_from_settings = 1;
        alarm_list_refresh();
        lv_scr_load(scr_alarm);
        wshot("w32_alarm_list.bmp");
        break;
    case 32:
        /* 阶段 5 验收：闹钟编辑（时/分滚轮 + 重复/铃声 + 开关） */
        alarm_edit_open(1);
        lv_scr_load(scr_alarm_edit);
        wshot("w33_alarm_edit.bmp");
        break;
    case 33:
        /* 阶段 5 验收：铃声选择（第 3 项打勾） */
        ed_ring = 2;
        ring_check_style();
        lv_scr_load(scr_ring);
        wshot("w34_ring.bmp");
        break;
    case 34:
        /* 阶段 5 验收：到点响铃（抢占播放 + 停止/稍后再响） */
        alarm_ring_idx = 0;
        alarm_ring_open();
        lv_scr_load(scr_alarm_ring);
        alarm_ring_prev = NULL;              /* 截图模式不回到音乐页 */
        wshot("w35_alarm_ring.bmp");
        break;
    case 35:
        /* 阶段 6 验收：设置主页（8 组） */
        alarm_ring_prev = NULL;
        ui_st.mic_muted = false;
        speaker_statusbar_refresh();
        wheel_set.pos = SET_PITCH * 2;   /* 第 3 项居中，露出上下相邻项 */
        wheel_set.drag = 0;
        wheel_update(&wheel_set);
        settings_value_refresh();
        lv_scr_load(scr_settings);
        wshot("w36_settings.bmp");
        break;
    case 36:
        /* 阶段 6 验收：蓝牙子页 */
        bt_conn_idx = 0;
        bt_refresh();
        lv_scr_load(scr_bt);
        wshot("w37_bt.bmp");
        break;
    case 37:
        /* 阶段 6 验收：Wi-Fi 列表 */
        wifi_refresh();
        lv_scr_load(scr_wifi);
        wshot("w38_wifi_list.bmp");
        break;
    case 38:
        /* 阶段 6 验收：Wi-Fi 密码键盘（已输入 10 位，末位明文） */
        lv_snprintf(wifi_cur_ssid, sizeof(wifi_cur_ssid), "%s", "TP-LINK_8821");
        if(wifi_pass_title) lv_label_set_text(wifi_pass_title, wifi_cur_ssid);
        lv_snprintf(wifi_pass_buf, sizeof(wifi_pass_buf), "%s", "home5g2024");
        wifi_pass_len = (uint8_t)strlen(wifi_pass_buf);
        wifi_kb_layer = 0;
        wifi_kb_caps  = 0;
        wifi_text_refresh();
        wifi_kb_apply();
        lv_scr_load(scr_wifi_pass);
        wshot("w39_wifi_pass.bmp");
        /* 大键键盘：字母第二页 / 数字符号页 */
        wifi_kb_layer = 1;
        wifi_kb_apply();
        wshot("w39b_wifi_pass_nz.bmp");
        wifi_kb_layer = 2;
        wifi_kb_apply();
        wshot("w39c_wifi_pass_123.bmp");
        wifi_kb_layer = 0;
        wifi_kb_apply();
        break;
    case 39:
        /* 阶段 6 验收：Wi-Fi 连接成功（绿勾，2s 自动返回） */
        if(wifi_pass_title) lv_label_set_text(wifi_pass_title, wifi_cur_ssid);
        wifi_st = 1;
        wifi_state_apply();
        lv_scr_load(scr_wifi_state);
        wshot("w40_wifi_ok.bmp");
        break;
    case 40:
        /* 阶段 6 验收：Wi-Fi 连接失败 */
        wifi_st = 2;
        wifi_state_apply();
        lv_scr_load(scr_wifi_state);
        wshot("w41_wifi_fail.bmp");
        break;
    case 41:
        /* 阶段 7 验收：OTA 更新成功（绿勾 + 已是最新版本） */
        ota_step = 4;
        ota_state_apply();
        lv_scr_load(scr_ota);
        wshot("w42_ota_ok.bmp");
        break;
    case 42:
        /* 阶段 7 验收：OTA 更新失败（保留原版本，可重试） */
        ota_step = 5;
        ota_state_apply();
        lv_scr_load(scr_ota);
        wshot("w43_ota_fail.bmp");
        break;
    case 43:
        /* 阶段 7 验收：设置页触发「恢复出厂」阻断式确认弹窗 */
        lv_scr_load(scr_settings);
        speaker_confirm("恢复出厂设置", "确定要清除 Wi-Fi、蓝牙配对和所有设置并重启？\n此操作不可撤销", factory_reset_cb);
        wshot_all("w44_factory_confirm.bmp");
        speaker_dialog_close();              /* 清掉弹窗，避免影响后续 case */
        break;
    case 44:
        /* 圆形放大转场：抓放大途中的一帧（此回调内会 exit，必须放最后） */
        lv_scr_load(scr_apps);
        if(g_gi[0].obj) zoom_reveal(g_gi[0].obj, apps[0].c1, NULL);
        lv_timer_create(zoom_shot_cb, 150, NULL);
        break;
    default:
        exit(0);        /* 抓完自动退出，方便脚本批量跑 */
    }

    lv_timer_create(wshot_cb, 900, NULL);
}
#endif

/**********************
 *   唤醒词：KWS 回调置位，LVGL 定时器里安全地切页/开麦
 **********************/
void watch_ui_wake_word_detected(void)
{
    wake_word_req = 1;
}

/* ---- 本地唤醒词模型的内置免唤醒指令词（JLKWS ret 4..10） ----
   纯端侧执行、不依赖网络：播放音乐/暂停播放/增大音量/减小音量/上一首/下一首。
   回调运行在 KWS 任务里只置位，真正动作在 wake_poll_cb（LVGL 任务）执行。 */
static volatile uint8_t wake_cmd_req;

void app_wake_word_cmd(int ret)
{
    if(ret >= 4 && ret <= 10) {
        wake_cmd_req = (uint8_t)ret;
    }
}

/* ---- 端侧语音互动气泡（非 AI 页面喊“小杰小杰”时弹出，不跳 AI 对话） ----
   气泡显示期间 KWS 继续运行：可继续说本地指令词（播放/暂停/音量/上下首）；
   点气泡才进入云端 AI 对话（“小杰同学”也直接进云端对话）。 */
static lv_obj_t *local_bubble;
static lv_obj_t *local_bubble_lbl;
static lv_timer_t *local_bubble_tmr;

static void local_bubble_hide_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);
    local_bubble_tmr = NULL;
    if(local_bubble) lv_obj_add_flag(local_bubble, LV_OBJ_FLAG_HIDDEN);
    /* 气泡超时结束：恢复唤醒时暂停的音乐 */
    local_media_resume_after_wake();
}

static void watch_ui_local_bubble_hide(void)
{
    if(local_bubble_tmr) {
        lv_timer_del(local_bubble_tmr);
        local_bubble_tmr = NULL;
    }
    if(local_bubble) lv_obj_add_flag(local_bubble, LV_OBJ_FLAG_HIDDEN);
}

static void local_bubble_click_cb(lv_event_t * e)
{
    lv_event_stop_bubbling(e);
    local_wake_media_paused = 0;    /* 进入 AI 对话：不恢复暂停的音乐 */
    watch_ui_local_bubble_hide();
    if(ota_step_busy() || power_key_is_user_off()) return;
    ai_wake_start = 1;
    watch_ui_ai_open();
}

static void watch_ui_local_bubble_show(const char *txt, uint32_t ms)
{
    if(!txt) return;
    if(screen_off) return;      /* 息屏时只在后台执行动作，不弹气泡 */

    if(local_bubble == NULL) {
        local_bubble = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(local_bubble);
        lv_obj_set_style_bg_color(local_bubble, C_ROW, 0);
        lv_obj_set_style_bg_opa(local_bubble, LV_OPA_90, 0);
        lv_obj_set_style_radius(local_bubble, 18, 0);
        lv_obj_set_style_border_width(local_bubble, 1, 0);
        lv_obj_set_style_border_color(local_bubble, C_ACCENT, 0);
        lv_obj_set_style_border_opa(local_bubble, 170, 0);
        lv_obj_set_style_pad_hor(local_bubble, 12, 0);
        lv_obj_set_style_pad_ver(local_bubble, 7, 0);
        lv_obj_clear_flag(local_bubble, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(local_bubble, LV_OBJ_FLAG_CLICKABLE);

        local_bubble_lbl = lv_label_create(local_bubble);
        lv_obj_set_style_text_font(local_bubble_lbl, &lv_font_music_16, 0);
        lv_obj_set_style_text_color(local_bubble_lbl, C_WHITE, 0);
        lv_obj_set_style_text_align(local_bubble_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(local_bubble_lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(local_bubble_lbl, 202);
        lv_obj_center(local_bubble_lbl);
        lv_obj_add_event_cb(local_bubble, local_bubble_click_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_add_flag(local_bubble, LV_OBJ_FLAG_HIDDEN);
    }
    label_set_text_if_changed(local_bubble_lbl, txt);
    lv_obj_set_size(local_bubble, 226, LV_SIZE_CONTENT);
    lv_obj_align(local_bubble, LV_ALIGN_BOTTOM_MID, 0, -14);
    lv_obj_clear_flag(local_bubble, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(local_bubble);

    if(local_bubble_tmr) lv_timer_del(local_bubble_tmr);
    local_bubble_tmr = lv_timer_create(local_bubble_hide_cb, ms, NULL);
}

/* 唤醒小杰时先把正在播放的音乐（SD/蓝牙）暂停，避免喇叭声音影响本地语音交互；
   气泡超时消失或执行了非“暂停播放”的指令后自动恢复播放 */
static void local_media_pause_for_wake(void)
{
    if(local_wake_media_paused) return;
    if(bt_call_active()) return;
    if(ui_st.src == UI_SRC_SD && sd_music_active() && sd_music_is_playing()) {
        sd_music_set_playing(0);
        mus_playing = false;
        if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PLAY);
        music_focus_sync();
        local_wake_media_paused = 1;
    } else if(ui_st.src == UI_SRC_BT && bt_switch_on && get_total_connect_dev() > 0 && mus_playing) {
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PAUSE, 0, NULL);
        mus_cmd_pending = 1;
        mus_cmd_target  = 0;
        mus_cmd_tick    = lv_tick_get();
        mus_playing = false;
        if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PLAY);
        music_focus_sync();
        local_wake_media_paused = 2;
    }
}

static void local_media_resume_after_wake(void)
{
    uint8_t src = local_wake_media_paused;

    local_wake_media_paused = 0;
    if(!src) return;
    if(bt_call_active()) return;
    if(src == 1 && ui_st.src == UI_SRC_SD && sd_music_active()) {
        sd_music_set_playing(1);
        mus_playing = sd_music_is_playing() ? true : false;
        if(mus_play_sym) lv_label_set_text(mus_play_sym, mus_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        music_focus_sync();
    } else if(src == 2 && ui_st.src == UI_SRC_BT && bt_switch_on && get_total_connect_dev() > 0) {
        if(!bt_music_channel_enabled()) bt_music_set_channel(1);
        user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PLAY, 0, NULL);
        mus_cmd_pending = 1;
        mus_cmd_target  = 1;
        mus_cmd_tick    = lv_tick_get();
        mus_bt_pos_tick = lv_tick_get();
        mus_bt_req_schedule(350);
        mus_playing = true;
        if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PAUSE);
        music_focus_sync();
    }
}

static void watch_ui_local_cmd(uint8_t ret)
{
    const bool call_busy = bt_call_active() || audio_focus_top() == AUDIO_FOCUS_CALL;
    const bool bt_on = (bt_switch_on && get_total_connect_dev() > 0);

    printf("WATCH_UI: local voice cmd ret=%u\n", (unsigned)ret);

    switch(ret) {
    case 7:     /* 增大音量 */
    case 8:     /* 减小音量 */
        speaker_volume_step(ret == 7 ? 5 : -5);
        break;

    case 4:     /* 播放音乐 */
        if(call_busy) break;
        if(ui_st.src == UI_SRC_SD && sd_music_active()) {
            /* SD 当前曲目续播 */
            sd_music_set_playing(1);
            mus_playing = sd_music_is_playing() ? true : false;
            if(mus_play_sym) lv_label_set_text(mus_play_sym, mus_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
            mus_source_apply();
            mus_refresh();
            music_focus_sync();
            watch_ui_screen_wake();
            music_open();
            watch_ui_local_bubble_show("播放音乐", 1500);
        } else if(ui_st.src == UI_SRC_BT && bt_on && bt_music_channel_enabled()) {
            /* 蓝牙音频通道已开：直接发 AVRCP PLAY */
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PLAY, 0, NULL);
            mus_cmd_pending = 1;
            mus_cmd_target  = 1;
            mus_cmd_tick    = lv_tick_get();
            mus_bt_pos_tick = lv_tick_get();
            mus_bt_req_schedule(350);
            mus_playing = true;
            if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PAUSE);
            music_focus_sync();
            watch_ui_screen_wake();
            music_open();
            watch_ui_local_bubble_show("播放音乐", 1500);
        } else if(bt_on) {
            watch_ui_screen_wake();
            music_enter(UI_SRC_BT);     /* 打开蓝牙通道+播放页并 PLAY */
            watch_ui_local_bubble_show("播放音乐", 1500);
        } else if(sd_media_ready()) {
            watch_ui_screen_wake();
            music_enter(UI_SRC_SD);     /* 有 SD 卡就播 SD 音乐 */
            watch_ui_local_bubble_show("播放音乐", 1500);
        }
        break;

    case 5:     /* 暂停播放 */
        if(call_busy) break;
        if(ui_st.src == UI_SRC_SD && sd_music_active() && sd_music_is_playing()) {
            sd_music_set_playing(0);
            mus_playing = false;
            if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PLAY);
            music_focus_sync();
            watch_ui_local_bubble_show("已暂停", 1500);
        } else if(ui_st.src == UI_SRC_BT && bt_on && mus_playing) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PAUSE, 0, NULL);
            mus_cmd_pending = 1;
            mus_cmd_target  = 0;
            mus_cmd_tick    = lv_tick_get();
            mus_playing = false;
            if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PLAY);
            music_focus_sync();
            watch_ui_local_bubble_show("已暂停", 1500);
        }
        break;

    case 9:     /* 上一首 */
    case 10:    /* 下一首 */
        {
            int8_t dir = (ret == 10) ? 1 : -1;
            if(call_busy) break;
            if(ui_st.src == UI_SRC_BT && bt_on) {
                user_send_cmd_prepare((dir > 0) ? USER_CTRL_AVCTP_OPID_NEXT
                                                : USER_CTRL_AVCTP_OPID_PREV,
                                      0, NULL);
                mus_bt_req_retry = 1;
                mus_bt_req_schedule(500);
                watch_ui_local_bubble_show(dir > 0 ? "下一首" : "上一首", 1500);
            } else if(ui_st.src == UI_SRC_SD && sd_music_active()) {
                int r = (dir > 0) ? sd_music_next() : sd_music_prev();
                if(r == 0) {
                    mus_playing = sd_music_is_playing() ? true : false;
                    mus_total = sd_music_duration();
                    mus_pos = sd_music_position();
                    if(mus_play_sym) lv_label_set_text(mus_play_sym, mus_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
                    mus_source_apply();
                    mus_refresh();
                    music_focus_sync();
                    watch_ui_local_bubble_show(dir > 0 ? "下一首" : "上一首", 1500);
                }
            }
        }
        break;

    default:
        break;
    }

    /* 唤醒时暂停的音乐：除“暂停播放”外，执行完指令后恢复播放（音量调整能立刻听到，
       切歌后继续放）；“暂停播放”则保持暂停 */
    if(ret == 5) {
        local_wake_media_paused = 0;
    } else if(local_wake_media_paused) {
        local_media_resume_after_wake();
    }
}

/* jlkws 唤醒词回调（运行在 KWS 任务里）：只置位，不直接碰 LVGL */
void app_wake_word_detected(int ret)
{
#if CONFIG_STORY_KWS_LEVEL_LOG
    printf("WATCH_UI: wake callback ret=%d\n", ret);
#else
    (void)ret;
#endif
    wake_word_req = 1;
}

static void wake_poll_cb(lv_timer_t * t)
{
    (void)t;
    /* 恢复出厂清理/重启期间不再拉起 AI、KWS 或 WiFi 扫描 */
    if(factory_reset_busy) return;

    /* 本地内置指令词（播放/暂停/音量/上下首）：纯端侧执行，不依赖网络 */
    if(wake_cmd_req) {
        uint8_t cmd = wake_cmd_req;
        wake_cmd_req = 0;
        if(!ota_step_busy()) {
            watch_ui_local_cmd(cmd);
        }
    }

    /* 对话页提示同步 KWS 实际状态：模型没起来时明确显示未就绪，便于现场判断 */
    if(ai_wake_hint) {
        static uint8_t hint_on = 0xFF;
        uint8_t on = (app_kws_running && aisp_is_ready() && !ui_st.mic_muted) ? 1 : 0;
        if(on && ai_state == AI_IDLE && !aisp_is_enc_open()) on = 0;
        if(on != hint_on) {
            hint_on = on;
            lv_label_set_text(ai_wake_hint,
                              on ? "说“小杰小杰”或轻触说话"
                                 : "唤醒词未就绪，轻触说话");
            lv_obj_set_style_text_color(ai_wake_hint, on ? C_SUB : C_ORANGE, 0);
        }
    }

    lv_obj_t * act = lv_scr_act();

    /* USB 供电下长按关机/开机：按息屏处理，重新开机后尽快整屏重绘并点亮背光 */
    if(power_key_is_user_off()) {
        if(!screen_user_off_seen) {
            screen_user_off_seen = 1;
            /* 关机时若正在闹钟响铃：停铃声、退掉响铃页，重新开机回原页面 */
            if(lv_scr_act() == scr_alarm_ring) alarm_ring_leave();
            else                                alarm_sound_stop();
            if(screen_off && (screen_music_kept || screen_call_kept)) {
                /* 已息屏且在后台播放音乐/通话：主动关机需要把外设一并关停 */
                screen_music_stop();
                screen_music_kept = 0;
                screen_call_kept = 0;
                if(!ota_step_busy()) {
                    if(bt_switch_on && get_call_status() == BT_CALL_HANGUP) {
                        bt_connection_disable();
                        bt_off_by_screen = 1;
                    }
                    screen_modules_off = 1;
                    thread_fork("scr_off", 12, 4096, 0, NULL, screen_off_worker_task, NULL);
                }
            } else {
                screen_enter_off();
            }
        }
    } else if(screen_user_off_seen) {
        screen_user_off_seen = 0;
        watch_ui_screen_wake();
    }

    /* 单击电源键：亮屏进入息屏，息屏时唤醒（类似手机电源键；长按 3s 关机由板级状态机处理） */
    if(power_key_take_short_click()) {
        if(!power_key_is_user_off()) {
            if(screen_off) watch_ui_screen_wake();
            else           screen_enter_off();
        }
    }

    const int call_busy = (get_call_status() != BT_CALL_HANGUP);

    if(!wake_word_req) {
        /* 升级期间不要重开/恢复 KWS，避免占 CPU 和 MIC */
        if(ota_step_busy()) return;
        /* 允许 KWS 运行的条件：没静音、没被上层挂起、不在通话中；对话页只在静止等待时跑 */
        const int kws_can_run = !call_busy && !ui_st.mic_muted && !ai_kws_suspended &&
                                (act != scr_ai || (ai_real && ai_state == AI_IDLE));
        /* 对齐旧豆包页 wf_wake_poll：空闲时周期性 aisp_resume()（幂等），
           防止被其他模块 suspend 后一直不再开麦。对话页内由 ai_voice_poll_cb 管。 */
        /* 开机动画结束后：open 失败或模型没起来时自动重试 */
        if(kws_can_run && act != scr_boot && (!app_kws_running || !aisp_is_ready())) {
            kws_ensure_open();
        }
        if(kws_can_run && app_kws_running && aisp_is_ready()) {
            aisp_resume();
        }
        return;
    }
    wake_word_req = 0;

    /* 已关机（USB 供电时 MCU 仍在跑）不响应唤醒；通话中不抢页面/麦克风 */
    if(power_key_is_user_off()) return;
    if(call_busy) return;
    /* OTA 检查/下载/等待重启期间不响应唤醒（其余页面全部可唤醒：小助手随身） */
    if(ota_step_busy()) return;
    watch_ui_screen_wake();

    if(act == NULL || act == scr_boot) return;
    if(act == scr_alarm_ring) {
        /* 闹钟响铃中唤醒：先停铃声、退响铃页，再弹本地气泡 */
        alarm_ring_leave();
        local_media_pause_for_wake();
        watch_ui_local_bubble_show("我在，请说\n说指令或点我对话", 4000);
        return;
    }

    if(act == scr_ai) {
        /* AI 页内唤醒：静止等待时直接开始一轮云端收音（播提示音）；听/思考/回答中忽略 */
        if(ai_real && ai_state == AI_IDLE) ai_request_listen(1);
        return;
    }

    /* 非 AI 页面（表盘/设置/音乐/配网等）：唤醒不跳 AI 对话页也不跳配网页，
       只弹端侧语音气泡；KWS 继续监听本地指令词（播放/暂停/音量±/上下首），
       点气泡才进入云端 AI 对话。不依赖唤醒词返回值映射，两个唤醒词行为一致。 */
#if CONFIG_STORY_KWS_LEVEL_LOG
    printf("WATCH_UI: wake word -> local bubble (scr=%p)\n", (void *)act);
#endif
    local_media_pause_for_wake();
    watch_ui_local_bubble_show("我在，请说\n说指令或点我对话", 4000);
}

/**********************
 *   息屏省电：3 分钟无操作关背光/停刷新，双击触摸或唤醒词点亮
 **********************/
/* 息屏期间关掉 LVGL 标脏与背光，不再渲染/推屏省电；KWS 与触摸轮询线程保持运行，
   保证双击触摸点亮和“小杰”语音唤醒可用。 */
static void screen_invalidate_all(void)
{
    lv_obj_t * scr = lv_scr_act();
    if(scr == NULL) return;
    lv_obj_invalidate(scr);
}

/* 当前是否有真实音乐在播放（SD 本地 / 蓝牙 A2DP）；暂停态不算，允许息屏正常断开 */
static int screen_music_is_playing(void)
{
    if(ui_st.src == UI_SRC_SD) {
        return sd_music_is_playing() ? 1 : 0;
    }
    if(ui_st.src == UI_SRC_BT) {
        return (mus_playing && get_total_connect_dev() > 0 &&
                bt_music_channel_enabled()) ? 1 : 0;
    }
    return 0;
}

/* 当前是否有蓝牙来电/通话：息屏时不能断开蓝牙连接，否则正在打的电话会掉 */
static int screen_bt_call_active(void)
{
    return (get_call_status() != BT_CALL_HANGUP) ||
           call_ringing ||
           audio_focus_has(AUDIO_FOCUS_CALL);
}

/* 息屏暂停的非必需 LVGL 定时器（保留 wake_poll_cb 唤醒检测 / clock_tick_cb 闹钟与低电保护 /
   call_poll_cb 通话状态；息屏保持播放音乐或通话时保留 bt_status_tmr 同步业务状态） */
static void screen_timers_pause(void)
{
    if(photo_poll_tmr)  lv_timer_pause(photo_poll_tmr);
    if(wifi_status_tmr) lv_timer_pause(wifi_status_tmr);
    if(bt_status_tmr && !screen_music_kept && !screen_call_kept) lv_timer_pause(bt_status_tmr);
    if(sd_status_tmr)   lv_timer_pause(sd_status_tmr);
    if(idle_check_tmr)  lv_timer_pause(idle_check_tmr);
    if(mus_tick_tmr)    lv_timer_pause(mus_tick_tmr);
    if(charge_poll_tmr) lv_timer_pause(charge_poll_tmr);
    if(sdf_poll_tmr)    lv_timer_pause(sdf_poll_tmr);
    if(phone_poll_tmr)  lv_timer_pause(phone_poll_tmr);
    if(sw_poll_tmr)     lv_timer_pause(sw_poll_tmr);
    if(ai_poll_tmr)     lv_timer_pause(ai_poll_tmr);
    /* OTA 轮询在升级过程中不能停，否则进度/完成事件不处理 */
    if(ota_poll_tmr && !ota_step_busy()) lv_timer_pause(ota_poll_tmr);
}

static void screen_timers_resume(void)
{
    if(photo_poll_tmr)  lv_timer_resume(photo_poll_tmr);
    if(wifi_status_tmr) lv_timer_resume(wifi_status_tmr);
    if(bt_status_tmr)   lv_timer_resume(bt_status_tmr);
    if(sd_status_tmr)   lv_timer_resume(sd_status_tmr);
    if(idle_check_tmr)  lv_timer_resume(idle_check_tmr);
    if(mus_tick_tmr)    lv_timer_resume(mus_tick_tmr);
    if(charge_poll_tmr) lv_timer_resume(charge_poll_tmr);
    if(sdf_poll_tmr)    lv_timer_resume(sdf_poll_tmr);
    if(phone_poll_tmr)  lv_timer_resume(phone_poll_tmr);
    if(sw_poll_tmr)     lv_timer_resume(sw_poll_tmr);
    if(ai_poll_tmr)     lv_timer_resume(ai_poll_tmr);
    if(ota_poll_tmr)    lv_timer_resume(ota_poll_tmr);
}

/* 息屏停音乐：SD 本地播放与蓝牙 A2DP 都停，释放音频焦点；
   提示音/闹钟/来电不属于音乐，不受影响。 */
static void screen_music_stop(void)
{
    if(sd_music_active()) {
        int idx = sd_music_current_index();
        if(idx >= 0) sd_last_music_idx = idx;
    }
    sd_music_release();

    if(bt_music_channel_enabled()) {
        if(ui_st.src == UI_SRC_BT && get_total_connect_dev() > 0) {
            user_send_cmd_prepare(USER_CTRL_AVCTP_OPID_PAUSE, 0, NULL);
        }
        bt_music_set_channel(0);
    }
    if(mus_sync_tmr) {
        lv_timer_del(mus_sync_tmr);
        mus_sync_tmr = NULL;
    }
    if(mus_bt_req_tmr) {
        lv_timer_del(mus_bt_req_tmr);
        mus_bt_req_tmr = NULL;
    }
    if(mus_ctrl_tmr) {
        lv_timer_del(mus_ctrl_tmr);
        mus_ctrl_tmr = NULL;
    }
    mus_cmd_pending = 0;
    mus_playing = false;
    music_focus_paused = 0;
    if(music_focus_held) {
        music_focus_held = 0;
        audio_focus_release(AUDIO_FOCUS_MUSIC);
    }
    if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PLAY);
}

/* 息屏把 AI 状态收回静止等待；云端 WS 挂起由 worker 线程完成（blocking），
   云端真正关麦后再更新 KWS（见 screen_off_worker_task）。 */
static void screen_ai_quiesce(void)
{
    if(!ai_real) return;
    ai_talking = 0;
    ai_listen_beep = 0;
    if(ai_auto_tmr) {
        lv_timer_del(ai_auto_tmr);
        ai_auto_tmr = NULL;
    }
    if(ai_state != AI_IDLE) ai_set_state(AI_IDLE);
}

/* 息屏清理线程：story_voice_suspend 会等云端 agent 退出（最长约 2.4s），
   SD 卸载也可能阻塞，不能放在 LVGL 任务里同步执行。 */
static void screen_off_worker_task(void *p)
{
    (void)p;
    if(!screen_off) return;

    story_voice_suspend();

    if(screen_off) {
        /* 等相册解码/目录扫描结束：息屏后 worker 不再开新活，拿到 photo_dec_lock
           即说明旧解码已退出；断电期间继续持锁，防止 worker 恰好此时开始新解码 */
        photo_dec_lock_pend();
        for (int i = 0; i < 200 && sdf_scan_busy; i++) {
            msleep(10);
        }
        if(screen_off) sd_media_power_off();
        photo_dec_lock_post();
        /* 云端挂起/关麦完成后再恢复本地 KWS（息屏仍要语音唤醒） */
        if(ai_real) ai_kws_resume();
        return;
    }
    /* 挂起期间已唤醒：补一次 resume，避免云端留在 suspended */
    if(screen_ai_was_active) story_voice_resume();
    if(ai_real) ai_kws_resume();
}

/* 唤醒后延迟重新上电 SD（放到独立线程，先让首帧亮屏） */
static void screen_sd_wake_task(void *p)
{
    (void)p;
    msleep(300);
    if(screen_off) return;
    if(!sd_media_is_powered_off()) return;
    sd_media_reprobe();
}

static void screen_enter_off(void)
{
    if(screen_off) return;
    screen_off = 1;
    screen_wake_bl_pending = 0;
    screen_ai_was_active = (ai_real && lv_scr_act() == scr_ai) ? 1 : 0;
    /* 客户要求：息屏时如果正在播放音乐（SD/蓝牙）或有蓝牙通话，不能打断，
       只有无播放/无通话时才做外设关停；用户主动长按关机时仍然停音乐/关外设 */
    screen_music_kept = (uint8_t)(!power_key_is_user_off() && screen_music_is_playing());
    screen_call_kept  = (uint8_t)(!power_key_is_user_off() && screen_bt_call_active());

    lv_disp_t * d = lv_disp_get_default();
    if(d != NULL) {
        /* 先清掉待刷新脏区，再关掉标脏/刷新定时器：息屏后屏幕状态在唤醒时整屏重绘 */
        _lv_inv_area(d, NULL);
        lv_disp_enable_invalidation(d, false);
        if(d->refr_timer) lv_timer_pause(d->refr_timer);
    }

    ai_bg_pause();
    lcd_bl_pinstate(0);
    lcd_sleep_control(1);       /* display off + TE off + sleep in，停面板扫描/TE 中断 */

    spt5113c_set_low_power(1);  /* 触摸轮询 10ms -> 30ms（双击唤醒窗口足够） */
    lv_anim_pause_all(true);    /* 暂停全部 LVGL 动画（含隐藏页面的无限动画） */
    screen_timers_pause();

    if(!screen_music_kept && !screen_call_kept) {
        screen_music_stop();
    }
    screen_ai_quiesce();

    if(!ota_step_busy() && !screen_music_kept && !screen_call_kept) {
        if(bt_switch_on && get_call_status() == BT_CALL_HANGUP) {
            bt_connection_disable();
            bt_off_by_screen = 1;
        }
        screen_modules_off = 1;
        thread_fork("scr_off", 12, 4096, 0, NULL, screen_off_worker_task, NULL);
    } else {
        /* OTA/升级进行中，或息屏时正在播放音乐/通话：只息屏显示，不断网络/蓝牙/SD */
        screen_modules_off = 0;
        if(screen_call_kept) {
            printf("WATCH_UI: screen off, keep bt call\n");
        }
        if(screen_music_kept) {
            printf("WATCH_UI: screen off, keep music playing\n");
        }
    }
    printf("WATCH_UI: screen off\n");
}

void watch_ui_screen_wake(void)
{
    if(power_key_is_user_off()) return;

    if(screen_off) {
        screen_off = 0;

        /* 面板先 sleep out 恢复显示/TE，再整屏重绘等 TE 推首帧 */
        lcd_sleep_control(0);
        spt5113c_set_low_power(0);

        lv_anim_pause_all(false);
        screen_timers_resume();

        lv_disp_t * d = lv_disp_get_default();
        if(d != NULL) {
            lv_disp_enable_invalidation(d, true);
            if(d->refr_timer) lv_timer_resume(d->refr_timer);
            screen_invalidate_all();
        }
        if(lv_scr_act() == scr_clock) ai_bg_resume();

        if(screen_modules_off) {
            screen_modules_off = 0;
            if(bt_off_by_screen) {
                bt_off_by_screen = 0;
                if(bt_switch_on) bt_connection_wake_restore();
                /* 息屏断开的蓝牙重新回连：重置连接态，避免唤醒轮询弹“蓝牙已断开” */
                bt_connected_prev = false;
                bt_paired = false;
                bt_conn_idx = 0xFF;
                pair_busy = false;
                ui_st.bt_ok = false;
                speaker_statusbar_refresh();
            }
            if(screen_ai_was_active || (lv_scr_act() == scr_ai && ai_real)) {
                story_voice_resume();
            }
            if(ai_real) ai_kws_resume();
            thread_fork("scr_sd_on", 10, 4096, 0, NULL, screen_sd_wake_task, NULL);
        }
        screen_ai_was_active = 0;
        screen_music_kept = 0;
        screen_call_kept = 0;

        wifi_status_poll_cb(NULL);
        bt_status_poll_cb(NULL);

        /* 背光由 lvgl_demo_task 在首帧整屏推完后再打开，避免看到息屏前的旧画面 */
        screen_wake_bl_pending = 1;
        printf("WATCH_UI: screen wake\n");
    }

    /* 唤醒/语音交互都算一次操作，重新开始 3 分钟空闲计时 */
    lv_disp_trig_activity(NULL);
}

uint8_t watch_ui_screen_is_off(void)
{
    /* 用户长按关机（USB 供电）时也按息屏处理，触摸只吞掉不操作界面 */
    return (screen_off || power_key_is_user_off()) ? 1 : 0;
}

uint8_t watch_ui_screen_wake_pending(void)
{
    return screen_wake_bl_pending;
}

void watch_ui_screen_wake_done(void)
{
    screen_wake_bl_pending = 0;
}

/* 息屏/唤醒阶段的触摸过滤：息屏下所有触摸都吞掉，只统计“两次有效轻点”来唤醒；
   单击、长按、滑动都不点亮，避免误触。唤醒后这一次按压吞到抬手，避免误点界面。 */
uint8_t watch_ui_wake_touch_filter(uint8_t down, int x, int y)
{
    const uint32_t now = lv_tick_get();

    if(wake_touch_swallow) {
        if(!down) wake_touch_swallow = 0;
        return 1;
    }

    const uint8_t off = watch_ui_screen_is_off();
    const uint8_t pending = watch_ui_screen_wake_pending();

    if(!off && !pending) {
        /* 正常亮屏：清掉息屏轻点状态，触摸直接交给 LVGL */
        wake_touch_down = 0;
        wake_tap_armed = 0;
        return 0;
    }

    if(pending) {
        /* 已唤醒等首帧亮屏：触摸吞掉，若正按着则一直吞到抬手 */
        if(down) wake_touch_swallow = 1;
        wake_touch_down = 0;
        wake_tap_armed = 0;
        return 1;
    }

    /* 息屏且未唤醒：全部吞掉，只统计轻点 */
    if(down) {
        if(!wake_touch_down) {
            if(wake_tap_armed &&
               (uint32_t)(now - wake_tap_ms) <= WATCH_WAKE_DOUBLE_MS &&
               abs(x - wake_tap_x) <= WATCH_WAKE_TAP_SLOP &&
               abs(y - wake_tap_y) <= WATCH_WAKE_TAP_SLOP) {
                /* 第二下按下：判定双击，唤醒并吞掉本次按压到抬手 */
                wake_tap_armed = 0;
                wake_touch_down = 1;
                wake_touch_moved = 0;
                wake_down_x = x;
                wake_down_y = y;
                wake_touch_swallow = 1;
                watch_ui_screen_wake();
                return 1;
            }
            wake_touch_down = 1;
            wake_touch_moved = 0;
            wake_down_ms = now;
            wake_down_x = x;
            wake_down_y = y;
        } else if(!wake_touch_moved &&
                  (abs(x - wake_down_x) > WATCH_WAKE_TAP_SLOP ||
                   abs(y - wake_down_y) > WATCH_WAKE_TAP_SLOP)) {
            wake_touch_moved = 1;
        }
        return 1;
    }

    /* 抬手：时间、位移都在轻点窗口内才武装，等待第二下 */
    if(wake_touch_down) {
        wake_touch_down = 0;
        if(!wake_touch_moved &&
           (uint32_t)(now - wake_down_ms) <= WATCH_WAKE_TAP_MAX_MS) {
            wake_tap_armed = 1;
            wake_tap_ms = now;
            wake_tap_x = x;
            wake_tap_y = y;
        } else {
            wake_tap_armed = 0;
        }
    }
    return 1;
}

static void idle_check_cb(lv_timer_t * t)
{
    (void)t;

    if(screen_off) return;

    lv_obj_t * act = lv_scr_act();
    lv_disp_t * d = lv_disp_get_default();

    /* 以下状态正在进行中，不能息屏；持续重置计时，结束后重新按 3 分钟算 */
    if(act == NULL || act == scr_boot || act == scr_alarm_ring ||
       get_call_status() != BT_CALL_HANGUP ||
       (d != NULL && d->scr_to_load != NULL) ||     /* 页面切换动画中（prev_scr 被立即切屏打断后可能残留） */
       ota_step_busy() ||
       (act == scr_ai && (ai_state != AI_IDLE || ai_talking))) {
        lv_disp_trig_activity(NULL);
        return;
    }

    if(lv_disp_get_inactive_time(NULL) < WATCH_IDLE_SCREEN_OFF_MS) return;

    screen_enter_off();
}

/**********************
 *      初始化
 **********************/
void watch_ui_init(lv_ui * ui)
{
    gui = ui;
    audio_focus_init(watch_ui_audio_focus_cb, NULL);

    /* 开机先从 RTC 取时间（上次同步/手动设置会保留）；未校时则保持默认值，
       等连上 WiFi 后由 NTP 任务更新时间。 */
    {
        struct sys_time st;
        if(clock_rtc_read(&st) && clock_rtc_valid(&st)) {
            clock_apply_rtc_time(&st, false);
            printf("[CLOCK] boot RTC: %04d-%02d-%02d %02d:%02d:%02d\n",
                   st.year, st.month, st.day, st.hour, st.min, st.sec);
        }
    }

    alarm_load_cfg();

    build_boot_screen();
    build_clock_screen();
    build_apps_screen();
    build_settings_screen();
    build_datetime_screen();
    build_calendar_screen();
    build_ota_screen();
    build_pair_screen();
    build_bt_screen();
    build_wifi_screen();
    build_wifi_pass_screen();
    build_wifi_state_screen();
    build_about_screen();
    build_music_screen();
    build_ai_screen();
    /* 控制中心已无入口，不再构建其屏幕（省下开机 LVGL 对象/内存） */
    /* build_cc_screen(); */
    build_notif_screen();
    build_charge_screen();
    build_photos_screen();
    build_photo_view_screen();
    build_sd_files_screen();
    photo_poll_tmr = lv_timer_create(photo_async_poll_cb, 60, NULL);   /* 缩略图/高清解码结果回填 */
    build_sw_screen();
    build_phone_screen();
    build_call_screen();
    build_alarm_list_screen();
    build_alarm_edit_screen();
    build_ring_screen();
    build_alarm_ring_screen();

    lv_obj_clear_flag(lv_layer_top(), LV_OBJ_FLAG_CLICKABLE);

    /* 默认亮度（40%）在开机就生效；先于 toast/音量浮层创建，保证它们不被遮罩压暗 */
    bright_apply();

    /* 全局组件（状态栏 / 浮条 / 音量 / 确认弹窗）初始化 */
    speaker_ui_init();

    /* STA 连接超时从 60s 降到 10s：避免旧 SSID 回连失败时长时间占住
       扫描/配网请求（wifi_scan_req 在连接中会一直返回忙） */
    wifi_set_sta_connect_timeout(10);

    /* 真实 WiFi 状态同步（状态栏 / 设置页 / WiFi 页） */
    wifi_status_poll_cb(NULL);
    wifi_status_tmr = lv_timer_create(wifi_status_poll_cb, 500, NULL);

    /* 联网后自动校时（写入 RTC，clock_tick_cb 每秒轮询同步到 UI） */
    os_sem_create(&clock_ntp_lock, 1);
    clock_ntp_lock_ready = 1;
    thread_fork("clock_ntp", 8, 3 * 1024, 0, NULL, clock_ntp_sync_task, NULL);

    /* 经典蓝牙作为音源：延时到 btstack_init 完成后再打开可发现/回连 */
    lv_timer_create(bt_enable_cb, 3000, NULL);
    bt_connected_prev = false;
    bt_paired = false;
    ui_st.bt_ok = false;
    bt_status_tmr = lv_timer_create(bt_status_poll_cb, 250, NULL);

    /* 唤醒词：KWS 回调只置位，这里 100ms 轮询一次（不在 KWS 任务里碰 LVGL） */
    lv_timer_create(wake_poll_cb, 100, NULL);
    /* 蓝牙 HFP 来电/通话状态全局轮询（250ms） */
    lv_timer_create(call_poll_cb, 250, NULL);

    /* SD 卡插拔状态全局轮询（500ms）：插拔后自动刷新 SD 列表/相册 */
    sd_status_tmr = lv_timer_create(sd_status_poll_cb, 500, NULL);

    /* 空闲检测：3 分钟无操作息屏，触摸/唤醒词点亮 */
#if !WATCH_SHOT && WATCH_IDLE_SCREEN_OFF_ENABLE
    idle_check_tmr = lv_timer_create(idle_check_cb, 1000, NULL);
    lv_disp_trig_activity(NULL);        /* 从 UI 就绪开始计 3 分钟空闲 */
#endif

    /* 如果上次选的是 SD 卡照片背景，等 SD 卡挂载后恢复（卡未就绪时 30s 超时退表盘） */
    if (ai_bg_sd_pending()) {
        sd_bg_restore_tries = 0;
        lv_timer_create(sd_bg_restore_cb, 500, NULL);
    }

    lv_scr_load(scr_boot);

#if WATCH_SHOT
    lv_timer_create(wshot_cb, 700, NULL);
#endif
}

/* 外部（custom.c 的配网页/豆包页）调用的返回表盘入口 */
void watch_ui_show_apps(void)
{
    if(scr_apps) lv_scr_load_anim(scr_apps, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}