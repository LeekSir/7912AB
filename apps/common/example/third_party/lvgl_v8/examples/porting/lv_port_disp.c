/**
 * @file lv_port_disp_templ.c
 *
 */

/*Copy this file as "lv_port_disp.c" and set this value to "1" to enable content*/
#if 1

/*********************
 *      INCLUDES
 *********************/
#define BOOL_DEFINE_CONFLICT
#include "lv_port_disp.h"
#include "lcd_drive.h"

/*********************
 *      DEFINES
 *********************/
#ifndef MY_DISP_HOR_RES
#warning Please define or replace the macro MY_DISP_HOR_RES with the actual screen width, default value 320 is used for now.
#define MY_DISP_HOR_RES    320
#endif

#ifndef MY_DISP_VER_RES
#warning Please define or replace the macro MY_DISP_HOR_RES with the actual screen height, default value 240 is used for now.
#define MY_DISP_VER_RES    240
#endif

/**********************
 *      TYPEDEFS
 **********************/

/**********************
 *  STATIC PROTOTYPES
 **********************/
static void disp_init(void);

static void disp_flush(lv_disp_drv_t *disp_drv, const lv_area_t *area, lv_color_t *color_p);

/**********************
 *  STATIC VARIABLES
 **********************/
static lv_disp_drv_t disp_drv;                         /*Descriptor of a display driver*/

/**********************
 *      MACROS
 **********************/
/* #define THREE_FB_ACCELERATION  //利用双核双线程+3FB加速 ,防止mcu lcd刷新完还空隙闲着,某些场景能够提升1-2帧    */

#ifdef THREE_FB_ACCELERATION
#include "os/os_api.h"
#include "spinlock.h"
static OS_SEM mcu_lcd_physics_flush_sem, mcu_lcd_physics_flush_end_sem;
static lv_color_t buf_3_3[MY_DISP_HOR_RES * MY_DISP_VER_RES] __attribute__((aligned(4)));            /*3th screen sized buffer*/

struct lv_fb_t {
    lv_color_t *fb;
    lv_area_t area;
};
static struct lv_fb_t cur_disp;/*当前 LCD 的显示显存*/
volatile static struct lv_fb_t next_disp;/* next_fb地址 */
static struct lv_fb_t next_offline_disp;/* 上一帧online_fb，也是下一帧offline_fb */
static spinlock_t fb_lock; //双核互斥锁
#endif

/**********************
 *   GLOBAL FUNCTIONS
 **********************/

void lv_port_disp_init(void)
{
    /*-------------------------
     * Initialize your display
     * -----------------------*/
    disp_init();

    /*-----------------------------
     * Create a buffer for drawing
     *----------------------------*/

    /**
     * LVGL requires a buffer where it internally draws the widgets.
     * Later this buffer will passed to your display driver's `flush_cb` to copy its content to your display.
     * The buffer has to be greater than 1 display row
     *
     * There are 3 buffering configurations:
     * 1. Create ONE buffer:
     *      LVGL will draw the display's content here and writes it to your display
     *
     * 2. Create TWO buffer:
     *      LVGL will draw the display's content to a buffer and writes it your display.
     *      You should use DMA to write the buffer's content to the display.
     *      It will enable LVGL to draw the next part of the screen to the other buffer while
     *      the data is being sent form the first buffer. It makes rendering and flushing parallel.
     *
     * 3. Double buffering
     *      Set 2 screens sized buffers and set disp_drv.full_refresh = 1.
     *      This way LVGL will always provide the whole rendered screen in `flush_cb`
     *      and you only need to change the frame buffer's address.
     */
#if 0
    /* Example for 1) */
    static lv_disp_draw_buf_t draw_buf_dsc_1;
    static lv_color_t buf_1[MY_DISP_HOR_RES * 10] __attribute__((aligned(4)));    /*A buffer for 10 rows*/
    lv_disp_draw_buf_init(&draw_buf_dsc_1, buf_1, NULL, MY_DISP_HOR_RES * 10);   /*Initialize the display buffer*/
#endif

#if 0
    /* Example for 2) */
    static lv_disp_draw_buf_t draw_buf_dsc_2;
    static lv_color_t buf_2_1[MY_DISP_HOR_RES * 10] __attribute__((aligned(4)));                        /*A buffer for 10 rows*/
    static lv_color_t buf_2_2[MY_DISP_HOR_RES * 10] __attribute__((aligned(4)));                        /*An other buffer for 10 rows*/
    lv_disp_draw_buf_init(&draw_buf_dsc_2, buf_2_1, buf_2_2, MY_DISP_HOR_RES * 10);   /*Initialize the display buffer*/
#endif

#ifndef LVGL_DIRECT_FB
#if defined(CONFIG_STORY_LCD_LANDSCAPE)
#define LVGL_DIRECT_FB 1
#else
#define LVGL_DIRECT_FB 0
#endif
#endif

#if LVGL_DIRECT_FB
    /* 持久整屏显存 + direct_mode：
       LVGL 只把本轮脏区域按绝对坐标画进这块显存（保留局部重绘的渲染性能），
       flush_cb 在最后一块脏区域才等 TE 并整帧推送，一次面板刷新只写一整帧，
       多个脏区域不会跨帧写入，拖动时不再撕裂。 */
    static lv_color_t buf_direct[MY_DISP_HOR_RES * MY_DISP_VER_RES] __attribute__((aligned(4)));
    static lv_disp_draw_buf_t draw_buf_dsc_direct;
    lv_disp_draw_buf_init(&draw_buf_dsc_direct, buf_direct, NULL, NULL,
                          MY_DISP_HOR_RES * MY_DISP_VER_RES);
#else
    /* 整帧双缓冲：配合 TE + full_refresh，一次写完整屏，避免分片/撕裂 */
    static lv_color_t buf_3_1[MY_DISP_HOR_RES * MY_DISP_VER_RES] __attribute__((aligned(4)));            /*A screen sized buffer*/
    static lv_color_t buf_3_2[MY_DISP_HOR_RES * MY_DISP_VER_RES] __attribute__((aligned(4)));            /*Another screen sized buffer*/
    static lv_disp_draw_buf_t draw_buf_dsc_3;

#ifndef THREE_FB_ACCELERATION
#define  buf_3_3 NULL
#endif
    lv_disp_draw_buf_init(&draw_buf_dsc_3, buf_3_1, buf_3_2, buf_3_3,
                          MY_DISP_HOR_RES * MY_DISP_VER_RES);   /*Initialize the display buffer*/
#endif
    /*-----------------------------------
     * Register the display in LVGL
     *----------------------------------*/

    lv_disp_drv_init(&disp_drv);                    /*Basic initialization*/

    /*Set up the functions to access to your display*/

    /*Set the resolution of the display*/
    disp_drv.hor_res = MY_DISP_HOR_RES;
    disp_drv.ver_res = MY_DISP_VER_RES;

    /*Used to copy the buffer's content to the display*/
    disp_drv.flush_cb = disp_flush;

    /*Set a display buffer*/
#if LVGL_DIRECT_FB
    disp_drv.draw_buf = &draw_buf_dsc_direct;
    disp_drv.direct_mode = 1;
#else
    disp_drv.draw_buf = &draw_buf_dsc_3;
#endif

    /* 局部重绘：关闭后 LVGL 只重绘 invalidate 到的区域（按钮、时间数字、
       状态栏只刷局部），避免任何小改动都整屏 296x240 重绘。
       LVGL_DIRECT_FB 下由 flush_cb 在最后一块脏区域整帧推送，兼得局部渲染与整帧防撕裂。 */
#ifndef LVGL_FULL_REFRESH
#define LVGL_FULL_REFRESH 0
#endif
    disp_drv.full_refresh = LVGL_FULL_REFRESH;

    /*Required for Example 3)*/
#ifdef THREE_FB_ACCELERATION //3FB BUG NEED FIX
    disp_drv.full_refresh = 1; //0:局部区域重绘,适合MCU屏, 1:适合RGB屏,整帧刷
#endif

    /*Finally register the driver*/
    lv_disp_drv_register(&disp_drv);

#ifdef THREE_FB_ACCELERATION
    /* next_offline_fb 变量保存下一帧的 offline_fb 地址  */
    next_offline_disp.fb = buf_3_3;
    /* 调用系统API把 online_fb 的地址设置为当前 LCD 的显示显存 */
    cur_disp.fb = buf_3_2;

    lcd_interface_set_non_block(0); //因为有专用线程, 因此使用阻塞方式释放cpu
    os_sem_create(&mcu_lcd_physics_flush_sem, 0);
    os_sem_create(&mcu_lcd_physics_flush_end_sem, 1);
    void lvgl_lcd_draw_task(void *p);
    thread_fork("lvgl_lcd_draw_task", 29, 200, 0, NULL, lvgl_lcd_draw_task, NULL);
#endif
}

/**********************
 *   STATIC FUNCTIONS
 **********************/


volatile bool disp_flush_enabled = true;

/* Enable updating the screen (the flushing process) when disp_flush() is called by LVGL
 */
void disp_enable_update(void)
{
    disp_flush_enabled = true;
}

/* Disable updating the screen (the flushing process) when disp_flush() is called by LVGL
 */
void disp_disable_update(void)
{
    disp_flush_enabled = false;
}

#ifdef THREE_FB_ACCELERATION
static void lv_lcd_draw_trig(const lv_area_t *area)
{
    /* 等到s_next_fb空闲同步已完成 */
    os_sem_pend(&mcu_lcd_physics_flush_end_sem, 0);
    /*while (next_disp.fb != NULL) {};*/

    spin_lock(&fb_lock);
    /* 将绘制好的 offline_fb 设置为 next_fb */
    lv_disp_draw_buf_t *draw_buf = lv_disp_get_draw_buf(_lv_refr_get_disp_refreshing());
    next_disp.fb = draw_buf->buf_act;
    if (disp_drv.full_refresh == 0) {
        memcpy((void *)&next_disp.area, area, sizeof(lv_area_t));
    }
    /* 把上一帧的 online_fb 作为下一帧的 offline_fb */
    draw_buf->buf_act = next_offline_disp.fb;
    spin_unlock(&fb_lock);

    /*os_sem_set(&mcu_lcd_physics_flush_sem,0);*/
    os_sem_post(&mcu_lcd_physics_flush_sem);
}

void lvgl_lcd_draw_task(void *p)
{
    while (1) {
        os_sem_pend(&mcu_lcd_physics_flush_sem, 0);

        while (next_disp.fb != NULL) {
            spin_lock(&fb_lock);
            /* next_offline_fb 变量保存上一帧的 online_fb 地址 */
            next_offline_disp.fb = cur_disp.fb;
            /* 调用系统API把 online_fb 的地址设置为当前 LCD 的显示显存 */
            cur_disp.fb = next_disp.fb;
            if (disp_drv.full_refresh == 0) {
                memcpy(&cur_disp.area, (const void *)&next_disp.area, sizeof(lv_area_t));
            }
            next_disp.fb = NULL;
            spin_unlock(&fb_lock);
            os_sem_post(&mcu_lcd_physics_flush_end_sem);
            if (disp_drv.full_refresh == 0) {
                lcd_lvgl_full(cur_disp.area.x1, cur_disp.area.x2, cur_disp.area.y1, cur_disp.area.y2, cur_disp.fb);
            } else {
                lcd_lvgl_full(0, MY_DISP_HOR_RES, 0, MY_DISP_VER_RES, cur_disp.fb);
            }
        }
    }
}
#endif

/*Initialize your display and the required peripherals.*/
static void disp_init(void)
{
    /*You code here*/
    user_lcd_init();
}

/*Flush the content of the internal buffer the specific area on the display
 *You can use DMA or any hardware acceleration to do this operation in the background but
 *'lv_disp_flush_ready()' has to be called when finished.*/
#ifndef LVGL_WAIT_TE
#define LVGL_WAIT_TE 1
#endif
#ifndef LVGL_TE_TIMEOUT_TICKS
#define LVGL_TE_TIMEOUT_TICKS 3   /* 100Hz tick => 30ms，足够覆盖一个面板帧 */
#endif

static void disp_flush(lv_disp_drv_t *disp_drv, const lv_area_t *area, lv_color_t *color_p)
{
    static u32 flush_ms_acc;
    static u32 flush_cnt;
    static u32 te_wait_acc;
    static u32 te_wait_cnt;
    static u32 te_timeout_cnt;
#if LVGL_DIRECT_FB
    static lv_coord_t dirty_y1;
    static lv_coord_t dirty_y2;
    static u8 dirty_any;
#endif
    u32 t0;

    if (disp_flush_enabled) {
#if LVGL_DIRECT_FB
        lv_disp_draw_buf_t *draw_buf = lv_disp_get_draw_buf(_lv_refr_get_disp_refreshing());
        (void)color_p;

        /* 记录本轮刷新所有脏区域的纵向并集：最后一块才等 TE，把并集行带整宽推送。
           持久显存里未改动行本来就是最新画面，只推脏行减少 SPI 时间。 */
        {
            lv_coord_t ay1 = (area->y1 < 0) ? 0 : area->y1;
            lv_coord_t ay2 = (area->y2 >= MY_DISP_VER_RES) ? (MY_DISP_VER_RES - 1) : area->y2;
            if (!dirty_any) {
                dirty_y1 = ay1;
                dirty_y2 = ay2;
                dirty_any = 1;
            } else {
                if (ay1 < dirty_y1) dirty_y1 = ay1;
                if (ay2 > dirty_y2) dirty_y2 = ay2;
            }
        }

        /* direct_mode 显存是整屏持久帧：前几块脏区域只画进显存，
           最后一块刷完才等 TE 整帧/整带推屏（一次窗口写入，避免多区域跨帧撕裂） */
        if (draw_buf->flushing_last) {
            lv_coord_t y1 = dirty_any ? dirty_y1 : 0;
            lv_coord_t y2 = dirty_any ? dirty_y2 : (MY_DISP_VER_RES - 1);
            char *fb = (char *)draw_buf->buf_act;
            u8 te_ok = 0;

            dirty_any = 0;
            if (y1 < 0) y1 = 0;
            if (y2 >= MY_DISP_VER_RES) y2 = MY_DISP_VER_RES - 1;

            t0 = timer_get_ms();
#if LVGL_WAIT_TE
            te_ok = lcd_lvgl_wait_te(LVGL_TE_TIMEOUT_TICKS);
#endif
            te_wait_acc += timer_get_ms() - t0;
            te_wait_cnt++;
            if (!te_ok) te_timeout_cnt++;

            t0 = timer_get_ms();
            if (y2 >= y1) {
                fb += (u32)y1 * MY_DISP_HOR_RES * sizeof(lv_color_t);
                lcd_lvgl_full(0, MY_DISP_HOR_RES - 1, y1, y2, fb);
            }
            flush_ms_acc += timer_get_ms() - t0;
            flush_cnt++;

            {
                static u32 time_lapse_hdl;
                static u8 fps_cnt;
                ++fps_cnt;
                u32 tdiff = time_lapse(&time_lapse_hdl, 1000);
                if (tdiff) {
                    printf("lv draw %d fps, flush %dms/%d avg %dms, te %dms to %d/%d\n",
                           fps_cnt * 1000 / (int)tdiff, (int)flush_ms_acc, (int)flush_cnt,
                           flush_cnt ? (int)(flush_ms_acc / flush_cnt) : 0,
                           te_wait_cnt ? (int)(te_wait_acc / te_wait_cnt) : 0,
                           (int)te_timeout_cnt, (int)te_wait_cnt);
                    fps_cnt = 0;
                    flush_ms_acc = 0;
                    flush_cnt = 0;
                    te_wait_acc = 0;
                    te_wait_cnt = 0;
                    te_timeout_cnt = 0;
                }
            }
        }
#else
        lv_disp_draw_buf_t *draw_buf = lv_disp_get_draw_buf(_lv_refr_get_disp_refreshing());

#ifdef THREE_FB_ACCELERATION
        lv_lcd_draw_trig(area);
        t0 = timer_get_ms();
#else
        /* 等 TE 沿再写整帧，和面板扫描对齐 */
#if LVGL_WAIT_TE
        (void)lcd_lvgl_wait_te(LVGL_TE_TIMEOUT_TICKS);
#endif
        t0 = timer_get_ms();
        lcd_lvgl_full(area->x1, area->x2, area->y1, area->y2, color_p);
#endif
        flush_ms_acc += timer_get_ms() - t0;
        flush_cnt++;

        if (draw_buf->flushing_last) {
#if 1
            static u32 time_lapse_hdl;
            static u8 fps_cnt;
            ++fps_cnt;
            u32 tdiff = time_lapse(&time_lapse_hdl, 1000);
            if (tdiff) {
                printf("lv draw %d fps, flush %dms/%d avg %dms\n",
                       fps_cnt * 1000 / tdiff, (int)flush_ms_acc, (int)flush_cnt,
                       flush_cnt ? (int)(flush_ms_acc / flush_cnt) : 0);
                fps_cnt = 0;
                flush_ms_acc = 0;
                flush_cnt = 0;
            }
            /*return;//仅统计软件渲染性能*/
#endif
        }
#endif
    }

    /*IMPORTANT!!!
     *Inform the graphics library that you are ready with the flushing*/
    lv_disp_flush_ready(disp_drv);
}

#else /*Enable this file at the top*/

/*This dummy typedef exists purely to silence -Wpedantic.*/
typedef int keep_pedantic_happy;
#endif
