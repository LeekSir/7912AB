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
#include "../llm/volc_rt.h"

#if defined(CONFIG_BOARD_7912AB) && TCFG_LCD_JD9853_ENABLE && CONFIG_STORY_UI_WIFI_CFG

#define WF_W                    296     /* 可见宽度，禁止越界 */
#define WF_H                    240     /* 可见高度，禁止越界 */
#define WF_FB_BYTES             (WF_W * WF_H * 2)
#define WF_LCD_BYTES            (LCD_W * LCD_H * 2)

#define WF_TITLE_H              22
#define WF_FONT_H               16

/* 列表 */
#define WF_LIST_Y               24
#define WF_ROW_H                21
#define WF_MAX_AP               10

/* 键盘 */
#define WF_KEY_Y0               70
#define WF_KEY_H                26
#define WF_CONFIRM_Y            186
#define WF_CONFIRM_H            30
#define WF_STATUS_Y             220

/* 颜色（逻辑 RGB565，绘制时统一做面板反色/BR 补偿） */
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
    char label[8];
    u16 code;       /* 动作码 0x100+ 不能用 u8，否则会被截断 */
};

static u8 *wf_fb;               /* 296x240 逻辑缓冲 */
static u8 *wf_lcd;              /* 240x296 原生缓冲 */
static struct font_info *wf_font;

static int wf_clip_x0, wf_clip_y0, wf_clip_x1, wf_clip_y1;

static int wf_page;
static int wf_shift;
static int wf_sym_mode;

static struct wf_ap wf_aps[WF_MAX_AP];
static int wf_ap_cnt;
static struct wf_ap wf_sel;

static char wf_pwd[65];
static int wf_pwd_len;

static char wf_status[64];
static u16 wf_status_color;

static int wf_rt_state_shown = -1;  /* 豆包页当前显示的语音 agent 状态 */
static int wf_talk_press;           /* 豆包页按住说话中 */

static struct wf_key wf_keys[WF_MAX_KEYS];
static int wf_key_cnt;

static u32 wf_conn_t0;
static u32 wf_last_draw;
static int wf_conn_done;
static u32 wf_conn_succ_ms;
static int wf_reconfig;         /* 用户主动重新配网，不要被后台连接拉回豆包页 */

extern int spt5113c_get_touch(int *x, int *y, int *down);
extern void wifi_sta_connect(char *ssid, char *pwd, char save);
extern int wifi_bringup_is_on_done(void);

/* ---------------- 基础绘制 ---------------- */

/* 面板实测为反色 + BGR：写入 ~swap_rb(目标色) 才能显示目标色 */
static u16 wf_panel_color(u16 c)
{
    u16 r = (c >> 11) & 0x1F;
    u16 g = (c >> 5) & 0x3F;
    u16 b = c & 0x1F;
    return (u16)~((b << 11) | (g << 5) | r);
}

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
    color = wf_panel_color(color);
    u8 *p = wf_fb + (y * WF_W + x) * 2;
    p[0] = color & 0xff;
    p[1] = color >> 8;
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
}

/* ---------------- 通用控件 ---------------- */

static void wf_title(const char *title, const char *right)
{
    wf_fill(0, 0, WF_W, WF_TITLE_H, C_TITLE);
    wf_text(8, 3, title, C_TEXT, 200);
    if (right && right[0]) {
        int w = wf_text_width(right);
        wf_text(WF_W - 8 - w, 3, right, C_TEXT, w + 2);
    }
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
    wf_text_center(10, WF_W - 10, WF_H / 2 - 8, buf, C_TEXT);
    wf_flush();
}

static void wf_draw_scan(int dots)
{
    char buf[32];

    wf_fill(0, 0, WF_W, WF_H, C_BG);
    wf_title("正在扫描 WiFi", NULL);
    snprintf(buf, sizeof(buf), "请稍候%.*s", dots, "...");
    wf_text_center(10, WF_W - 10, WF_H / 2 - 8, buf, C_TEXT_DIM);
    wf_flush();
}

static void wf_draw_list(void)
{
    char title[48];

    wf_fill(0, 0, WF_W, WF_H, C_BG);
    snprintf(title, sizeof(title), "选择 WiFi (%d)", wf_ap_cnt);
    wf_title(title, "刷新");

    if (wf_ap_cnt == 0) {
        wf_text_center(10, WF_W - 10, WF_H / 2 - 8,
                       wf_status[0] ? wf_status : "未扫描到 WiFi",
                       wf_status[0] ? wf_status_color : C_TEXT_DIM);
        wf_text_center(10, WF_W - 10, WF_H / 2 + 14, "点右上角刷新", C_TEXT_DIM);
    }

    for (int i = 0; i < wf_ap_cnt; i++) {
        int y = WF_LIST_Y + i * WF_ROW_H;
        u16 bg = (i & 1) ? C_ROW_ALT : C_ROW;

        wf_fill(0, y, WF_W, WF_ROW_H - 1, bg);
        wf_text(8, y + 2, wf_aps[i].ssid, C_TEXT, 218);
        if (wf_aps[i].auth != WIFI_AUTH_MODE_OPEN) {
            wf_lock(246, y + 6, C_TEXT_DIM);
        }
        wf_signal_bars(266, y + 17, wf_rssi_level(wf_aps[i].rssi), C_ACCENT);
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

static void wf_keys_build(void)
{
    wf_key_cnt = 0;

    if (wf_sym_mode) {
        static const char *rows[3] = {
            "1234567890",
            "!@#$%^&*()",
            "-_=+[]{},.",
        };

        for (int r = 0; r < 3; r++) {
            for (int i = 0; i < 10; i++) {
                char s[2] = { rows[r][i], 0 };

                wf_key_set(8 + i * 28, WF_KEY_Y0 + r * 28, 26, WF_KEY_H,
                           s, (u8)rows[r][i]);
            }
        }
    } else {
        static const char *r1 = "qwertyuiop";
        static const char *r2 = "asdfghjkl";
        static const char *r3 = "zxcvbnm";

        for (int i = 0; i < 10; i++) {
            char c = r1[i];
            char s[2] = { wf_shift ? (char)(c - 32) : c, 0 };

            wf_key_set(8 + i * 28, WF_KEY_Y0, 26, WF_KEY_H, s, (u8)s[0]);
        }
        for (int i = 0; i < 9; i++) {
            char c = r2[i];
            char s[2] = { wf_shift ? (char)(c - 32) : c, 0 };

            wf_key_set(22 + i * 28, WF_KEY_Y0 + 28, 26, WF_KEY_H, s, (u8)s[0]);
        }
        /* 左右 shift + 中间 zxcvbnm */
        wf_key_set(8, WF_KEY_Y0 + 56, 38, WF_KEY_H,
                   wf_shift ? "aA" : "Aa", WF_KEY_SHIFT);
        for (int i = 0; i < 7; i++) {
            char c = r3[i];
            char s[2] = { wf_shift ? (char)(c - 32) : c, 0 };

            wf_key_set(48 + i * 28, WF_KEY_Y0 + 56, 26, WF_KEY_H, s, (u8)s[0]);
        }
        wf_key_set(246, WF_KEY_Y0 + 56, 42, WF_KEY_H,
                   wf_shift ? "aA" : "Aa", WF_KEY_SHIFT);
    }

    /* 底部功能行：模式 / 空格 / 删除 / 清空 */
    wf_key_set(8, WF_KEY_Y0 + 84, 50, WF_KEY_H,
               wf_sym_mode ? "abc" : "123", WF_KEY_MODE);
    wf_key_set(60, WF_KEY_Y0 + 84, 110, WF_KEY_H, "空格", WF_KEY_SPACE);
    wf_key_set(172, WF_KEY_Y0 + 84, 54, WF_KEY_H, "删除", WF_KEY_DEL);
    wf_key_set(228, WF_KEY_Y0 + 84, 54, WF_KEY_H, "清空", WF_KEY_CLEAR);
}

static void wf_draw_pass(void)
{
    char buf[80];
    char show[48];

    wf_fill(0, 0, WF_W, WF_H, C_BG);
    wf_title("输入 WiFi 密码", "返回");

    snprintf(buf, sizeof(buf), "网络: %s", wf_sel.ssid);
    wf_text(6, 25, buf, C_TEXT_DIM, WF_W - 12);

    /* 密码框 */
    wf_fill(6, 42, WF_W - 12, 22, C_BOX);
    wf_frame(6, 42, WF_W - 12, 22, C_KEY_EDGE);
    {
        int n = wf_pwd_len;
        int start = 0;

        /* 只显示最后 30 个字符，避免超框 */
        if (n > 30) {
            start = n - 30;
        }
        memcpy(show, wf_pwd + start, n - start);
        show[n - start] = 0;
        wf_text(10, 45, show, 0x0000, WF_W - 20);
    }

    /* 键盘 */
    for (int i = 0; i < wf_key_cnt; i++) {
        struct wf_key *k = &wf_keys[i];
        wf_button(k->x, k->y, k->w, k->h, k->label, C_KEY, C_TEXT);
    }

    /* 连接按钮 */
    wf_button(6, WF_CONFIRM_Y, WF_W - 12, WF_CONFIRM_H, "连 接", C_TITLE, C_TEXT);

    if (wf_status[0]) {
        wf_text_center(6, WF_W - 6, WF_STATUS_Y, wf_status, wf_status_color);
    } else {
        snprintf(buf, sizeof(buf), "%d 个字符", wf_pwd_len);
        wf_text_center(6, WF_W - 6, WF_STATUS_Y, buf, C_TEXT_DIM);
    }
    wf_flush();
}

static void wf_draw_conn(int dots)
{
    char buf[80];

    wf_fill(0, 0, WF_W, WF_H, C_BG);
    wf_title("正在连接", NULL);

    snprintf(buf, sizeof(buf), "%s", wf_sel.ssid);
    wf_text_center(10, WF_W - 10, 62, buf, C_TEXT);

    snprintf(buf, sizeof(buf), "%.*s", dots, "...");
    wf_text_center(10, WF_W - 10, 100, "正在连接路由器", C_TEXT_DIM);
    wf_text_center(10, WF_W - 10, 124, buf, C_ACCENT);

    if (wf_status[0]) {
        wf_text_center(10, WF_W - 10, 160, wf_status, wf_status_color);
    }
    wf_flush();
}

/* 豆包虚拟形象占位页 */
static void wf_draw_doubao(void)
{
    char buf[64];
    int cx = WF_W / 2;

    /* 进入豆包页即启动 realtime agent（联网后才会真正连云端） */
#if CONFIG_STORY_VOLC_RT_ENABLE
    volc_rt_init();
#endif

    /* 背景：上下渐变蓝 */
    for (int y = 0; y < WF_H; y++) {
        u16 c = (u16)(0x0841 + ((y * 0x0821) / WF_H));
        wf_fill(0, y, WF_W, 1, c);
    }

    /* 头像：圆脸 + 眼睛 + 微笑 */
    for (int y = -46; y <= 46; y++) {
        for (int x = -46; x <= 46; x++) {
            if (x * x + y * y <= 46 * 46) {
                wf_px(cx + x, 92 + y, 0xEF5D);
            }
        }
    }
    wf_fill(cx - 22, 80, 12, 14, 0x18E3);
    wf_fill(cx + 10, 80, 12, 14, 0x18E3);
    wf_fill(cx - 9, 110, 18, 4, 0x18E3);
    wf_fill(cx - 14, 106, 5, 4, 0x18E3);
    wf_fill(cx + 9, 106, 5, 4, 0x18E3);

    snprintf(buf, sizeof(buf), "已连接: %s", wf_sel.ssid[0] ? wf_sel.ssid : "WiFi");
    wf_text_center(10, WF_W - 10, 146, "豆包", C_TEXT);
    wf_text_center(10, WF_W - 10, 166, buf, C_TEXT_DIM);

#if CONFIG_STORY_VOLC_RT_ENABLE
    {
        int st = volc_rt_get_state();
        u16 sc = C_TEXT_DIM;

        if (st == VOLC_RT_STATE_READY) {
            sc = C_OK;
        } else if (st == VOLC_RT_STATE_LISTEN || st == VOLC_RT_STATE_SPEAKING) {
            sc = C_ACCENT;
        } else if (st == VOLC_RT_STATE_ERROR) {
            sc = C_ERR;
        }
        wf_text_center(10, WF_W - 10, 192, volc_rt_state_str(), sc);
        wf_rt_state_shown = st;
    }
#endif

    /* 重新配网按钮 */
    wf_button(cx - 70, 212, 140, 26, "重新配网", C_ROW, C_TEXT);

    wf_flush();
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

static void wf_conn_poll(void)
{
    u32 now = timer_get_ms();
    enum wifi_sta_connect_state state = wifi_get_sta_connect_state();

    if (wf_net_ready()) {
        if (!wf_conn_done) {
            wf_conn_done = 1;
            wf_conn_succ_ms = now;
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

static void wf_key_press(const struct wf_key *k)
{
    u16 code = k->code;

    if (code >= 0x20 && code <= 0x7e) {
        if (wf_pwd_len < (int)sizeof(wf_pwd) - 1) {
            wf_pwd[wf_pwd_len++] = code;
            wf_pwd[wf_pwd_len] = 0;
        }
    } else if (code == WF_KEY_SPACE) {
        if (wf_pwd_len < (int)sizeof(wf_pwd) - 1) {
            wf_pwd[wf_pwd_len++] = ' ';
            wf_pwd[wf_pwd_len] = 0;
        }
    } else if (code == WF_KEY_DEL) {
        if (wf_pwd_len > 0) {
            wf_pwd[--wf_pwd_len] = 0;
        }
    } else if (code == WF_KEY_CLEAR) {
        wf_pwd_len = 0;
        wf_pwd[0] = 0;
    } else if (code == WF_KEY_SHIFT) {
        wf_shift = !wf_shift;
        wf_keys_build();
    } else if (code == WF_KEY_MODE) {
        wf_sym_mode = !wf_sym_mode;
        wf_keys_build();
    }
    wf_status[0] = 0;
    wf_draw_pass();
}

static void wf_on_tap(int x, int y)
{
    switch (wf_page) {
    case WF_PAGE_LIST:
        if (y < WF_TITLE_H && x > 240) {
            wf_enter_scan();
            return;
        }
        if (y >= WF_LIST_Y) {
            int idx = (y - WF_LIST_Y) / WF_ROW_H;

            if (idx >= 0 && idx < wf_ap_cnt) {
                wf_sel = wf_aps[idx];
                wf_pwd[0] = 0;
                wf_pwd_len = 0;
                wf_shift = 0;
                wf_sym_mode = 0;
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
            if (x > 240) {
                wf_page = WF_PAGE_LIST;
                wf_draw_list();
            }
            return;
        }
        if (y >= WF_CONFIRM_Y && y < WF_CONFIRM_Y + WF_CONFIRM_H) {
            if (wf_pwd_len > 0) {
                wf_start_connect();
            }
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
        /* 只有"重新配网"按钮响应点击；其他区域是按住说话 */
        if (y >= 212 && y < 238 && x >= WF_W / 2 - 70 && x < WF_W / 2 + 70) {
            wf_reconfig = 1;
            wf_enter_scan();
        }
        break;

    default:
        break;
    }
}

static void wf_touch_poll(void)
{
    static int last_down;
    static int press_x, press_y;
    static int tap_armed;
    int rx = 0, ry = 0, down = 0;
    int x, y;

    if (!spt5113c_get_touch(&rx, &ry, &down)) {
        return;
    }
    x = WF_TOUCH_X(ry);
    y = WF_TOUCH_Y(rx);

    if (down && !last_down) {
        press_x = x;
        press_y = y;
        tap_armed = 1;
#if CONFIG_STORY_VOLC_RT_ENABLE
        if (wf_page == WF_PAGE_DOUBAO) {
            int on_btn = (y >= 212 && y < 238 &&
                          x >= WF_W / 2 - 70 && x < WF_W / 2 + 70);
            if (!on_btn && volc_rt_start_talk() == 0) {
                wf_talk_press = 1;
            }
        }
#endif
    }
    if (!down && last_down && tap_armed) {
        tap_armed = 0;
#if CONFIG_STORY_VOLC_RT_ENABLE
        if (wf_talk_press) {
            wf_talk_press = 0;
            volc_rt_stop_talk();
        }
#endif
        if (abs(x - press_x) < 24 && abs(y - press_y) < 24) {
            wf_on_tap(press_x, press_y);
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

static void wf_task(void *p)
{
#if CONFIG_STORY_UI_BOOT_CAROUSEL
    /* 开机先轮播官方故事机 UI 三页图片（每张 2s），第一张推屏后开背光，
       之后再进入 WiFi 配网/自动连接流程。WiFi 在后台并行启动。 */
    extern void ui_demo_boot_carousel(void);
    ui_demo_boot_carousel();
#endif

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
        printf("WIFI_CFG: font ok, %dx%d\n", wf_text_width("WiFi"), WF_FONT_H);
    } else {
        printf("WIFI_CFG: font open fail\n");
    }

    wf_keys_build();

    /* WiFi 已由 late_initcall 启动：等初始化完成后进入配网/自动连接流程 */
    wf_page = WF_PAGE_SCAN;
    wf_draw_scan(0);
    for (int i = 0; i < 300 && !wifi_bringup_is_on_done(); i++) {
        if ((i % 5) == 4) {
            wf_draw_scan(i / 5);
        }
        os_time_dly(10);
    }

#ifdef CONFIG_STORY_WIFI_FIXED_SSID
    wf_fixed_connect();
#else
    wf_boot();
#endif

    while (1) {
        wf_touch_poll();

        if (wf_page == WF_PAGE_CONN) {
            wf_conn_poll();
        } else if (!wf_reconfig && (wf_page == WF_PAGE_LIST || wf_page == WF_PAGE_PASS)) {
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
#if CONFIG_STORY_VOLC_RT_ENABLE
        /* 豆包页状态变化时重绘（连接中/聆听/思考/回答） */
        if (wf_page == WF_PAGE_DOUBAO &&
            volc_rt_get_state() != wf_rt_state_shown) {
            wf_draw_doubao();
        }
#endif
        os_time_dly(2);     /* 20ms */
    }
}

void ui_wifi_cfg_start(void)
{
    thread_fork("ui_wifi_cfg", 11, 6144, 32, 0, wf_task, NULL);
}

#endif /* CONFIG_BOARD_7912AB && TCFG_LCD_JD9853_ENABLE && CONFIG_STORY_UI_WIFI_CFG */
