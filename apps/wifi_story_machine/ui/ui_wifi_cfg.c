/* 屏幕配网 UI + 豆包占位页
 *
 * 可见面板 296x240（物理横屏），本文件在 296x240 逻辑画布上绘制，
 * 推屏前软件旋转到 LCD 原生竖屏 240x296（与 ui_demo_slide.c 一致）。
 * 触摸已按原生竖屏 1:1 标定，这里只做坐标旋转，不改触摸驱动参数。
 *
 * 流程：
 *   启动 -> 有保存的 WiFi 则等自动连接，连上直接进豆包页
 *        -> 否则扫描 WiFi，按信号强度显示前 10 个
 *        -> 点击某个 WiFi -> 密码键盘 -> 连接 -> DHCP 成功 -> 豆包页
 *
 * 所有像素坐标必须限制在 296x240 内，不允许越界。
 */

#include "system/includes.h"
#include "app_config.h"
#include "lcd_drive.h"
#include "lcd_data_driver.h"
#include "font/font_textout.h"
#include "font/font_all.h"
#include "font/language_list.h"
#include "wifi/wifi_connect.h"
#include "syscfg/syscfg_id.h"
#ifdef CONFIG_ASSIGN_MACADDR_ENABLE
#include "net/assign_macaddr.h"
#endif
#include "../llm/story_voice.h"
#include "dev_manager.h"
#include "dev_update.h"
#include "update/update.h"
#include "../ota/net_ota_update.h"

#if defined(CONFIG_BOARD_7912AB) && TCFG_LCD_JD9853_ENABLE && CONFIG_STORY_UI_WIFI_CFG

#define WF_W                    296     /* 可见宽度，禁止越界 */
#define WF_H                    240     /* 可见高度，禁止越界 */
#define WF_FB_BYTES             (WF_W * WF_H * 2)
#define WF_LCD_BYTES            (LCD_W * LCD_H * 2)

/* 屏幕四角是圆角，所有文字/控件都要留安全边距，不要贴边 */
#define WF_SAFE_X               24
#define WF_TITLE_H              36
#define WF_FONT_H               24

/* 列表：大字号，每页 6 行，可上下滑动，最多保留 20 个 */
#define WF_LIST_Y               40
#define WF_ROW_H                32
#define WF_LIST_ROWS            ((WF_H - WF_LIST_Y) / WF_ROW_H)
#define WF_MAX_AP               20

/* 密码页：9 键 T9 */
#define WF_SSID_Y               40
#define WF_PWD_BOX_Y            66
#define WF_PWD_BOX_H            30
#define WF_T9_X0                16
#define WF_T9_Y0                100
#define WF_T9_KEY_W             84
#define WF_T9_KEY_H             32
#define WF_T9_GAP_X             2
#define WF_T9_GAP_Y             2

/* 豆包页 */
#define WF_DB_BTN_Y             204
#define WF_DB_BTN_H             28
#define WF_DB_BTN_W             112
/* 顶部一行：豆包/千问/京东 + 升级 */
#define WF_DB_SEL_Y             6
#define WF_DB_SEL_H             24
#define WF_DB_SEL_W             58
#define WF_DB_SEL_X0            24
#define WF_DB_SEL_GAP           4
/* 升级按钮紧跟在三个平台按钮之后 */
#define WF_DB_UPG_X             (WF_DB_SEL_X0 + STORY_VOICE_PLATFORM_NUM * (WF_DB_SEL_W + WF_DB_SEL_GAP))
#define WF_DB_UPG_Y             WF_DB_SEL_Y
#define WF_DB_UPG_W             WF_DB_SEL_W
#define WF_DB_UPG_H             WF_DB_SEL_H

/* 颜色（逻辑 RGB565，直接以大端写入 framebuffer） */
#define C_BG                    0x18E3
#define C_TITLE                 0x0A6D
#define C_ROW                   0x2965
#define C_ROW_ALT               0x2104
#define C_ROW_SEL               0x3D8F
#define C_TEXT                  0xFFFF
#define C_TEXT_DIM              0xBDF7
#define C_ACCENT                0x07FF
#define C_OK                    0x07E0
#define C_ERR                   0xF800
#define C_KEY                   0x4A69
#define C_KEY_EDGE              0x6B4D
#define C_BOX                   0xF7DE

/* 触摸上报坐标 -> 逻辑横屏坐标（与 dp_flush 旋转互逆） */
#define WF_TOUCH_X(ry)          (LCD_H - 1 - (ry))
#define WF_TOUCH_Y(rx)          ((rx))

struct wf_ap {
    char ssid[33];
    s8 rssi;
    u8 auth;
};

enum {
    WF_PAGE_BOOT = 0,
    WF_PAGE_SCAN,
    WF_PAGE_LIST,
    WF_PAGE_PASS,
    WF_PAGE_CONN,
    WF_PAGE_DOUBAO,
};

/* 键盘按键动作码（>0x7f） */
#define WF_KEY_SHIFT            0x100
#define WF_KEY_DEL              0x101
#define WF_KEY_MODE             0x102
#define WF_KEY_CLEAR            0x103
#define WF_KEY_SPACE            0x104

#define WF_MAX_KEYS             44

struct wf_key {
    s16 x, y, w, h;
    char label[16];
    u16 code;       /* 动作码 0x100+ 不能用 u8，否则会被截断 */
};

static u8 *wf_fb;               /* 296x240 逻辑缓冲 */
static u8 *wf_lcd;              /* 240x296 原生缓冲 */
static struct font_info *wf_font;

static int wf_clip_x0, wf_clip_y0, wf_clip_x1, wf_clip_y1;

static int wf_page;

static struct wf_ap wf_aps[WF_MAX_AP];
static int wf_ap_cnt;
static struct wf_ap wf_sel;

/* 列表滚动 */
static int wf_list_top;         /* 当前显示的第一项索引 */
static int wf_list_drag_y;      /* 滑动锚点 */
static int wf_list_dragging;

/* 9 键 T9 输入 */
enum {
    WF_T9_ABC = 0,
    WF_T9_ABC_UP,
    WF_T9_NUM,
};
static int wf_t9_mode;
static int wf_t9_key;           /* 上一次按键的字符键 */
static int wf_t9_idx;           /* 该键已循环到的字符下标 */
static u32 wf_t9_time;

/* 按下反馈：手指按下立即高亮，松手执行动作并恢复 */
enum {
    WF_BTN_NONE = 0,
    WF_BTN_REFRESH,
    WF_BTN_BACK,
    WF_BTN_CONNECT,
    WF_BTN_CLEAR,
    WF_BTN_RECONFIG,
    WF_BTN_BACK_CAROUSEL,
    WF_BTN_UPGRADE,
};
static int wf_press_key = -1;   /* 密码页按下的键下标 */
static int wf_press_row = -1;   /* 列表页按下的 WiFi 索引 */
static int wf_press_btn = WF_BTN_NONE;
static int wf_press_platform = -1;  /* 豆包页按下的云平台 */
static int wf_action_down;      /* 密码键已在按下时执行，松手不再重复 */

static char wf_pwd[65];
static int wf_pwd_len;

static char wf_status[64];
static u16 wf_status_color;

#if CONFIG_OTA_NET_UPDATE
static int wf_ota_state_shown = -1; /* 豆包页当前显示的网络升级状态 */
static int wf_ota_pct_shown = -1;   /* 当前显示的下载百分比 */
#endif

static int wf_rt_state_shown = -1;  /* 豆包页当前显示的语音 agent 状态 */
static int wf_talk_press;           /* 豆包页按住说话中 */

static struct wf_key wf_keys[WF_MAX_KEYS];
static int wf_key_cnt;

static u32 wf_conn_t0;
static u32 wf_last_draw;
static int wf_conn_done;
static u32 wf_conn_succ_ms;
static int wf_reconfig;         /* 用户主动重新配网，不要被后台连接拉回豆包页 */
static int wf_back_carousel;    /* 豆包页点“返回”后回到图片轮播 */

extern int spt5113c_get_touch(int *x, int *y, int *down);
extern void wifi_sta_connect(char *ssid, char *pwd, char save);
extern int wifi_bringup_is_on_done(void);

/* “重新配网”标志：点按钮后写 VM，掉电重启仍进配网界面；
   新网络连接成功后再清掉 */
static int wf_reconfig_flag_get(void)
{
    u8 v = 0;

    if (syscfg_read(VM_STORY_WIFI_RECONFIG_INDEX, &v, sizeof(v)) != sizeof(v)) {
        return 0;
    }
    return v ? 1 : 0;
}

static void wf_reconfig_flag_set(u8 on)
{
    syscfg_write(VM_STORY_WIFI_RECONFIG_INDEX, &on, sizeof(on));
}

/* 删掉所有保存过的 SSID + 当前模式记录：避免重启后 WiFi 栈又自动连回旧路由 */
static void wf_clear_stored_wifi(void)
{
    struct wifi_stored_sta_info stored[NETWORK_SSID_INFO_CNT];

    for (int round = 0; round < NETWORK_SSID_INFO_CNT + 2; round++) {
        int n = wifi_get_stored_sta_info(stored);

        if (n <= 0) {
            break;
        }
        if (n > NETWORK_SSID_INFO_CNT) {
            n = NETWORK_SSID_INFO_CNT;
        }
        for (int i = 0; i < n; i++) {
            printf("WIFI_CFG: del stored [%s]\n", (char *)stored[i].ssid);
            wifi_del_stored_sta_info((char *)stored[i].ssid);
        }
    }
    /* 清掉 WIFI_INFO_IDX 中的当前 STA 配置，防止重置/重启后按旧记录回连 */
    wifi_store_mode_info(SMP_CFG_MODE, "", "");
}

#if CONFIG_STORY_WAKE_WORD_ENABLE
extern int aisp_open(u16 sample_rate);
extern void aisp_suspend(void);
extern void aisp_resume(void);

static volatile int wf_wake_req;
static int wf_kws_started;
static int wf_kws_ok;
static int wf_wake_session;
static int wf_wake_resume_pending;
static u32 wf_wake_resume_ms;

/* JLKWS 唤醒词回调（运行在 KWS 任务里）。
   LVGL 对话页使用 watch_ui.c 里的同名强符号回调，这里旧的豆包页面板只在
   非 LVGL UI 构建时定义，避免重复符号。 */
#if !CONFIG_STORY_UI_LVGL_DEMO
void app_wake_word_detected(int ret)
{
    (void)ret;
    wf_wake_req = 1;
}
void app_wake_word_cmd(int ret)
{
    (void)ret;      /* 旧面板不支持本地指令词 */
}
#endif
#endif

/* ---------------- 基础绘制 ---------------- */

/* 面板通路：大端 RGB565 + JD9853 0x21 Display Inversion ON。
   与 2026-11-25 验证过的 DUI 资源字节序一致，不做软件反色/交换。 */

static void wf_clip_set(int x0, int y0, int x1, int y1)
{
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > WF_W) {
        x1 = WF_W;
    }
    if (y1 > WF_H) {
        y1 = WF_H;
    }
    wf_clip_x0 = x0;
    wf_clip_y0 = y0;
    wf_clip_x1 = x1;
    wf_clip_y1 = y1;
}

static void wf_px(int x, int y, u16 color)
{
    if (x < wf_clip_x0 || x >= wf_clip_x1 || y < wf_clip_y0 || y >= wf_clip_y1) {
        return;
    }
    u8 *p = wf_fb + (y * WF_W + x) * 2;
    p[0] = color >> 8;      /* 大端 RGB565：高字节在前 */
    p[1] = color & 0xff;
}

static void wf_fill(int x, int y, int w, int h, u16 color)
{
    int x1 = x + w;
    int y1 = y + h;

    for (int yy = y; yy < y1; yy++) {
        for (int xx = x; xx < x1; xx++) {
            wf_px(xx, yy, color);
        }
    }
}

static void wf_frame(int x, int y, int w, int h, u16 color)
{
    wf_fill(x, y, w, 1, color);
    wf_fill(x, y + h - 1, w, 1, color);
    wf_fill(x, y, 1, h, color);
    wf_fill(x + w - 1, y, 1, h, color);
}

/* 字库点阵输出：bit=1 处画前景色，背景保持原样 */
static void wf_font_putchar(struct font_info *info, u8 *pixel, u16 width, u16 height, u16 x, u16 y)
{
    u16 color = (u16)info->disp.color;

    for (int j = 0; j < (height + 7) / 8; j++) {
        for (int i = 0; i < width; i++) {
            u8 bits = pixel[j * width + i];
            for (int h = 0; h < 8; h++) {
                if ((j * 8 + h) >= height) {
                    break;
                }
                if (bits & BIT(h)) {
                    wf_px(x + i, y + j * 8 + h, color);
                }
            }
        }
    }
}

static int wf_text_width(const char *s)
{
    if (!wf_font || !s || !s[0]) {
        return 0;
    }
    return font_textu_width(wf_font, (u8 *)s, strlen(s));
}

static void wf_text(int x, int y, const char *s, u16 color, int max_w)
{
    if (!wf_font || !s || !s[0] || max_w <= 0) {
        return;
    }
    wf_clip_set(x, y, x + max_w, y + WF_FONT_H);
    wf_font->flags = FONT_SHOW_PIXEL;
    wf_font->text_width = max_w;
    wf_font->text_height = WF_FONT_H;
    wf_font->disp.color = color;
    font_textout_utf8(wf_font, (u8 *)s, (u16)strlen(s), x, y);
    wf_clip_set(0, 0, WF_W, WF_H);
}

/* 在 [x0, x1) 区域内水平居中显示文字 */
static void wf_text_center(int x0, int x1, int y, const char *s, u16 color)
{
    int w = wf_text_width(s);
    int x = x0 + (x1 - x0 - w) / 2;

    if (x < x0) {
        x = x0;
    }
    wf_text(x, y, s, color, x1 - x);
}

/* 没有开机轮播后，由 WiFi UI 第一帧负责点亮背光并确认按键开机 */
static void wf_backlight_on_once(void)
{
    static u8 done;

    if (done) {
        return;
    }
    done = 1;
#ifdef CONFIG_STORY_BRINGUP
    {
        extern u8 power_key_is_user_off(void);
        extern void power_key_boot_confirm(void);

        if (power_key_is_user_off()) {
            return;
        }
        power_key_boot_confirm();
    }
#endif
    lcd_bl_pinstate(1);
}

/* 逻辑画布旋转推屏：逻辑 (px,py) -> 原生 (py, LCD_H-1-px) */
static void wf_flush(void)
{
    for (int py = 0; py < WF_H; py++) {
        const u8 *src = wf_fb + py * WF_W * 2;
        for (int px = 0; px < WF_W; px++) {
            int nx = py;
            int ny = LCD_H - 1 - px;
            u8 *dst = wf_lcd + (ny * LCD_W + nx) * 2;
            dst[0] = src[2 * px];
            dst[1] = src[2 * px + 1];
        }
    }
    lcd_set_draw_area(0, LCD_W - 1, 0, LCD_H - 1);
    ui_send_data_ready(wf_lcd, WF_LCD_BYTES);
    wf_backlight_on_once();
}

/* ---------------- 通用控件 ---------------- */

static void wf_title_ex(const char *title, const char *right, u16 right_color)
{
    int ty = (WF_TITLE_H - WF_FONT_H) / 2;

    wf_fill(0, 0, WF_W, WF_TITLE_H, C_TITLE);
    wf_text(WF_SAFE_X, ty, title, C_TEXT, WF_W - WF_SAFE_X * 2);
    if (right && right[0]) {
        int w = wf_text_width(right);
        wf_text(WF_W - WF_SAFE_X - w, ty, right, right_color, w + 2);
    }
}

static void wf_title(const char *title, const char *right)
{
    wf_title_ex(title, right, C_TEXT);
}

static void wf_signal_bars(int x, int base_y, int level, u16 on)
{
    static const u8 hgt[4] = {4, 7, 10, 13};

    for (int i = 0; i < 4; i++) {
        u16 c = (i < level) ? on : C_TEXT_DIM;
        wf_fill(x + i * 6, base_y - hgt[i], 4, hgt[i], c);
    }
}

static void wf_lock(int x, int y, u16 color)
{
    wf_fill(x + 2, y, 5, 2, color);
    wf_px(x + 1, y + 1, color);
    wf_px(x + 7, y + 1, color);
    wf_px(x, y + 2, color);
    wf_px(x + 8, y + 2, color);
    wf_fill(x, y + 3, 9, 6, color);
    wf_px(x + 4, y + 5, C_BG);
    wf_px(x + 4, y + 6, C_BG);
}

static int wf_rssi_level(int rssi)
{
    if (rssi >= -55) {
        return 4;
    }
    if (rssi >= -67) {
        return 3;
    }
    if (rssi >= -78) {
        return 2;
    }
    return 1;
}

static void wf_button(int x, int y, int w, int h, const char *label, u16 bg, u16 fg)
{
    wf_fill(x, y, w, h, bg);
    wf_frame(x, y, w, h, C_KEY_EDGE);
    wf_text_center(x + 2, x + w - 2, y + (h - WF_FONT_H) / 2, label, fg);
}

/* ---------------- 各页面 ---------------- */

static void wf_draw_boot(const char *msg, int dots)
{
    char buf[64];

    wf_fill(0, 0, WF_W, WF_H, C_BG);
    wf_title("WiFi 配网", NULL);
    snprintf(buf, sizeof(buf), "%s%.*s", msg, dots, "...");
    wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X,
                   WF_H / 2 - WF_FONT_H / 2, buf, C_TEXT);
    wf_flush();
}

static void wf_draw_scan(int dots)
{
    char buf[32];

    wf_fill(0, 0, WF_W, WF_H, C_BG);
    wf_title("正在扫描 WiFi", NULL);
    snprintf(buf, sizeof(buf), "请稍候%.*s", dots, "...");
    wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X,
                   WF_H / 2 - WF_FONT_H / 2, buf, C_TEXT_DIM);
    wf_flush();
}

static void wf_draw_list(void)
{
    char title[48];
    int rows = WF_LIST_ROWS;
    int max_top = (wf_ap_cnt > rows) ? (wf_ap_cnt - rows) : 0;

    if (wf_list_top > max_top) {
        wf_list_top = max_top;
    }
    if (wf_list_top < 0) {
        wf_list_top = 0;
    }

    wf_fill(0, 0, WF_W, WF_H, C_BG);
    snprintf(title, sizeof(title), "选择 WiFi (%d)", wf_ap_cnt);
    wf_title_ex(title, "刷新",
                wf_press_btn == WF_BTN_REFRESH ? C_ACCENT : C_TEXT);

    if (wf_ap_cnt == 0) {
        wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X,
                       WF_H / 2 - WF_FONT_H / 2,
                       wf_status[0] ? wf_status : "未扫描到 WiFi",
                       wf_status[0] ? wf_status_color : C_TEXT_DIM);
        wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X,
                       WF_H / 2 + WF_FONT_H,
                       "点右上角刷新", C_TEXT_DIM);
        wf_flush();
        return;
    }

    for (int r = 0; r < rows; r++) {
        int i = wf_list_top + r;
        int y = WF_LIST_Y + r * WF_ROW_H;
        u16 bg;

        if (i >= wf_ap_cnt) {
            break;
        }
        bg = (i == wf_press_row) ? C_ROW_SEL :
             ((i & 1) ? C_ROW_ALT : C_ROW);
        /* 左右留 16px 安全边距，文字再缩进 8px */
        wf_fill(16, y, WF_W - 32, WF_ROW_H - 2, bg);
        wf_text(24, y + (WF_ROW_H - 2 - WF_FONT_H) / 2, wf_aps[i].ssid,
                C_TEXT, WF_W - 24 - 72);
        if (wf_aps[i].auth != WIFI_AUTH_MODE_OPEN) {
            wf_lock(WF_W - 62, y + 8, C_TEXT_DIM);
        }
        wf_signal_bars(WF_W - 46, y + WF_ROW_H - 8,
                       wf_rssi_level(wf_aps[i].rssi), C_ACCENT);
    }

    /* 右侧滚动条（避开圆角，最右只到 290） */
    if (wf_ap_cnt > rows) {
        int track_y = WF_LIST_Y;
        int track_h = rows * WF_ROW_H - 2;
        int thumb_h = track_h * rows / wf_ap_cnt;
        int thumb_y;

        if (thumb_h < 10) {
            thumb_h = 10;
        }
        thumb_y = track_y + (track_h - thumb_h) * wf_list_top / (wf_ap_cnt - rows);
        wf_fill(WF_W - 8, track_y, 3, track_h, C_ROW_ALT);
        wf_fill(WF_W - 8, thumb_y, 3, thumb_h, C_ACCENT);
    }
    wf_flush();
}

static void wf_key_set(int x, int y, int w, int h, const char *label, u16 code)
{
    struct wf_key *k = &wf_keys[wf_key_cnt++];

    k->x = x;
    k->y = y;
    k->w = w;
    k->h = h;
    strncpy(k->label, label, sizeof(k->label) - 1);
    k->label[sizeof(k->label) - 1] = 0;
    k->code = code;
}

/* 9 键 T9 字符表（下标 = 按键数字） */
static const char *wf_t9_letters(int digit)
{
    static const char *map[10] = {
        " ", ".,?!-_@#", "abc", "def", "ghi", "jkl",
        "mno", "pqrs", "tuv", "wxyz",
    };

    return (digit >= 0 && digit <= 9) ? map[digit] : "";
}

static void wf_keys_build(void)
{
    wf_key_cnt = 0;

    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            int d = r * 3 + c + 1;
            char label[16];

            if (wf_t9_mode == WF_T9_NUM) {
                snprintf(label, sizeof(label), "%d", d);
            } else if (d == 1) {
                snprintf(label, sizeof(label), "1符号");
            } else {
                const char *s = wf_t9_letters(d);

                snprintf(label, sizeof(label), "%d%s", d, s);
                if (wf_t9_mode == WF_T9_ABC_UP) {
                    for (char *p = label + 1; *p; p++) {
                        if (*p >= 'a' && *p <= 'z') {
                            *p -= 32;
                        }
                    }
                }
            }
            wf_key_set(WF_T9_X0 + c * (WF_T9_KEY_W + WF_T9_GAP_X),
                       WF_T9_Y0 + r * (WF_T9_KEY_H + WF_T9_GAP_Y),
                       WF_T9_KEY_W, WF_T9_KEY_H, label, '0' + d);
        }
    }

    {
        int y = WF_T9_Y0 + 3 * (WF_T9_KEY_H + WF_T9_GAP_Y);
        const char *mode = (wf_t9_mode == WF_T9_ABC) ? "abc" :
                           (wf_t9_mode == WF_T9_ABC_UP) ? "ABC" : "123";

        wf_key_set(WF_T9_X0, y, WF_T9_KEY_W, WF_T9_KEY_H, mode, WF_KEY_MODE);
        if (wf_t9_mode == WF_T9_NUM) {
            wf_key_set(WF_T9_X0 + (WF_T9_KEY_W + WF_T9_GAP_X), y,
                       WF_T9_KEY_W, WF_T9_KEY_H, "0", '0');
        } else {
            wf_key_set(WF_T9_X0 + (WF_T9_KEY_W + WF_T9_GAP_X), y,
                       WF_T9_KEY_W, WF_T9_KEY_H, "0 空格", '0');
        }
        wf_key_set(WF_T9_X0 + 2 * (WF_T9_KEY_W + WF_T9_GAP_X), y,
                   WF_T9_KEY_W, WF_T9_KEY_H, "删除", WF_KEY_DEL);
    }
}

static void wf_draw_pass(void)
{
    char buf[96];
    char show[80];
    int ty = (WF_TITLE_H - WF_FONT_H) / 2;
    int bx = WF_SAFE_X;
    int bw = WF_W - WF_SAFE_X * 2;
    int box_text_w = bw - 64;

    wf_fill(0, 0, WF_W, WF_H, C_BG);

    /* 标题栏：左返回 / 中标题 / 右连接 */
    wf_fill(0, 0, WF_W, WF_TITLE_H, C_TITLE);
    wf_text(WF_SAFE_X, ty, "返回",
            wf_press_btn == WF_BTN_BACK ? C_ACCENT : C_TEXT, 80);
    {
        int w = wf_text_width("连接");
        u16 c = wf_press_btn == WF_BTN_CONNECT ? C_ACCENT :
                (wf_pwd_len ? C_TEXT : C_TEXT_DIM);

        wf_text(WF_W - WF_SAFE_X - w, ty, "连接", c, w + 2);
    }
    wf_text_center(90, WF_W - 90, ty, "WiFi 密码", C_TEXT);

    /* SSID / 错误提示 */
    if (wf_status[0]) {
        wf_text(WF_SAFE_X, WF_SSID_Y, wf_status,
                wf_status_color, WF_W - WF_SAFE_X * 2);
    } else {
        snprintf(buf, sizeof(buf), "网络: %s", wf_sel.ssid);
        wf_text(WF_SAFE_X, WF_SSID_Y, buf, C_TEXT_DIM,
                WF_W - WF_SAFE_X * 2);
    }

    /* 密码框 */
    wf_fill(bx, WF_PWD_BOX_Y, bw, WF_PWD_BOX_H, C_BOX);
    wf_frame(bx, WF_PWD_BOX_Y, bw, WF_PWD_BOX_H, C_KEY_EDGE);

    if (wf_pwd_len == 0) {
        wf_text(bx + 8, WF_PWD_BOX_Y + (WF_PWD_BOX_H - WF_FONT_H) / 2,
                "输入密码", 0x630C, box_text_w);
    } else {
        int n = wf_pwd_len;
        int start = 0;

        /* 只显示最后 12 个字符，保证 24px 字不超框 */
        if (n > 12) {
            start = n - 12;
        }
        memcpy(show, wf_pwd + start, n - start);
        show[n - start] = 0;
        wf_text(bx + 8, WF_PWD_BOX_Y + (WF_PWD_BOX_H - WF_FONT_H) / 2,
                show, 0x0000, box_text_w);
    }

    /* 密码框右侧：清空 */
    wf_button(WF_W - WF_SAFE_X - 56, WF_PWD_BOX_Y + 3,
              48, WF_PWD_BOX_H - 6, "清空",
              wf_press_btn == WF_BTN_CLEAR ? C_ROW_SEL : C_ROW, C_TEXT_DIM);

    /* 9 键 T9 键盘 */
    for (int i = 0; i < wf_key_cnt; i++) {
        struct wf_key *k = &wf_keys[i];

        wf_button(k->x, k->y, k->w, k->h, k->label,
                  (i == wf_press_key) ? C_ROW_SEL : C_KEY, C_TEXT);
    }

    wf_flush();
}

static void wf_draw_conn(int dots)
{
    char buf[80];

    wf_fill(0, 0, WF_W, WF_H, C_BG);
    wf_title("正在连接", NULL);

    snprintf(buf, sizeof(buf), "%s", wf_sel.ssid);
    wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X, 64, buf, C_TEXT);

    snprintf(buf, sizeof(buf), "%.*s", dots, "...");
    wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X, 108, "正在连接路由器", C_TEXT_DIM);
    wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X, 140, buf, C_ACCENT);

    if (wf_status[0]) {
        wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X, 180, wf_status, wf_status_color);
    }
    wf_flush();
}

/* 豆包语音页 */
static void wf_draw_doubao(void)
{
    char buf[64];
    int cx = WF_W / 2;

    /* 进入豆包页即启动 realtime agent（联网后才会真正连云端） */
#if CONFIG_STORY_WAKE_WORD_ENABLE
    /* 先起 KWS，模型堆先分配，避免和 TLS 抢内存 */
    if (!wf_kws_started) {
        int r;

        wf_kws_started = 1;
        r = aisp_open(16000);
        wf_kws_ok = (r >= 0);
        printf("WIFI_CFG: kws open %d\n", r);
    }
#endif
#if STORY_VOICE_ENABLE
    story_voice_init();
#endif

    /* 背景：深蓝 -> 紫色渐变 */
    for (int y = 0; y < WF_H; y++) {
        int r = 1 + (y * 9) / WF_H;
        int g = 4 + (y * 5) / WF_H;
        int b = 1 + (y * 18) / WF_H;

        wf_fill(0, y, WF_W, 1, (u16)((r << 11) | (g << 5) | b));
    }

    /* 顶部云平台选择：豆包 / 千问 / 京东 */
#if STORY_VOICE_ENABLE
    {
        int sel = (wf_press_platform >= 0) ? wf_press_platform : story_voice_get_platform();

        for (int i = 0; i < STORY_VOICE_PLATFORM_NUM; i++) {
            int x = WF_DB_SEL_X0 + i * (WF_DB_SEL_W + WF_DB_SEL_GAP);

            wf_button(x, WF_DB_SEL_Y, WF_DB_SEL_W, WF_DB_SEL_H,
                      story_voice_platform_name(i),
                      sel == i ? C_ROW_SEL : C_ROW, C_TEXT);
        }
    }
#else
    wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X, 8, "语音助手", C_TEXT);
#endif

    /* 头像：外圈光晕 + 脸 */
    for (int y = -56; y <= 56; y++) {
        for (int x = -56; x <= 56; x++) {
            int d2 = x * x + y * y;

            if (d2 <= 56 * 56 && d2 > 48 * 48) {
                wf_px(cx + x, 92 + y, 0x2128);
            }
        }
    }
    for (int y = -48; y <= 48; y++) {
        for (int x = -48; x <= 48; x++) {
            if (x * x + y * y <= 48 * 48) {
                wf_px(cx + x, 92 + y, 0xF6BB);
            }
        }
    }
    /* 眼睛 */
    wf_fill(cx - 22, 78, 12, 16, 0x3186);
    wf_fill(cx + 10, 78, 12, 16, 0x3186);
    /* 笑嘴 */
    wf_fill(cx - 12, 110, 24, 4, 0x3186);
    wf_px(cx - 16, 106, 0x3186);
    wf_px(cx - 15, 107, 0x3186);
    wf_px(cx + 15, 106, 0x3186);
    wf_px(cx + 14, 107, 0x3186);

    /* 语音 agent 状态 */
#if STORY_VOICE_ENABLE
    {
        int st = story_voice_get_state();
        u16 sc = C_TEXT_DIM;

        if (st == STORY_VOICE_STATE_READY) {
            sc = C_OK;
        } else if (st == STORY_VOICE_STATE_LISTEN || st == STORY_VOICE_STATE_SPEAKING) {
            sc = C_ACCENT;
        } else if (st == STORY_VOICE_STATE_ERROR) {
            sc = C_ERR;
        }
#if CONFIG_STORY_WAKE_WORD_ENABLE
        if (st == STORY_VOICE_STATE_READY && wf_kws_ok) {
            wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X, 150,
                           "说小杰小杰或按住说话", sc);
        } else
#endif
        {
            wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X, 150,
                           story_voice_state_str(), sc);
        }
        wf_rt_state_shown = st;
    }
#endif

    /* 升级状态优先显示，否则显示已连接 WiFi */
    if (wf_status[0]) {
        wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X, 176, wf_status, wf_status_color);
    } else {
#if CONFIG_OTA_NET_UPDATE
        if (CONFIG_OTA_FW_VERSION[0]) {
            snprintf(buf, sizeof(buf), "v%s  %s", CONFIG_OTA_FW_VERSION,
                     wf_sel.ssid[0] ? wf_sel.ssid : "WiFi");
        } else {
            snprintf(buf, sizeof(buf), "已连接: %s",
                     wf_sel.ssid[0] ? wf_sel.ssid : "WiFi");
        }
#else
        snprintf(buf, sizeof(buf), "已连接: %s",
                 wf_sel.ssid[0] ? wf_sel.ssid : "WiFi");
#endif
        wf_text_center(WF_SAFE_X, WF_W - WF_SAFE_X, 176, buf, C_TEXT_DIM);
    }

    /* 右上角：网络 / SD 卡升级入口 */
    wf_button(WF_DB_UPG_X, WF_DB_UPG_Y, WF_DB_UPG_W, WF_DB_UPG_H, "升级",
              wf_press_btn == WF_BTN_UPGRADE ? C_ROW_SEL : C_ROW, C_TEXT);

    /* 重新配网（开机轮播已去掉，不再提供“返回轮播”按钮） */
    wf_button(WF_W - WF_SAFE_X - WF_DB_BTN_W, WF_DB_BTN_Y,
              WF_DB_BTN_W, WF_DB_BTN_H, "重新配网",
              wf_press_btn == WF_BTN_RECONFIG ? C_ROW_SEL : C_ROW, C_TEXT);

    wf_flush();
}

/* 豆包页"升级"：检查 SD 卡里的 update.ufw 并启动升级 */
static void wf_sd_update_start(void)
{
    static int sd_mgr_inited;
    struct __dev *dev;
    u16 r;

    wf_status[0] = 0;
    wf_status_color = C_TEXT_DIM;

    /* 开机不再挂载 SD：首次点“升级”时按需初始化存储管理 */
    if (!sd_mgr_inited) {
        extern void dev_manager_init(void);

        sd_mgr_inited = 1;
        snprintf(wf_status, sizeof(wf_status), "正在挂载SD卡...");
        wf_status_color = C_TEXT_DIM;
        wf_draw_doubao();
        printf("WIFI_CFG: init dev_manager on demand\n");
        dev_manager_init();
    }

    dev = dev_manager_find_spec("sd0", 0);
    if (!dev) {
        snprintf(wf_status, sizeof(wf_status), "SD卡未挂载");
        wf_status_color = C_ERR;
        printf("WIFI_CFG: SD card not mounted\n");
        wf_draw_doubao();
        return;
    }

    printf("WIFI_CFG: SD update start\n");
    r = dev_update_check("sd0");
    if (r == UPDATA_READY) {
        snprintf(wf_status, sizeof(wf_status), "正在升级，请勿断电");
        wf_status_color = C_OK;
    } else if (r == UPDATA_NON || r == UPDATA_SUCC) {
        snprintf(wf_status, sizeof(wf_status), "已是最新版本");
        wf_status_color = C_OK;
    } else if (r == UPDATA_DEV_ERR) {
        snprintf(wf_status, sizeof(wf_status), "未找到 update.ufw");
        wf_status_color = C_ERR;
    } else if (r == UPDATA_PARM_ERR) {
        snprintf(wf_status, sizeof(wf_status), "升级参数错误");
        wf_status_color = C_ERR;
    } else {
        snprintf(wf_status, sizeof(wf_status), "升级失败(%d)", r);
        wf_status_color = C_ERR;
    }
    wf_draw_doubao();
}

/* ---------------- 扫描 / 连接逻辑 ---------------- */

static int wf_ap_cmp(const struct wf_ap *a, const struct wf_ap *b)
{
    return a->rssi - b->rssi;
}

static void wf_scan_collect(void)
{
    u32 cnt = 0;
    struct wifi_scan_ssid_info *res = wifi_get_scan_result(&cnt);
    struct wf_ap tmp[32];
    int n = 0;

    memset(wf_aps, 0, sizeof(wf_aps));
    wf_ap_cnt = 0;
    if (!res) {
        return;
    }

    for (u32 i = 0; i < cnt && n < (int)ARRAY_SIZE(tmp); i++) {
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
                tmp[dup].auth = res[i].auth_mode;
            }
            continue;
        }
        memset(&tmp[n], 0, sizeof(tmp[n]));
        strncpy(tmp[n].ssid, res[i].ssid, sizeof(tmp[n].ssid) - 1);
        tmp[n].rssi = res[i].rssi;
        tmp[n].auth = res[i].auth_mode;
        n++;
    }

    wifi_clear_scan_result();
    free(res);

    /* 按信号从强到弱排序（简单插入排序） */
    for (int i = 1; i < n; i++) {
        struct wf_ap key = tmp[i];
        int j = i - 1;

        while (j >= 0 && wf_ap_cmp(&tmp[j], &key) < 0) {
            tmp[j + 1] = tmp[j];
            j--;
        }
        tmp[j + 1] = key;
    }

    if (n > WF_MAX_AP) {
        n = WF_MAX_AP;
    }
    memcpy(wf_aps, tmp, n * sizeof(tmp[0]));
    wf_ap_cnt = n;
    printf("WIFI_CFG: scan %d ap, show %d\n", (int)cnt, wf_ap_cnt);
}

static void wf_enter_scan(void)
{
    int dots = 0;
    int i;

#if CONFIG_STORY_WAKE_WORD_ENABLE
    if (wf_kws_ok) {
        aisp_suspend();
    }
    wf_wake_session = 0;
    wf_wake_resume_pending = 0;
#endif

    wf_page = WF_PAGE_SCAN;
    wf_status[0] = 0;
    wf_draw_scan(0);

    /* 等 WiFi 启动完成（wifi_on 初始化可能 1~3s） */
    for (i = 0; i < 100; i++) {
        if (wifi_is_on()) {
            break;
        }
        if ((i % 5) == 4) {
            wf_draw_scan(dots++);
        }
        os_time_dly(10);
    }
    if (!wifi_is_on()) {
        printf("WIFI_CFG: wifi not on\n");
        strncpy(wf_status, "WiFi 启动失败", sizeof(wf_status) - 1);
        wf_status_color = C_ERR;
        wf_ap_cnt = 0;
        wf_page = WF_PAGE_LIST;
        wf_draw_list();
        return;
    }

    wifi_clear_scan_result();
    if (wifi_scan_req() != 0) {
        /* -1 可能表示正在扫描/连接中，等结果即可 */
        printf("WIFI_CFG: scan req busy\n");
    }

    /* 等扫描完成（约 4.5s），期间刷新动画 */
    for (i = 0; i < 45; i++) {
        os_time_dly(10);
        if ((i % 5) == 4) {
            wf_draw_scan(dots++);
        }
    }

    wf_scan_collect();
    if (wf_ap_cnt == 0) {
        strncpy(wf_status, "未扫描到 WiFi", sizeof(wf_status) - 1);
        wf_status_color = C_TEXT_DIM;
    }
    wf_page = WF_PAGE_LIST;
    wf_draw_list();
}

static void wf_fail(const char *msg)
{
    printf("WIFI_CFG: connect fail: %s\n", msg);
    strncpy(wf_status, msg, sizeof(wf_status) - 1);
    wf_status_color = C_ERR;
    wf_page = WF_PAGE_PASS;
    wf_draw_pass();
}

static void wf_start_connect(void)
{
    printf("WIFI_CFG: connect [%s] pwd len %d\n", wf_sel.ssid, wf_pwd_len);
    wf_status[0] = 0;
    wf_status_color = C_TEXT_DIM;
    wf_conn_t0 = timer_get_ms();
    wf_conn_done = 0;
    wf_conn_succ_ms = 0;
    wf_reconfig = 0;
    wf_page = WF_PAGE_CONN;
    wf_draw_conn(0);

    wifi_sta_connect(wf_sel.ssid, wf_pwd, 1);
    wf_last_draw = timer_get_ms();
}

/* 网络是否真正就绪：
 * 首次开机 DHCP 成功后，杰理服务器分配 MAC 完成会重启 STA（wifi_return_sta_mode），
 * 必须等 is_server_assign_macaddr_ok() 为真再进豆包页，否则 volc_rt 先连上云会被
 * STA 重启踢掉，表现为“连上一次又断开重连”。
 * 服务器不可达时不能无限等，20s 后放行。 */
static bool wf_net_ready(void)
{
    u32 now = timer_get_ms();

    if (wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
        return false;
    }
#ifdef CONFIG_ASSIGN_MACADDR_ENABLE
    if (!is_server_assign_macaddr_ok()) {
        static u32 wait_start;
        static u8 wait_logged;

        if (!wait_start) {
            wait_start = now;
        }
        if (now - wait_start < 20000) {
            return false;
        }
        if (!wait_logged) {
            wait_logged = 1;
            printf("WIFI_CFG: server assign macaddr timeout, continue\n");
        }
    }
#endif
    return true;
}

#if CONFIG_OTA_NET_UPDATE
/* 豆包页"升级"：从服务端直链拉 update.ufw，走单备份网络升级 */
static void wf_net_update_start(void)
{
    int ret;

    wf_status[0] = 0;
    wf_status_color = C_TEXT_DIM;

    if (!CONFIG_OTA_FW_URL[0]) {
        snprintf(wf_status, sizeof(wf_status), "未配置升级地址");
        wf_status_color = C_ERR;
        wf_draw_doubao();
        return;
    }

    if (!wf_net_ready()) {
        snprintf(wf_status, sizeof(wf_status), "请先连接WiFi");
        wf_status_color = C_ERR;
        wf_draw_doubao();
        return;
    }

    /* 升级期间不要唤醒/放音，避免抢 CPU 和网络 */
    story_voice_stop_talk();
    if (wf_kws_ok) {
        aisp_suspend();
    }

    wf_ota_state_shown = -1;
    wf_ota_pct_shown = -1;
    snprintf(wf_status, sizeof(wf_status), "正在连接升级服务器...");
    wf_status_color = C_TEXT_DIM;
    wf_draw_doubao();

    ret = net_ota_update_start(CONFIG_OTA_FW_URL);
    if (ret) {
        if (ret == -5) {
            snprintf(wf_status, sizeof(wf_status), "服务器固件版本过旧");
        } else if (ret == -6) {
            snprintf(wf_status, sizeof(wf_status), "固件名无版本号");
        } else if (ret == -7) {
            snprintf(wf_status, sizeof(wf_status), "本机版本未配置");
        } else if (ret == -8) {
            snprintf(wf_status, sizeof(wf_status), "升级清单获取失败");
        } else {
            snprintf(wf_status, sizeof(wf_status), "升级启动失败(%d)", ret);
        }
        wf_status_color = C_ERR;
        printf("WIFI_CFG: net ota start fail %d\n", ret);
        wf_draw_doubao();
    } else {
        printf("WIFI_CFG: net ota start\n");
    }
}
#endif /* CONFIG_OTA_NET_UPDATE */

static void wf_conn_poll(void)
{
    u32 now = timer_get_ms();
    enum wifi_sta_connect_state state = wifi_get_sta_connect_state();

    if (wf_net_ready()) {
        if (!wf_conn_done) {
            wf_conn_done = 1;
            wf_conn_succ_ms = now;
            /* 新网络已连通：清掉“重新配网”标志，下次开机正常进豆包页 */
            wf_reconfig_flag_set(0);
            strcpy(wf_status, "连接成功");
            wf_status_color = C_OK;
            wf_draw_conn(3);
        }
        if (now - wf_conn_succ_ms >= 1200) {
            wf_page = WF_PAGE_DOUBAO;
            wf_draw_doubao();
        }
        return;
    }

    if (state == WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
        /* 已拿到 IP，正在等服务器分配 MAC，别走 25s 连接失败逻辑 */
        if (now - wf_last_draw >= 400) {
            wf_last_draw = now;
            wf_draw_conn(((now / 400) % 3));
        }
        return;
    }

    if (state == WIFI_STA_CONNECT_TIMEOUT_NOT_FOUND_SSID) {
        wf_fail("找不到该 WiFi");
        return;
    }
    if (state == WIFI_STA_CONNECT_ASSOCIAT_FAIL) {
        wf_fail("密码错误或拒绝接入");
        return;
    }
    if (state == WIFI_STA_CONNECT_ASSOCIAT_TIMEOUT) {
        wf_fail("连接超时");
        return;
    }
    if (state == WIFI_STA_NETWORK_STACK_DHCP_TIMEOUT) {
        wf_fail("获取 IP 超时");
        return;
    }

    if (now - wf_conn_t0 > 25000) {
        wf_fail("连接失败，请重试");
        return;
    }

    if (now - wf_last_draw >= 400) {
        wf_last_draw = now;
        wf_draw_conn(((now / 400) % 3));
    }
}

/* ---------------- 触摸 ---------------- */

static char wf_t9_char(int digit, int idx)
{
    const char *chars = wf_t9_letters(digit);
    char c;

    if (!chars || idx < 0 || !chars[idx]) {
        return 0;
    }
    c = chars[idx];
    if (wf_t9_mode == WF_T9_ABC_UP && c >= 'a' && c <= 'z') {
        c -= 32;
    }
    return c;
}

static void wf_key_press(const struct wf_key *k)
{
    u16 code = k->code;
    u32 now = timer_get_ms();

    if (code == WF_KEY_MODE) {
        wf_t9_mode = (wf_t9_mode + 1) % 3;
        wf_t9_key = 0;
        wf_keys_build();
        wf_status[0] = 0;
        wf_draw_pass();
        return;
    }
    if (code == WF_KEY_DEL) {
        if (wf_pwd_len > 0) {
            wf_pwd[--wf_pwd_len] = 0;
        }
        wf_t9_key = 0;
        wf_status[0] = 0;
        wf_draw_pass();
        return;
    }
    if (code == WF_KEY_CLEAR) {
        wf_pwd_len = 0;
        wf_pwd[0] = 0;
        wf_t9_key = 0;
        wf_status[0] = 0;
        wf_draw_pass();
        return;
    }
    if (code < '0' || code > '9') {
        return;
    }

    if (wf_t9_mode == WF_T9_NUM) {
        if (wf_pwd_len < (int)sizeof(wf_pwd) - 1) {
            wf_pwd[wf_pwd_len++] = (char)code;
            wf_pwd[wf_pwd_len] = 0;
        }
        wf_t9_key = 0;
    } else {
        int digit = code - '0';
        const char *chars = wf_t9_letters(digit);
        int len = strlen(chars);

        if (len == 0) {
            return;
        }
        if (wf_t9_key == digit && (now - wf_t9_time) < 900) {
            wf_t9_idx = (wf_t9_idx + 1) % len;
            if (wf_pwd_len > 0) {
                wf_pwd[wf_pwd_len - 1] = wf_t9_char(digit, wf_t9_idx);
            }
        } else {
            wf_t9_key = digit;
            wf_t9_idx = 0;
            if (wf_pwd_len < (int)sizeof(wf_pwd) - 1) {
                wf_pwd[wf_pwd_len++] = wf_t9_char(digit, 0);
                wf_pwd[wf_pwd_len] = 0;
            }
        }
        wf_t9_time = now;
    }
    wf_status[0] = 0;
    wf_draw_pass();
}

static void wf_on_tap(int x, int y)
{
    switch (wf_page) {
    case WF_PAGE_LIST:
        if (y < WF_TITLE_H && x > WF_W - 100) {
            wf_list_top = 0;
            wf_enter_scan();
            return;
        }
        if (y >= WF_LIST_Y && y < WF_LIST_Y + WF_LIST_ROWS * WF_ROW_H) {
            int row = (y - WF_LIST_Y) / WF_ROW_H;
            int idx = wf_list_top + row;

            if (idx >= 0 && idx < wf_ap_cnt) {
                wf_sel = wf_aps[idx];
                wf_pwd[0] = 0;
                wf_pwd_len = 0;
                wf_t9_mode = WF_T9_ABC;
                wf_t9_key = 0;
                wf_status[0] = 0;
                if (wf_sel.auth == WIFI_AUTH_MODE_OPEN) {
                    wf_start_connect();
                } else {
                    wf_keys_build();
                    wf_page = WF_PAGE_PASS;
                    wf_draw_pass();
                }
            }
        }
        break;

    case WF_PAGE_PASS:
        if (y < WF_TITLE_H) {
            if (x < 90) {
                wf_page = WF_PAGE_LIST;
                wf_draw_list();
            } else if (x > WF_W - 90) {
                if (wf_pwd_len > 0) {
                    wf_start_connect();
                }
            }
            return;
        }
        if (y >= WF_PWD_BOX_Y && y < WF_PWD_BOX_Y + WF_PWD_BOX_H &&
            x >= WF_W - WF_SAFE_X - 56) {
            wf_pwd_len = 0;
            wf_pwd[0] = 0;
            wf_t9_key = 0;
            wf_status[0] = 0;
            wf_draw_pass();
            return;
        }
        for (int i = 0; i < wf_key_cnt; i++) {
            struct wf_key *k = &wf_keys[i];

            if (x >= k->x && x < k->x + k->w && y >= k->y && y < k->y + k->h) {
                wf_key_press(k);
                return;
            }
        }
        break;

    case WF_PAGE_DOUBAO:
        if (y >= WF_DB_UPG_Y && y < WF_DB_UPG_Y + WF_DB_UPG_H &&
            x >= WF_DB_UPG_X && x < WF_DB_UPG_X + WF_DB_UPG_W) {
#if CONFIG_OTA_NET_UPDATE
            wf_net_update_start();
#else
            wf_sd_update_start();
#endif
            break;
        }
        if (y >= WF_DB_BTN_Y && y < WF_DB_BTN_Y + WF_DB_BTN_H &&
            x >= WF_W - WF_SAFE_X - WF_DB_BTN_W && x < WF_W - WF_SAFE_X) {
            /* 重新配网：置掉电保持标志并清掉旧 SSID，
               这样断电重启后也会停在配网界面，而不是直接进豆包页 */
            printf("WIFI_CFG: reconfig requested\n");
            wf_reconfig_flag_set(1);
            wf_clear_stored_wifi();
#if STORY_VOICE_ENABLE
            /* 配网期间停掉对话并断开云端连接；回豆包页时自动恢复 */
            story_voice_suspend();
#endif
            wf_reconfig = 1;
            wf_list_top = 0;
            wf_enter_scan();
        }
        break;

    default:
        break;
    }
}

/* 按下时立即高亮，松手执行动作 */
static void wf_press_clear(void)
{
    wf_press_key = -1;
    wf_press_row = -1;
    wf_press_btn = WF_BTN_NONE;
    wf_press_platform = -1;
    wf_action_down = 0;
}

static void wf_press_begin(int x, int y)
{
    wf_press_clear();

    switch (wf_page) {
    case WF_PAGE_LIST:
        if (y < WF_TITLE_H && x > WF_W - 100) {
            wf_press_btn = WF_BTN_REFRESH;
            wf_draw_list();
        } else if (y >= WF_LIST_Y &&
                   y < WF_LIST_Y + WF_LIST_ROWS * WF_ROW_H) {
            int row = (y - WF_LIST_Y) / WF_ROW_H;
            int idx = wf_list_top + row;

            if (idx >= 0 && idx < wf_ap_cnt) {
                wf_press_row = idx;
                wf_draw_list();
            }
        }
        break;

    case WF_PAGE_PASS:
        if (y < WF_TITLE_H) {
            if (x < 90) {
                wf_press_btn = WF_BTN_BACK;
            } else if (x > WF_W - 90) {
                wf_press_btn = WF_BTN_CONNECT;
            }
            if (wf_press_btn) {
                wf_draw_pass();
            }
        } else if (y >= WF_PWD_BOX_Y &&
                   y < WF_PWD_BOX_Y + WF_PWD_BOX_H &&
                   x >= WF_W - WF_SAFE_X - 56) {
            wf_press_btn = WF_BTN_CLEAR;
            wf_draw_pass();
        } else {
            for (int i = 0; i < wf_key_cnt; i++) {
                struct wf_key *k = &wf_keys[i];

                if (x >= k->x && x < k->x + k->w &&
                    y >= k->y && y < k->y + k->h) {
                    wf_press_key = i;
                    wf_action_down = 1;
                    /* 密码键按下立即出字，并在重绘中高亮该键 */
                    wf_key_press(k);
                    break;
                }
            }
        }
        break;

    case WF_PAGE_DOUBAO:
        if (y >= WF_DB_SEL_Y && y < WF_DB_SEL_Y + WF_DB_SEL_H) {
            for (int i = 0; i < STORY_VOICE_PLATFORM_NUM; i++) {
                int x0 = WF_DB_SEL_X0 + i * (WF_DB_SEL_W + WF_DB_SEL_GAP);

                if (x >= x0 && x < x0 + WF_DB_SEL_W) {
                    wf_press_platform = i;
                    wf_draw_doubao();
                    return;
                }
            }
            if (x >= WF_DB_UPG_X && x < WF_DB_UPG_X + WF_DB_UPG_W) {
                wf_press_btn = WF_BTN_UPGRADE;
                wf_draw_doubao();
                return;
            }
        }
        if (y >= WF_DB_BTN_Y && y < WF_DB_BTN_Y + WF_DB_BTN_H &&
            x >= WF_W - WF_SAFE_X - WF_DB_BTN_W && x < WF_W - WF_SAFE_X) {
            wf_press_btn = WF_BTN_RECONFIG;
            wf_draw_doubao();
        }
        break;

    default:
        break;
    }
}

static void wf_press_end(int x, int y, int moved)
{
    int btn = wf_press_btn;
    int row = wf_press_row;
    int platform = wf_press_platform;
    int action_down = wf_action_down;
    int page_before = wf_page;

    wf_press_clear();

    if (platform >= 0) {
        if (!moved) {
            story_voice_select(platform);
            wf_rt_state_shown = -1;
            printf("WIFI_CFG: switch voice platform -> %s\n",
                   story_voice_platform_name(platform));
        }
        wf_draw_doubao();
        return;
    }

    if (action_down) {
        /* 密码键已在按下时执行，松手只清除高亮 */
        if (wf_page == WF_PAGE_PASS) {
            wf_draw_pass();
        }
        return;
    }
    if (btn == WF_BTN_NONE && row < 0) {
        return;
    }
    if (moved) {
        if (wf_page == WF_PAGE_LIST) {
            wf_draw_list();
        } else if (wf_page == WF_PAGE_PASS) {
            wf_draw_pass();
        } else if (wf_page == WF_PAGE_DOUBAO) {
            wf_draw_doubao();
        }
        return;
    }

    wf_on_tap(x, y);

    /* 动作没有切页/重绘时，清掉按下高亮 */
    if (wf_page == page_before) {
        if (wf_page == WF_PAGE_LIST) {
            wf_draw_list();
        } else if (wf_page == WF_PAGE_PASS) {
            wf_draw_pass();
        } else if (wf_page == WF_PAGE_DOUBAO) {
            wf_draw_doubao();
        }
    }
}

static void wf_touch_poll(void)
{
    static int last_down;
    static int press_x, press_y;
    static int tap_armed;
    int rx = 0, ry = 0, down = 0;
    int x, y;

#if CONFIG_OTA_NET_UPDATE
    /* OTA 期间不接受触摸收音/切页，避免和升级抢资源 */
    if (net_ota_update_busy()) {
        return;
    }
#endif

    if (!spt5113c_get_touch(&rx, &ry, &down)) {
        return;
    }
    x = WF_TOUCH_X(ry);
    y = WF_TOUCH_Y(rx);

    if (down && !last_down) {
        press_x = x;
        press_y = y;
        tap_armed = 1;
        wf_list_dragging = 0;
        wf_list_drag_y = y;
        wf_press_begin(x, y);   /* 按下立即高亮 */
#if STORY_VOICE_ENABLE
        if (wf_page == WF_PAGE_DOUBAO) {
            int on_btn = (y >= WF_DB_BTN_Y && y < WF_DB_BTN_Y + WF_DB_BTN_H &&
                          ((x >= WF_SAFE_X && x < WF_SAFE_X + WF_DB_BTN_W) ||
                           (x >= WF_W - WF_SAFE_X - WF_DB_BTN_W &&
                            x < WF_W - WF_SAFE_X)));
            int on_sel = (y >= WF_DB_SEL_Y && y < WF_DB_SEL_Y + WF_DB_SEL_H);
            if (!on_btn && !on_sel) {
#if CONFIG_STORY_WAKE_WORD_ENABLE
                if (wf_kws_ok) {
                    aisp_suspend();
                }
#endif
                if (story_voice_start_talk() == 0) {
                    wf_talk_press = 1;
#if CONFIG_STORY_WAKE_WORD_ENABLE
                    wf_wake_session = 1;
                    wf_wake_resume_pending = 0;
#endif
                } else {
#if CONFIG_STORY_WAKE_WORD_ENABLE
                    if (wf_kws_ok && !wf_wake_session) {
                        aisp_resume();
                    }
#endif
                }
            }
        }
#endif
    }

    /* 列表页：按住上下拖动，按行滚动 */
    if (down && last_down && tap_armed && wf_page == WF_PAGE_LIST) {
        int dy = y - wf_list_drag_y;

        if (abs(y - press_y) > 12) {
            if (!wf_list_dragging) {
                wf_list_dragging = 1;
                wf_press_row = -1;
                wf_press_btn = WF_BTN_NONE;
                wf_draw_list();     /* 去掉按下行的高亮 */
            }
        }
        if (wf_list_dragging && abs(dy) >= WF_ROW_H / 2) {
            int step = -dy / (WF_ROW_H / 2);   /* 拖动 16px = 1 行，快速滑动可多行 */
            int old = wf_list_top;

            if (step == 0) {
                step = (dy < 0) ? 1 : -1;
            }
            int max_top = (wf_ap_cnt > WF_LIST_ROWS) ? (wf_ap_cnt - WF_LIST_ROWS) : 0;

            wf_list_top += step;
            if (wf_list_top < 0) {
                wf_list_top = 0;
            }
            if (wf_list_top > max_top) {
                wf_list_top = max_top;
            }
            wf_list_drag_y = y;
            if (wf_list_top != old) {
                wf_draw_list();
            }
        }
    }

    if (!down && last_down && tap_armed) {
        tap_armed = 0;
#if STORY_VOICE_ENABLE
        if (wf_talk_press) {
            wf_talk_press = 0;
            story_voice_stop_talk();
        }
#endif
        {
            int moved = (wf_page == WF_PAGE_LIST) ? wf_list_dragging :
                        (abs(x - press_x) >= 24 || abs(y - press_y) >= 24);

            wf_press_end(press_x, press_y, moved);
        }
    }
    last_down = down;
}

/* ---------------- 启动 ---------------- */

static int wf_wait_wifi_on(int max_100ms, const char *msg)
{
    int dots = 0;

    for (int i = 0; i < max_100ms; i++) {
        if (wifi_is_on()) {
            return 1;
        }
        if ((i % 5) == 4) {
            wf_draw_boot(msg, dots++);
        }
        os_time_dly(10);
    }
    return wifi_is_on();
}

static void wf_boot(void)
{
    struct wifi_stored_sta_info stored[NETWORK_SSID_INFO_CNT];
    int n = 0;

    wf_page = WF_PAGE_BOOT;
    wf_draw_boot("正在启动网络", 0);

    /* 等 wifi_on 完成，避免协议栈初始化前访问 */
    if (!wf_wait_wifi_on(80, "正在启动网络")) {
        printf("WIFI_CFG: wifi on timeout\n");
        strncpy(wf_status, "WiFi 启动超时", sizeof(wf_status) - 1);
        wf_status_color = C_ERR;
        wf_ap_cnt = 0;
        wf_page = WF_PAGE_LIST;
        wf_draw_list();
        return;
    }

    n = wifi_get_stored_sta_info(stored);
    if (n > 0) {
        struct wifi_mode_info mi = {0};

        mi.mode = STA_MODE;
        wifi_get_mode_cur_info(&mi);
        if (mi.ssid && mi.ssid[0]) {
            strncpy(wf_sel.ssid, mi.ssid, sizeof(wf_sel.ssid) - 1);
        } else {
            strncpy(wf_sel.ssid, (char *)stored[0].ssid, sizeof(wf_sel.ssid) - 1);
        }
        printf("WIFI_CFG: stored ssid [%s], wait connect\n", wf_sel.ssid);

        /* 等自动连接 + DHCP（首次开机还要等服务器分配 MAC 后重启 STA），最多 20s */
        for (int i = 0; i < 200; i++) {
            if (wf_net_ready()) {
                mi.mode = STA_MODE;
                mi.ssid = NULL;
                wifi_get_mode_cur_info(&mi);
                if (mi.ssid && mi.ssid[0]) {
                    strncpy(wf_sel.ssid, mi.ssid, sizeof(wf_sel.ssid) - 1);
                }
                printf("WIFI_CFG: auto connected [%s]\n", wf_sel.ssid);
                wf_page = WF_PAGE_DOUBAO;
                wf_draw_doubao();
                return;
            }
            if ((i % 10) == 9) {
                wf_draw_boot("正在连接已保存网络", (i / 10) % 4);
            }
            os_time_dly(10);
        }
        printf("WIFI_CFG: auto connect timeout\n");
    }

    wf_enter_scan();
}

#ifdef CONFIG_STORY_WIFI_FIXED_SSID
/* 固定 SSID 调试模式：不进入扫描/密码页，等 DHCP 成功直接进豆包页 */
static void wf_fixed_connect(void)
{
    wf_page = WF_PAGE_BOOT;
    wf_draw_boot("正在连接网络", 0);

    for (int i = 0; i < 300; i++) {
        if (wf_net_ready()) {
            strncpy(wf_sel.ssid, CONFIG_STORY_WIFI_FIXED_SSID,
                    sizeof(wf_sel.ssid) - 1);
            printf("WIFI_CFG: fixed ssid [%s] connected\n", wf_sel.ssid);
            wf_page = WF_PAGE_DOUBAO;
            wf_draw_doubao();
            return;
        }
        if ((i % 10) == 9) {
            wf_draw_boot("正在连接网络", (i / 10) % 4);
        }
        os_time_dly(10);
    }

    printf("WIFI_CFG: fixed connect timeout\n");
    strncpy(wf_status, "连接固定 WiFi 失败", sizeof(wf_status) - 1);
    wf_status_color = C_ERR;
    wf_ap_cnt = 0;
    wf_page = WF_PAGE_LIST;
    wf_draw_list();
}
#endif

#if CONFIG_STORY_WAKE_WORD_ENABLE
static void wf_wake_poll(void)
{
    int st;

    if (wf_page != WF_PAGE_DOUBAO) {
        return;
    }

#if CONFIG_OTA_NET_UPDATE
    /* OTA 期间保持 KWS suspend：否则空闲分支会不断 aisp_resume()，
       KWS/AEC 抢 CPU 导致 busy! 刷屏、UI 进度不刷新 */
    if (net_ota_update_busy()) {
        return;
    }
#endif

    if (wf_wake_req) {
        wf_wake_req = 0;
        if (wf_wake_session) {
            return;     /* 已经在会话里，忽略残留唤醒请求 */
        }
        if (story_voice_get_state() == STORY_VOICE_STATE_READY &&
            story_voice_start_talk_beep() == 0) {
            wf_wake_session = 1;
            wf_wake_resume_pending = 0;
            printf("WIFI_CFG: wake word -> listen\n");
        } else {
            aisp_resume();
        }
    }

    if (!wf_wake_session) {
        /* 空闲时保持 KWS 运行（aisp_resume 幂等） */
        if (wf_kws_ok &&
            story_voice_get_state() == STORY_VOICE_STATE_READY &&
            !story_voice_is_playing()) {
            aisp_resume();
        }
        return;
    }

    st = story_voice_get_state();
    if ((st == STORY_VOICE_STATE_READY && !story_voice_is_playing()) ||
        st == STORY_VOICE_STATE_ERROR || st == STORY_VOICE_STATE_IDLE) {
        u32 now = timer_get_ms();
        u32 wait_ms = (st == STORY_VOICE_STATE_READY) ? 500 : 2000;

        if (!wf_wake_resume_pending) {
            wf_wake_resume_pending = 1;
            wf_wake_resume_ms = now;
        } else if (now - wf_wake_resume_ms > wait_ms) {
            wf_wake_session = 0;
            wf_wake_resume_pending = 0;
            /* 强制再刷一次豆包页状态：回答结束的下一次重绘可能和音频播放
               抢总线被丢掉，避免屏幕停在"思考中" */
            wf_rt_state_shown = -1;
            aisp_resume();
            printf("WIFI_CFG: wake kws resume\n");
        }
    } else {
        wf_wake_resume_pending = 0;
    }
}
#endif

static int wf_has_stored_wifi(void)
{
    struct wifi_stored_sta_info stored[NETWORK_SSID_INFO_CNT];

    return wifi_get_stored_sta_info(stored) > 0;
}

static void wf_task(void *p)
{
    int ui_inited = 0;

    while (1) {
#if CONFIG_STORY_UI_BOOT_CAROUSEL
        /* 图片轮播：三张 2s 循环，触摸松开后按配网状态进入对应页面 */
        extern int ui_demo_boot_carousel(void);
        ui_demo_boot_carousel();
#endif

        if (!ui_inited) {
            wf_fb = malloc(WF_FB_BYTES);
            wf_lcd = malloc(WF_LCD_BYTES);
            if (!wf_fb || !wf_lcd) {
                printf("WIFI_CFG: malloc fail\n");
                free(wf_fb);
                free(wf_lcd);
                wf_fb = wf_lcd = NULL;
                return;
            }
            wf_clip_set(0, 0, WF_W, WF_H);

            wf_font = font_open(NULL, Chinese_Simplified);
            if (wf_font) {
                wf_font->flags = FONT_SHOW_PIXEL;
                wf_font->putchar = wf_font_putchar;
                wf_font->text_height = WF_FONT_H;
                printf("WIFI_CFG: font ok, %dx%d\n",
                       wf_text_width("WiFi"), WF_FONT_H);
            } else {
                printf("WIFI_CFG: font open fail\n");
            }
            wf_keys_build();
            ui_inited = 1;
        }

        /* 等 WiFi 初始化完成（最多 3s），再判断有没有配过网 */
        for (int i = 0; i < 300 && !wifi_bringup_is_on_done(); i++) {
            os_time_dly(10);
        }

        if (wf_reconfig_flag_get()) {
            /* 上次点了“重新配网”：即使还存着旧 WiFi，也先停留在配网界面 */
            printf("WIFI_CFG: reconfig flag set, enter scan\n");
            wf_reconfig = 1;
            wf_enter_scan();
        } else if (wf_has_stored_wifi()) {
            printf("WIFI_CFG: provisioned, enter voice page\n");
            wf_page = WF_PAGE_DOUBAO;
            wf_draw_doubao();
        } else {
            printf("WIFI_CFG: not provisioned, enter scan\n");
            wf_enter_scan();
        }

        wf_back_carousel = 0;
        while (!wf_back_carousel) {
            wf_touch_poll();
#if CONFIG_STORY_WAKE_WORD_ENABLE
            wf_wake_poll();
#endif

            if (wf_page == WF_PAGE_CONN) {
                wf_conn_poll();
            } else if (!wf_reconfig &&
                       (wf_page == WF_PAGE_LIST || wf_page == WF_PAGE_PASS)) {
                /* 后台自动连接晚于 UI 超时的情况：网络真正就绪后直接进豆包页 */
                if (wf_net_ready()) {
                    struct wifi_mode_info mi = {0};

                    mi.mode = STA_MODE;
                    wifi_get_mode_cur_info(&mi);
                    if (mi.ssid && mi.ssid[0]) {
                        strncpy(wf_sel.ssid, mi.ssid, sizeof(wf_sel.ssid) - 1);
                    }
                    printf("WIFI_CFG: background connected [%s]\n", wf_sel.ssid);
                    wf_page = WF_PAGE_DOUBAO;
                    wf_draw_doubao();
                }
            }
#if STORY_VOICE_ENABLE
            /* 豆包页状态变化时重绘（连接中/聆听/思考/回答） */
            if (wf_page == WF_PAGE_DOUBAO &&
                story_voice_get_state() != wf_rt_state_shown) {
                wf_draw_doubao();
            }
#endif
#if CONFIG_OTA_NET_UPDATE
            /* 网络升级进度（只在百分比变化时重绘，避免刷屏） */
            if (wf_page == WF_PAGE_DOUBAO) {
                u8 ota_st = NET_OTA_STATE_IDLE;
                u8 ota_pct = 0;
                int ota_err = 0;

                net_ota_update_get_status(&ota_st, &ota_pct, &ota_err);
                if (ota_st != wf_ota_state_shown ||
                    (ota_st == NET_OTA_STATE_DOWNLOADING && ota_pct != wf_ota_pct_shown)) {
                    wf_ota_state_shown = ota_st;
                    wf_ota_pct_shown = ota_pct;
                    if (ota_st == NET_OTA_STATE_DOWNLOADING) {
                        snprintf(wf_status, sizeof(wf_status), "正在下载升级包 %d%%", ota_pct);
                        wf_status_color = C_TEXT_DIM;
                        wf_draw_doubao();
                    } else if (ota_st == NET_OTA_STATE_DONE) {
                        snprintf(wf_status, sizeof(wf_status), "升级中，请勿断电");
                        wf_status_color = C_OK;
                        wf_draw_doubao();
                    } else if (ota_st == NET_OTA_STATE_SAME) {
                        /* 服务器固件与本机相同：不是失败 */
                        snprintf(wf_status, sizeof(wf_status), "已是最新版本");
                        wf_status_color = C_OK;
                        wf_draw_doubao();
                        net_ota_update_reset();
                        wf_ota_state_shown = NET_OTA_STATE_IDLE;
                    } else if (ota_st == NET_OTA_STATE_FAIL) {
                        snprintf(wf_status, sizeof(wf_status), "升级失败(%d)", ota_err);
                        wf_status_color = C_ERR;
                        wf_draw_doubao();
                        net_ota_update_reset();
                        wf_ota_state_shown = NET_OTA_STATE_IDLE;
                    }
                }
            }
#endif
            os_time_dly(2);     /* 20ms */
        }

        /* 豆包页点“返回”：结束本轮收音/暂停唤醒，回到图片轮播 */
        printf("WIFI_CFG: back to carousel\n");
        story_voice_stop_talk();
#if CONFIG_STORY_WAKE_WORD_ENABLE
        if (wf_kws_ok) {
            aisp_suspend();
        }
        wf_wake_req = 0;
        wf_wake_session = 0;
        wf_wake_resume_pending = 0;
#endif
        os_time_dly(2);
    }
}

void ui_wifi_cfg_start(void)
{
    thread_fork("ui_wifi_cfg", 11, 6144, 32, 0, wf_task, NULL);
}

#endif /* CONFIG_BOARD_7912AB && TCFG_LCD_JD9853_ENABLE && CONFIG_STORY_UI_WIFI_CFG */
