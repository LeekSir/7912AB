#include "system/includes.h"
#include "action.h"
#include "app_config.h"
#include "storage_device.h"
#include "generic/log.h"
#include "os/os_api.h"
#include "event/key_event.h"
#include "event/bt_event.h"
#include "event/device_event.h"
#include "event/net_event.h"
#include "wifi/wifi_connect.h"
#ifdef CONFIG_STORY_SD_SELFTEST
#include "asm/gpio.h"
#include "asm/clock.h"
#include "asm/WL82.h"
#include "asm/cpu.h"
#include "asm/p33.h"
#include "fs/fs.h"
#include "dev_manager.h"
#endif


/*中断列表 */
const struct irq_info irq_info_table[] = {
    //中断号   //优先级0-7   //注册的cpu(0或1)
#ifdef CONFIG_IPMASK_ENABLE
    //不可屏蔽中断方法：支持写flash，但中断函数和调用函数和const要全部放在内部ram
    { IRQ_SOFT5_IDX,      6,   0    }, //此中断强制注册到cpu0
    { IRQ_SOFT4_IDX,      6,   1    }, //此中断强制注册到cpu1
#if 0 //如下，SPI1使用不可屏蔽中断设置
    { IRQ_SPI1_IDX,      7,   1    },//中断强制注册到cpu0/1
#endif
#endif
#if CPU_CORE_NUM == 1
    { IRQ_SOFT5_IDX,      7,   0    }, //此中断强制注册到cpu0
    { IRQ_SOFT4_IDX,      7,   1    }, //此中断强制注册到cpu1
    { -2,     			-2,   -2   },//如果加入了该行, 那么只有该行之前的中断注册到对应核, 其他所有中断强制注册到CPU0
#endif

    { -1,     -1,   -1    },
};


/*创建使用 os_task_create_static 或者task_create 接口的 静态任务堆栈*/
#define SYS_TIMER_STK_SIZE 512
#define SYS_TIMER_Q_SIZE 128
static u8 sys_timer_tcb_stk_q[sizeof(StaticTask_t) + SYS_TIMER_STK_SIZE * 4 + sizeof(struct task_queue) + SYS_TIMER_Q_SIZE] ALIGNE(4);

#define SYSTIMER_STK_SIZE 256
static u8 systimer_tcb_stk_q[sizeof(StaticTask_t) + SYSTIMER_STK_SIZE * 4] ALIGNE(4);

#define SYS_EVENT_STK_SIZE 512
static u8 sys_event_tcb_stk_q[sizeof(StaticTask_t) + SYS_EVENT_STK_SIZE * 4] ALIGNE(4);

#define APP_CORE_STK_SIZE 2048
#define APP_CORE_Q_SIZE 1024
static u8 app_core_tcb_stk_q[sizeof(StaticTask_t) + APP_CORE_STK_SIZE * 4 + sizeof(struct task_queue) + APP_CORE_Q_SIZE] ALIGNE(4);

/*创建使用  thread_fork 接口的 静态任务堆栈*/
#define WIFI_TASKLET_STK_SIZE 1400
static u8 wifi_tasklet_tcb_stk_q[sizeof(struct thread_parm) + WIFI_TASKLET_STK_SIZE * 4] ALIGNE(4);

#define WIFI_CMDQ_STK_SIZE 300
static u8 wifi_cmdq_tcb_stk_q[sizeof(struct thread_parm) + WIFI_CMDQ_STK_SIZE * 4] ALIGNE(4);

#define WIFI_MLME_STK_SIZE 700
static u8 wifi_mlme_tcb_stk_q[sizeof(struct thread_parm) + WIFI_MLME_STK_SIZE * 4] ALIGNE(4);

#define WIFI_RX_STK_SIZE 256
static u8 wifi_rx_tcb_stk_q[sizeof(struct thread_parm) + WIFI_RX_STK_SIZE * 4] ALIGNE(4);


/*任务列表 */
const struct task_info task_info_table[] = {
    {"thread_fork_kill",    25,      256,   0     },
#ifndef CONFIG_STORY_BRINGUP
    {"led_ui_server",       30,      256,   64    },
#endif
    {"app_core",            15,     APP_CORE_STK_SIZE,	  APP_CORE_Q_SIZE,		 app_core_tcb_stk_q },
    {"sys_event",           29,     SYS_EVENT_STK_SIZE,	   0, 					 sys_event_tcb_stk_q },
    {"systimer",            14,     SYSTIMER_STK_SIZE, 	   0,					 systimer_tcb_stk_q },
    {"sys_timer",            9,     SYS_TIMER_STK_SIZE,	  SYS_TIMER_Q_SIZE,		 sys_timer_tcb_stk_q },
    {"audio_server",        16,      512,   64    },
    {"audio_mix",           28,      512,   0     },
    {"audio_encoder",       12,      384,   64    },
    {"speex_encoder",       13,      512,   0     },
    {"mp3_encoder",         13,      768,   0     },
    {"opus_encoder",        13,     1536,   0     },
    {"vir_dev_task",        14,      256,   0     },
    {"amr_encoder",         13,     1024,   0     },
    {"cvsd_encoder",        13,      512,   0     },
    {"vad_encoder",         14,      768,   0     },
    {"aec_encoder",         13,     1024,   0     },
    {"dns_encoder",         13,      512,   0     },
    {"msbc_encoder",        13,      256,   0     },
    {"sbc_encoder",         13,      512,   0     },
    {"adpcm_encoder",       13,      512,   0     },
    {"echo_deal",           11,     1024,   32    },
    {"uac_sync",            20,      512,   0     },
    {"uac_play0",           26,      512,   32    },
    {"uac_play1",           26,      512,   32    },
    {"uac_record0",         26,      512,   0     },
    {"uac_record1",         26,      512,   0     },
#if (RCSP_MODE)
    {"rcsp",            	4,       768,   128  },
#endif//RCSP_MODE
#if (TCFG_DEV_MANAGER_ENABLE)
    {"#C0dev_mg",           3,       512,   512  },
#endif
#if (TCFG_DEV_MANAGER_ENABLE)
    {"file_bs",              1,       768,   0  },
    {"ftran_back",           1,       512,   0  },
#endif
#if CPU_CORE_NUM > 1
    {"#C0usb_msd0",          1,      512,   128   },
#else
    {"usb_msd0",             1,      512,   128   },
#endif
    {"usb_msd1",             1,      512,   128   },
    {"uda_main",             2,     7000,   0     },

    {"update",              21,      512,   32    },
    {"dw_update",           21,      512,   32    },
    {"iperf_test",          15,     1024,   0     },

    {"tcpip_thread",        16,      800,    0    },
#ifdef CONFIG_WIFI_ENABLE
    {"tcpip_thread",        16,      800,   0     },
    {"tasklet",             10,     WIFI_TASKLET_STK_SIZE,   0,		 wifi_tasklet_tcb_stk_q	 },//通过调节任务优先级平衡WIFI收发占据总CPU的比重
    {"RtmpMlmeTask",        17,     WIFI_MLME_STK_SIZE,  	 0, 	 wifi_mlme_tcb_stk_q	 },
    {"RtmpCmdQTask",        17,     WIFI_CMDQ_STK_SIZE,   	 0,  	 wifi_cmdq_tcb_stk_q	 },
    {"wl_rx_irq_thread",     7,     WIFI_RX_STK_SIZE,    	 0,  	 wifi_rx_tcb_stk_q  	 },
#endif
#ifdef CONFIG_BT_ENABLE
#if CPU_CORE_NUM > 1
    {"#C0btencry",          14,      512,   128   },
#else
    {"btencry",             14,      512,   128   },
#endif
#if CPU_CORE_NUM > 1
    {"#C0btctrler",         19,      512,   384   },
    {"#C0btstack",          18,      1024,  384   },
#else
    {"btctrler",            19,      512,   384   },
    {"btstack",             18,      768,   384   },
#endif
#endif
    {"wl80_test",            1,     2048,   64    },

    {"video_server",        16,      768,   128   },
    {"vpkg_server",         16,      512,   128   },
    {"video0_rec0",         20,      256,   128   },
    {"video0_rec1",         20,      256,   128   },
    {"video2_rec0",         20,      512,   128   },
    {"video2_rec1",         20,      512,   128   },
    {"net_video_server",    16,      256,   64    },

    {"net_avi0",            18,      512,   0     },
    {"net_avi1",            18,      512,   0     },

    {"avi0",                11,      320,   64    },
    {"jpg_dec",             10,     1024,   32    },
    {"video_dec_server",    16,     1024,   256   },
    {"vunpkg_server",       16,     1024,   128   },

#ifdef CONFIG_UI_ENABLE
    {"ui",                  21,      768,   256   },
#endif
#if defined(CONFIG_UI_ENABLE) || defined(CONFIG_STORY_LCD_TEST)
    {"lcd_task_0",			8,	  1024,	  32   },
    {"lcd_task_1",			8,	  1024,	  32   },
    {"te_task",		    	9,	  1024,	  32   },
#endif

    {0, 0},
};

#if 0
char task_designated_cpu(const char *task_name)//返回0指定CPU0运行,返回1指定CPU1运行,返回-1 CPU01都可以运行
{
    if (!strcmp(task_name, "init")) {
        return -1;//操作系统第一个任务init任务必须安装在核0,运行完会自动删除
    }
    if (!strcmp(task_name, "thread_fork_kill")) {
        return -1;
    }

    //用户在此增加指定任务

    return -1;
}
#endif


/*
 * 默认的系统事件处理函数
 * 当所有活动的app的事件处理函数都返回false时此函数会被调用
 */
void app_default_event_handler(struct sys_event *event)
{
    switch (event->type) {
    case SYS_KEY_EVENT:
        break;
    case SYS_TOUCH_EVENT:
        break;
    case SYS_DEVICE_EVENT:
        break;
    case SYS_NET_EVENT:
        break;
    case SYS_BT_EVENT:
#if (RCSP_MODE)
        if (event->from == BT_EVENT_FROM_BLE_RCSP_UPDATE) {
            struct bt_event *e = (struct device_event *)event->payload;
            JL_rcsp_update_msg_deal(NULL, e->event, e->args);
        }
#endif
        break;
    default:
        ASSERT(0, "unknow event type: %s\n", __func__);
        break;
    }
}


#ifdef CONFIG_STORY_LCD_TEST
extern void story_lcd_bb_test(void);
extern void user_lcd_init(void);
extern void lcd_test_show_color(u32 color);
extern void lcd_bl_pinstate(u8 state);

#define LCD_TEST_USE_BITBANG 0  /* 1: GPIO bit-bang（已验证能亮）；0: 硬件 SPI2 */

/* 阶段3 LCD 点亮：NT1137G0020-V2 240x296 JD9853 */
static void story_lcd_test_task(void *p)
{
    os_time_dly(100);

#if LCD_TEST_USE_BITBANG
    story_lcd_bb_test();    /* 不返回：bit-bang 初始化 + 纯色循环 */
#else
    user_lcd_init();
    lcd_bl_pinstate(1);
    printf("STORY_LCD_TEST: SPI framework init done, first RED 2s\r\n");

    /* 先整屏红停 2s，确认满屏纯色 */
    lcd_test_show_color(0xF800);
    os_time_dly(200);

    while (1) {
        lcd_test_show_color(0x07E0); os_time_dly(100);
        lcd_test_show_color(0x001F); os_time_dly(100);
        lcd_test_show_color(0xFFFF); os_time_dly(100);
        lcd_test_show_color(0xF800); os_time_dly(100);
    }
#endif
}
#endif

#ifdef CONFIG_STORY_BRINGUP
extern u32 power_key_adc_value(void);

static void story_bringup_hb(void *p)
{
    while (1) {
        /* 临时关闭 ADC 心跳打印，方便看 LVGL 刷新率日志；调试电源键时恢复 */
        /* printf("STORY_BRINGUP_HB KEY_ADC=%d\r\n", power_key_adc_value()); */
        (void)power_key_adc_value();
        os_time_dly(100);
    }
}

#ifdef CONFIG_STORY_SD_SELFTEST
/* 临时 SD 自检：开机 3s 后按旧豆包页升级按钮的路径初始化并挂载 sd0，
   只打印驱动/挂载日志，不执行升级。调完删掉或关掉宏 */
static volatile int sd_pin_mon_run;

static void story_sd_dump_pins(const char *tag)
{
    u32 out = JL_PORTA->OUT, in = JL_PORTA->IN, dir = JL_PORTA->DIR;
    u32 pu = JL_PORTA->PU, pd = JL_PORTA->PD, die = JL_PORTA->DIE;

    printf("SD_GPIO[%s]: PA4 O%d I%d D%d PU%d PD%d DIE%d | "
           "CMD7 O%d I%d D%d PU%d DIE%d | CLK8 O%d I%d D%d PU%d DIE%d | "
           "DAT9 O%d I%d D%d PU%d DIE%d\r\n", tag,
           (out >> 4) & 1, (in >> 4) & 1, (dir >> 4) & 1, (pu >> 4) & 1, (pd >> 4) & 1, (die >> 4) & 1,
           (out >> 7) & 1, (in >> 7) & 1, (dir >> 7) & 1, (pu >> 7) & 1, (die >> 7) & 1,
           (out >> 8) & 1, (in >> 8) & 1, (dir >> 8) & 1, (pu >> 8) & 1, (die >> 8) & 1,
           (out >> 9) & 1, (in >> 9) & 1, (dir >> 9) & 1, (pu >> 9) & 1, (die >> 9) & 1);
    printf("SD_REG[%s]: IOMAP_CON0=%08x SD0_CON0=%08x CON1=%08x CON2=%08x | PB8 O%d D%d PU%d | SDPG_CON=0x%02x\r\n", tag,
           JL_IOMAP->CON0, JL_SD0->CON0, JL_SD0->CON1, JL_SD0->CON2,
           (JL_PORTB->OUT >> 8) & 1, (JL_PORTB->DIR >> 8) & 1, (JL_PORTB->PU >> 8) & 1,
           p33_rx_1byte(P3_SDPG_CON));
}

/* 采样 PA7/PA8/PA9 电平变化次数：验证 SD 控制器有没有真的输出 CLK/CMD 波形。
   只读 IN 寄存器，不改变引脚配置。 */
static void sd_pin_monitor_task(void *p)
{
    u32 last = timer_get_ms();
    u32 sum7 = 0, sum8 = 0, sum9 = 0, c0_chg = 0;
    u32 c0_or = 0, c0_and = 0xffffffff;
    int cpu = current_cpu_id();
    volatile u8 *cb = (volatile u8 *)0x01c1933cUL;
    u8 prev_op = 0;
    u8 snap_cmd8[4] = {0}, snap_cmd41[4] = {0}, snap_cmd55[4] = {0};
    u32 cnt_cmd8 = 0, cnt_cmd41 = 0, cnt_cmd55 = 0;

    printf("SD_MON: task start cpu=%d\r\n", cpu);
    while (1) {
        u32 in, p7, p8, p9, c7 = 0, c8 = 0, c9 = 0;
        u32 now, el, pc0 = JL_SD0->CON0;

        if (!sd_pin_mon_run) {
            os_time_dly(20);
            last = timer_get_ms();
            sum7 = sum8 = sum9 = 0;
            c0_chg = 0;
            c0_or = 0;
            c0_and = 0xffffffff;
            continue;
        }

        in = JL_PORTA->IN;
        p7 = (in >> 7) & 1;
        p8 = (in >> 8) & 1;
        p9 = (in >> 9) & 1;
        for (u32 i = 0; i < 60000; i++) {
            u32 cur = JL_PORTA->IN;
            u32 c0 = JL_SD0->CON0;
            u32 b7 = (cur >> 7) & 1;
            u32 b8 = (cur >> 8) & 1;
            u32 b9 = (cur >> 9) & 1;
            u8 op = cb[0];
            if (b7 != p7) { c7++; p7 = b7; }
            if (b8 != p8) { c8++; p8 = b8; }
            if (b9 != p9) { c9++; p9 = b9; }
            c0_or |= c0;
            c0_and &= c0;
            if (c0 != pc0) { c0_chg++; pc0 = c0; }
            if (op != prev_op) {
                /* 新命令刚写入 opcode 时，响应区还是上一条命令的响应 */
                if (prev_op == 0x48) {
                    snap_cmd8[0] = cb[7]; snap_cmd8[1] = cb[8];
                    snap_cmd8[2] = cb[9]; snap_cmd8[3] = cb[10];
                    cnt_cmd8++;
                } else if (prev_op == 0x69) {
                    snap_cmd41[0] = cb[7]; snap_cmd41[1] = cb[8];
                    snap_cmd41[2] = cb[9]; snap_cmd41[3] = cb[10];
                    cnt_cmd41++;
                } else if (prev_op == 0x77) {
                    snap_cmd55[0] = cb[7]; snap_cmd55[1] = cb[8];
                    snap_cmd55[2] = cb[9]; snap_cmd55[3] = cb[10];
                    cnt_cmd55++;
                }
                prev_op = op;
            }
        }
        sum7 += c7; sum8 += c8; sum9 += c9;
        now = timer_get_ms();
        if ((u32)(now - last) >= 500) {
            u32 cptr = JL_SD0->CPTR;
            el = now - last;
            printf("SD_MON t=%u el=%ums cpu=%d: CMD7 lv=%u e=%u | CLK8 lv=%u e=%u | DAT9 lv=%u e=%u | "
                   "CON0=%08x chg=%u or=%08x and=%08x CON1=%08x cptr=%08x\r\n",
                   now, el, cpu, p7, sum7, p8, sum8, p9, sum9,
                   JL_SD0->CON0, c0_chg, c0_or, c0_and, JL_SD0->CON1, cptr);
            {
                /* 诊断：sd0_cmd_buf 固定地址（见 sdk.map），打印命令/响应缓冲区 */
                printf("SD_BUF live: %02x %02x %02x %02x %02x  %02x %02x %02x %02x %02x %02x %02x %02x\r\n",
                       cb[0], cb[1], cb[2], cb[3], cb[4],
                       cb[5], cb[6], cb[7], cb[8], cb[9], cb[10], cb[11], cb[12]);
                printf("SD_RESP: cmd8 n=%u [%02x %02x %02x %02x] | cmd41 n=%u [%02x %02x %02x %02x] | cmd55 n=%u [%02x %02x %02x %02x]\r\n",
                       cnt_cmd8, snap_cmd8[0], snap_cmd8[1], snap_cmd8[2], snap_cmd8[3],
                       cnt_cmd41, snap_cmd41[0], snap_cmd41[1], snap_cmd41[2], snap_cmd41[3],
                       cnt_cmd55, snap_cmd55[0], snap_cmd55[1], snap_cmd55[2], snap_cmd55[3]);
                cnt_cmd8 = cnt_cmd41 = cnt_cmd55 = 0;
            }
            if (cptr >= 0x1c00000 && cptr < 0x1c40000) {
                u8 *b = (u8 *)cptr;
                printf("SD_BUF: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\r\n",
                       b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
                       b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
            }
            sum7 = sum8 = sum9 = 0;
            c0_chg = 0; c0_or = 0; c0_and = 0xffffffff;
            last = now;
        }
        if (cpu != 1) {
            os_time_dly(1);
        }
    }
}

static void story_sd_selftest_task(void *p)
{
    struct __dev *dev = NULL;
    FILE *fp;
    u32 t0;

    sd_pin_mon_run = 1;
    os_task_create(sd_pin_monitor_task, NULL, 4, 1024, 0, "#C1sd_pin_mon");

    story_sd_dump_pins("boot");
    os_time_dly(300);   /* 3s：等系统/UI 稳定 */

    story_sd_dump_pins("selftest_start");
    printf("SD_SELFTEST: start pa4_out=%d pa4_in=%d sys=%d hsb=%d lsb=%d sd=%d\r\n",
           (JL_PORTA->OUT >> 4) & 1, (JL_PORTA->IN >> 4) & 1,
           clk_get("sys"), clk_get("hsb"), clk_get("timer"), clk_get("sd"));

    t0 = timer_get_ms();
    dev_manager_init();
    sd_pin_mon_run = 0;
    story_sd_dump_pins("done");
    printf("SD_SELFTEST: dev_manager_init done, cost %ums\r\n",
           (u32)(timer_get_ms() - t0));

    dev = dev_manager_find_spec("sd0", 0);
    printf("SD_SELFTEST: sd0 dev=0x%08x ready=%d\r\n",
           (u32)dev, sdcard_storage_device_ready("sd0"));
    if (dev) {
        const char *root = dev_manager_get_root_path(dev);
        printf("SD_SELFTEST: root=%s\r\n", root ? root : "(null)");

        fp = fopen("storage/sd0/C/update.ufw", "r");
        printf("SD_SELFTEST: fopen update.ufw=%s\r\n", fp ? "OK" : "FAIL");
        if (fp) {
            u8 hdr[8] = {0};
            int n = fread(hdr, 1, sizeof(hdr), fp);
            printf("SD_SELFTEST: fread=%d hdr=%02x %02x %02x %02x\r\n",
                   n, hdr[0], hdr[1], hdr[2], hdr[3]);
            fclose(fp);
        }
    }
    printf("SD_SELFTEST: done\r\n");

    while (1) {
        os_time_dly(1000);
    }
}
#endif
#endif

#ifdef CONFIG_STORY_AUDIO_TEST
#include "server/audio_server.h"
#include "server/server_core.h"

#define MIC_TEST_SR             16000
#define MIC_TEST_ADC_CH_BIT     0       /* MIC0 -> ADC 逻辑通道 0（PA2/PA1 差分） */
#define MIC_TEST_SEC            3
#define MIC_TEST_MONITOR_SEC    8
#define MIC_TEST_ADC_GAIN       70      /* ADC 增益，原 100 容易削顶 */
#define MIC_TEST_DEC_VOLUME     70      /* 回放模拟音量，原 100 */
#define MIC_TEST_DRAIN_TICKS    50      /* 500ms，等解码器/DAC 排空 */
#define MIC_TEST_BUF_SIZE       (MIC_TEST_SR * 2 * MIC_TEST_SEC * 2)   /* 留 2x 余量 */

/* 0=只监听  1=只录放  2=交替（默认，烧录一次同时验证两种效果） */
#define MIC_TEST_MODE_MONITOR       0
#define MIC_TEST_MODE_RECORD_PLAY   1
#define MIC_TEST_MODE_ALTERNATE     2
#ifndef MIC_TEST_MODE
#define MIC_TEST_MODE               MIC_TEST_MODE_ALTERNATE
#endif

static u8 *mic_test_buf;
static volatile u32 mic_test_len;
static volatile u32 mic_test_play_pos;     /* 解码任务写，测试任务读 */
static volatile u32 mic_test_peak;
static volatile u32 mic_test_frames;

static int mic_test_fwrite(void *file, void *data, u32 len)
{
    s16 *pcm = (s16 *)data;
    u32 peak = 0;

    (void)file;

    for (u32 i = 0; i < len / 2; i++) {
        s32 v = pcm[i];     /* s32：避免 -32768 取负溢出 */
        if (v < 0) {
            v = -v;
        }
        if (v > peak) {
            peak = v;
        }
    }
    if (peak > mic_test_peak) {
        mic_test_peak = peak;
    }

    if (mic_test_buf && mic_test_len + len <= MIC_TEST_BUF_SIZE) {
        memcpy(mic_test_buf + mic_test_len, data, len);
        mic_test_len += len;
    }
    mic_test_frames++;
    return len;
}

static int mic_test_fread(void *file, void *data, u32 len)
{
    u32 remain = mic_test_len - mic_test_play_pos;

    (void)file;

    if (remain == 0) {
        return 0;   /* EOF */
    }
    if (len > remain) {
        len = remain;
    }
    memcpy(data, mic_test_buf + mic_test_play_pos, len);
    mic_test_play_pos += len;
    return len;
}

static const struct audio_vfs_ops mic_test_vfs_ops = {
    .fwrite = mic_test_fwrite,
    .fread  = mic_test_fread,
};

/* direct2dac 硬件直通：MIC0 -> DAC，低延迟监听（不经过软件 DNS/编码） */
static int mic_test_monitor_run(void)
{
    union audio_req req;
    void *enc = server_open("audio_server", "enc");

    if (!enc) {
        printf("STORY_MIC_TEST: monitor open enc fail\r\n");
        return -1;
    }

    memset(&req, 0, sizeof(req));
    req.enc.cmd = AUDIO_ENC_OPEN;
    req.enc.channel = 1;
    req.enc.channel_bit_map = BIT(MIC_TEST_ADC_CH_BIT);
    req.enc.volume = MIC_TEST_ADC_GAIN;
    req.enc.sample_rate = MIC_TEST_SR;
    req.enc.format = "pcm";
    req.enc.sample_source = "mic";
    req.enc.direct2dac = 1;     /* 硬件 ADC->DAC，低延迟 */
    req.enc.high_gain = 1;

    if (server_request(enc, AUDIO_REQ_ENC, &req)) {
        printf("STORY_MIC_TEST: monitor enc open fail\r\n");
        server_close(enc);
        return -1;
    }

    printf("STORY_MIC_TEST: monitor ON %ds (direct2dac)\r\n", MIC_TEST_MONITOR_SEC);
    for (int i = 0; i < MIC_TEST_MONITOR_SEC * 10; i++) {
        os_time_dly(10);        /* 80 x 100ms */
    }

    req.enc.cmd = AUDIO_ENC_CLOSE;
    server_request(enc, AUDIO_REQ_ENC, &req);
    server_close(enc);
    printf("STORY_MIC_TEST: monitor OFF\r\n");
    return 0;
}

/* MIC0 录 3s，再完整回放 */
static int mic_test_record_play(void)
{
    union audio_req req;

    if (!mic_test_buf) {
        mic_test_buf = malloc(MIC_TEST_BUF_SIZE);
        if (!mic_test_buf) {
            printf("STORY_MIC_TEST: no mem\r\n");
            return -1;
        }
    }

    void *enc = server_open("audio_server", "enc");
    if (!enc) {
        printf("STORY_MIC_TEST: open enc fail\r\n");
        return -1;
    }

    mic_test_peak = 0;
    mic_test_frames = 0;
    mic_test_len = 0;

    memset(&req, 0, sizeof(req));
    req.enc.cmd = AUDIO_ENC_OPEN;
    req.enc.channel = 1;
    req.enc.channel_bit_map = BIT(MIC_TEST_ADC_CH_BIT);
    req.enc.volume = MIC_TEST_ADC_GAIN;
    req.enc.dns_enable = 1;                 /* 软件降噪 */
    req.enc.sample_rate = MIC_TEST_SR;
    req.enc.frame_size = MIC_TEST_SR / 100 * 4;
    req.enc.output_buf_len = req.enc.frame_size * 3;
    req.enc.format = "pcm";
    req.enc.sample_source = "mic";
    req.enc.vfs_ops = &mic_test_vfs_ops;
    req.enc.file = (FILE *)mic_test_buf;

    if (server_request(enc, AUDIO_REQ_ENC, &req)) {
        printf("STORY_MIC_TEST: enc open fail\r\n");
        server_close(enc);
        return -1;
    }

    printf("STORY_MIC_TEST: MIC0 recording %ds (gain=%d, dns=on)...\r\n",
           MIC_TEST_SEC, MIC_TEST_ADC_GAIN);
    for (int i = 0; i < MIC_TEST_SEC * 2; i++) {
        os_time_dly(50);    /* 500ms */
        printf("STORY_MIC_TEST: peak=%d frames=%d\r\n", mic_test_peak, mic_test_frames);
        mic_test_peak = 0;
    }

    req.enc.cmd = AUDIO_ENC_CLOSE;
    server_request(enc, AUDIO_REQ_ENC, &req);
    server_close(enc);

    printf("STORY_MIC_TEST: recorded %d bytes, play back\r\n", mic_test_len);

    if (mic_test_len) {
        void *dec = server_open("audio_server", "dec");
        if (!dec) {
            printf("STORY_MIC_TEST: open dec fail\r\n");
        } else {
            memset(&req, 0, sizeof(req));
            req.dec.cmd = AUDIO_DEC_OPEN;
            req.dec.volume = MIC_TEST_DEC_VOLUME;
            req.dec.output_buf_len = 4 * 1024;
            req.dec.channel = 1;
            req.dec.sample_rate = MIC_TEST_SR;
            req.dec.dec_type = "pcm";
            req.dec.sample_source = "dac";
            req.dec.vfs_ops = &mic_test_vfs_ops;
            req.dec.file = (FILE *)mic_test_buf;

            if (server_request(dec, AUDIO_REQ_DEC, &req)) {
                printf("STORY_MIC_TEST: dec open fail\r\n");
            } else {
                u32 play_ms = mic_test_len * 1000 / (MIC_TEST_SR * 2);
                u32 t0 = timer_get_ms();

                mic_test_play_pos = 0;
                req.dec.cmd = AUDIO_DEC_START;
                if (server_request(dec, AUDIO_REQ_DEC, &req) == 0) {
                    while (mic_test_play_pos < mic_test_len &&
                           (timer_get_ms() - t0) < (play_ms + 2000)) {
                        os_time_dly(2);
                    }
                    os_time_dly(MIC_TEST_DRAIN_TICKS);
                }
                req.dec.cmd = AUDIO_DEC_STOP;
                server_request(dec, AUDIO_REQ_DEC, &req);
            }
            server_close(dec);
        }
    }
    printf("STORY_MIC_TEST: play done pos=%d/%d\r\n", mic_test_play_pos, mic_test_len);
    return 0;
}

static void story_mic_test_task(void *p)
{
    os_time_dly(300);   /* 等系统/音频服务稳定 */

#if MIC_TEST_MODE == MIC_TEST_MODE_MONITOR
    while (1) {
        if (mic_test_monitor_run()) {
            os_time_dly(300);
        }
        os_time_dly(100);
    }
#elif MIC_TEST_MODE == MIC_TEST_MODE_RECORD_PLAY
    while (1) {
        if (mic_test_record_play()) {
            os_time_dly(300);
        }
        os_time_dly(100);
    }
#else
    while (1) {
        if (mic_test_monitor_run()) {
            os_time_dly(300);
        }
        os_time_dly(10);            /* 100ms，避免监听与录放争 DAC */
        if (mic_test_record_play()) {
            os_time_dly(300);
        }
        os_time_dly(100);           /* 停 1s */
    }
#endif
}
#endif

/*
 * 应用程序主函数
 */
void app_main()
{
#ifdef CONFIG_STORY_BRINGUP
    puts("------------- wifi_story_machine app main (STAGE1 BRINGUP) -------------\n");
    {
        /* 系统初始化完成（VM 可用）：判定本次是 OTA 热复位还是冷启动，
           决定是否保持 PB7 电源自锁。必须在 UI 开背光之前完成 */
        extern void power_key_boot_decide(void);
        power_key_boot_decide();
    }
    /* SD 不在开机时挂载：卡异常会拖住启动/电源键，改为豆包页“升级”按需初始化 */
    os_task_create(story_bringup_hb, NULL, 10, 1024, 0, "story_bringup_hb");
#ifdef CONFIG_STORY_SD_SELFTEST
    os_task_create(story_sd_selftest_task, NULL, 4, 1024, 0, "sd_selftest");
#endif
#ifdef CONFIG_STORY_AUDIO_TEST
    os_task_create(story_mic_test_task, NULL, 11, 2048, 0, "story_mic_test");
#endif
#if defined(CONFIG_STORY_LCD_TEST) && !defined(CONFIG_STORY_UI)
    os_task_create(story_lcd_test_task, NULL, 12, 2048, 0, "story_lcd_test");
#endif
#ifdef CONFIG_STORY_UI
    extern int ui_demo_task_init(void);
    ui_demo_task_init();    /* DUI UI：lcd_ui_init + UIPACKRES + music_ui */
#endif
#ifdef CONFIG_BT_ENABLE
    {
        /* app_music 必须是当前 app，btstack 的 HCI/连接事件才会派发到
           bt_music.c（SSP 配对确认、A2DP 开解码、AVRCP 都在那里处理）。
           不 start_app 的话配对被手机挂起，超时后链路断开 */
        struct intent it;
        init_intent(&it);
        it.name = "app_music";
        it.action = ACTION_MUSIC_PLAY_MAIN;
        start_app(&it);
    }
#endif
    return;
#else
    struct intent it;

    puts("------------- wifi_story_machine app main-------------\n");

    init_intent(&it);
    it.name = "app_music";
    it.action = ACTION_MUSIC_PLAY_MAIN;
    start_app(&it);

#if defined CONFIG_BT_ENABLE && !defined CONFIG_WIFI_ENABLE
    extern void bt_ble_module_init(void);
    bt_ble_module_init();
#endif
#endif
}

