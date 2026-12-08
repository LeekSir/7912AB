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
#include "events_init.h"

#if CONFIG_STORY_UI_LVGL_DEMO

lv_ui guider_ui;

static void lvgl_goto_talk_cb(lv_event_t *e)
{
    (void)e;
    lv_scr_load(guider_ui.screen_2);
}

static void lvgl_goto_wifi_cb(lv_event_t *e)
{
    (void)e;
    lv_scr_load(guider_ui.screen);
}

extern int spt5113c_get_touch(int *x, int *y, int *down);

static void lvgl_touch_read(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    int rx = 0, ry = 0, down = 0;

    /* 这里给面板原生坐标即可：LVGL 会按 display 的 rotated(ROT_90)
       自动换成 296x240 逻辑坐标，不能自己再转一次。 */
    spt5113c_get_touch(&rx, &ry, &down);
    data->point.x = rx;
    data->point.y = ry;
    data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void lvgl_demo_task(void *priv)
{
    static lv_indev_drv_t indev_drv;
    lv_disp_t *disp;

    lv_init();
    lv_port_disp_init();

    /* 面板原生 240x296 竖屏，LVGL 逻辑 296x240 横屏：
       用 LVGL 软件旋转，flush 回调收到的就是原生坐标和旋转后的数据 */
    disp = lv_disp_get_default();
    disp->driver->sw_rotate = 1;
    lv_disp_set_rotation(disp, LV_DISP_ROT_90);

    printf("LVGL: demo start, logical %dx%d, native %dx%d\n",
           lv_disp_get_hor_res(NULL), lv_disp_get_ver_res(NULL),
           MY_DISP_HOR_RES, MY_DISP_VER_RES);

    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = lvgl_touch_read;
    lv_indev_drv_register(&indev_drv);

    setup_ui(&guider_ui);
    setup_scr_screen_2(&guider_ui);
    events_init(&guider_ui);

    /* 第一版先做页面跳转：WiFi 页的“连接/跳过”进语音页，“退出”回 WiFi 页 */
    lv_obj_add_event_cb(guider_ui.screen_btn_conn, lvgl_goto_talk_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(guider_ui.screen_btn_skip, lvgl_goto_talk_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(guider_ui.screen_2_btn_exit, lvgl_goto_wifi_cb, LV_EVENT_CLICKED, NULL);

    {
        int bl_on = 0;

        while (1) {
            u32 time_till_next = lv_timer_handler();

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

            /* LVGL 任务必须让出 CPU，否则会抢语音/网络 */
            if (time_till_next >= 1000 / OS_TICKS_PER_SEC) {
                msleep(time_till_next);
            } else {
                msleep(5);
            }
        }
    }
}

void lvgl_story_demo_init(void)
{
    thread_fork("lvgl_demo", 1, 8 * 1024, 0, 0, lvgl_demo_task, NULL);
}

#endif /* CONFIG_STORY_UI_LVGL_DEMO */
