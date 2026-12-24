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
#include "os/os_api.h"

#ifndef LVGL_DIRECT_FB
#if defined(CONFIG_STORY_LCD_LANDSCAPE)
#define LVGL_DIRECT_FB 1
#else
#define LVGL_DIRECT_FB 0
#endif
#endif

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

#if LVGL_DIRECT_FB
/* 异步推屏：LVGL 线程只做转置并投递，等 TE / 启动 SPI DMA 放到高优先级线程。
   LVGL 线程不再被 wait_te 阻塞，渲染下一帧与 TE 等待/上一帧 DMA 并行；
   高优先级保证 TE 沿到来后能尽快启动 DMA，避免被 WiFi/音频任务抢占导致撕裂。 */
#define LVGL_FLUSH_BUF_CNT 2
#define LVGL_FLUSH_DMA_NONE 0xFF

typedef struct {
    lv_coord_t y1, y2, v1, v2;
    u32 len;
    u8 do_push;
} lvgl_flush_job_t;

static lv_color_t lvgl_flush_native[LVGL_FLUSH_BUF_CNT][MY_DISP_HOR_RES * MY_DISP_VER_RES] __attribute__((aligned(4)));
static lvgl_flush_job_t lvgl_flush_jobs[LVGL_FLUSH_BUF_CNT];
static OS_SEM lvgl_flush_free_sem[LVGL_FLUSH_BUF_CNT];
static OS_SEM lvgl_flush_ready_sem;
static u8 lvgl_flush_head;
static u8 lvgl_flush_tail;
static u8 lvgl_flush_last_dma = LVGL_FLUSH_DMA_NONE;

static void lvgl_lcd_flush_task(void *priv)
{
    (void)priv;
    u32 flush_ms_acc = 0, flush_cnt = 0;
    u32 te_wait_acc = 0, te_wait_cnt = 0, te_timeout_cnt = 0;

    while (1) {
        os_sem_pend(&lvgl_flush_ready_sem, 0);

        u8 idx = lvgl_flush_head;
        lvgl_flush_head = (u8)((idx + 1) % LVGL_FLUSH_BUF_CNT);
        lvgl_flush_job_t job = lvgl_flush_jobs[idx];

        u32 t0 = timer_get_ms();
        lcd_lvgl_wait_done();
        if (lvgl_flush_last_dma != LVGL_FLUSH_DMA_NONE) {
            os_sem_post(&lvgl_flush_free_sem[lvgl_flush_last_dma]);
            lvgl_flush_last_dma = LVGL_FLUSH_DMA_NONE;
        }

        if (job.do_push) {
            u8 te_ok = 0;
            if (lcd_lvgl_async_supported()) {
                lcd_lvgl_set_window(job.y1, job.y2, job.v1, job.v2);
            }
            u32 tw = timer_get_ms();
#if LVGL_WAIT_TE
            te_ok = lcd_lvgl_wait_te(LVGL_TE_TIMEOUT_TICKS);
#else
            te_ok = 1;
#endif
            te_wait_acc += timer_get_ms() - tw;
            te_wait_cnt++;
            if (!te_ok) te_timeout_cnt++;

            if (lcd_lvgl_async_supported()) {
                lcd_lvgl_write_async((u8 *)lvgl_flush_native[idx], job.len);
                lvgl_flush_last_dma = idx;
            } else {
                lcd_lvgl_full(job.y1, job.y2, job.v1, job.v2, (char *)lvgl_flush_native[idx]);
                os_sem_post(&lvgl_flush_free_sem[idx]);
            }
        } else {
            os_sem_post(&lvgl_flush_free_sem[idx]);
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
}
#endif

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

#if LVGL_DIRECT_FB
    /* 持久整屏显存 + direct_mode：
       LVGL 只把本轮脏区域按绝对坐标画进这块显存（保留局部重绘的渲染性能），
       flush_cb 在最后一块脏区域才等 TE 转换并推送。
       注意：面板必须保持原生竖屏扫描（MADCTL 不带 MV），横屏 296x240 的脏行带
       在 flush 时转置成原生 240x296 布局再按行推送，写入顺序与面板栅极扫描顺序一致，
       TE 同步才能真正消除撕裂；若用 MADCTL MV 让面板硬件横屏，写/读方向互相垂直，
       TE 无效，会出现斜向撕裂/像素条拼接。 */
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

#if LVGL_DIRECT_FB
    os_sem_create(&lvgl_flush_free_sem[0], 1);
    os_sem_create(&lvgl_flush_free_sem[1], 1);
    os_sem_create(&lvgl_flush_ready_sem, 0);
    if (thread_fork("lvgl_flush", 27, 2 * 1024, 0, NULL,
                    lvgl_lcd_flush_task, NULL) < 0) {
        printf("lvgl_flush task fork fail\n");
    }
#endif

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
    u32 t0;

    if (disp_flush_enabled) {
#if LVGL_DIRECT_FB
        lv_disp_draw_buf_t *draw_buf = lv_disp_get_draw_buf(_lv_refr_get_disp_refreshing());
        (void)color_p;

        /* direct_mode 下 flush_cb 的 area 参数是整屏 buf_area，不是真实脏区；
           直接取本轮 inv_areas 求脏矩形并集，最后一块脏区域才转置并投递推屏。 */
        if (draw_buf->flushing_last) {
            lv_coord_t x1 = 0, y1 = 0;
            lv_coord_t x2 = MY_DISP_HOR_RES - 1, y2 = MY_DISP_VER_RES - 1;
            u8 do_push = 0;
            u8 any = 0;
            lv_coord_t v1 = 0, v2 = 0;
            u32 len = 0;
            lv_disp_t *d = _lv_refr_get_disp_refreshing();

            if (d != NULL && d->inv_p > 0) {
                for (uint16_t i = 0; i < d->inv_p; i++) {
                    const lv_area_t *a = &d->inv_areas[i];
                    if (a->x2 < 0 || a->x1 >= MY_DISP_HOR_RES ||
                        a->y2 < 0 || a->y1 >= MY_DISP_VER_RES) {
                        continue;
                    }
                    lv_coord_t ax1 = (a->x1 < 0) ? 0 : a->x1;
                    lv_coord_t ax2 = (a->x2 >= MY_DISP_HOR_RES) ? (MY_DISP_HOR_RES - 1) : a->x2;
                    lv_coord_t ay1 = (a->y1 < 0) ? 0 : a->y1;
                    lv_coord_t ay2 = (a->y2 >= MY_DISP_VER_RES) ? (MY_DISP_VER_RES - 1) : a->y2;
                    if (!any) {
                        x1 = ax1; x2 = ax2; y1 = ay1; y2 = ay2;
                        any = 1;
                    } else {
                        if (ax1 < x1) x1 = ax1;
                        if (ax2 > x2) x2 = ax2;
                        if (ay1 < y1) y1 = ay1;
                        if (ay2 > y2) y2 = ay2;
                    }
                }
            } else {
                any = 1;        /* 无脏区列表（异常兜底）：按整屏推送 */
            }

            if (!any) {         /* 所有脏区都在屏外：不推屏 */
                x1 = 0; x2 = -1; y1 = 0; y2 = -1;
            }
            if (x1 < 0) x1 = 0;
            if (x2 >= MY_DISP_HOR_RES) x2 = MY_DISP_HOR_RES - 1;
            if (y1 < 0) y1 = 0;
            if (y2 >= MY_DISP_VER_RES) y2 = MY_DISP_VER_RES - 1;

            u8 idx = lvgl_flush_tail;
            lvgl_flush_tail = (u8)((idx + 1) % LVGL_FLUSH_BUF_CNT);

            /* 等这块转置缓冲的上一帧 DMA 用完，再做转置；
               LVGL 渲染线程只做内存转置，不等待 TE/SPI */
            os_sem_pend(&lvgl_flush_free_sem[idx], 0);

            if (y2 >= y1 && x2 >= x1) {
                const lv_color_t *fb = (const lv_color_t *)draw_buf->buf_act;
                lv_color_t *dst = lvgl_flush_native[idx];
                v1 = MY_DISP_HOR_RES - 1 - x2;
                v2 = MY_DISP_HOR_RES - 1 - x1;

                /* 按 v 行主序转置：每行 u 方向连续，和面板原生栅极扫描顺序一致 */
                for (lv_coord_t v = v1; v <= v2; v++) {
                    const lv_color_t *col = fb + (MY_DISP_HOR_RES - 1 - v);
                    lv_coord_t y = y1;
                    for (; y + 1 <= y2; y += 2) {
                        dst[0] = col[(u32)y * MY_DISP_HOR_RES];
                        dst[1] = col[(u32)(y + 1) * MY_DISP_HOR_RES];
                        dst += 2;
                    }
                    if (y <= y2) {
                        *dst++ = col[(u32)y * MY_DISP_HOR_RES];
                    }
                }
                len = (u32)(y2 - y1 + 1) * (u32)(v2 - v1 + 1) * sizeof(lv_color_t);
                do_push = 1;
            }

            lvgl_flush_job_t *job = &lvgl_flush_jobs[idx];
            job->y1 = y1; job->y2 = y2;
            job->v1 = v1; job->v2 = v2;
            job->len = len;
            job->do_push = do_push;
            os_sem_post(&lvgl_flush_ready_sem);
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
