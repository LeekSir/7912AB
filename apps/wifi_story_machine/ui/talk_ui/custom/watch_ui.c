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
#include "lvgl.h"
#include "gui_guider.h"
#include "custom.h"
#include "ui_theme.h"
#include "ui_speaker.h"

/*********************
 *      字体 / 图片
 *********************/
extern const lv_font_t lv_font_watch_20;      /* custom/lv_font_watch_20.c：中文 + ASCII 20px */
extern const lv_font_t lv_font_watch_14;      /* custom/lv_font_watch_14.c：中文 + ASCII 14px */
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

/**********************
 *      数据类型
 **********************/
typedef struct {
    const char * sym;       /* LV_SYMBOL_xxx 图标 */
    const char * name;
    uint32_t     c1;        /* 图标渐变亮色（上） */
    uint32_t     c2;        /* 图标渐变暗色（下） */
    uint8_t      action;    /* 0=占位 1=设置 2=网络 3=对话 4=玻璃 5=音乐 6=蓝牙配对 8=电量 9=闹钟 */
} app_def_t;

typedef struct {
    const char * sym;
    const char * name;
    const char * value;
    uint32_t     color;
    uint8_t      action;    /* 0=提示 1=闹钟 2=音量 3=蓝牙 4=无线网络 5=麦克风 6=灯光 7=关于本机 8=恢复出厂 */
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
    int32_t    vel;         /* 最近一次拖动速度，松手后换算成惯性距离 */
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
} grid_item_t;

/**********************
 *      静态变量
 **********************/
static lv_ui   *gui;
static lv_obj_t *scr_boot;
static lv_obj_t *scr_clock;
static lv_obj_t *scr_apps;
static lv_obj_t *scr_settings;
static lv_obj_t *scr_datetime;
static lv_obj_t *scr_ota;
static lv_obj_t *scr_glass;
static lv_obj_t *scr_cc;                   /* 控制中心 */
static lv_obj_t *scr_notif;                /* 通知中心 */
#define NOTIF_CNT 2
static lv_obj_t *notif_card[NOTIF_CNT];
static lv_obj_t *notif_dot;                /* 表盘顶部的未读小红点（点击进通知中心） */
static lv_obj_t *scr_faces;                /* 表盘选择器 */

/* ---- 表盘：三套表盘叠在同一屏里，只显示一套 ---- */
#define FACE_CNT 3
static lv_obj_t *face_thumb[FACE_CNT];     /* 表盘缩略图 */
static lv_obj_t *scr_charge;               /* 充电 / 低电量页 */

static lv_obj_t *clock_face[FACE_CNT];
static lv_obj_t *clock_time[FACE_CNT];
static lv_obj_t *clock_date[FACE_CNT];
static lv_obj_t *clock_dot[FACE_CNT];
static lv_obj_t *clock_alarm_ic;           /* 主页时间旁的小闹钟图标 */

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

/* ---- App 圆形放大转场 ---- */
static lv_obj_t *zoom_ovl;
static void (*zoom_action)(void);

/* ---- 息屏遮罩 ---- */
static lv_obj_t *dim_ovl;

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
    { LV_SYMBOL_EYE_OPEN,     "玻璃", 0xD07BFF, 0x7A1FC8, 4 },
    { LV_SYMBOL_WIFI,         "网络", 0x6AAEFF, 0x0A62D6, 2 },
    { LV_SYMBOL_ENVELOPE,     "对话", 0x5AE07D, 0x11A03C, 3 },
    { LV_SYMBOL_AUDIO,        "音乐", 0xFF7A7A, 0xD3173F, 5 },
    { LV_SYMBOL_IMAGE,        "相册", 0xFFC94D, 0xEE8600, 0 },
    { LV_SYMBOL_BATTERY_FULL, "电量", 0x7BE87B, 0x1E9E1E, 8 },
    { LV_SYMBOL_BLUETOOTH,    "蓝牙", 0x8FDDFF, 0x2085CC, 6 },
    { LV_SYMBOL_BELL,         "闹钟", 0xFFE066, 0xDFA200, 9 },
    { LV_SYMBOL_GPS,          "定位", 0xC88CFF, 0x6D28C4, 0 },
    { LV_SYMBOL_LOOP,         "计时", 0x9A9AFF, 0x3F3FD6, 0 },
    { LV_SYMBOL_VOLUME_MID,   "Podcast", 0xB48CFF, 0x5E22B8, 0 },
    { LV_SYMBOL_TINT,         "BloodO2",  0xFF7070, 0xC41212, 0 },
    { LV_SYMBOL_EYE_CLOSE,    "Mindful",  0x7ED8C3, 0x1B8A72, 0 },
    { LV_SYMBOL_VOLUME_MAX,   "Noise",    0xA6E36A, 0x4E9B12, 0 },
    { LV_SYMBOL_HOME,         "World",    0x6EC6FF, 0x0B5FA5, 0 },
    { LV_SYMBOL_EDIT,         "Note",     0xFFD24D, 0xC98A00, 0 },
    { LV_SYMBOL_CALL,         "Phone",    0x7BE87B, 0x1E9E1E, 0 },
    { LV_SYMBOL_KEYBOARD,     "Input",    0xB9C2D0, 0x5A6472, 0 },
};
#define APP_CNT ((uint8_t)(sizeof(apps) / sizeof(apps[0])))

static const setting_def_t settings[] = {
    { LV_SYMBOL_BELL,       "闹钟",       "3 个",     0xFFD60A, 1 },
    { LV_SYMBOL_VOLUME_MAX, "音量",       "62%",      0xFF375F, 2 },
    { LV_SYMBOL_BLUETOOTH,  "蓝牙",       "未连接",   0x0A84FF, 3 },
    { LV_SYMBOL_WIFI,       "无线网络",   "已连接",   0x0A84FF, 4 },
    { LV_SYMBOL_MUTE,       "麦克风",     "开启",     0xFF9F0A, 5 },
    { LV_SYMBOL_TINT,       "灯光",       "关闭",     0xBF5AF2, 6 },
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
static int32_t     g_vel_x;                          /* 松手瞬间的速度，用来区分快速轻扫 */
static lv_coord_t  g_last_px;                        /* 上一帧触点 */
static uint8_t     g_page;                           /* 当前页 0..GRID_PAGES-1 */
static lv_coord_t  g_page_target;                    /* 松手后的吸附目标 */
static bool        g_anim_on;                        /* 是否正在吸附动画 */
static lv_obj_t *  g_page_dots[GRID_PAGES];          /* 底部页点指示器 */
static uint8_t     g_mode = APPS_MODE_GRID;          /* 当前菜单风格 */
static lv_obj_t *  g_wheel_box;                      /* 轮盘容器（和网格互斥显示） */
static lv_obj_t *  g_mode_btn;                       /* 右上角风格切换按钮 */

/* ---- 蓝牙音箱 / 音乐 ---- */
static lv_obj_t *  scr_pair;
static lv_obj_t *  scr_music;
static bool        bt_paired = false;                /* 手机连上后才让进播放页 */
static bool        pair_busy;                        /* 配对中，避免连点重复发起 */
static uint8_t     pair_from_settings;               /* 0=应用 / 1=设置 / 2=蓝牙子页，返回时回原页 */
static lv_obj_t *  pair_state_lbl;                   /* "等待连接 / 连接中 / 已连接" */
static lv_obj_t *  pair_card;                        /* 设备卡片 */
static lv_obj_t *  mus_cover;
static lv_obj_t *  mus_prog;
static lv_obj_t *  mus_time;
static lv_obj_t *  mus_play_sym;
static lv_obj_t *  mus_src_tag;                      /* 右上角音源标签：蓝牙 / 在线 */
static lv_obj_t *  mus_ttl;                          /* 顶部标题 */
static lv_obj_t *  mus_artist;                       /* 播放来源行 */
static lv_obj_t *  mus_ctrl;                         /* 控制区容器（3s 自动隐藏） */
static lv_timer_t *mus_ctrl_tmr;
static bool        mus_ducking;                      /* AI 唤醒压低音量中 */
static uint8_t     mus_vol_save = 62;                /* ducking 前的音量 */
static bool        mus_playing = true;
static int32_t     mus_pos = 42;                     /* 已播秒数 */
#define MUS_LEN 213

/* ---- AI 语音助手 ---- */
#define AI_CY        100                             /* 中心圆核纵向位置 */
#define AI_CORE_D     58
typedef enum { AI_LISTEN = 0, AI_THINK, AI_REPLY } ai_state_t;

static lv_obj_t *  scr_ai;
static lv_obj_t *  ai_ripple[3];                     /* 收音涟漪 */
static lv_obj_t *  ai_core;                          /* 中心圆核 */
static lv_obj_t *  ai_state_lbl;                     /* 「在听」 */
static lv_obj_t *  ai_reply_lbl;                     /* 一句回复 */
static lv_obj_t *  ai_dot[3];                        /* 思考三点 */
static lv_timer_t *ai_auto_tmr;                      /* 三态自动推进 */
static lv_obj_t *  ai_prev;                          /* 唤醒前的页面 */
static uint8_t     ai_state;
static bool        ai_ducked;                        /* 是否压低了音乐 */

/* AI 平台：豆包 / 京东 / 千问，点顶部芯片即时切换 */
#define AI_PLATFORM_CNT 3
static uint8_t     ai_platform;                      /* 当前平台索引 */
static lv_obj_t *  ai_plat_pill[AI_PLATFORM_CNT];
static lv_obj_t *  ai_plat_lbl[AI_PLATFORM_CNT];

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
static lv_obj_t *  bt_row[2];                        /* 已配对设备行 */
static lv_obj_t *  bt_row_sub[2];                    /* 行内状态小字 */
static lv_obj_t *  bt_row_tick[2];                   /* 行内对勾 */
static uint8_t     bt_conn_idx = 0;                  /* 当前连接设备下标，0xFF = 未连接 */

static lv_obj_t *  wifi_switch;
static lv_obj_t *  wifi_state_lbl;
static lv_obj_t *  wifi_conn_row;
static lv_obj_t *  wifi_scan_lbl;
static lv_obj_t *  wifi_ap_row[2];                   /* 扫到的其他网络 */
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
static char        wifi_cur_ssid[32] = "Home-5G";    /* 当前 / 目标 SSID */
static char        wifi_pass_buf[64];                /* 已输入密码（ASCII） */
static uint8_t     wifi_pass_len;                    /* 已输入密码位数 */
static uint8_t     wifi_kb_layer;                    /* 0=字母 1=数字符号 */
static uint8_t     wifi_kb_caps;                     /* 1=下一位大写 */
static uint8_t     wifi_st;                          /* 0=连接中 1=成功 2=失败 */
static bool        light_on;                         /* 灯光开关 */
static bool        bt_switch_on = true;              /* 蓝牙总开关状态 */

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

/* ---- 日期与时间设置 ---- */
static lv_obj_t * dt_val_lbl[5];                     /* 年/月/日/时/分 */

/* ---- 系统升级 ---- */
static lv_obj_t * ota_icon;                          /* 圆底图标 */
static lv_obj_t * ota_icon_sym;                      /* 圆底内的符号 */
static lv_obj_t * ota_ver_lbl;
static lv_obj_t * ota_state_lbl;
static lv_obj_t * ota_prog;
static lv_obj_t * ota_btn_lbl;
static uint8_t    ota_step;                          /* 0=待检查 1=检查中 2=可更新 3=下载中 4=成功 5=失败 */

/**********************
 *      前置声明
 **********************/
static void build_boot_screen(void);
static void build_clock_screen(void);
static void build_apps_screen(void);
static void build_settings_screen(void);
static void build_datetime_screen(void);
static void build_ota_screen(void);
static void build_glass_screen(void);
static void build_pair_screen(void);
static void build_bt_screen(void);
static void build_wifi_screen(void);
static void build_wifi_pass_screen(void);
static void build_wifi_state_screen(void);
static void build_about_screen(void);
static lv_obj_t * alarm_make_switch(lv_obj_t * parent);
static void settings_value_refresh(void);
static void bt_refresh(void);
static void wifi_refresh(void);
static void wifi_state_apply(void);
static void ota_state_apply(void);
static void wifi_open_pass(const char * ssid);
static void build_music_screen(void);
static void build_cc_screen(void);
static void cc_open(void);
static void build_notif_screen(void);
static void notif_open(void);
static void notif_dot_cb(lv_event_t * e);
static void build_faces_screen(void);
static void faces_open(void);
static void build_charge_screen(void);
static void charge_open(void);
static void charge_set_low(bool low);
static void build_alarm_list_screen(void);
static void build_alarm_edit_screen(void);
static void build_ring_screen(void);
static void build_alarm_ring_screen(void);
static void alarm_open(void);
static void alarm_edit_open(uint8_t idx);
static void ring_open(void);
static void alarm_ring_open(void);
static void alarm_list_refresh(void);
static void act_alarm(void);
static void music_open(void);
static void music_enter(ui_src_t src);
static void mus_ctrl_show(void);
static void clock_refresh(void);
static void clock_analog_update(int32_t total_min, int32_t sec);
static void toast_show(const char * txt);
static void build_ai_screen(void);
static void ai_close(void);
void watch_ui_ai_open(void);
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
        if(w->win) {
            int32_t dd = (int32_t)i - ni;
            if(dd < 0) dd = -dd;
            if(dd > (int32_t)w->win) {
                lv_obj_set_style_opa(it, LV_OPA_TRANSP, 0);
                continue;
            }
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

        /* 近大远小：cos 映射到 [zoom_min, zoom_max]，再平方一次让落差更明显 */
        int32_t k = (c - cos_s) * 1000 / (32767 - cos_s);
        if(k < 0) k = 0;
        if(k > 1000) k = 1000;
        k = k * k / 1000;

        int32_t zoom = w->zoom_min + (w->zoom_max - w->zoom_min) * k / 1000;
        int32_t opa  = w->opa_min + (255 - (int32_t)w->opa_min) * k / 1000;

        /* 已经转到背面的项直接隐藏，省得贴在边缘一条暗线 */
        if(LV_ABS(t) > 1100) opa = 0;

        lv_obj_set_pos(it, (cw - lv_obj_get_width(it)) / 2, y - w->item_h / 2);
        lv_obj_set_style_transform_zoom(it, zoom, 0);
        lv_obj_set_style_opa(it, (lv_opa_t)opa, 0);

        if(w->hl) {
            /* 中间那项底色提亮（越靠中心越亮），形成"选中"感 */
            lv_obj_set_style_bg_color(it,
                                      lv_color_mix(lv_color_hex(w->hl), C_BG, (uint8_t)(255 * k / 1000)), 0);
        }
    }
}

static void wheel_anim_cb(void * var, int32_t v)
{
    wheel_t * w = (wheel_t *)var;
    w->pos = v;
    wheel_update(w);
}

static void wheel_snap(wheel_t * w, int32_t extra)
{
    int32_t p = w->pos + extra;
    int32_t target = ((p + w->pitch / 2) / w->pitch) * w->pitch;

    if(target < 0) target = 0;
    if(target > w->max_pos) target = w->max_pos;
    if(target == w->pos) return;

    lv_anim_del(w, NULL);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, w);
    lv_anim_set_values(&a, w->pos, target);
    /* 有惯性时给足时间，收尾仍是 ease_out，不会冲过头再弹回 */
    lv_anim_set_time(&a, extra != 0 ? 320 : 260);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, wheel_anim_cb);
    lv_anim_start(&a);
}

static void wheel_pressed_cb(lv_event_t * e)
{
    wheel_t * w = (wheel_t *)lv_event_get_user_data(e);
    w->drag = 0;
    w->vel  = 0;
    lv_anim_del(w, NULL);
}

static void wheel_drag_cb(lv_event_t * e)
{
    wheel_t * w = (wheel_t *)lv_event_get_user_data(e);
    lv_indev_t * indev = lv_indev_get_act();
    if(indev == NULL) return;

    lv_point_t v;
    lv_indev_get_vect(indev, &v);
    if(v.y == 0) return;

    int32_t np = w->pos - v.y;
    if(np < 0) np = 0;
    if(np > w->max_pos) np = w->max_pos;

    w->drag += LV_ABS(v.y);
    w->vel   = -v.y;        /* 与 pos 增量同号：往下拖是回到前面的项 */
    w->pos = np;
    wheel_update(w);
}

static void wheel_released_cb(lv_event_t * e)
{
    wheel_t * w = (wheel_t *)lv_event_get_user_data(e);

    /* 临界阻尼惯性：按松手速度多滑一段，最多再走 2 格；
       超过边界的部分由 wheel_snap 直接夹住，不会来回弹 */
    int32_t extra = w->vel * 6;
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

static void boot_done_cb(lv_timer_t * t)
{
    lv_timer_del(t);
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

/* 把 clk_* 状态刷到各套表盘（时间 + 日期 + 设置页里的日期取值） */
static void clock_refresh(void)
{
    int32_t total = clk_base_min + (int32_t)((lv_tick_get() - clock_base_tick) / 60000);
    total %= 24 * 60;
    if(total < 0) total += 24 * 60;

    const bool changed = (total != clock_last_min);
    clock_last_min = total;

    for(int i = 0; i < FACE_CNT; i++) {
        if(clock_time[i]) {
            /* 表盘 2 是双行数字：上排小时、下排分钟 */
            if(i == 1)
                lv_label_set_text_fmt(clock_time[i], "%02d", (int)(total / 60));
            else
                lv_label_set_text_fmt(clock_time[i], "%02d:%02d", (int)(total / 60), (int)(total % 60));
            if(changed && clock_alive && i == face_idx) clock_flip(clock_time[i]);
        }
        if(clock_date[i])
            lv_label_set_text_fmt(clock_date[i], "%d月%d日 %s", clk_month, clk_day,
                                  wday_cn[((clk_wday % 7) + 7) % 7]);
    }
    if(face4_m) lv_label_set_text_fmt(face4_m, "%02d", (int)(total % 60));

    /* 闹钟图标随时钟开关联动 */
    if(clock_alarm_ic) {
        if(ui_st.alarm_on) lv_obj_clear_flag(clock_alarm_ic, LV_OBJ_FLAG_HIDDEN);
        else               lv_obj_add_flag(clock_alarm_ic, LV_OBJ_FLAG_HIDDEN);
    }
}

static void clock_tick_cb(lv_timer_t * t)
{
    (void)t;
    clock_refresh();

    /* 表盘 2：竖向秒条从底部往上生长 */
    int32_t sec = (int32_t)((lv_tick_get() - clock_base_tick) / 1000) % 60;
    if(sec < 0) sec += 60;
    if(face4_sec_fill) {
        lv_coord_t fh = (lv_coord_t)(96 * sec / 60);
        if(fh < 8) fh = 8;
        lv_obj_set_height(face4_sec_fill, fh);
        lv_obj_set_y(face4_sec_fill, 172 - fh);
    }

    /* 表盘 3：指针每秒重算 */
    clock_analog_update(clock_last_min, sec);

    /* 电量：低电量 / 充满各提示一次，状态恢复后重新武装 */
    if(ui_st.charging && ui_st.batt_pct >= 100) {
        if(batt_alert_state != 2) {
            batt_alert_state = 2;
            speaker_toast("已充满");
        }
    } else if(!ui_st.charging && ui_st.batt_pct <= 20) {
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
                alarm_last_fire_tick = lv_tick_get();
                alarm_ring_idx = (uint8_t)i;
                if(a->rep == ALARM_REP_NONE) {      /* 不重复：响一次自动关 */
                    a->on = false;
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

static void face_zoom_exec(void * var, int32_t v)
{
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, (lv_coord_t)v, 0);
}

static void face_hide_ready(lv_anim_t * a)
{
    if(a == NULL || a->var == NULL) return;
    for(int i = 0; i < FACE_CNT; i++) {
        if(clock_face[i] == (lv_obj_t *)a->var && i == face_idx) return;   /* 又切回来了 */
    }
    lv_obj_add_flag((lv_obj_t *)a->var, LV_OBJ_FLAG_HIDDEN);
}

static void face_show(int8_t idx, bool anim)
{
    if(idx < 0) idx = FACE_CNT - 1;
    if(idx >= FACE_CNT) idx = 0;
    if(idx == face_idx && !anim) return;

    lv_obj_t * old = clock_face[face_idx];
    lv_obj_t * nw  = clock_face[idx];
    face_idx = idx;
    face_dots_refresh();
    if(nw == NULL) return;

    lv_obj_clear_flag(nw, LV_OBJ_FLAG_HIDDEN);

    if(!anim || old == NULL || old == nw) {
        for(int i = 0; i < FACE_CNT; i++) {
            if(i != idx) lv_obj_add_flag(clock_face[i], LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_opa(nw, LV_OPA_COVER, 0);
        lv_obj_set_style_transform_zoom(nw, 256, 0);
        lv_obj_set_style_translate_y(nw, 0, 0);
        return;
    }

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, old);
    lv_anim_set_values(&a, 255, 0);
    lv_anim_set_time(&a, 150);
    lv_anim_set_exec_cb(&a, clock_fade_exec);
    lv_anim_set_ready_cb(&a, face_hide_ready);
    lv_anim_start(&a);

    lv_obj_set_style_opa(nw, LV_OPA_TRANSP, 0);
    lv_obj_set_style_transform_zoom(nw, 224, 0);
    lv_anim_init(&a);
    lv_anim_set_var(&a, nw);
    lv_anim_set_values(&a, 224, 256);
    lv_anim_set_time(&a, 260);
    lv_anim_set_exec_cb(&a, face_zoom_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
    lv_anim_init(&a);
    lv_anim_set_var(&a, nw);
    lv_anim_set_values(&a, 0, 255);
    lv_anim_set_time(&a, 220);
    lv_anim_set_delay(&a, 40);
    lv_anim_set_exec_cb(&a, clock_fade_exec);
    lv_anim_start(&a);
}

static void clock_gesture_cb(lv_event_t * e)
{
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
        lv_scr_load_anim(scr_apps, LV_SCR_LOAD_ANIM_OVER_TOP, 260, 0, false);
        break;
    case LV_DIR_BOTTOM:
        cc_open();               /* 下滑呼出控制中心 */
        break;
    default:
        break;
    }
}

static void clock_click_cb(lv_event_t * e)
{
    (void)e;
    /* 长按唤醒 AI 后松开还会补一个 click，这里挡掉 */
    if(lv_scr_act() != scr_clock) return;
    /* 主页轻点：唤起音量浮层（2.5s 自动消失），不再直接跳应用列表 */
    speaker_volume_overlay();
}

static void clock_long_cb(lv_event_t * e)
{
    (void)e;
    watch_ui_ai_open();          /* 长按表盘 → 唤醒 AI */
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

static void clock_loaded_cb(lv_event_t * e)
{
    (void)e;
    clock_alive = true;

    /* 表盘整体 0.9 → 1 弹入，接住息屏/返回的转场 */
    lv_obj_t * f = clock_face[face_idx];
    if(f) {
        lv_obj_set_style_opa(f, LV_OPA_TRANSP, 0);
        lv_obj_set_style_transform_zoom(f, 230, 0);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, f);
        lv_anim_set_values(&a, 230, 256);
        lv_anim_set_time(&a, 380);
        lv_anim_set_exec_cb(&a, face_zoom_exec);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        lv_anim_init(&a);
        lv_anim_set_var(&a, f);
        lv_anim_set_values(&a, 0, 255);
        lv_anim_set_time(&a, 300);
        lv_anim_set_exec_cb(&a, clock_fade_exec);
        lv_anim_start(&a);
    }

    clock_refresh();
}

/* 未读小红点：呼吸状的投影，提示"有新通知" */
static void notif_dot_pulse_exec(void * var, int32_t v)
{
    lv_obj_set_style_shadow_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void notif_dot_cb(lv_event_t * e)
{
    (void)e;
    notif_open();
}

/* 表盘底部页码点区域：轻点呼出表盘选择器 */
static void dots_hit_cb(lv_event_t * e)
{
    (void)e;
    faces_open();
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
    lv_obj_add_event_cb(scr_clock, clock_long_cb,    LV_EVENT_LONG_PRESSED,   NULL);
    lv_obj_add_event_cb(scr_clock, clock_gesture_cb, LV_EVENT_GESTURE,        NULL);
    lv_obj_add_event_cb(scr_clock, clock_loaded_cb,  LV_EVENT_SCREEN_LOADED,  NULL);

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

    /* --- 页码点热区：透明条盖住三点，轻点进入表盘选择器 --- */
    lv_obj_t * dots_hit = lv_obj_create(scr_clock);
    lv_obj_remove_style_all(dots_hit);
    lv_obj_set_size(dots_hit, 62, 22);
    lv_obj_set_pos(dots_hit, 117, 212);
    lv_obj_set_style_bg_opa(dots_hit, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(dots_hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(dots_hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(dots_hit, dots_hit_cb, LV_EVENT_CLICKED, NULL);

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
    lv_obj_set_ext_click_area(notif_dot, 14);
    lv_obj_add_event_cb(notif_dot, notif_dot_cb, LV_EVENT_CLICKED, NULL);

    lv_anim_t pa;
    lv_anim_init(&pa);
    lv_anim_set_var(&pa, notif_dot);
    lv_anim_set_values(&pa, 60, 190);
    lv_anim_set_time(&pa, 900);
    lv_anim_set_playback_time(&pa, 900);
    lv_anim_set_repeat_count(&pa, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&pa, lv_anim_path_ease_in_out);
    lv_anim_set_exec_cb(&pa, notif_dot_pulse_exec);
    lv_anim_start(&pa);

    /* --- 主页时间旁的小闹钟图标（有开启的闹钟才显示） --- */
    clock_alarm_ic = lv_label_create(clock_face[0]);
    lv_obj_set_style_text_font(clock_alarm_ic, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(clock_alarm_ic, UI_ORANGE, 0);
    lv_label_set_text(clock_alarm_ic, LV_SYMBOL_BELL);
    lv_obj_align(clock_alarm_ic, LV_ALIGN_TOP_MID, 72, 26);

    /* --- 顶部状态栏：WiFi / 蓝牙 / Mic / 电量 --- */
    speaker_statusbar(scr_clock);

    clock_base_tick = lv_tick_get();
    clock_refresh();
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

static void dim_ovl_del_ready(lv_anim_t * a)
{
    (void)a;
    if(dim_ovl) {
        lv_obj_del(dim_ovl);
        dim_ovl = NULL;
    }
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

/* Apple Watch 打开 App：从被点的图标位置，同色圆放大铺满，再切屏 */
static void zoom_reveal(lv_obj_t * from, uint32_t color, void (*action)(void))
{
    if(from == NULL) {
        if(action) action();
        return;
    }

    zoom_ovl_del();

    lv_area_t a;
    lv_obj_get_coords(from, &a);
    const lv_coord_t cx = (a.x1 + a.x2) / 2;
    const lv_coord_t cy = (a.y1 + a.y2) / 2;

    zoom_action = action;

    lv_obj_t * o = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, ZOOM_D, ZOOM_D);
    lv_obj_set_pos(o, cx - ZOOM_D / 2, cy - ZOOM_D / 2);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_transform_pivot_x(o, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(o, lv_pct(50), 0);
    lv_obj_set_style_transform_zoom(o, 18, 0);   /* 18/256 ≈ 56px，正好是图标大小 */
    zoom_ovl = o;

    lv_anim_t an;
    lv_anim_init(&an);
    lv_anim_set_var(&an, o);
    lv_anim_set_values(&an, 18, 256);
    lv_anim_set_time(&an, 320);
    lv_anim_set_exec_cb(&an, zoom_scale_exec);
    lv_anim_set_path_cb(&an, lv_anim_path_ease_out);
    lv_anim_set_ready_cb(&an, zoom_cover_ready);
    lv_anim_start(&an);
}

/* 息屏：黑遮罩渐暗到全黑 → 切回表盘 → 遮罩淡出，像抬腕亮屏 */
static void dim_opa_exec(void * var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void dim_black_ready(lv_anim_t * a)
{
    (void)a;
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_FADE_ON, 240, 0, false);

    if(dim_ovl) {
        lv_anim_t b;
        lv_anim_init(&b);
        lv_anim_set_var(&b, dim_ovl);
        lv_anim_set_values(&b, 255, 0);
        lv_anim_set_time(&b, 620);
        lv_anim_set_delay(&b, 80);
        lv_anim_set_exec_cb(&b, dim_opa_exec);
        lv_anim_set_ready_cb(&b, dim_ovl_del_ready);
        lv_anim_start(&b);
    }
}

static void dim_sleep(void)
{
    if(dim_ovl) return;

    lv_obj_t * o = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, 296, 240);
    lv_obj_set_pos(o, 0, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    dim_ovl = o;

    lv_anim_t an;
    lv_anim_init(&an);
    lv_anim_set_var(&an, o);
    lv_anim_set_values(&an, 0, 255);
    lv_anim_set_time(&an, 420);
    lv_anim_set_exec_cb(&an, dim_opa_exec);
    lv_anim_set_ready_cb(&an, dim_black_ready);
    lv_anim_start(&an);
}

/* App 打开动作表（供圆形放大转场调用） */
static void act_settings(void)  { lv_scr_load_anim(scr_settings, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false); }
static void act_glass(void)     { lv_scr_load_anim(scr_glass,    LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false); }
static void act_network(void)
{
    wifi_from_settings = 0;
    wifi_refresh();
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
    if(bt_paired) {
        music_enter(UI_SRC_BT);
    }
    else {
        pair_from_settings = 0;
        lv_scr_load_anim(scr_pair, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
        toast_show("连接");
    }
}
static void act_charge(void)    { charge_open(); }
static void act_alarm(void)     { alarm_from_settings = 0; alarm_open(); }

/**********************
 *   3. 应用（蜂窝网格）
 **********************/
/* 应用点击 */
static void app_click_real_cb(lv_event_t * e)
{
    const uint8_t id = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(id >= APP_CNT) return;

    /* 刚才是滑动就不算点击：两种风格各自的位移量分开看 */
    if(g_mode == APPS_MODE_GRID) {
        if(g_moved > 14) return;
    }
    else {
        if(wheel_apps.drag > 14) return;
    }

    /* 从被点的图标放大进入，颜色跟着图标主色走 */
    lv_obj_t * icon = lv_event_get_current_target(e);
    const uint32_t c = apps[id].c1;

    switch(apps[id].action) {
    case 1:
        zoom_reveal(icon, c, act_settings);
        break;
    case 2:
        zoom_reveal(icon, c, act_network);
        break;
    case 3:
        zoom_reveal(icon, c, watch_ui_ai_open);
        break;
    case 4:
        zoom_reveal(icon, c, act_glass);
        break;
    case 5:
        zoom_reveal(icon, c, act_music);
        break;
    case 6:
        zoom_reveal(icon, c, act_pair);
        break;
    case 8:
        zoom_reveal(icon, c, act_charge);
        break;
    case 9:
        zoom_reveal(icon, c, act_alarm);
        break;
    default:
        toast_show("开发中");
        break;
    }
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
    lv_obj_add_flag(it, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(it, LV_OBJ_FLAG_EVENT_BUBBLE);   /* 拖动事件要冒泡到整片网格 */
    lv_obj_set_style_transform_pivot_x(it, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(it, lv_pct(50), 0);
    lv_obj_set_ext_click_area(it, 4);
    lv_obj_add_event_cb(it, app_click_real_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)id);

    /* 顶部高光：压扁的椭圆，模拟球面反光 */
    lv_obj_t * hl = lv_obj_create(it);
    lv_obj_remove_style_all(hl);
    lv_obj_set_size(hl, GRID_ICON * 58 / 100, GRID_ICON * 34 / 100);
    lv_obj_align(hl, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_style_radius(hl, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(hl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(hl, 34, 0);
    lv_obj_clear_flag(hl, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    /* 符号：28px 实心，60 的圆里留一圈呼吸感，宽字形也不会顶出去 */
    lv_obj_t * sym = lv_label_create(it);
    lv_obj_set_style_text_font(sym, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(sym, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(sym, a->sym);
    lv_obj_align(sym, LV_ALIGN_CENTER, 0, 1);

    return it;
}

/* ---------------- 网格：跟手拖动 + 焦点放大 ---------------- */
static lv_coord_t grid_toward(lv_coord_t v, lv_coord_t target, int32_t div)
{
    int32_t d = (int32_t)target - (int32_t)v;
    if(d > -2 && d < 2) return target;
    return (lv_coord_t)((int32_t)v + d / div);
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

/* 弹入 / 按下 / 松开的缩放动画：只改增益，
 * 位置和基础缩放仍由 grid_refresh 每帧统一算，两者不会打架 */
static void grid_extra_anim_cb(void * var, int32_t v)
{
    grid_item_t * it = (grid_item_t *)var;
    it->extra = (int16_t)v;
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
            lv_obj_set_pos(it->obj, (lv_coord_t)cur_x, (lv_coord_t)cur_y);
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

        /* 缩放只由 extra 决定（弹入 / 按压反馈），常态恒为 256 */
        if(it->extra != it->lz) {
            lv_obj_set_style_transform_zoom(it->obj, it->extra, 0);
            it->lz = it->extra;
        }
    }
}

/* 按下：先放大一点，手上有反馈 */
static void app_pressed_cb(lv_event_t * e)
{
    grid_item_t * it = (grid_item_t *)lv_event_get_user_data(e);
    lv_anim_del(it, grid_extra_anim_cb);
    it->extra = 292;
    grid_refresh();
}

/* 松开：弹回原大小 */
static void app_released_cb(lv_event_t * e)
{
    grid_item_t * it = (grid_item_t *)lv_event_get_user_data(e);
    if(it->extra == 256) return;

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, it);
    lv_anim_set_values(&a, it->extra, 256);
    lv_anim_set_time(&a, 280);
    lv_anim_set_exec_cb(&a, grid_extra_anim_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

/* 进场：从 0.15 倍弹出来，逐个错开 26ms，末尾带一点过冲 */
static void grid_pop_in(uint8_t i)
{
    grid_item_t * it = &g_gi[i];
    lv_anim_del(it, grid_extra_anim_cb);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, it);
    lv_anim_set_values(&a, 38, 256);
    lv_anim_set_time(&a, 430);
    lv_anim_set_delay(&a, (uint32_t)(i % GRID_PER_PAGE) * 26);   /* 按页内序号错开 */
    lv_anim_set_exec_cb(&a, grid_extra_anim_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
    lv_anim_start(&a);
}

static void grid_press_cb(lv_event_t * e)
{
    if(g_mode != APPS_MODE_GRID) return;
    lv_indev_t * indev = lv_indev_get_act();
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
    g_anim_on  = false;
}

static void grid_pressing_cb(lv_event_t * e)
{
    if(!g_drag_on) return;
    if(g_mode != APPS_MODE_GRID) return;
    lv_indev_t * indev = lv_indev_get_act();
    if(indev == NULL) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    int32_t ddx = (int32_t)p.x - (int32_t)g_drag_x0;
    int32_t ddy = (int32_t)p.y - (int32_t)g_drag_y0;
    g_moved = (ddx < 0 ? -ddx : ddx) + (ddy < 0 ? -ddy : ddy);

    /* 采样速度，松手后靠它判断"快速轻扫" */
    g_vel_x = (int32_t)p.x - (int32_t)g_last_px;
    g_last_px = p.x;

    const lv_coord_t lo = (lv_coord_t)(-(int32_t)(GRID_PAGES - 1) * GRID_PAGE_W);
    g_off_x = grid_rubber((lv_coord_t)(g_off_x0 + ddx), lo, 0);

    grid_refresh();
}

/* 松手：按位移/速度决定翻到哪一页，然后吸附过去 */
static void grid_released_cb(lv_event_t * e)
{
    (void)e;
    if(!g_drag_on) return;
    g_drag_on = false;
    if(g_mode != APPS_MODE_GRID) return;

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
    g_anim_on     = true;
}

/* 松手后：把轨道吸附到当前页；没在动画就看当前页 */
static void grid_tick_cb(lv_timer_t * t)
{
    (void)t;
    if(lv_scr_act() != scr_apps) return;
    if(g_mode != APPS_MODE_GRID) return;

    if(!g_drag_on && g_anim_on) {
        g_off_x = grid_toward(g_off_x, g_page_target, 3);
        if(g_off_x == g_page_target) g_anim_on = false;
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
        if(g_moved < 60) return;
    }
    else {
        if(wheel_apps.drag < 60) return;
    }

    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 每次进入 App 页：回到第 1 页，然后逐项弹入 */
static void apps_loaded_cb(lv_event_t * e)
{
    (void)e;
    g_page        = 0;
    g_off_x       = 0;
    g_page_target = 0;
    g_anim_on     = false;
    g_drag_on     = false;
    g_moved       = 0;
    g_vel_x       = 0;

    if(g_mode == APPS_MODE_GRID) {
        for(uint8_t i = 0; i < APP_CNT; i++) {
            if(g_gi[i].obj) {
                g_gi[i].fresh = 1;
                g_gi[i].extra = 256;
                g_gi[i].lz    = 0;
                grid_pop_in(i);
            }
        }
        grid_refresh();
        grid_dots_refresh();
    }
    else {
        wheel_update(&wheel_apps);
    }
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

    lv_obj_t * sym = lv_label_create(ic);
    lv_obj_set_style_text_font(sym, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(sym, C_WHITE, 0);
    lv_label_set_text(sym, a->sym);
    lv_obj_center(sym);

    lv_obj_t * tx = lv_label_create(it);
    /* 中文走 watch_20 子集；纯 ASCII 的名字用 montserrat，免得缺字显示方块 */
    lv_obj_set_style_text_font(tx, (a->name[0] > 0 && a->name[0] < 0x80)
                                    ? &lv_font_montserrat_20 : &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(tx, C_WHITE, 0);
    lv_label_set_text(tx, a->name);
    lv_obj_align(tx, LV_ALIGN_LEFT_MID, 50, 0);

    return it;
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
    lv_obj_add_event_cb(scr_apps, apps_back_cb,     LV_EVENT_GESTURE,  NULL);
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

        /* 按住放大、松手回弹，use_data 指向自己的槽位 */
        lv_obj_add_event_cb(o, app_pressed_cb,  LV_EVENT_PRESSED,    &g_gi[i]);
        lv_obj_add_event_cb(o, app_released_cb, LV_EVENT_RELEASED,   &g_gi[i]);
        lv_obj_add_event_cb(o, app_released_cb, LV_EVENT_PRESS_LOST, &g_gi[i]);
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
    lv_timer_create(grid_tick_cb, 25, NULL);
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

    if(set_val_lbl[1]) lv_label_set_text_fmt(set_val_lbl[1], "%d%%", ui_st.vol);

    if(set_val_lbl[2]) {
        lv_label_set_text(set_val_lbl[2], (ui_st.bt_ok && bt_switch_on) ? "已连接" : "未连接");
        lv_obj_set_style_text_color(set_val_lbl[2],
                                    (ui_st.bt_ok && bt_switch_on) ? UI_GREEN : C_SUB, 0);
    }
    if(set_val_lbl[3]) {
        lv_label_set_text(set_val_lbl[3], ui_st.wifi_ok ? "已连接" : "未连接");
        lv_obj_set_style_text_color(set_val_lbl[3], ui_st.wifi_ok ? UI_GREEN : C_SUB, 0);
    }
    if(set_val_lbl[4]) {
        lv_label_set_text(set_val_lbl[4], ui_st.mic_muted ? "已关闭" : "开启");
        lv_obj_set_style_text_color(set_val_lbl[4], ui_st.mic_muted ? UI_ORANGE : C_SUB, 0);
    }
    if(set_val_lbl[5]) {
        lv_label_set_text(set_val_lbl[5], light_on ? "开启" : "关闭");
        lv_obj_set_style_text_color(set_val_lbl[5], light_on ? UI_GREEN : C_SUB, 0);
    }
    if(set_val_lbl[6]) lv_label_set_text_fmt(set_val_lbl[6], "%d月%d日", clk_month, clk_day);
}

static void factory_reset_cb(void)
{
    ui_st.vol       = 62;
    ui_st.mic_muted = false;
    ui_st.wifi_ok   = true;
    ui_st.bt_ok     = true;
    ui_st.alarm_on  = true;
    light_on        = false;
    bt_switch_on    = true;
    bt_conn_idx     = 0;
    settings_value_refresh();
    speaker_statusbar_refresh();
    speaker_toast("已恢复出厂设置");
}

static void setting_item_cb(lv_event_t * e)
{
    const uint8_t id = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(id >= SET_CNT) return;
    if(wheel_set.drag > 12) return;

    switch(settings[id].action) {
    case 1:      /* 闹钟 */
        alarm_from_settings = 1;
        alarm_open();
        break;
    case 2:      /* 音量：直接调出临时浮层 */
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
        lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
        break;
    case 5:      /* 麦克风：切换静音 */
        ui_st.mic_muted = !ui_st.mic_muted;
        settings_value_refresh();
        speaker_statusbar_refresh();
        toast_show(ui_st.mic_muted ? "麦克风已关闭" : "麦克风已开启");
        break;
    case 6:      /* 灯光 */
        light_on = !light_on;
        settings_value_refresh();
        toast_show(light_on ? "灯光已开启" : "灯光已关闭");
        break;
    case 7:      /* 关于本机 */
        lv_scr_load_anim(scr_about, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
        break;
    case 8:      /* 恢复出厂 */
        speaker_confirm("恢复出厂设置", "确定要抹掉所有设置？\n此操作不可撤销", factory_reset_cb);
        break;
    case 9:      /* 日期与时间 */
        lv_scr_load_anim(scr_datetime, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
        break;
    case 10:     /* 系统更新 */
        ota_state_apply();
        lv_scr_load_anim(scr_ota, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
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
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 20);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, settings_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_settings);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "设置");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    /* 轮盘：y 40..240 */
    lv_obj_t * cont = lv_obj_create(scr_settings);
    lv_obj_remove_style_all(cont);
    lv_obj_set_size(cont, 296, 200);
    lv_obj_align(cont, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(cont, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(cont, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(cont, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(cont, LV_OBJ_FLAG_EVENT_BUBBLE);

    for(uint8_t i = 0; i < SET_CNT; i++) make_set_item(cont, &settings[i], i);

    wheel_init(&wheel_set, cont, SET_PITCH, SET_ITEM_H, SET_CNT,
               SET_ZOOM_MAX, SET_ZOOM_MIN, SET_OPA_MIN, 0x3A3A3C);
    wheel_update(&wheel_set);
}

/**********************
 *   4.1 日期与时间设置
 **********************/
static int dt_hour, dt_min;

static void dt_refresh_labels(void)
{
    if(dt_val_lbl[0]) lv_label_set_text_fmt(dt_val_lbl[0], "%d", clk_year);
    if(dt_val_lbl[1]) lv_label_set_text_fmt(dt_val_lbl[1], "%d", clk_month);
    if(dt_val_lbl[2]) lv_label_set_text_fmt(dt_val_lbl[2], "%d", clk_day);
    if(dt_val_lbl[3]) lv_label_set_text_fmt(dt_val_lbl[3], "%02d", dt_hour);
    if(dt_val_lbl[4]) lv_label_set_text_fmt(dt_val_lbl[4], "%02d", dt_min);
}

/* 进页面时从当前表盘时间同步一次，避免显示的是打开页面前的旧值 */
static void dt_sync(void)
{
    int32_t total = clk_base_min + (int32_t)((lv_tick_get() - clock_base_tick) / 60000);
    total %= 24 * 60;
    if(total < 0) total += 24 * 60;
    dt_hour = (int)(total / 60);
    dt_min  = (int)(total % 60);
    dt_refresh_labels();
}

static void dt_loaded_cb(lv_event_t * e)
{
    (void)e;
    dt_sync();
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
        clk_year += dir;
        if(clk_year < 2000) clk_year = 2000;
        if(clk_year > 2099) clk_year = 2099;
        break;
    case 1:
        clk_month += dir;
        if(clk_month < 1) clk_month = 12;
        if(clk_month > 12) clk_month = 1;
        break;
    case 2:
        clk_day += dir;
        if(clk_day < 1) clk_day = days_in_month(clk_year, clk_month);
        if(clk_day > days_in_month(clk_year, clk_month)) clk_day = 1;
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
    if(clk_day > days_in_month(clk_year, clk_month)) clk_day = days_in_month(clk_year, clk_month);
    clk_wday = calc_wday(clk_year, clk_month, clk_day);

    /* 立刻写回表盘：重新定基准，走时从新时间继续 */
    clk_base_min = (int32_t)(dt_hour * 60 + dt_min);
    clock_base_tick = lv_tick_get();
    clock_refresh();
    dt_refresh_labels();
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
        lv_obj_set_size(row, 246, 32);
        lv_obj_set_pos(row, 25, 42 + i * 35);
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

    dt_sync();
}

/**********************
 *   4.2 系统升级（OTA）
 **********************/
static void ota_set_btn(const char * txt)
{
    if(ota_btn_lbl) lv_label_set_text(ota_btn_lbl, txt);
}

/* 统一三态视觉：圆底图标 + 版本行 + 状态行 + 按钮文案 */
static void ota_state_apply(void)
{
    uint32_t c1 = 0x0A84FF, c2 = 0x0050E6;
    const char * sym = LV_SYMBOL_DOWNLOAD;

    switch(ota_step) {
    default:
    case 0:
        if(ota_ver_lbl) lv_label_set_text(ota_ver_lbl, "本机版本 v1.0.0");
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "点击检查更新");
        ota_set_btn("检查更新");
        if(ota_prog) {
            lv_bar_set_value(ota_prog, 0, LV_ANIM_OFF);
            lv_obj_set_style_bg_color(ota_prog, C_ACCENT, LV_PART_INDICATOR);
        }
        break;
    case 2:
        if(ota_ver_lbl) lv_label_set_text(ota_ver_lbl, "新版本 v1.1.0");
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "有新版本 · 建议更新");
        ota_set_btn("下载更新");
        break;
    case 4:      /* 成功 */
        c1 = 0x32D74B; c2 = 0x1E9E36; sym = LV_SYMBOL_OK;
        if(ota_ver_lbl) lv_label_set_text(ota_ver_lbl, "已升级到 v1.1.0");
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "更新成功 · 已是最新版本");
        ota_set_btn("重启设备");
        if(ota_prog) {
            lv_bar_set_value(ota_prog, 100, LV_ANIM_OFF);
            lv_obj_set_style_bg_color(ota_prog, UI_GREEN, LV_PART_INDICATOR);
        }
        break;
    case 5:      /* 失败：保留原版本，可重试 */
        c1 = 0xFF453A; c2 = 0xC22A20; sym = LV_SYMBOL_CLOSE;
        if(ota_ver_lbl) lv_label_set_text(ota_ver_lbl, "已保留原版本 v1.0.0");
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "更新失败 · 请检查网络后重试");
        ota_set_btn("重试");
        if(ota_prog) lv_obj_set_style_bg_color(ota_prog, UI_RED, LV_PART_INDICATOR);
        break;
    }

    if(ota_icon) {
        lv_obj_set_style_bg_color(ota_icon, lv_color_hex(c1), 0);
        lv_obj_set_style_bg_grad_color(ota_icon, lv_color_hex(c2), 0);
    }
    if(ota_icon_sym) lv_label_set_text(ota_icon_sym, sym);
}

static void ota_done_reset_cb(lv_timer_t * t)
{
    lv_timer_del(t);
    ota_step = 0;
    ota_state_apply();
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_FADE_ON, 300, 0, false);
}

static void ota_found_cb(lv_timer_t * t)
{
    if(ota_step != 1) { lv_timer_del(t); return; }
    lv_timer_del(t);
    ota_step = 2;
    ota_state_apply();
}

static void ota_tick_cb(lv_timer_t * t)
{
    if(ota_step != 3) { lv_timer_del(t); return; }

    int32_t v = ota_prog ? lv_bar_get_value(ota_prog) + 2 : 100;
    if(v >= 100) {
        lv_timer_del(t);
        ota_step = 4;
        ota_state_apply();
        return;
    }
    if(ota_state_lbl) lv_label_set_text_fmt(ota_state_lbl, "正在下载 %d%%", (int)v);
    if(ota_prog) lv_bar_set_value(ota_prog, v, LV_ANIM_OFF);
}

static void ota_start_download(void)
{
    ota_step = 3;
    if(ota_ver_lbl) lv_label_set_text(ota_ver_lbl, "新版本 v1.1.0");
    if(ota_prog) {
        lv_bar_set_value(ota_prog, 0, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(ota_prog, C_ACCENT, LV_PART_INDICATOR);
    }
    if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "正在下载 0%");
    ota_set_btn("下载中");
    lv_timer_create(ota_tick_cb, 60, NULL);
}

static void ota_btn_cb(lv_event_t * e)
{
    (void)e;

    switch(ota_step) {
    case 0:
        ota_step = 1;
        if(ota_state_lbl) lv_label_set_text(ota_state_lbl, "正在检查更新…");
        ota_set_btn("检查中");
        lv_timer_create(ota_found_cb, 900, NULL);
        break;
    case 2:
        ota_start_download();
        break;
    case 4:
        toast_show("正在重启…");
        lv_timer_create(ota_done_reset_cb, 900, NULL);
        break;
    case 5:      /* 失败后重试 */
        ota_start_download();
        break;
    default:
        break;          /* 1/3：进行中，忽略连点 */
    }
}

static void ota_back_cb(lv_event_t * e)
{
    if(ota_step == 1 || ota_step == 3) return;      /* 检查/下载过程中不许退出 */
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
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
    lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, 36);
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

    ota_ver_lbl = lv_label_create(scr_ota);
    lv_obj_set_style_text_font(ota_ver_lbl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(ota_ver_lbl, C_WHITE, 0);
    lv_label_set_text(ota_ver_lbl, "本机版本 v1.0.0");
    lv_obj_align(ota_ver_lbl, LV_ALIGN_TOP_MID, 0, 96);

    ota_prog = lv_bar_create(scr_ota);
    lv_obj_set_size(ota_prog, 210, 6);
    lv_obj_align(ota_prog, LV_ALIGN_TOP_MID, 0, 122);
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
    lv_obj_align(ota_state_lbl, LV_ALIGN_TOP_MID, 0, 134);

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

    ota_step = 0;
    ota_state_apply();                  /* 归位初始态 */
}

/**********************
 *   5. 液态玻璃演示（可拖动方块）
 **********************/
#define GLASS_CNT   3

typedef struct {
    lv_obj_t * obj;
    int32_t    x, y;        /* 当前实际位置 */
    int32_t    tx, ty;      /* 手指给的目标位置，实际位置靠阻尼追上去 = 液态拖尾 */
    lv_coord_t w, h;
} glass_t;

static glass_t glass_blocks[GLASS_CNT];
static lv_timer_t * glass_timer;
static bool glass_dragging;

static void glass_zoom_cb(void * var, int32_t v)
{
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, v, 0);
}

/* 阻尼跟随：不发飘也不死跟手 */
static void glass_tick_cb(lv_timer_t * t)
{
    bool busy = false;

    for(int i = 0; i < GLASS_CNT; i++) {
        glass_t * g = &glass_blocks[i];
        if(g->obj == NULL) continue;

        const int32_t dx = g->tx - g->x;
        const int32_t dy = g->ty - g->y;
        if(dx == 0 && dy == 0) continue;

        int32_t sx = dx * 42 / 100;
        int32_t sy = dy * 42 / 100;
        if(dx && sx == 0) sx = (dx > 0) ? 1 : -1;
        if(dy && sy == 0) sy = (dy > 0) ? 1 : -1;

        g->x += sx;
        g->y += sy;
        lv_obj_set_pos(g->obj, g->x, g->y);
        busy = true;
    }

    if(!busy && !glass_dragging) {
        lv_timer_del(t);
        glass_timer = NULL;
    }
}

static void glass_pressed_cb(lv_event_t * e)
{
    glass_t * g = (glass_t *)lv_event_get_user_data(e);
    glass_dragging = true;

    lv_obj_move_foreground(g->obj);
    lv_obj_set_style_shadow_width(g->obj, 28, 0);
    lv_obj_set_style_shadow_opa(g->obj, 110, 0);
    lv_obj_set_style_border_opa(g->obj, 165, 0);
    lv_obj_set_style_bg_opa(g->obj, 74, 0);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, g->obj);
    lv_anim_set_values(&a, 256, 276);
    lv_anim_set_time(&a, 130);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, glass_zoom_cb);
    lv_anim_start(&a);

    if(glass_timer == NULL) glass_timer = lv_timer_create(glass_tick_cb, 16, NULL);
}

static void glass_pressing_cb(lv_event_t * e)
{
    glass_t * g = (glass_t *)lv_event_get_user_data(e);
    lv_indev_t * indev = lv_indev_get_act();
    if(indev == NULL) return;

    lv_point_t v;
    lv_indev_get_vect(indev, &v);
    if(v.x == 0 && v.y == 0) return;

    g->tx += v.x;
    g->ty += v.y;

    if(g->tx < 0) g->tx = 0;
    if(g->ty < 0) g->ty = 0;
    if(g->tx > 296 - g->w) g->tx = 296 - g->w;
    if(g->ty > 240 - g->h) g->ty = 240 - g->h;
}

static void glass_released_cb(lv_event_t * e)
{
    glass_t * g = (glass_t *)lv_event_get_user_data(e);
    glass_dragging = false;

    lv_obj_set_style_shadow_width(g->obj, 20, 0);
    lv_obj_set_style_shadow_opa(g->obj, 80, 0);
    lv_obj_set_style_border_opa(g->obj, 96, 0);
    lv_obj_set_style_bg_opa(g->obj, 52, 0);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, g->obj);
    lv_anim_set_values(&a, 276, 256);
    lv_anim_set_time(&a, 220);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, glass_zoom_cb);
    lv_anim_start(&a);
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

/* 玻璃方块：半透明白 + 竖向渐变 + 亮边 + 投影 + 顶部高光 */
static lv_obj_t * make_glass_block(lv_obj_t * parent, int32_t x, int32_t y,
                                   lv_coord_t w, lv_coord_t h, lv_coord_t r,
                                   const char * sym, const char * txt, uint8_t idx)
{
    lv_obj_t * o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_radius(o, r, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_grad_color(o, lv_color_hex(0x9CC3FF), 0);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(o, 52, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(o, 96, 0);
    lv_obj_set_style_shadow_width(o, 20, 0);
    lv_obj_set_style_shadow_color(o, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(o, 80, 0);
    lv_obj_set_style_shadow_ofs_y(o, 8, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_transform_pivot_x(o, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(o, lv_pct(50), 0);

    /* 顶部那条高光，玻璃感全靠它（窄一点、淡一点，圆角上才不生硬） */
    lv_obj_t * hl = lv_obj_create(o);
    lv_obj_remove_style_all(hl);
    lv_obj_set_size(hl, w * 45 / 100, 2);
    lv_obj_align(hl, LV_ALIGN_TOP_MID, 0, 5);
    lv_obj_set_style_radius(hl, 1, 0);
    lv_obj_set_style_bg_color(hl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(hl, 95, 0);
    lv_obj_clear_flag(hl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(hl, LV_OBJ_FLAG_CLICKABLE);

    if(sym && txt && w >= h * 3 / 2) {
        /* 胶囊：图标在左、文字在右 */
        lv_obj_t * ic = lv_label_create(o);
        lv_obj_set_style_text_font(ic, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(ic, C_WHITE, 0);
        lv_label_set_text(ic, sym);
        lv_obj_align(ic, LV_ALIGN_LEFT_MID, 14, 0);

        lv_obj_t * tx = lv_label_create(o);
        lv_obj_set_style_text_font(tx, &lv_font_watch_14, 0);
        lv_obj_set_style_text_color(tx, C_WHITE, 0);
        lv_label_set_text(tx, txt);
        lv_obj_align(tx, LV_ALIGN_LEFT_MID, 46, 0);
    }
    else {
        if(sym) {
            lv_obj_t * ic = lv_label_create(o);
            lv_obj_set_style_text_font(ic, &lv_font_montserrat_24, 0);
            lv_obj_set_style_text_color(ic, C_WHITE, 0);
            lv_label_set_text(ic, sym);
            lv_obj_align(ic, txt ? LV_ALIGN_TOP_MID : LV_ALIGN_CENTER, 0, txt ? 12 : 0);
        }
        if(txt) {
            lv_obj_t * tx = lv_label_create(o);
            lv_obj_set_style_text_font(tx, &lv_font_watch_14, 0);
            lv_obj_set_style_text_color(tx, C_WHITE, 0);
            lv_label_set_text(tx, txt);
            lv_obj_align(tx, LV_ALIGN_BOTTOM_MID, 0, -6);
        }
    }

    glass_t * g = &glass_blocks[idx];
    g->obj = o;
    g->x = g->tx = x;
    g->y = g->ty = y;
    g->w = w;
    g->h = h;

    lv_obj_add_event_cb(o, glass_pressed_cb, LV_EVENT_PRESSED, g);
    lv_obj_add_event_cb(o, glass_pressing_cb, LV_EVENT_PRESSING, g);
    lv_obj_add_event_cb(o, glass_released_cb, LV_EVENT_RELEASED, g);
    lv_obj_add_event_cb(o, glass_released_cb, LV_EVENT_PRESS_LOST, g);

    return o;
}

static void build_glass_screen(void)
{
    scr_glass = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_glass);
    lv_obj_set_style_bg_color(scr_glass, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_glass, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_glass, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr_glass, settings_back_cb, LV_EVENT_GESTURE, NULL);

    /* 背景光斑：玻璃要有东西可以透 */
    make_glow(scr_glass, 14, -6, 150, 0x3A6BFF, 0x00E0FF, 120);
    make_glow(scr_glass, 148, 96, 170, 0xFF2D6F, 0xFFB300, 105);
    make_glow(scr_glass, 96, 24, 90, 0x8E5CFF, 0x000000, 90);

    lv_obj_t * back = lv_label_create(scr_glass);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_WHITE, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 22);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, settings_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_glass);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "液态玻璃");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

    /* 三个可拖动玻璃块 */
    make_glass_block(scr_glass, 18, 46, 92, 92, 30, LV_SYMBOL_PLAY, NULL, 0);
    make_glass_block(scr_glass, 128, 44, 132, 58, 29, LV_SYMBOL_AUDIO, "音乐", 1);
    make_glass_block(scr_glass, 176, 128, 88, 88, 44, LV_SYMBOL_BELL, NULL, 2);

    lv_obj_t * hint = lv_label_create(scr_glass);
    lv_obj_set_style_text_font(hint, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint, C_SUB, 0);
    lv_label_set_text(hint, "拖动试试");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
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
    const bool bt = (ui_st.src == UI_SRC_BT);

    if(mus_src_tag) {
        lv_label_set_text(mus_src_tag, bt ? "蓝牙" : "在线");
        lv_obj_set_style_text_color(mus_src_tag, bt ? UI_BLUE : UI_ACCENT, 0);
    }
    if(mus_ttl)    lv_label_set_text(mus_ttl, bt ? "蓝牙音乐" : "在线音乐");
    if(mus_artist) lv_label_set_text(mus_artist, bt ? "来自 iPhone 15 Pro" : "在线音乐");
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

/* 进入播放页：蓝牙源直接进；在线源离线时拒绝并提示 */
static void music_enter(ui_src_t src)
{
    if(src == UI_SRC_ONLINE && !ui_st.wifi_ok) {
        speaker_toast("网络不可用，请检查 Wi-Fi");
        return;
    }
    ui_st.src = src;
    mus_source_apply();
    speaker_statusbar_refresh();
    music_open();
    mus_ctrl_show();
}

/* 蓝牙连接状态变化（配对 / 设置页 / 手机侧断开时调用） */
void watch_ui_bt_state(bool connected)
{
    ui_st.bt_ok = connected;
    speaker_statusbar_refresh();

    /* 蓝牙源播放中被断开：自动回待机主页 */
    if(!connected && lv_scr_act() == scr_music && ui_st.src == UI_SRC_BT) {
        lv_scr_load(scr_clock);
    }
    speaker_toast(connected ? "蓝牙已连接" : "蓝牙已断开");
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
        if(!mus_ducking) {
            mus_vol_save = ui_st.vol ? ui_st.vol : 62;
            mus_ducking = true;
        }
        uint8_t v = (uint8_t)((uint32_t)mus_vol_save * 30U / 100U);
        ui_st.vol = (v < 5U) ? 5U : v;
    } else if(mus_ducking) {
        ui_st.vol = mus_vol_save;
        mus_ducking = false;
    }
}

static void pair_to_music_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);
    music_enter(UI_SRC_BT);
}

/* 连接成功：变绿 + 气泡提示，1.1s 后直接进播放页 */
static void pair_done_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);
    bt_paired = true;
    pair_busy = false;
    ui_st.bt_ok = true;
    speaker_statusbar_refresh();

    if(pair_state_lbl) {
        lv_label_set_text(pair_state_lbl, "已连接");
        lv_obj_set_style_text_color(pair_state_lbl, lv_color_hex(0x30D158), 0);
    }
    if(pair_card) {
        lv_anim_del(pair_card, pair_breath_cb);
        lv_obj_set_style_border_color(pair_card, lv_color_hex(0x30D158), 0);
        lv_obj_set_style_border_opa(pair_card, 160, 0);
    }
    settings_value_refresh();
    bt_refresh();
    toast_show("iPhone 15 Pro 已连接");
    /* 只有还停在配对页才自动跳播放页，用户已经离开就别把人拽回来 */
    if(lv_scr_act() == scr_pair) lv_timer_create(pair_to_music_cb, 1100, NULL);
}

static void pair_card_cb(lv_event_t * e)
{
    (void)e;

    if(bt_paired) { music_enter(UI_SRC_BT); return; }   /* 已连过，点一下就直接听 */
    if(pair_busy) return;                        /* 连接中，忽略连点 */
    pair_busy = true;
    if(pair_state_lbl) {
        lv_label_set_text(pair_state_lbl, "连接中");
        lv_obj_set_style_text_color(pair_state_lbl, C_ACCENT, 0);
    }
    if(pair_card) {
        lv_obj_set_style_border_color(pair_card, C_ACCENT, 0);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, pair_card);
        lv_anim_set_exec_cb(&a, pair_breath_cb);
        lv_anim_set_values(&a, 50, 210);
        lv_anim_set_time(&a, 520);
        lv_anim_set_playback_time(&a, 520);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&a);
    }
    lv_timer_create(pair_done_cb, 1500, NULL);
}

static void pair_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    lv_obj_t * dst = (pair_from_settings == 1) ? scr_settings
                   : (pair_from_settings == 2) ? scr_bt : scr_apps;
    lv_scr_load_anim(dst, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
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

    /* 搜到的设备卡片 */
    pair_card = lv_obj_create(scr_pair);
    lv_obj_remove_style_all(pair_card);
    lv_obj_set_size(pair_card, 210, 50);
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

    lv_obj_t * cn = lv_label_create(pair_card);
    lv_obj_set_style_text_font(cn, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(cn, C_WHITE, 0);
    lv_label_set_text(cn, "iPhone 15 Pro");
    lv_obj_align(cn, LV_ALIGN_LEFT_MID, 50, -7);

    lv_obj_t * cs = lv_label_create(pair_card);
    lv_obj_set_style_text_font(cs, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(cs, C_SUB, 0);
    lv_label_set_text(cs, "点击连接");
    lv_obj_align(cs, LV_ALIGN_LEFT_MID, 50, 10);

    lv_obj_t * hint = lv_label_create(scr_pair);
    lv_obj_set_style_text_font(hint, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x5A5A5E), 0);
    lv_label_set_text(hint, "手机连接即可播放音乐");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -8);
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
    lv_scr_load_anim(dst, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 行右侧的小对勾 */
static void bt_row_style(void)
{
    for(uint8_t i = 0; i < 2; i++) {
        if(bt_row[i] == NULL) continue;
        const bool conn = bt_switch_on && ui_st.bt_ok && (bt_conn_idx == i);
        if(bt_row_tick[i]) {
            if(conn) lv_obj_clear_flag(bt_row_tick[i], LV_OBJ_FLAG_HIDDEN);
            else     lv_obj_add_flag(bt_row_tick[i], LV_OBJ_FLAG_HIDDEN);
        }
        if(bt_row_sub[i]) {
            lv_label_set_text(bt_row_sub[i], conn ? "已连接" : "点击连接");
            lv_obj_set_style_text_color(bt_row_sub[i], conn ? UI_GREEN : C_SUB, 0);
        }
    }
    if(bt_state_lbl) {
        lv_label_set_text(bt_state_lbl, bt_switch_on ? "蓝牙已开启" : "蓝牙已关闭");
        lv_obj_set_style_text_color(bt_state_lbl, bt_switch_on ? UI_GREEN : C_SUB, 0);
    }
}

static void bt_refresh(void)
{
    bt_row_style();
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
    ui_st.bt_ok  = bt_switch_on;
    speaker_toast(bt_switch_on ? "蓝牙已开启" : "蓝牙已关闭");
    bt_refresh();
}

static void bt_row_cb(lv_event_t * e)
{
    const uint8_t i = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(!bt_switch_on) { speaker_toast("请先开启蓝牙"); return; }

    if(ui_st.bt_ok && bt_conn_idx == i) {
        ui_st.bt_ok = false;
        bt_conn_idx = 0xFF;
        speaker_toast(i == 0 ? "已断开 iPhone 15 Pro" : "已断开 AirPods Pro");
    } else {
        bt_conn_idx = i;
        ui_st.bt_ok = true;
        speaker_toast(i == 0 ? "已连接 iPhone 15 Pro" : "已连接 AirPods Pro");
    }
    bt_refresh();
}

static void bt_del_cb(lv_event_t * e)
{
    lv_event_stop_bubbling(e);
    const uint8_t i = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(ui_st.bt_ok && bt_conn_idx == i) {
        ui_st.bt_ok = false;
        bt_conn_idx = 0xFF;
    }
    speaker_toast("已删除配对");
    bt_refresh();
}

static void bt_pair_cb(lv_event_t * e)
{
    (void)e;
    pair_from_settings = 2;              /* 配完返回蓝牙子页 */
    speaker_toast("正在进入配对模式");
    if(scr_pair) lv_scr_load_anim(scr_pair, LV_SCR_LOAD_ANIM_OVER_LEFT, 220, 0, false);
}

static lv_obj_t * bt_device_row(lv_obj_t * parent, uint8_t i,
                                const char * name, uint32_t c1, uint32_t c2, lv_coord_t y)
{
    lv_obj_t * row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, 246, 40);
    lv_obj_set_pos(row, 25, y);
    lv_obj_set_style_radius(row, 12, 0);
    lv_obj_set_style_bg_color(row, C_ROW, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, bt_row_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
    press_feedback(row);

    lv_obj_t * ic = lv_obj_create(row);
    lv_obj_remove_style_all(ic);
    lv_obj_set_size(ic, 28, 28);
    lv_obj_set_pos(ic, 6, 6);
    lv_obj_set_style_radius(ic, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ic, lv_color_hex(c1), 0);
    lv_obj_set_style_bg_grad_color(ic, lv_color_hex(c2), 0);
    lv_obj_set_style_bg_grad_dir(ic, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(ic, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t * is = lv_label_create(ic);
    lv_obj_set_style_text_font(is, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(is, C_WHITE, 0);
    lv_label_set_text(is, LV_SYMBOL_BLUETOOTH);
    lv_obj_center(is);

    lv_obj_t * nm = lv_label_create(row);
    lv_obj_set_style_text_font(nm, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(nm, C_WHITE, 0);
    lv_label_set_text(nm, name);
    lv_obj_align(nm, LV_ALIGN_LEFT_MID, 44, -7);

    lv_obj_t * sub = lv_label_create(row);
    lv_obj_set_style_text_font(sub, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(sub, C_SUB, 0);
    lv_label_set_text(sub, "点击连接");
    lv_obj_align(sub, LV_ALIGN_LEFT_MID, 44, 9);
    bt_row_sub[i] = sub;

    lv_obj_t * tick = lv_label_create(row);
    lv_obj_set_style_text_font(tick, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(tick, UI_GREEN, 0);
    lv_label_set_text(tick, LV_SYMBOL_OK);
    lv_obj_align(tick, LV_ALIGN_RIGHT_MID, -36, 0);
    bt_row_tick[i] = tick;

    lv_obj_t * del = lv_label_create(row);
    lv_obj_set_style_text_font(del, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(del, C_SUB, 0);
    lv_label_set_text(del, LV_SYMBOL_TRASH);
    lv_obj_align(del, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_add_flag(del, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(del, 10);
    lv_obj_add_event_cb(del, bt_del_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

    bt_row[i] = row;
    return row;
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
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, bt_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_bt);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "蓝牙");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    speaker_statusbar(scr_bt);

    /* 总开关卡片 */
    lv_obj_t * swc = lv_obj_create(scr_bt);
    lv_obj_remove_style_all(swc);
    lv_obj_set_size(swc, 246, 34);
    lv_obj_set_pos(swc, 25, 32);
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

    /* 已配对设备 */
    lv_obj_t * sec = lv_label_create(scr_bt);
    lv_obj_set_style_text_font(sec, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(sec, C_SUB, 0);
    lv_label_set_text(sec, "已配对设备");
    lv_obj_align(sec, LV_ALIGN_TOP_LEFT, 33, 72);

    bt_device_row(scr_bt, 0, "iPhone 15 Pro", 0x8FDDFF, 0x2085CC, 90);
    bt_device_row(scr_bt, 1, "AirPods Pro",   0xD0D0D6, 0x7A7A82, 134);

    /* 进入配对模式 */
    lv_obj_t * btn = lv_obj_create(scr_bt);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, 246, 32);
    lv_obj_set_pos(btn, 25, 186);
    lv_obj_set_style_radius(btn, 16, 0);
    lv_obj_set_style_bg_color(btn, C_ACCENT, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn, bt_pair_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(btn);

    lv_obj_t * bl = lv_label_create(btn);
    lv_obj_set_style_text_font(bl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(bl, C_WHITE, 0);
    lv_label_set_text(bl, "进入配对模式");
    lv_obj_center(bl);

    bt_row_style();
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
    lv_obj_t * dst = wifi_from_settings ? scr_settings : scr_apps;
    lv_scr_load_anim(dst, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void wifi_switch_cb(lv_event_t * e)
{
    const bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    ui_st.wifi_ok = on;
    speaker_toast(on ? "无线网络已开启" : "无线网络已关闭");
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
    const char * ssid = (const char *)lv_event_get_user_data(e);
    wifi_open_pass(ssid);
}

static void wifi_refresh(void)
{
    if(wifi_switch) {
        if(ui_st.wifi_ok) lv_obj_add_state(wifi_switch, LV_STATE_CHECKED);
        else              lv_obj_clear_state(wifi_switch, LV_STATE_CHECKED);
    }
    if(wifi_state_lbl) {
        lv_label_set_text(wifi_state_lbl, ui_st.wifi_ok ? "已开启" : "已关闭");
        lv_obj_set_style_text_color(wifi_state_lbl, ui_st.wifi_ok ? UI_GREEN : C_SUB, 0);
    }
    if(wifi_conn_row) {
        if(ui_st.wifi_ok) lv_obj_clear_flag(wifi_conn_row, LV_OBJ_FLAG_HIDDEN);
        else              lv_obj_add_flag(wifi_conn_row, LV_OBJ_FLAG_HIDDEN);
    }
    if(wifi_scan_lbl) {
        lv_label_set_text(wifi_scan_lbl, ui_st.wifi_ok ? "其他网络" : "扫描到 3 个网络");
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
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, wifi_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * title = lv_label_create(scr_wifi);
    lv_obj_set_style_text_font(title, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(title, C_WHITE, 0);
    lv_label_set_text(title, "无线网络");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    speaker_statusbar(scr_wifi);

    /* 开关卡片 */
    lv_obj_t * swc = lv_obj_create(scr_wifi);
    lv_obj_remove_style_all(swc);
    lv_obj_set_size(swc, 246, 34);
    lv_obj_set_pos(swc, 25, 32);
    lv_obj_set_style_radius(swc, 12, 0);
    lv_obj_set_style_bg_color(swc, C_ROW, 0);
    lv_obj_set_style_bg_opa(swc, LV_OPA_COVER, 0);
    lv_obj_clear_flag(swc, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t * swl = lv_label_create(swc);
    lv_obj_set_style_text_font(swl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(swl, C_WHITE, 0);
    lv_label_set_text(swl, "Wi-Fi");
    lv_obj_align(swl, LV_ALIGN_LEFT_MID, 12, 0);

    wifi_state_lbl = lv_label_create(swc);
    lv_obj_set_style_text_font(wifi_state_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(wifi_state_lbl, UI_GREEN, 0);
    lv_label_set_text(wifi_state_lbl, "已开启");
    lv_obj_align(wifi_state_lbl, LV_ALIGN_LEFT_MID, 78, 1);

    wifi_switch = alarm_make_switch(swc);
    lv_obj_align(wifi_switch, LV_ALIGN_RIGHT_MID, -10, 0);
    lv_obj_add_event_cb(wifi_switch, wifi_switch_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* 已连接 */
    lv_obj_t * csec = lv_label_create(scr_wifi);
    lv_obj_set_style_text_font(csec, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(csec, C_SUB, 0);
    lv_label_set_text(csec, "已连接");
    lv_obj_align(csec, LV_ALIGN_TOP_LEFT, 33, 72);

    wifi_conn_row = lv_obj_create(scr_wifi);
    lv_obj_remove_style_all(wifi_conn_row);
    lv_obj_set_size(wifi_conn_row, 246, 34);
    lv_obj_set_pos(wifi_conn_row, 25, 90);
    lv_obj_set_style_radius(wifi_conn_row, 12, 0);
    lv_obj_set_style_bg_color(wifi_conn_row, C_ROW, 0);
    lv_obj_set_style_bg_opa(wifi_conn_row, LV_OPA_COVER, 0);
    lv_obj_clear_flag(wifi_conn_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(wifi_conn_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(wifi_conn_row, wifi_conn_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(wifi_conn_row);

    lv_obj_t * ck = lv_label_create(wifi_conn_row);
    lv_obj_set_style_text_font(ck, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ck, UI_GREEN, 0);
    lv_label_set_text(ck, LV_SYMBOL_OK);
    lv_obj_align(ck, LV_ALIGN_LEFT_MID, 12, 0);

    lv_obj_t * cnm = lv_label_create(wifi_conn_row);
    lv_obj_set_style_text_font(cnm, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(cnm, C_WHITE, 0);
    lv_label_set_text(cnm, "Home-5G");
    lv_obj_align(cnm, LV_ALIGN_LEFT_MID, 34, 0);

    lv_obj_t * csub = lv_label_create(wifi_conn_row);
    lv_obj_set_style_text_font(csub, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(csub, UI_GREEN, 0);
    lv_label_set_text(csub, "已连接");
    lv_obj_align(csub, LV_ALIGN_RIGHT_MID, -12, 0);

    /* 其他网络 */
    wifi_scan_lbl = lv_label_create(scr_wifi);
    lv_obj_set_style_text_font(wifi_scan_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(wifi_scan_lbl, C_SUB, 0);
    lv_label_set_text(wifi_scan_lbl, "其他网络");
    lv_obj_align(wifi_scan_lbl, LV_ALIGN_TOP_LEFT, 33, 130);

    static const char * ap_names[2] = { "TP-LINK_8821", "Xiaomi_AX3000" };
    for(uint8_t i = 0; i < 2; i++) {
        lv_obj_t * r = lv_obj_create(scr_wifi);
        lv_obj_remove_style_all(r);
        lv_obj_set_size(r, 246, 34);
        lv_obj_set_pos(r, 25, 148 + i * 38);
        lv_obj_set_style_radius(r, 12, 0);
        lv_obj_set_style_bg_color(r, C_ROW, 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(r, wifi_ap_cb, LV_EVENT_CLICKED, (void *)ap_names[i]);
        press_feedback(r);

        lv_obj_t * nm = lv_label_create(r);
        lv_obj_set_style_text_font(nm, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(nm, C_WHITE, 0);
        lv_label_set_text(nm, ap_names[i]);
        lv_obj_align(nm, LV_ALIGN_LEFT_MID, 14, 0);

        wifi_lock_make(r, 218, 9);
        lv_obj_t * ar = lv_label_create(r);
        lv_obj_set_style_text_font(ar, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(ar, C_SUB, 0);
        lv_label_set_text(ar, LV_SYMBOL_RIGHT);
        lv_obj_align(ar, LV_ALIGN_RIGHT_MID, -10, 0);

        wifi_ap_row[i] = r;
    }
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
 * 三层：0=字母 A–M，1=字母 N–Z，2=数字符号（每层都是 5/5/3，切层不移动键位）。 */

/* 键位几何：[行][列] */
static const lv_coord_t kb_x[4][10] = {
    {  10,  66, 122, 178, 234 },
    {  10,  66, 122, 178, 234 },
    {  66, 122, 178,   0,   0 },
    {  10,  58, 106, 154, 242 }
};
static const lv_coord_t kb_w[4][10] = {
    { 52, 52, 52, 52, 52 },
    { 52, 52, 52, 52, 52 },
    { 52, 52, 52,  0,  0 },
    { 44, 44, 44, 84, 44 }
};
#define KB_ROW_Y(r)     (54 + (int32_t)(r) * 42)
#define KB_H            38
#define KB_LAYER_CNT    3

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

/* 每层键面：行 0/1 各 5 键，行 2 三键；三层都是 13 个字符 */
static const char * const kb_lay[KB_LAYER_CNT][3] = {
    { "abcde", "fghij", "klm" },     /* 0：字母 A–M */
    { "nopqr", "stuvw", "xyz" },     /* 1：字母 N–Z */
    { "12345", "67890", "-_." }      /* 2：数字符号（@ # 放在功能行空出的两键） */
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
            if(wifi_kb_layer != 2 && wifi_kb_caps && ch >= 'a' && ch <= 'z')
                ch = (char)(ch - 'a' + 'A');
            char t[2] = { ch, '\0' };
            lv_label_set_text(l, t);
        }
    }

    /* 功能行：⇧ / 换页 / 123 · ABC / 空格 / ⌫ */
    if(wifi_kb_lbl[3][0]) {
        if(wifi_kb_layer == 2) {
            lv_label_set_text(wifi_kb_lbl[3][0], "ABC");
            lv_obj_set_style_text_color(wifi_kb_lbl[3][0], C_WHITE, 0);
        } else {
            lv_label_set_text(wifi_kb_lbl[3][0], LV_SYMBOL_UP);
            lv_obj_set_style_text_color(wifi_kb_lbl[3][0],
                                        wifi_kb_caps ? C_ACCENT : C_WHITE, 0);
        }
    }
    if(wifi_kb_lbl[3][1])
        lv_label_set_text(wifi_kb_lbl[3][1],
                          wifi_kb_layer == 2 ? "@"
                                             : (wifi_kb_layer == 0 ? "N-Z" : "A-M"));
    if(wifi_kb_lbl[3][2])
        lv_label_set_text(wifi_kb_lbl[3][2], wifi_kb_layer == 2 ? "#" : "123");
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
            if(wifi_kb_layer == 2) {
                wifi_kb_layer = 0;
                wifi_kb_caps  = 0;
                wifi_kb_apply();
            } else {
                wifi_kb_caps = wifi_kb_caps ? 0 : 1;
                wifi_kb_apply();
            }
        } else if(col == 1) {                                   /* 字母两页切换 / @ */
            if(wifi_kb_layer == 2) {
                wifi_kb_put('@');
            } else {
                wifi_kb_layer = wifi_kb_layer ? 0 : 1;
                wifi_kb_caps  = 0;
                wifi_kb_apply();
            }
        } else if(col == 2) {                                   /* 123 符号层 / # */
            if(wifi_kb_layer == 2) {
                wifi_kb_put('#');
            } else {
                wifi_kb_layer = 2;
                wifi_kb_caps  = 0;
                wifi_kb_apply();
            }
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
    lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 右上「连接」：少于 8 位只提示，不跳转 */
static void wifi_pass_connect_cb(lv_event_t * e)
{
    (void)e;
    if(wifi_pass_len < 8) { speaker_toast("密码至少 8 位"); return; }
    wifi_pass_buf[wifi_pass_len] = '\0';
    wifi_st = 0;
    wifi_state_apply();
    lv_scr_load_anim(scr_wifi_state, LV_SCR_LOAD_ANIM_FADE_ON, 200, 0, false);
}

static void wifi_open_pass(const char * ssid)
{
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

    /* 返回箭头：贴左上弧角会被裁掉，内缩到 UI_SAFE_LR */
    lv_obj_t * back = lv_label_create(scr_wifi_pass);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, UI_SAFE_LR, 2);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 14);
    lv_obj_add_event_cb(back, wifi_pass_back_cb, LV_EVENT_CLICKED, NULL);

    /* SSID 标题 */
    wifi_pass_title = lv_label_create(scr_wifi_pass);
    lv_obj_set_style_text_font(wifi_pass_title, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(wifi_pass_title, C_WHITE, 0);
    lv_label_set_text(wifi_pass_title, wifi_cur_ssid);
    lv_obj_align(wifi_pass_title, LV_ALIGN_TOP_MID, 0, 2);

    /* 密码显示条 */
    lv_obj_t * fld = lv_obj_create(scr_wifi_pass);
    lv_obj_remove_style_all(fld);
    lv_obj_set_pos(fld, 10, 24);
    lv_obj_set_size(fld, 276, 26);
    lv_obj_set_style_radius(fld, 9, 0);
    lv_obj_set_style_bg_color(fld, C_ROW, 0);
    lv_obj_set_style_bg_opa(fld, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(fld, 1, 0);
    lv_obj_set_style_border_color(fld, C_ACCENT, 0);
    lv_obj_set_style_border_opa(fld, 90, 0);
    lv_obj_clear_flag(fld, LV_OBJ_FLAG_SCROLLABLE);
    wifi_pass_fld = fld;

    wifi_pass_txt = lv_label_create(fld);
    lv_obj_set_style_text_font(wifi_pass_txt, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(wifi_pass_txt, C_SUB, 0);
    lv_label_set_text(wifi_pass_txt, "输入密码");
    lv_obj_align(wifi_pass_txt, LV_ALIGN_LEFT_MID, 12, 0);

    /* 右上「连接」胶囊：贴弧角会被裁，右侧内缩 */
    lv_obj_t * okb = lv_obj_create(scr_wifi_pass);
    lv_obj_remove_style_all(okb);
    lv_obj_set_size(okb, 56, 20);
    lv_obj_align(okb, LV_ALIGN_TOP_RIGHT, -40, 2);
    lv_obj_set_style_radius(okb, 10, 0);
    lv_obj_set_style_bg_color(okb, C_ACCENT, 0);
    lv_obj_set_style_bg_opa(okb, LV_OPA_COVER, 0);
    lv_obj_clear_flag(okb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(okb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(okb, wifi_pass_connect_cb, LV_EVENT_CLICKED, NULL);
    press_feedback(okb);

    lv_obj_t * okl = lv_label_create(okb);
    lv_obj_set_style_text_font(okl, &lv_font_watch_14, 0);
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
}

/* ---- 5.4 连接中 / 成功 / 失败 ---- */
static void wifi_retry_cb(lv_event_t * e)
{
    (void)e;
    wifi_st = 0;
    wifi_state_apply();
}

static void wifi_st_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

static void wifi_ok_home_cb(lv_timer_t * t)
{
    lv_timer_del(t);
    if(lv_scr_act() == scr_wifi_state)
        lv_scr_load_anim(scr_wifi, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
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
        lv_label_set_text(wifi_st_sub, "请检查密码后重试");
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
        lv_label_set_text(vl, v[i]);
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
    lv_snprintf(buf, sizeof(buf), "%d:%02d / %d:%02d",
                (int)(mus_pos / 60), (int)(mus_pos % 60),
                (int)(MUS_LEN / 60), (int)(MUS_LEN % 60));
    lv_label_set_text(mus_time, buf);
}

static void mus_refresh(void)
{
    if(mus_prog) {
        lv_bar_set_value(mus_prog, (int32_t)((int32_t)mus_pos * 1000 / MUS_LEN), LV_ANIM_OFF);
    }
    mus_time_update();
}

static void mus_tick_cb(lv_timer_t * t)
{
    (void)t;
    if(lv_scr_act() != scr_music) return;
    if(!mus_playing) return;

    mus_pos++;
    if(mus_pos >= MUS_LEN) mus_pos = 0;
    mus_refresh();
}

static void mus_play_cb(lv_event_t * e)
{
    (void)e;
    mus_playing = !mus_playing;
    if(mus_play_sym) {
        lv_label_set_text(mus_play_sym, mus_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }
}

static void mus_skip_cb(lv_event_t * e)
{
    const int8_t dir = (int8_t)(intptr_t)lv_event_get_user_data(e);
    mus_pos += (dir > 0) ? 38 : -38;
    if(mus_pos < 0) mus_pos = 0;
    if(mus_pos >= MUS_LEN) mus_pos = 0;
    mus_refresh();
    (void)dir;
}

static void mus_cover_zoom_cb(void * var, int32_t v)
{
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, (lv_coord_t)v, 0);
}

static void mus_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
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
    uint8_t    idx;             /* 亮度档 0..2 */
} cc_btn_t;

static cc_btn_t cc_btns[CC_BTN_CNT];

/* 亮：蓝底 + 冷光投影；灭：深灰底 */
static void cc_style_refresh(cc_btn_t * b)
{
    if(b == NULL || b->btn == NULL) return;

    lv_obj_set_style_bg_color(b->btn, b->on ? C_ACCENT : lv_color_hex(0x2C2C2E), 0);
    lv_obj_set_style_bg_grad_color(b->btn, b->on ? lv_color_hex(0x0060DF) : lv_color_hex(0x1C1C1E), 0);
    lv_obj_set_style_shadow_opa(b->btn, b->on ? 110 : 0, 0);
}

static void cc_btn_cb(lv_event_t * e)
{
    cc_btn_t * b = (cc_btn_t *)lv_event_get_user_data(e);
    if(b == NULL) return;

    if(b->is_level != 0) {
        static const uint8_t pct[3] = { 40, 70, 100 };
        b->idx = (uint8_t)((b->idx + 1) % 3);
        b->on  = 1;
        lv_label_set_text_fmt(b->txt, "%u%%", (unsigned)pct[b->idx]);
    }
    else {
        b->on = (uint8_t)!b->on;
    }
    cc_style_refresh(b);
}

static void cc_zoom_exec(void * var, int32_t v)
{
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, (lv_coord_t)v, 0);
}

/* 弹入：四个圆钮按 55ms 错峰从 0 放大到满尺寸 */
static void cc_pop_start_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);

    for(uint8_t i = 0; i < CC_BTN_CNT; i++) {
        lv_obj_t * b = cc_btns[i].btn;
        if(b == NULL) continue;

        lv_anim_del(b, cc_zoom_exec);
        lv_obj_set_style_transform_zoom(b, 0, 0);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, b);
        lv_anim_set_values(&a, 0, 256);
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
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_OVER_TOP, 220, 0, false);
}

static void cc_open(void)
{
    if(scr_cc == NULL) return;

    /* 每次呼出都从 0 放大，先归零避免闪一帧满尺寸 */
    for(uint8_t i = 0; i < CC_BTN_CNT; i++) {
        if(cc_btns[i].btn) lv_obj_set_style_transform_zoom(cc_btns[i].btn, 0, 0);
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
    b->idx      = is_level ? 1 : 0;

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
    if(is_level) lv_label_set_text(tx, "70%");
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

    /* 右上角电量 */
    lv_obj_t * bat = lv_label_create(scr_cc);
    lv_obj_set_style_text_font(bat, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(bat, lv_color_hex(0x32D74B), 0);
    lv_label_set_text(bat, LV_SYMBOL_BATTERY_3 " 62%");
    lv_obj_align(bat, LV_ALIGN_TOP_RIGHT, -UI_SAFE_LR, 24);

    make_cc_btn(scr_cc, CC_BTN_X0, CC_BTN_Y0, &cc_btns[0], LV_SYMBOL_WIFI,      "Wi-Fi", 0);
    make_cc_btn(scr_cc, CC_BTN_X1, CC_BTN_Y0, &cc_btns[1], LV_SYMBOL_BLUETOOTH, "蓝牙",  0);
    make_cc_btn(scr_cc, CC_BTN_X0, CC_BTN_Y1, &cc_btns[2], LV_SYMBOL_MUTE,      "静音",  0);
    make_cc_btn(scr_cc, CC_BTN_X1, CC_BTN_Y1, &cc_btns[3], LV_SYMBOL_EYE_OPEN,  "亮度",  1);

    lv_obj_t * hint = lv_label_create(scr_cc);
    lv_obj_set_style_text_font(hint, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint, C_SUB, 0);
    lv_label_set_text(hint, "上滑关闭");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -4);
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
static const char *  notif_icon[NOTIF_CNT]  = { LV_SYMBOL_ENVELOPE, LV_SYMBOL_BATTERY_FULL };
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

static void notif_card_cb(lv_event_t * e)
{
    (void)e;
    toast_show("已读");
}

/* 三张卡按 70ms 错峰依次滑入 */
static void notif_pop_start_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);

    for(uint8_t i = 0; i < NOTIF_CNT; i++) {
        lv_obj_t * c = notif_card[i];
        if(c == NULL) continue;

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
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_OVER_BOTTOM, 220, 0, false);
}

static void notif_open(void)
{
    if(scr_notif == NULL) return;

    /* 归零入场态，避免先闪一帧终态 */
    for(uint8_t i = 0; i < NOTIF_CNT; i++) {
        if(notif_card[i]) {
            lv_obj_set_style_opa(notif_card[i], LV_OPA_TRANSP, 0);
            lv_obj_set_style_translate_y(notif_card[i], 22, 0);
        }
    }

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

    lv_obj_add_event_cb(c, notif_card_cb, LV_EVENT_CLICKED, NULL);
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

    lv_obj_t * cnt = lv_label_create(scr_notif);
    lv_obj_set_style_text_font(cnt, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(cnt, lv_color_hex(0xFF453A), 0);
    lv_label_set_text(cnt, "2 new");
    lv_obj_align(cnt, LV_ALIGN_TOP_RIGHT, -UI_SAFE_LR, 12);

    for(uint8_t i = 0; i < NOTIF_CNT; i++) {
        notif_card[i] = make_notif_card(i);
    }

    lv_obj_t * hint = lv_label_create(scr_notif);
    lv_obj_set_style_text_font(hint, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint, C_SUB, 0);
    lv_label_set_text(hint, "右滑返回");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -2);
}

/**********************
 *   8. 表盘选择器（点表盘底部页码点进入）
 **********************/
#define THUMB_W   50
#define THUMB_H   62
#define THUMB_Y   40
#define THUMB_GAP 6

static uint8_t faces_pending;

static void thumb_zoom_exec(void * var, int32_t v)
{
    lv_obj_set_style_transform_zoom((lv_obj_t *)var, (lv_coord_t)v, 0);
}

static void thumb_opa_exec(void * var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void faces_pick(uint8_t i)
{
    face_show((int8_t)i, false);
    lv_scr_load(scr_clock);
}

static void faces_do_pick(void)
{
    faces_pick(faces_pending);
}

static void face_thumb_cb(lv_event_t * e)
{
    lv_obj_t * card = lv_event_get_target(e);
    uint8_t i = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if(card == NULL || i >= FACE_CNT) return;

    static const uint32_t rc[FACE_CNT] = { 0xFF9F0A, 0x64D2FF, 0xBF5AF2 };
    faces_pending = i;
    zoom_reveal(card, rc[i], faces_do_pick);
}

static lv_obj_t * make_face_thumb(uint8_t i, lv_coord_t x)
{
    lv_obj_t * c = lv_obj_create(scr_faces);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, THUMB_W, THUMB_H);
    lv_obj_set_pos(c, x, THUMB_Y);
    lv_obj_set_style_radius(c, 16, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(0x0B0B0D), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c, (i == (uint8_t)face_idx) ? 2 : 1, 0);
    lv_obj_set_style_border_color(c, (i == (uint8_t)face_idx) ? C_ACCENT : lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(c, (i == (uint8_t)face_idx) ? LV_OPA_COVER : 24, 0);
    lv_obj_set_style_shadow_color(c, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_width(c, 14, 0);
    lv_obj_set_style_shadow_opa(c, 120, 0);
    lv_obj_set_style_clip_corner(c, true, 0);
    lv_obj_set_style_transform_pivot_x(c, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(c, lv_pct(50), 0);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c, face_thumb_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

    if(i == 0) {
        /* 大字号简洁款 */
        lv_obj_t * t = lv_label_create(c);
        lv_obj_set_style_text_font(t, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(t, C_WHITE, 0);
        lv_label_set_text(t, "10:09");
        lv_obj_align(t, LV_ALIGN_CENTER, 0, -8);

        lv_obj_t * d = lv_label_create(c);
        lv_obj_set_style_text_font(d, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(d, C_ORANGE, 0);
        lv_label_set_text(d, "12/12");
        lv_obj_align(d, LV_ALIGN_CENTER, 0, 10);
    }
    else if(i == 1) {
        /* 双行数字 + 竖向秒条 */
        lv_obj_t * th = lv_label_create(c);
        lv_obj_set_style_text_font(th, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(th, C_WHITE, 0);
        lv_label_set_text(th, "10");
        lv_obj_align(th, LV_ALIGN_TOP_MID, -7, 8);

        lv_obj_t * tm = lv_label_create(c);
        lv_obj_set_style_text_font(tm, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(tm, lv_color_hex(0x64D2FF), 0);
        lv_label_set_text(tm, "09");
        lv_obj_align(tm, LV_ALIGN_TOP_MID, -7, 26);

        lv_obj_t * sb = lv_obj_create(c);
        lv_obj_remove_style_all(sb);
        lv_obj_set_size(sb, 4, 34);
        lv_obj_set_pos(sb, 38, 12);
        lv_obj_set_style_radius(sb, 2, 0);
        lv_obj_set_style_bg_color(sb, lv_color_hex(0x64D2FF), 0);
        lv_obj_set_style_bg_opa(sb, LV_OPA_COVER, 0);
        lv_obj_clear_flag(sb, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    }
    else {
        /* 指针盘：外圈 + 时 / 分针 + 中心点 */
        lv_obj_t * rim = lv_obj_create(c);
        lv_obj_remove_style_all(rim);
        lv_obj_set_size(rim, 42, 42);
        lv_obj_center(rim);
        lv_obj_set_style_radius(rim, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(rim, 2, 0);
        lv_obj_set_style_border_color(rim, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_border_opa(rim, 55, 0);
        lv_obj_clear_flag(rim, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        static lv_point_t th[2] = { { 21, 21 }, { 21, 12 } };
        static lv_point_t tm[2] = { { 21, 21 }, { 29, 26 } };

        lv_obj_t * lh = lv_line_create(c);
        lv_obj_set_pos(lh, 4, 10);
        lv_line_set_points(lh, th, 2);
        lv_obj_set_style_line_color(lh, C_WHITE, 0);
        lv_obj_set_style_line_width(lh, 3, 0);
        lv_obj_set_style_line_rounded(lh, true, 0);
        lv_obj_clear_flag(lh, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t * lm = lv_line_create(c);
        lv_obj_set_pos(lm, 4, 10);
        lv_line_set_points(lm, tm, 2);
        lv_obj_set_style_line_color(lm, lv_color_hex(0xFF9F0A), 0);
        lv_obj_set_style_line_width(lm, 2, 0);
        lv_obj_set_style_line_rounded(lm, true, 0);
        lv_obj_clear_flag(lm, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t * dot = lv_obj_create(c);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 5, 5);
        lv_obj_align(dot, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, C_WHITE, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    }

    if(i == (uint8_t)face_idx) {
        lv_obj_t * mk = lv_label_create(c);
        lv_obj_set_style_text_font(mk, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(mk, C_ACCENT, 0);
        lv_label_set_text(mk, LV_SYMBOL_OK);
        lv_obj_align(mk, LV_ALIGN_TOP_RIGHT, -6, 4);
    }

    return c;
}

/* 缩略图错峰弹入 */
static void faces_pop_start_cb(lv_timer_t * t)
{
    if(t) lv_timer_del(t);

    for(uint8_t i = 0; i < FACE_CNT; i++) {
        lv_obj_t * c = face_thumb[i];
        if(c == NULL) continue;

        lv_anim_del(c, thumb_zoom_exec);
        lv_anim_del(c, thumb_opa_exec);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, c);
        lv_anim_set_values(&a, 150, 256);
        lv_anim_set_time(&a, 300);
        lv_anim_set_delay(&a, (uint32_t)i * 60);
        lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
        lv_anim_set_exec_cb(&a, thumb_zoom_exec);
        lv_anim_start(&a);

        lv_anim_init(&a);
        lv_anim_set_var(&a, c);
        lv_anim_set_values(&a, 0, 255);
        lv_anim_set_time(&a, 220);
        lv_anim_set_delay(&a, (uint32_t)i * 60);
        lv_anim_set_exec_cb(&a, thumb_opa_exec);
        lv_anim_start(&a);
    }
}

static void faces_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL) return;
        lv_dir_t d = lv_indev_get_gesture_dir(indev);
        if(d != LV_DIR_RIGHT && d != LV_DIR_BOTTOM) return;
    }
    lv_scr_load_anim(scr_clock, LV_SCR_LOAD_ANIM_OVER_BOTTOM, 220, 0, false);
}

static void faces_open(void)
{
    if(scr_faces == NULL) return;

    for(uint8_t i = 0; i < FACE_CNT; i++) {
        if(face_thumb[i]) {
            lv_obj_set_style_opa(face_thumb[i], LV_OPA_TRANSP, 0);
            lv_obj_set_style_transform_zoom(face_thumb[i], 150, 0);
        }
    }

    lv_scr_load_anim(scr_faces, LV_SCR_LOAD_ANIM_OVER_TOP, 240, 0, false);
    lv_timer_create(faces_pop_start_cb, 40, NULL);
}

static void build_faces_screen(void)
{
    scr_faces = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr_faces);
    lv_obj_set_style_bg_color(scr_faces, C_BG, 0);
    lv_obj_set_style_bg_opa(scr_faces, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr_faces, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_faces, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_faces, faces_back_cb, LV_EVENT_GESTURE, NULL);

    /* 背景冷光斑 */
    make_glow(scr_faces, -30, 120, 170, 0x0A84FF, 0x000000, 34);
    make_glow(scr_faces, 172, -40, 160, 0xFA114F, 0x000000, 30);

    lv_obj_t * back = lv_label_create(scr_faces);
    lv_obj_set_style_text_font(back, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(back, C_ACCENT, 0);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 36, 14);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 16);
    lv_obj_add_event_cb(back, faces_back_cb, LV_EVENT_CLICKED, NULL);

    /* 3 张缩略图：屏宽 296，3*50 + 2*6 = 162，居中左边距 (296-162)/2 = 67 */
    for(uint8_t i = 0; i < FACE_CNT; i++)
        face_thumb[i] = make_face_thumb(i, (lv_coord_t)(67 + i * (THUMB_W + THUMB_GAP)));

    lv_obj_t * hint = lv_label_create(scr_faces);
    lv_obj_set_style_text_font(hint, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint, C_SUB, 0);
    lv_label_set_text(hint, "点按选择");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -10);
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
        lv_label_set_text(charge_bolt, charge_low ? LV_SYMBOL_WARNING : LV_SYMBOL_CHARGE);
        lv_obj_set_style_text_color(charge_bolt, lv_color_hex(c), 0);
    }
    if(charge_pct_lbl) {
        lv_label_set_text_fmt(charge_pct_lbl, "%u%%", (unsigned)charge_pct);
    }
    if(charge_state_lbl) {
        lv_label_set_text(charge_state_lbl,
                          charge_low ? "低电量" : (charge_pct >= CHARGE_FULL ? "已充满" : "充电中"));
        lv_obj_set_style_text_color(charge_state_lbl, lv_color_hex(c), 0);
    }
}

static void charge_set_low(bool low)
{
    charge_low = low;
    charge_pct = low ? 8 : 62;
    charge_apply();
    if(low) charge_blink_start();
    else    charge_blink_stop();
}

/* 充电中每 380ms 加 1%，到 100% 停在“已充满” */
static void charge_tick_cb(lv_timer_t * t)
{
    (void)t;
    if(charge_low || charge_pct >= CHARGE_FULL) return;
    charge_pct++;
    charge_apply();
}

static void charge_back_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) {
        lv_indev_t * indev = lv_event_get_indev(e);
        if(indev == NULL || lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) return;
    }
    lv_scr_load_anim(scr_apps, LV_SCR_LOAD_ANIM_OVER_RIGHT, 220, 0, false);
}

/* 点按空白处：在“充电中”和“低电量”之间切换，方便看两种动效 */
static void charge_tap_cb(lv_event_t * e)
{
    if(lv_event_get_code(e) == LV_EVENT_GESTURE) return;
    charge_set_low(!charge_low);
}

static void charge_open(void)
{
    if(scr_charge == NULL) return;
    charge_set_low(false);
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
    lv_obj_add_event_cb(scr_charge, charge_tap_cb, LV_EVENT_CLICKED, NULL);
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
    lv_obj_align(hint, LV_ALIGN_BOTTOM_LEFT, 30, -12);

    lv_obj_t * hint2 = lv_label_create(scr_charge);
    lv_obj_set_style_text_font(hint2, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(hint2, C_SUB, 0);
    lv_label_set_text(hint2, "点按 低电量");
    lv_obj_align(hint2, LV_ALIGN_BOTTOM_RIGHT, -30, -12);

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

    charge_apply();
    lv_timer_create(charge_tick_cb, 380, NULL);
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
    if(alarms[i].on) {
        ui_st.alarm_on = true;
        speaker_statusbar_refresh();
        toast_show("闹钟已开启");
    }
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
    (void)e;
    alarm_ring_leave();
    toast_show("闹钟已停止");
}

static void alarm_snooze_fire_cb(lv_timer_t * t)
{
    (void)t;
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

    alarm_ring_prev = lv_scr_act();
    mus_playing = false;                     /* 闹钟优先级最高：抢占播放 */

    alarm_t * a = &alarms[alarm_ring_idx < ALARM_CNT ? alarm_ring_idx : 0];
    if(alarm_ring_time_lbl) lv_label_set_text_fmt(alarm_ring_time_lbl, "%02d:%02d", a->hh, a->mm);
    if(alarm_ring_sub_lbl)
        lv_label_set_text_fmt(alarm_ring_sub_lbl, "%s · %s", alarm_rep_names[a->rep], ring_names[a->ring]);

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

    /* 右上角音源标签：蓝牙 / 在线 */
    mus_src_tag = lv_label_create(scr_music);
    lv_obj_set_style_text_font(mus_src_tag, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(mus_src_tag, UI_BLUE, 0);
    lv_obj_set_style_bg_color(mus_src_tag, UI_CARD, 0);
    lv_obj_set_style_bg_opa(mus_src_tag, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(mus_src_tag, 8, 0);
    lv_obj_set_style_pad_hor(mus_src_tag, 8, 0);
    lv_obj_set_style_pad_ver(mus_src_tag, 1, 0);
    lv_label_set_text(mus_src_tag, "蓝牙");
    lv_obj_align(mus_src_tag, LV_ALIGN_TOP_RIGHT, -20, 24);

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

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, mus_cover);
    lv_anim_set_exec_cb(&a, mus_cover_zoom_cb);
    lv_anim_set_values(&a, 250, 264);
    lv_anim_set_time(&a, 1800);
    lv_anim_set_playback_time(&a, 1800);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&a);

    lv_obj_t * name = lv_label_create(scr_music);
    lv_obj_set_style_text_font(name, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(name, C_WHITE, 0);
    lv_label_set_text(name, "Sunny Day");
    lv_obj_align(name, LV_ALIGN_TOP_MID, 0, 118);

    mus_artist = lv_label_create(scr_music);
    lv_obj_set_style_text_font(mus_artist, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(mus_artist, C_SUB, 0);
    lv_label_set_text(mus_artist, "来自 iPhone 15 Pro");
    lv_obj_align(mus_artist, LV_ALIGN_TOP_MID, 0, 138);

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

    make_mus_btn(mus_ctrl, 94, 192, 34, NULL, LV_SYMBOL_PREV, mus_skip_cb, (void *)(intptr_t)-1);
    make_mus_btn(mus_ctrl, 131, 190, 38, &mus_play_sym, LV_SYMBOL_PAUSE, mus_play_cb, NULL);
    make_mus_btn(mus_ctrl, 176, 192, 34, NULL, LV_SYMBOL_NEXT, mus_skip_cb, (void *)(intptr_t)1);

    mus_source_apply();
    mus_refresh();
    mus_ctrl_show();
    lv_timer_create(mus_tick_cb, 1000, NULL);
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

static void ai_set_state(uint8_t st)
{
    ai_state = st;

    for(uint8_t i = 0; i < 3; i++) {
        ai_vis(ai_ripple[i], st == AI_LISTEN);
        ai_vis(ai_dot[i],    st == AI_THINK);
    }
    ai_vis(ai_state_lbl, st == AI_LISTEN);
    ai_vis(ai_reply_lbl, st == AI_REPLY);

    if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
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
    if(ai_state == AI_LISTEN)      ai_set_state(AI_THINK);
    else if(ai_state == AI_THINK)  ai_set_state(AI_REPLY);
    else                           ai_close();
}

static void ai_close(void)
{
    if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
    if(ai_ducked) { watch_ui_music_duck(false); ai_ducked = false; }

    lv_obj_t * back = (ai_prev != NULL) ? ai_prev : scr_clock;
    ai_prev = NULL;
    lv_scr_load_anim(back, LV_SCR_LOAD_ANIM_FADE_ON, 200, 0, false);
}

/* 对外入口：唤醒词 / 长按表盘 / 环形菜单「对话」 */
void watch_ui_ai_open(void)
{
    if(ui_st.mic_muted) {
        speaker_toast("麦克风已关闭");     /* 静音时不进收音 */
        return;
    }

    ai_prev = lv_scr_act();
    if(ai_prev == scr_ai) ai_prev = scr_clock;

    /* 音乐播放中被唤醒：ducking，对话结束恢复 */
    ai_ducked = (ai_prev == scr_music && mus_playing);
    if(ai_ducked) watch_ui_music_duck(true);

    lv_scr_load(scr_ai);
    ai_set_state(AI_LISTEN);
    speaker_statusbar_refresh();
}

static void ai_tap_cb(lv_event_t * e)
{
    (void)e;
    /* 轻触：推进下一态（回复中轻触 = 打断并结束） */
    if(ai_state == AI_LISTEN)      ai_set_state(AI_THINK);
    else if(ai_state == AI_THINK)  ai_set_state(AI_REPLY);
    else                           ai_close();
}

static void ai_gesture_cb(lv_event_t * e)
{
    lv_indev_t * indev = lv_event_get_indev(e);
    if(indev == NULL) return;
    if(lv_indev_get_gesture_dir(indev) == LV_DIR_RIGHT) ai_close();
}

/* ---- AI 平台：豆包 / 京东 / 千问 ---- */
typedef struct {
    const char * name;          /* 芯片文字 */
    const char * hello;         /* 切到该平台时的欢迎语 */
    uint32_t     c_light;       /* 圆核 / 涟漪 / 芯片边 亮色 */
    uint32_t     c_dark;        /* 圆核渐变下色 / 选中芯片底 */
} ai_plat_t;

static const ai_plat_t ai_plats[AI_PLATFORM_CNT] = {
    { "豆包", "你好，我是豆包",  0x0A84FF, 0x0551D0 },
    { "京东", "京东助手在听",    0xFF4B3F, 0x8E0B05 },
    { "千问", "我是千问，请讲",  0x7B61FF, 0x4C31C8 },
};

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
    if(ai_state_lbl) lv_obj_set_style_text_color(ai_state_lbl, lv_color_hex(p->c_light), 0);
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
    ai_set_state(AI_LISTEN);        /* 换平台回到「在听」 */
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

    /* 平台芯片行：豆包 / 京东 / 千问，点击即时切换（y=30，避开关闭键与涟漪球） */
    for(uint8_t i = 0; i < AI_PLATFORM_CNT; i++) {
        lv_obj_t * p = lv_obj_create(scr_ai);
        lv_obj_remove_style_all(p);
        lv_obj_set_size(p, 52, 20);
        lv_obj_align(p, LV_ALIGN_TOP_MID, (lv_coord_t)((int32_t)i * 58 - 58), 30);
        lv_obj_set_style_radius(p, 10, 0);
        lv_obj_set_style_bg_color(p, C_ROW, 0);
        lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(p, 1, 0);
        lv_obj_set_style_border_color(p, C_HL, 0);
        lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(p, ai_plat_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        press_feedback(p);

        lv_obj_t * l = lv_label_create(p);
        lv_obj_set_style_text_font(l, &lv_font_watch_14, 0);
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

    /* 「在听」 */
    ai_state_lbl = lv_label_create(scr_ai);
    lv_obj_set_style_text_font(ai_state_lbl, &lv_font_watch_14, 0);
    lv_obj_set_style_text_color(ai_state_lbl, UI_ACCENT, 0);
    lv_label_set_text(ai_state_lbl, "在听");
    lv_obj_align(ai_state_lbl, LV_ALIGN_TOP_MID, 0, AI_CY + 52);

    /* 思考三点 */
    for(uint8_t i = 0; i < 3; i++) {
        lv_obj_t * d = lv_obj_create(scr_ai);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 8, 8);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, C_WHITE, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_align(d, LV_ALIGN_TOP_MID, (lv_coord_t)((int32_t)i * 20 - 20), AI_CY + 56);
        lv_obj_add_flag(d, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        ai_dot[i] = d;
    }
    ai_dots_start();

    /* 一句回复（不做聊天历史） */
    ai_reply_lbl = lv_label_create(scr_ai);
    lv_obj_set_style_text_font(ai_reply_lbl, &lv_font_watch_20, 0);
    lv_obj_set_style_text_color(ai_reply_lbl, C_WHITE, 0);
    lv_obj_set_style_text_align(ai_reply_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(ai_reply_lbl, 256);
    lv_label_set_long_mode(ai_reply_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(ai_reply_lbl, "你好，我在");
    lv_obj_align(ai_reply_lbl, LV_ALIGN_TOP_MID, 0, AI_CY + 40);
    lv_obj_add_flag(ai_reply_lbl, LV_OBJ_FLAG_HIDDEN);

    ai_plat_apply();
    ai_set_state(AI_LISTEN);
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
        lv_scr_load(scr_faces);
        /* 缩略图入场起点是透明+缩小，截图前直接落到终态 */
        for(uint8_t i = 0; i < FACE_CNT; i++) {
            if(face_thumb[i]) {
                lv_anim_del(face_thumb[i], thumb_zoom_exec);
                lv_anim_del(face_thumb[i], thumb_opa_exec);
                lv_obj_set_style_opa(face_thumb[i], LV_OPA_COVER, 0);
                lv_obj_set_style_transform_zoom(face_thumb[i], 256, 0);
            }
        }
        wshot("w18_faces.bmp");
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
        speaker_confirm("恢复出厂设置", "确定要抹掉所有设置？\n此操作不可撤销", NULL);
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
        mus_pos = 42;
        mus_playing = true;
        music_enter(UI_SRC_BT);
        if(mus_play_sym) lv_label_set_text(mus_play_sym, LV_SYMBOL_PAUSE);
        mus_refresh();
        mus_ctrl_show();
        wshot("w26_music_bt.bmp");
        break;
    case 26:
        /* 阶段 3 验收：在线音乐页（右上【在线】标签） */
        music_enter(UI_SRC_ONLINE);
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
        /* 平台即时切换：京东 / 千问 */
        ai_platform = 1;
        ai_plat_apply();
        ai_set_state(AI_LISTEN);
        if(ai_auto_tmr) { lv_timer_del(ai_auto_tmr); ai_auto_tmr = NULL; }
        wshot("w28b_ai_jd.bmp");
        ai_platform = 2;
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
        ai_ducked = false;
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
        speaker_confirm("恢复出厂设置", "确定要抹掉所有设置？\n此操作不可撤销", factory_reset_cb);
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
 *   休眠：空闲自动回表盘（息屏时钟）
 **********************/
#define IDLE_SLEEP_MS   20000

static void idle_check_cb(lv_timer_t * t)
{
    (void)t;
    lv_obj_t * act = lv_scr_act();
    if(act == NULL || act == scr_boot || act == scr_clock) return;
    if(ota_step == 1 || ota_step == 3) return;      /* 检查/下载升级中不打断 */
    if(lv_disp_get_inactive_time(NULL) < IDLE_SLEEP_MS) return;

    /* 用户离开了：先渐黑，再亮回表盘当息屏时钟 */
    dim_sleep();
}

/**********************
 *      初始化
 **********************/
void watch_ui_init(lv_ui * ui)
{
    gui = ui;

    build_boot_screen();
    build_clock_screen();
    build_apps_screen();
    build_settings_screen();
    build_datetime_screen();
    build_ota_screen();
    build_glass_screen();
    build_pair_screen();
    build_bt_screen();
    build_wifi_screen();
    build_wifi_pass_screen();
    build_wifi_state_screen();
    build_about_screen();
    build_music_screen();
    build_ai_screen();
    build_cc_screen();
    build_notif_screen();
    build_faces_screen();
    build_charge_screen();
    build_alarm_list_screen();
    build_alarm_edit_screen();
    build_ring_screen();
    build_alarm_ring_screen();

    lv_obj_clear_flag(lv_layer_top(), LV_OBJ_FLAG_CLICKABLE);

    /* 全局组件（状态栏 / 浮条 / 音量 / 确认弹窗）初始化 */
    speaker_ui_init();

    /* 空闲检测：离开后自动回表盘（息屏时钟） */
#if !WATCH_SHOT
    lv_timer_create(idle_check_cb, 1000, NULL);
#endif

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