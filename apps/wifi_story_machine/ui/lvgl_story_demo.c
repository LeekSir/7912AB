/* 7912AB LVGL v8 基线 demo
 *
 * 先用 SDK 里现成的 lv_demo_widgets 验证：
 *   JD9853 屏推屏、SPT5113C 触摸、LVGL 渲染帧率/内存。
 * 通过 app_config.h 的 CONFIG_STORY_UI_LVGL_DEMO 打开。
 */

#include "system/includes.h"
#include "app_config.h"
#include "lv_conf.h"
#include "lvgl.h"
#include "lv_port_disp.h"
#include "lcd_drive.h"
#include "gui_guider.h"
#include "custom.h"

#if CONFIG_STORY_UI_LVGL_DEMO

lv_ui guider_ui;

extern int spt5113c_get_touch(int *x, int *y, int *down);

static volatile u8 lvgl_touch_down;

static void lvgl_touch_read(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    int rx = 0, ry = 0, down = 0;

    /* 面板已用 MADCTL 0xA0 横屏，LVGL 不再做软件旋转；
       触摸仍是原生竖屏坐标（rx: 0..239, ry: 0..295），映射到 296x240 逻辑坐标。
       整机装配方向相对 MADCTL 0x60 旋转了 180°，两轴都取反：
       logical x = 295 - ry, logical y = rx */
    spt5113c_get_touch(&rx, &ry, &down);
    lvgl_touch_down = down ? 1 : 0;

    /* 息屏下吞掉所有触摸，只有双击才唤醒；唤醒那一下吞到抬手，避免误点界面 */
    const int lx = 295 - ry;
    const int ly = rx;
    if(watch_ui_wake_touch_filter(down ? 1 : 0, lx, ly)) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    data->point.x = (lv_coord_t)lx;
    data->point.y = (lv_coord_t)ly;
    data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void lvgl_demo_task(void *priv)
{
    static lv_indev_drv_t indev_drv;
    lv_disp_t *disp;

    lv_init();
    lv_port_disp_init();

    /* 面板 MADCTL 已配置为横屏 296x240，LVGL 直接按 296x240 渲染，
       不再做 sw_rotate（省掉每块区域的旋转拷贝，才能配合整帧 TE 刷新） */
    disp = lv_disp_get_default();

    printf("LVGL: demo start, logical %dx%d, native %dx%d\n",
           lv_disp_get_hor_res(NULL), lv_disp_get_ver_res(NULL),
           MY_DISP_HOR_RES, MY_DISP_VER_RES);

    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = lvgl_touch_read;
    lv_indev_drv_register(&indev_drv);

    /* AI 音箱整套页面（待机/音乐/AI/闹钟/设置/配网/OTA）由 custom/watch_ui.c 构建 */
    custom_init(&guider_ui);

    {
        int bl_on = 0;

        while (1) {
            u32 time_till_next = lv_timer_handler();

            /* 有脏区就立即刷新：msleep 最小粒度是 1 个 10ms tick，若等
               refr_timer(1ms) 下一轮再刷，会在输入事件和渲染之间白白插入 10ms 延迟；
               这里在同一轮 handler 内把本轮输入/动画产生的脏区马上渲染并启动推屏，
               使滑动跟手响应。 */
            {
                lv_disp_t *d = lv_disp_get_default();
                if(d != NULL && d->inv_p) {
                    lv_refr_now(d);
                }
            }

            if (!bl_on) {
                /* 第一帧推屏后再开背光（原 UI 也是这么做的），
                   否则会先闪一屏花点 */
                bl_on = 1;
                msleep(20);
                lcd_bl_pinstate(1);
#ifdef CONFIG_STORY_BRINGUP
                {
                    /* 屏幕已显示：松手不再按未满 3s 关机 */
                    extern void power_key_boot_confirm(void);
                    power_key_boot_confirm();
                }
#endif
                printf("LVGL: backlight on\n");
            }

            /* 息屏唤醒：等首帧整屏推完再开背光，避免亮屏瞬间看到息屏前的旧画面 */
            if (watch_ui_screen_wake_pending()) {
                lcd_lvgl_wait_done();
                if (!watch_ui_screen_is_off()) {
                    lcd_bl_pinstate(1);
                    printf("LVGL: backlight on (wake)\n");
                }
                watch_ui_screen_wake_done();
            }

            /* LVGL 任务必须让出 CPU，否则会抢语音/网络。
               但手指按住/拖动期间不能睡满 10ms 系统 tick，否则触摸采样和下一帧
               渲染会错过 TE，滑动掉到 30fps 并出现拖影/撕裂；这里短暂 udelay 让出。 */
            if (lvgl_touch_down) {
                udelay(500);
            } else if (time_till_next >= 1000 / OS_TICKS_PER_SEC) {
                msleep(time_till_next);
            } else {
                msleep(5);
            }
        }
    }
}

void lvgl_story_demo_init(void)
{
    /* 原先优先级 1（几乎最低）：主界面常驻 KWS(aisp=3)、aec_mix=4、WiFi(10)、
       音频(12~16) 都会抢占 LVGL，滑动时被切碎掉帧。提到 6：
       高于 KWS/aisp(3)、aec_mix(4)、audio_input(5)，低于 WiFi/系统定时器(7~10)
       和音频实时任务(12~16/28)、触摸采样(29)；每轮渲染后仍 msleep 让出 CPU。 */
    thread_fork("lvgl_demo", 6, 8 * 1024, 0, 0, lvgl_demo_task, NULL);
}

#endif /* CONFIG_STORY_UI_LVGL_DEMO */
