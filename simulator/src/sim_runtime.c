/* LVGL 运行环境（显示/输入/帧缓冲）与通用热键，平台无关 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "lvgl.h"
#include "gui_guider.h"
#include "custom.h"
#include "sim_runtime.h"

uint32_t sim_fb[SIM_W * SIM_H];
static volatile int sim_fb_dirty = 1;

static lv_color_t draw_buf_mem[SIM_W * SIM_H];
static lv_disp_draw_buf_t draw_buf;
static lv_ui sim_ui;

static int  sim_ptr_x;
static int  sim_ptr_y;
static bool sim_ptr_down;
static int  sim_touch_wake_swallow;
static int  sim_fb_blanked;

static void sim_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p)
{
    const int32_t w = lv_area_get_width(area);
    const int32_t h = lv_area_get_height(area);

    for (int32_t y = 0; y < h; y++) {
        const lv_color_t *src = color_p + y * w;
        uint32_t *dst = &sim_fb[(area->y1 + y) * SIM_W + area->x1];
        for (int32_t x = 0; x < w; x++) {
            dst[x] = lv_color_to32(src[x]);   /* 0xAARRGGBB，SDL RGB888/Win32 BI_RGB 都能直接用 */
        }
    }
    sim_fb_dirty = 1;
    lv_disp_flush_ready(drv);
}

static void sim_indev_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;

    if(sim_touch_wake_swallow) {
        if(!sim_ptr_down) sim_touch_wake_swallow = 0;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if(sim_ptr_down && (watch_ui_screen_is_off() || watch_ui_screen_wake_pending())) {
        watch_ui_screen_wake();
        sim_touch_wake_swallow = 1;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    data->point.x = (lv_coord_t)sim_ptr_x;
    data->point.y = (lv_coord_t)sim_ptr_y;
    data->state = sim_ptr_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

void sim_pointer_set(int pressed, int x, int y)
{
    if (x < 0) x = 0;
    if (x >= SIM_W) x = SIM_W - 1;
    if (y < 0) y = 0;
    if (y >= SIM_H) y = SIM_H - 1;
    sim_ptr_x = x;
    sim_ptr_y = y;
    sim_ptr_down = pressed ? true : false;
}

int sim_fb_take_dirty(void)
{
    int d = sim_fb_dirty;
    sim_fb_dirty = 0;
    return d;
}

bool sim_fb_save_bmp(const char *path)
{
    if (path == NULL) return false;
    FILE *f = fopen(path, "wb");
    if (f == NULL) return false;

    const int w = SIM_W, h = SIM_H;
    const int row = (w * 3 + 3) & ~3;
    const uint32_t datasize = (uint32_t)row * (uint32_t)h;
    const uint32_t off = 54;
    uint8_t head[54];
    memset(head, 0, sizeof(head));
    head[0] = 'B'; head[1] = 'M';
    uint32_t file_size = off + datasize;
    uint32_t planes = 1;
    uint16_t bpp = 24;
    uint32_t hdr_size = 40;
    memcpy(&head[2], &file_size, 4);
    memcpy(&head[10], &off, 4);
    memcpy(&head[14], &hdr_size, 4);
    memcpy(&head[18], &w, 4);
    memcpy(&head[22], &h, 4);
    memcpy(&head[26], &planes, 2);
    memcpy(&head[28], &bpp, 2);
    memcpy(&head[34], &datasize, 4);
    fwrite(head, 1, sizeof(head), f);

    uint8_t *line = (uint8_t *)malloc((size_t)row);
    if (line == NULL) { fclose(f); return false; }
    for (int y = h - 1; y >= 0; y--) {
        memset(line, 0, (size_t)row);
        for (int x = 0; x < w; x++) {
            uint32_t c = sim_fb[y * w + x];
            line[x * 3 + 0] = (uint8_t)(c & 0xFF);          /* B */
            line[x * 3 + 1] = (uint8_t)((c >> 8) & 0xFF);   /* G */
            line[x * 3 + 2] = (uint8_t)((c >> 16) & 0xFF);  /* R */
        }
        fwrite(line, 1, (size_t)row, f);
    }
    free(line);
    fclose(f);
    return true;
}

void sim_handle_hotkey(int key)
{
    switch (tolower((unsigned char)key)) {
    case ' ':
        printf("[SIM] wake word triggered (Space)\n");
        watch_ui_wake_word_detected();
        break;
    case 'b':
        sim_stub_toggle_bt();
        break;
    case 'w':
        sim_stub_toggle_wifi();
        break;
    case 's': {
        const char *name = "ui_shot.bmp";
        if (sim_fb_save_bmp(name)) printf("[SIM] screenshot saved: %s\n", name);
        else printf("[SIM] screenshot failed\n");
        break;
    }
    default:
        break;
    }
}

void sim_runtime_init(void)
{
    lv_init();

    lv_disp_draw_buf_init(&draw_buf, draw_buf_mem, NULL, NULL, SIM_W * SIM_H);

    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = SIM_W;
    disp_drv.ver_res = SIM_H;
    disp_drv.flush_cb = sim_flush_cb;
    disp_drv.draw_buf = &draw_buf;
    lv_disp_drv_register(&disp_drv);

    static lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = sim_indev_read_cb;
    lv_indev_drv_register(&indev_drv);

    memset(&sim_ui, 0, sizeof(sim_ui));
    watch_ui_init(&sim_ui);

    printf("[SIM] UI ready: 296x240 | mouse=touch | hotkeys: Space=wake, B=BT, W=WiFi, S=screenshot\n");
}

void sim_runtime_loop(int elapsed_ms)
{
    if (elapsed_ms < 0) elapsed_ms = 0;
    if (elapsed_ms > 100) elapsed_ms = 100;
    if (elapsed_ms == 0) elapsed_ms = 1;

    lv_tick_inc((uint32_t)elapsed_ms);
    sim_stubs_tick();
    lv_timer_handler();

    if(watch_ui_screen_wake_pending()) {
        lv_refr_now(lv_disp_get_default());
        extern void lcd_bl_pinstate(unsigned char state);
        lcd_bl_pinstate(1);
        watch_ui_screen_wake_done();
    }

    /* 模拟息屏后背光关闭：把帧缓冲清黑，避免窗口继续显示息屏前最后一帧 */
    extern int sim_backlight_on;
    if(!sim_backlight_on) {
        if(!sim_fb_blanked) {
            memset(sim_fb, 0, sizeof(sim_fb));
            sim_fb_dirty = 1;
            sim_fb_blanked = 1;
        }
    } else {
        sim_fb_blanked = 0;
    }
}
