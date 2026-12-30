#include "app_config.h"

#ifdef CONFIG_BOARD_7911B
#include "app_power_manage.h"
#include "generic/log.h"
#include "asm/system_reset_reason.h"
#include "syscfg/syscfg_id.h"
#include "system/includes.h"
#include "device/includes.h"
#include "device/iic.h"
#include "server/audio_dev.h"
#include "asm/includes.h"
#include "asm/p33.h"
#if defined(CONFIG_STORY_LCD_TEST)
#include "ui_api.h"
#include "lcd_drive.h"
#endif
#if TCFG_USB_SLAVE_ENABLE || TCFG_USB_HOST_ENABLE
#include "otg.h"
#include "usb_host.h"
#include "usb_storage.h"
#include "usb_host_cdc.h"
#endif

// *INDENT-OFF*

UART0_PLATFORM_DATA_BEGIN(uart0_data)
    .baudrate = 115200,
    .port = PORTB_1_2,
    .tx_pin = IO_PORTB_01,
    .rx_pin = IO_PORTB_02,
    .max_continue_recv_cnt = 1024,
    .idle_sys_clk_cnt = 500000,
    .clk_src = PLL_48M,
    .flags = UART_DEBUG,
UART0_PLATFORM_DATA_END();

UART1_PLATFORM_DATA_BEGIN(uart1_data)
    .baudrate = 115200,
    .port = PORTUSB_A,
    .tx_pin = IO_PORT_USB_DPA,
    .rx_pin = IO_PORT_USB_DMA,
    .max_continue_recv_cnt = 1024,
    .idle_sys_clk_cnt = 500000,
    .clk_src = PLL_48M,
    .flags = UART_DEBUG,
UART1_PLATFORM_DATA_END();

UART2_PLATFORM_DATA_BEGIN(uart2_data)
    .baudrate = 1000000,
    .port = PORT_REMAP,
#if CONFIG_AUDIO_ENC_SAMPLE_SOURCE == AUDIO_ENC_SAMPLE_SOURCE_PLNK0
    .output_channel = OUTPUT_CHANNEL1,
#else
    .output_channel = OUTPUT_CHANNEL0,
#endif
    .tx_pin = TCFG_DEBUG_PORT,
    .rx_pin = -1,
    .max_continue_recv_cnt = 1024,
    .idle_sys_clk_cnt = 500000,
    .clk_src = PLL_48M,
    .flags = UART_DEBUG,
UART2_PLATFORM_DATA_END();


/****************SD模块**********************************************************
 * 暂只支持1个SD外设，如需要多个SD外设，自行去掉下面SD0/1_ENABLE控制，另外定义即可
********************************************************************************/
#if TCFG_SD0_ENABLE
//sd0
#define SD_PLATFORM_DATA_BEGIN() SD0_PLATFORM_DATA_BEGIN(sd0_data)
#define SD_PLATFORM_DATA_END() SD0_PLATFORM_DATA_END()
#define SD_CLK_DETECT_FUNC		sdmmc_0_clk_detect
#elif TCFG_SD1_ENABLE
//sd1
#define SD_PLATFORM_DATA_BEGIN() SD1_PLATFORM_DATA_BEGIN(sd1_data)
#define SD_PLATFORM_DATA_END() SD1_PLATFORM_DATA_END()
#define SD_CLK_DETECT_FUNC		sdmmc_1_clk_detect
#endif

#if TCFG_SD0_ENABLE || TCFG_SD1_ENABLE

SD_PLATFORM_DATA_BEGIN()
    .port 					= TCFG_SD_PORTS,
    .priority 				= 3,
    .data_width 			= TCFG_SD_DAT_WIDTH,
	.speed 					= TCFG_SD_CLK,
    .detect_mode 			= TCFG_SD_DET_MODE,
#if (TCFG_SD_DET_MODE == SD_CLK_DECT)
    .detect_func 			= SD_CLK_DETECT_FUNC,
#elif (TCFG_SD_DET_MODE == SD_IO_DECT)
    .detect_func 			= sdmmc_0_io_detect,
    .detect_io              = TCFG_SD_DET_IO,
    .detect_io_level        = TCFG_SD_DET_IO_LEVEL,
#else
    .detect_func 			= NULL,
#endif
#if TCFG_SD_POWER_ENABLE
    .power                  = sd_set_power,
#endif
SD_PLATFORM_DATA_END()

#endif
/****************SD模块*********************/


HW_IIC0_PLATFORM_DATA_BEGIN(hw_iic1_data)
    .clk_pin = IO_PORTC_01,
    .dat_pin = IO_PORTC_02,
    .baudrate = 0x01,
HW_IIC0_PLATFORM_DATA_END()

SW_IIC_PLATFORM_DATA_BEGIN(sw_iic0_data)
    .clk_pin = IO_PORTC_01,
    .dat_pin = IO_PORTC_02,
    .sw_iic_delay = 50,
SW_IIC_PLATFORM_DATA_END()


#if TCFG_IRKEY_ENABLE
const struct irkey_platform_data irkey_data = {
    .enable = 1,
    .port = IO_PORTC_07,
};
#endif

#if TCFG_RDEC_KEY_ENABLE
const struct rdec_device rdeckey_list[] = {
    {
        .index = RDEC0 ,
        .sin_port0 = IO_PORTC_09,
        .sin_port1 = IO_PORTC_10,
        .key_value0 = KEY_VOLUME_DEC | BIT(7),
        .key_value1 = KEY_VOLUME_INC | BIT(7),
    },
};
const struct rdec_platform_data rdec_key_data = {
    .enable = 1,
    .num = ARRAY_SIZE(rdeckey_list),            //RDEC按键的个数
    .rdec = rdeckey_list,                       //RDEC按键参数表
};
#endif

#if TCFG_IOKEY_ENABLE
static const struct iokey_port iokey_list[] = {
    {
        .connect_way = ONE_PORT_TO_LOW,         //IO按键的连接方式
        .key_type.one_io.port = IO_PORTA_07,    //IO按键对应的引脚
        .key_value = KEY_UP,                    //按键值
    },
    {
        .connect_way = ONE_PORT_TO_LOW,
        .key_type.one_io.port = IO_PORTA_08,
        .key_value = KEY_DOWN,                  //按键值
    },
    /* PB01 已改为 UART0 TX，不再作为 KEY_MODE 按键 */
};
const struct iokey_platform_data iokey_data = {
    .enable = 1,                              //是否使能IO按键
    .num = ARRAY_SIZE(iokey_list),            //IO按键的个数
    .port = iokey_list,                       //IO按键参数表
};
#endif

#if TCFG_TOUCH_KEY_ENABLE
static const struct touch_key_port plcnt_port[] = {
    {
        .port = IO_PORTC_09,
        .key_value = KEY_VOLUME_DEC,
    },
    {
        .port = IO_PORTC_10,
        .key_value = KEY_VOLUME_INC,
    },
};
const struct touch_key_platform_data touch_key_data = {
    .num            = ARRAY_SIZE(plcnt_port),
    .clock          = TOUCH_KEY_PLL_240M_CLK,
    .change_gain 	= 4,		//变化放大倍数, 一般固定
    .press_cfg		= -100,		//触摸按下灵敏度, 类型:s16, 数值越大, 灵敏度越高
    .release_cfg0 	= -50,		//触摸释放灵敏度0, 类型:s16, 数值越大, 灵敏度越高
    .release_cfg1 	= -80,		//触摸释放灵敏度1, 类型:s16, 数值越大, 灵敏度越高
    .port_list      = plcnt_port,
};
#endif

#if TCFG_CTMU_TOUCH_KEY_ENABLE
static const struct touch_key_port ctmu_port[] = {
    {
        .port = IO_PORTC_09,
        .key_value = KEY_VOLUME_DEC,
    },
    {
        .port = IO_PORTC_10,
        .key_value = KEY_VOLUME_INC,
    },
};
const struct touch_key_platform_data ctmkey_data = {
    .num            = ARRAY_SIZE(ctmu_port),
    .press_cfg		= -10,
    .release_cfg0 	= -50,
    .release_cfg1 	= -80,
    .port_list      = ctmu_port,
};
#endif

#if TCFG_ADKEY_ENABLE
/*-------------ADKEY GROUP 1----------------*/

#define ADKEY_UPLOAD_R  22

#define ADC_VDDIO (0x3FF)
#define ADC_09   (0x3FF * 220 / (220 + ADKEY_UPLOAD_R))
#define ADC_08   (0x3FF * 100 / (100 + ADKEY_UPLOAD_R))
#define ADC_07   (0x3FF * 51  / (51  + ADKEY_UPLOAD_R))
#define ADC_06   (0x3FF * 33  / (33  + ADKEY_UPLOAD_R))
#define ADC_05   (0x3FF * 22  / (22  + ADKEY_UPLOAD_R))
#define ADC_04   (0x3FF * 15  / (15  + ADKEY_UPLOAD_R))
#define ADC_03   (0x3FF * 10  / (10  + ADKEY_UPLOAD_R))
#define ADC_02   (0x3FF * 51  / (51  + ADKEY_UPLOAD_R * 10))
#define ADC_01   (0x3FF * 22  / (22  + ADKEY_UPLOAD_R * 10))
#define ADC_00   (0)

#define ADKEY_V_9      	((ADC_09 + ADC_VDDIO)/2)
#define ADKEY_V_8 		((ADC_08 + ADC_09)/2)
#define ADKEY_V_7 		((ADC_07 + ADC_08)/2)
#define ADKEY_V_6 		((ADC_06 + ADC_07)/2)
#define ADKEY_V_5 		((ADC_05 + ADC_06)/2)
#define ADKEY_V_4 		((ADC_04 + ADC_05)/2)
#define ADKEY_V_3 		((ADC_03 + ADC_04)/2)
#define ADKEY_V_2 		((ADC_02 + ADC_03)/2)
#define ADKEY_V_1 		((ADC_01 + ADC_02)/2)
#define ADKEY_V_0 		((ADC_00 + ADC_01)/2)

const struct adkey_platform_data adkey_data = {
    .enable     = 1,
    .adkey_pin  = IO_PORTB_01,
    .extern_up_en = 1,
    .ad_channel = 3,
    .ad_value = {
        ADKEY_V_0,
        ADKEY_V_1,
        ADKEY_V_2,
        ADKEY_V_3,
        ADKEY_V_4,
        ADKEY_V_5,
        ADKEY_V_6,
        ADKEY_V_7,
        ADKEY_V_8,
        ADKEY_V_9,
    },
    .key_value = {
        KEY_POWER, /*0*/
        KEY_PHOTO, /*1*/
        KEY_ENC,   /*2*/
        KEY_F1,    /*3*/
        KEY_MODE,  /*4*/
        KEY_CANCLE,/*5*/
        KEY_OK,    /*6*/
        KEY_DOWN,  /*7*/
        KEY_UP,    /*8*/
        NO_KEY,
    },
};
#endif


/*
 * spi0接falsh
 */
SPI0_PLATFORM_DATA_BEGIN(spi0_data)
    .clk    = 40000000,
    .mode   = SPI_DUAL_MODE,
    .port   = 'A',
    .attr	= SPI_SCLK_L_UPL_SMPH | SPI_UPDATE_SAMPLE_SAME,
SPI0_PLATFORM_DATA_END()

SPI1_PLATFORM_DATA_BEGIN(spi1_data)
    .clk    = 20000000,
    .mode   = SPI_STD_MODE,
    .port   = 'B',
    .attr	= SPI_SCLK_L_UPH_SMPH | SPI_BIDIR_MODE,
SPI1_PLATFORM_DATA_END()

#ifdef CONFIG_STORY_LCD_TEST
/* NT1137G0020-V2 屏：4L1P SPI，SPI2 A 组（PAN_CK=PH0 / PAN_MOSI=PH1）。
   PH2 是 LCD 的 RS（命令/数据选择），不能配成 SPI2_DI，否则 RS 失效。
   这里自定义 io 表把 di_pin 设为 -1。 */
static const struct spi_io lcd_spi2_io[] = {
    {
        .cs_pin   = -1,
        .di_pin   = -1,
        .do_pin   = IO_PORTH_01,
        .clk_pin  = IO_PORTH_00,
        .d2_pin   = -1,
        .d3_pin   = -1,
    },
};

static void lcd_spi2_iomc_init(const struct spi_platform_data *pd)
{
    JL_IOMAP->CON1 &= ~(BIT(16) | BIT(17));    /* SPI2 组 A */
}

static const struct spi_platform_data spi2_data = {
    .port = 'A',
    .mode = SPI_1WIRE_MODE,
    .irq  = IRQ_SPI2_IDX,
    .attr = SPI_SCLK_L_UPL_SMPH | SPI_UNIDIR_MODE,
    /* 原 10MHz：全屏 240x296x2=142KB 要 114ms，LVGL 只有 ~8fps。
       sw_rotate 去掉后 LVGL 允许 full_refresh+TE：80MHz 整帧约 14.2ms，
       能放进 60Hz 面板一帧（16.7ms）；若花屏/初始化失败降到 60MHz */
    .clk  = 80000000,
    .io   = lcd_spi2_io,
    .reg  = (volatile struct spi_regs *)&JL_SPI2->CON,
    .init = lcd_spi2_iomc_init,
};
#else
SPI2_PLATFORM_DATA_BEGIN(spi2_data)
    .clk    = 20000000,
    .mode   = SPI_STD_MODE,
    .port   = 'B',
    .attr	= SPI_SCLK_L_UPH_SMPH | SPI_BIDIR_MODE,
SPI2_PLATFORM_DATA_END()
#endif

#ifdef CONFIG_AUDIO_ENABLE
static const struct dac_platform_data dac_data = {
    /* 功放 SD：PB5，低=输出、高=切断；由 DAC 驱动自动控制 */
    .pa_auto_mute = 1,
    .pa_mute_port = TCFG_DAC_MUTE_PORT,
    .pa_mute_value = TCFG_DAC_MUTE_VALUE,
    .sw_differ = 0,
    .differ_output = 0,
    /* WB-AC79-01 功放 NS4150B 单端输入；单端模式需要 2 个数字通道，
       同时打开 DACL/DACR，排除"只开 1 个数字通道导致 L 无输出" */
    .hw_channel = 0x03,
    .ch_num = 2,
    .vcm_init_delay_ms = 1000,
    .mute_delay_ms = 30,    /* 原 200ms：每轮问答重开播放器会吃掉开头 ~200ms 语音 */
#ifdef CONFIG_DEC_ANALOG_VOLUME_ENABLE
    .fade_enable = 1,
    .fade_delay_ms = 10,
#endif
#ifdef CONFIG_AEC_USE_PLAY_MUSIC_ENABLE
    .sr_points = 960,       /* 播歌 AEC 软件回采：一次中断取 960 点(48k 下 20ms) */
#endif
};
static const struct adc_platform_data adc_data = {
    .sr_points = 256,
    .mic_channel = TCFG_MIC_CHANNEL_MAP,
    .linein_channel = TCFG_LINEIN_CHANNEL_MAP,
    .mic_ch_num = TCFG_MIC_CHANNEL_NUM,
    .linein_ch_num = TCFG_LINEIN_CHANNEL_NUM,
    /* 7912AB 只配置了 MIC0/NUM=1：必须关掉 all_channel_open，
       否则 ADC DMA 按多路 slot 出数，单通道 PCM 编码器实测会以
       约 4x 实时速率回调，云端收到“快放”音频后判定无有效语音。 */
#ifdef CONFIG_ALL_ADC_CHANNEL_OPEN_ENABLE
    .all_channel_open = 1,
#else
    .all_channel_open = 0,
#endif
    .isel = 2,
    .dump_num = 320,
};
static const struct iis_platform_data iis0_data = {
    .channel_in = 0,
    .channel_out = BIT(0),
    .port_sel = IIS_PORTC,
    .data_width = 0,
    .mclk_output = 0,
    .slave_mode = 0,
};
static void plnk0_port_remap_cb(void)
{
    extern int gpio_plnk_rx_input(u32 gpio, u8 index, u8 data_sel);
    gpio_plnk_rx_input(IO_PORTA_02, 0, 0);
    gpio_output_channle(IO_PORTA_01, CH0_PLNK0_SCLK_OUT);	//SCLK0使用outputchannel0
    // JL_IOMAP->CON3 |= BIT(18); //配置plnk0默认sclk输出引脚pb3
}
static void plnk0_port_unremap_cb(void)
{
    // JL_IOMAP->CON3 &= ~BIT(18);
    gpio_clear_output_channle(IO_PORTA_01, CH0_PLNK0_SCLK_OUT);
    gpio_set_die(IO_PORTA_02, 0);
}
//plnk的时钟和数据引脚都采用重映射的使用例子
static const struct plnk_platform_data plnk0_data = {
    .hw_channel = PLNK_CH_MIC_L,
    .clk_out = 1,
    .port_remap_cb = plnk0_port_remap_cb,
    .port_unremap_cb = plnk0_port_unremap_cb,
    .sample_edge = 0,   //在CLK的下降沿采样左MIC
    .share_data_io = 1, //两个数字MIC共用一个DAT脚
    .high_gain = 1,
    .dc_cancelling_filter = 14,
    .dump_points_num = 640,
};
static const struct audio_pf_data audio_pf_d = {
    .adc_pf_data = &adc_data,
    .dac_pf_data = &dac_data,
    .iis0_pf_data = &iis0_data,
    .plnk0_pf_data = &plnk0_data,
};
static const struct audio_platform_data audio_data = {
    .private_data = (void *) &audio_pf_d,
};
#endif

#ifdef CONFIG_STORY_LCD_TEST
/* WB-AC79-01 PANEL：SPI2 A 组 + GPIO；NT1137G0020-V2 240x296 JD9853 */
static const struct ui_lcd_platform_data lcd_pdata = {
    .spi_id          = "spi2",
    .rs_pin          = IO_PORTH_02,     /* PAN_RS */
    .te_pin          = IO_PORTH_05,     /* PAN_TE */
    .rst_pin         = IO_PORTH_04,     /* PAN_RSTN */
    .cs_pin          = IO_PORTH_03,     /* PAN_CS */
    .bl_pin          = IO_PORTH_06,     /* PAN_BL_PWM */
    .touch_int_pin   = IO_PORTC_03,     /* TP_I2C_INT */
    .touch_reset_pin = IO_PORTC_00,     /* TP_I2C_RST */
    .lcd_if          = LCD_SPI,
};
const struct ui_devices_cfg ui_cfg_data = {
    .type = TFT_LCD,
    .private_data = (void *)&lcd_pdata,
};

#ifdef CONFIG_LCD_BITBANG_TEST
/* ---- bit-bang JD9853 点亮测试：绕过 SPI2 外设，验证 CK/SDA/RS/CS/RST 硬件链路 ---- */
#define LCD_BB_CK   IO_PORTH_00
#define LCD_BB_SDA  IO_PORTH_01
#define LCD_BB_RS   IO_PORTH_02
#define LCD_BB_CS   IO_PORTH_03
#define LCD_BB_RST  IO_PORTH_04
#define LCD_BB_BL   IO_PORTH_06

struct lcd_bb_cmd {
    u8 cmd;
    u8 len;
    u8 data[32];
};

static const struct lcd_bb_cmd lcd_bb_init_seq[] = {
    {0x11, 0, {0}},
    {0xDF, 2, {0x98, 0x53}},
    {0xDF, 2, {0x98, 0x53}},
    {0xB2, 1, {0x23}},
    {0xB7, 4, {0x00, 0x47, 0x00, 0x6F}},
    {0xBB, 6, {0x1C, 0x1A, 0x55, 0x73, 0x63, 0xF0}},
    {0xC0, 2, {0x44, 0xA4}},
    {0xC1, 1, {0x16}},
    {0xC3, 8, {0x7D, 0x07, 0x14, 0x06, 0xCF, 0x71, 0x72, 0x77}},
    {0xC4, 12, {0x00, 0x00, 0xA0, 0x79, 0x0B, 0x0A, 0x16, 0x79, 0x0B, 0x0A, 0x16, 0x82}},
    {0xC8, 32, {0x3F, 0x32, 0x29, 0x29, 0x27, 0x2B, 0x27, 0x28, 0x28, 0x26, 0x25, 0x17, 0x12, 0x0D, 0x04, 0x00,
                0x3F, 0x32, 0x29, 0x29, 0x27, 0x2B, 0x27, 0x28, 0x28, 0x26, 0x25, 0x17, 0x12, 0x0D, 0x04, 0x00}},
    {0xD0, 5, {0x04, 0x06, 0x6B, 0x0F, 0x00}},
    {0xD7, 2, {0x00, 0x30}},
    {0xE6, 1, {0x14}},
    {0xDE, 1, {0x01}},
    {0xB7, 5, {0x03, 0x13, 0xEF, 0x35, 0x35}},
    {0xC1, 3, {0x14, 0x15, 0xC0}},
    {0xC2, 2, {0x06, 0x3A}},
    {0xC4, 2, {0x72, 0x12}},
    {0xBE, 1, {0x00}},
    {0xDE, 1, {0x02}},
    {0xE5, 3, {0x00, 0x02, 0x00}},
    {0xE5, 3, {0x01, 0x02, 0x00}},
    {0xDE, 1, {0x00}},
    {0x35, 1, {0x00}},
    {0x3A, 1, {0x05}},
    {0x2A, 4, {0x00, 0x00, 0x00, 0xEF}},
    {0x2B, 4, {0x00, 0x00, 0x01, 0x27}},
    {0xDE, 1, {0x02}},
    {0xE5, 3, {0x00, 0x02, 0x00}},
    {0xDE, 1, {0x00}},
    {0x29, 0, {0}},
};

static void lcd_bb_delay(void)
{
    for (volatile int i = 0; i < 8; i++) {
    }
}

static void lcd_bb_byte(u8 dat, u8 rs)
{
    gpio_direction_output(LCD_BB_RS, rs);
    gpio_direction_output(LCD_BB_CS, 0);
    for (int i = 7; i >= 0; i--) {
        gpio_direction_output(LCD_BB_CK, 0);
        gpio_direction_output(LCD_BB_SDA, (dat >> i) & 1);
        lcd_bb_delay();
        gpio_direction_output(LCD_BB_CK, 1);
        lcd_bb_delay();
    }
    gpio_direction_output(LCD_BB_CS, 1);
}

static void lcd_bb_fill(u16 color)
{
    lcd_bb_byte(0x2A, 0);
    lcd_bb_byte(0, 1); lcd_bb_byte(0, 1); lcd_bb_byte(0, 1); lcd_bb_byte(239, 1);
    lcd_bb_byte(0x2B, 0);
    lcd_bb_byte(0, 1); lcd_bb_byte(0, 1); lcd_bb_byte(0x01, 1); lcd_bb_byte(0x27, 1);
    lcd_bb_byte(0x2C, 0);
    for (u32 i = 0; i < 240 * 296; i++) {
        lcd_bb_byte(color >> 8, 1);
        lcd_bb_byte(color & 0xff, 1);
    }
}

void story_lcd_bb_test(void)
{
    gpio_direction_output(LCD_BB_CK, 0);
    gpio_direction_output(LCD_BB_SDA, 0);
    gpio_direction_output(LCD_BB_RS, 0);
    gpio_direction_output(LCD_BB_CS, 1);
    gpio_direction_output(LCD_BB_RST, 1);
    gpio_direction_output(LCD_BB_BL, 1);

    lcd_delay(10);
    gpio_direction_output(LCD_BB_RST, 0);
    lcd_delay(30);
    gpio_direction_output(LCD_BB_RST, 1);
    lcd_delay(120);

    printf("STORY_LCD_BB: JD9853 bitbang init\r\n");
    for (u32 i = 0; i < ARRAY_SIZE(lcd_bb_init_seq); i++) {
        lcd_bb_byte(lcd_bb_init_seq[i].cmd, 0);
        for (u32 j = 0; j < lcd_bb_init_seq[i].len; j++) {
            lcd_bb_byte(lcd_bb_init_seq[i].data[j], 1);
        }
        if (lcd_bb_init_seq[i].cmd == 0x11) {
            lcd_delay(120);
        }
    }
    lcd_delay(50);

    printf("STORY_LCD_BB: color loop\r\n");
    while (1) {
        lcd_bb_fill(0xF800);
        lcd_delay(300);
        lcd_bb_fill(0x07E0);
        lcd_delay(300);
        lcd_bb_fill(0x001F);
        lcd_delay(300);
        lcd_bb_fill(0xFFFF);
        lcd_delay(300);
    }
}
#endif /* CONFIG_LCD_BITBANG_TEST */
#endif


#ifdef CONFIG_VIDEO_ENABLE
#define CAMERA_GROUP_PORT	ISC_GROUPA
/* #define CAMERA_GROUP_PORT	ISC_GROUPC */
static const struct camera_platform_data camera0_data = {
    .xclk_gpio      = IO_PORTC_00,//注意： 如果硬件xclk接到芯片IO，则会占用OUTPUT_CHANNEL1
    .reset_gpio     = -1,
    .online_detect  = NULL,
    .pwdn_gpio      = -1,
    .power_value    = 0,
    .interface      = SEN_INTERFACE0,//SEN_INTERFACE_CSI2,
    .dvp = {
#if (CAMERA_GROUP_PORT == ISC_GROUPA)
        .pclk_gpio   = IO_PORTA_08,
        .hsync_gpio  = IO_PORTA_09,
        .vsync_gpio  = IO_PORTA_10,
#else
        .pclk_gpio   = IO_PORTC_08,
        .hsync_gpio  = IO_PORTC_09,
        .vsync_gpio  = IO_PORTC_10,
#endif
		.group_port  = CAMERA_GROUP_PORT,
        .data_gpio = {
#if (CAMERA_GROUP_PORT == ISC_GROUPA)
               IO_PORTA_07,
               IO_PORTA_06,
               IO_PORTA_05,
               IO_PORTA_04,
               IO_PORTA_03,
               IO_PORTA_02,
               IO_PORTA_01,
               IO_PORTA_00,
               -1,
               -1,
#else
               IO_PORTC_07,
               IO_PORTC_06,
               IO_PORTC_05,
               IO_PORTC_04,
               IO_PORTC_03,
               IO_PORTC_02,
               IO_PORTC_01,
               IO_PORTC_00,
               -1,
               -1,
#endif
        },
    }
};
static const struct video_subdevice_data video0_subdev_data[] = {
    { VIDEO_TAG_CAMERA, (void *)&camera0_data },
};
static const struct video_platform_data video0_data = {
    .data = video0_subdev_data,
    .num = ARRAY_SIZE(video0_subdev_data),
};
#endif

PWM_PLATFORM_DATA_BEGIN(pwm_data0)
    .port   = IO_PORTC_01,
    .pwm_ch = PWM_TIMER3_OPCH3 | PWMCH4_L,//初始化可选多通道,如:PWMCH0_H | PWMCH0_L | PWMCH1_H ... | PWMCH7_H | PWMCH7_L | PWM_TIMER2_OPCH2 | PWM_TIMER3_OPCH3 ,
    .freq   = 200,//频率
    .duty   = 90,//占空比
    .point_bit = 0,//根据point_bit值调节占空比小数点精度位: 0<freq<=4K,point_bit=2;4K<freq<=40K,point_bit=1; freq>40K,point_bit=0;
PWM_PLATFORM_DATA_END()

PWM_PLATFORM_DATA_BEGIN(pwm_data1)
    .port   = IO_PORTC_06,//选择定时器的TIMER PWM任意IO，pwm_ch加上PWM_TIMER3_OPCH3或PWM_TIMER2_OPCH2有效,只支持2个PWM,占用output_channel2/3，其他外设使用output_channel需留意
    .pwm_ch = PWM_TIMER2_OPCH2,//初始化可选多通道,如:PWMCH0_H | PWMCH0_L | PWMCH1_H ... | PWMCH7_H | PWMCH7_L | PWM_TIMER2_OPCH2 | PWM_TIMER3_OPCH3 ,
    .freq   = 32768,//频率
    .duty   = 50,//占空比
    .point_bit = 0,//根据point_bit值调节占空比小数点精度位: 0<freq<=4K,point_bit=2;4K<freq<=40K,point_bit=1; freq>40K,point_bit=0;
PWM_PLATFORM_DATA_END()


#if TCFG_USB_SLAVE_ENABLE || TCFG_USB_HOST_ENABLE
static const struct otg_dev_data otg_data = {
#ifdef CONFIG_ALL_USB_ENABLE
    .usb_dev_en = 0x03,
#else
    .usb_dev_en = 0x01,
#endif
#if TCFG_USB_SLAVE_ENABLE
    .slave_online_cnt = 10,
    .slave_offline_cnt = 10,
#endif
#if TCFG_USB_HOST_ENABLE
    .host_online_cnt = 10,
    .host_offline_cnt = 10,
#endif
    .detect_mode = OTG_HOST_MODE | OTG_SLAVE_MODE | OTG_CHARGE_MODE,
    .detect_time_interval = 50,
};

#if TCFG_HOST_CDC_ENABLE
USB_CDC_PLATFORM_DATA_BEGIN(cdc_data)
    .baud_rate = 460800,
    .stop_bits = 0,
    .parity = 0,
    .data_bits = 8,
USB_CDC_PLATFORM_DATA_END()
#endif

#if TCFG_VIR_UDISK_ENABLE
extern const struct device_operations ram_disk_dev_ops;
#endif
#endif


#if defined CONFIG_BT_ENABLE || defined CONFIG_WIFI_ENABLE
#include "wifi/wifi_connect.h"
const struct wifi_calibration_param wifi_calibration_param = {
    .xosc_l     = 0xb,// 调节左晶振电容
    .xosc_r     = 0xb,// 调节右晶振电容
    .pa_trim_data = {1, 7, 4, 7, 11, 1, 7},// 根据MP测试生成PA TRIM值
	.mcs_dgain    = {
        50,//11B_1M
        50,//11B_2.2M
        50,//11B_5.5M
        50,//11B_11M

        72,//11G_6M
        72,//11G_9M
        85,//11G_12M
        80,//11G_18M
        64,//11G_24M
        64,//11G_36M
        62,//11G_48M
        52,//11G_54M

        72,//11N_MCS0
        90,//11N_MCS1
        80,//11N_MCS2
        64,//11N_MCS3
        64,//11N_MCS4
        64,//11N_MCS5
        50,//11N_MCS6
        43,//11N_MCS7
    }
};
#endif

#ifdef CONFIG_RTC_ENABLE
const struct rtc_init_config rtc_init_data = {
    .rtc_clk_sel = RTC_CLK_SEL_INSIDE,
    .rtc_power_sel = RTCVDD_SUPPLY_OUTSIDE,
};
#endif

#ifdef TCFG_GPCNT_ENABLE
#include "gpcnt.h"
const struct gpcnt_platform_data gpcnt_data = {
#if (defined RF_FCC_TEST_ENABLE && CONFIG_RF_FCC_TRIGGER_MODE == GPCNT_TRIGGER_MODE)
    .gpcnt_gpio = CONFIG_RF_FCC_TRIGGER_GPCNT_PORT,
#else
    .gpcnt_gpio = IO_PORTC_01,
#endif
    .gss_clk_source = GPCNT_PLL_CLK,//480M
    .ch_source  = GPCNT_INPUT_CHANNEL1,
    .cycle      = CYCLE_15,
};
#endif


REGISTER_DEVICES(device_table) = {
    { "pwm0",   &pwm_dev_ops,  (void *)&pwm_data0},
    { "pwm1",   &pwm_dev_ops,  (void *)&pwm_data1},

    { "iic0",  &iic_dev_ops, (void *)&sw_iic0_data },
    { "iic1",  &iic_dev_ops, (void *)&hw_iic1_data },

#ifdef CONFIG_AUDIO_ENABLE
    { "audio", &audio_dev_ops, (void *)&audio_data },
#endif

#if TCFG_SD0_ENABLE
   	{ "sd0",  &sd_dev_ops, (void *)&sd0_data },
#endif

#if TCFG_SD1_ENABLE
    { "sd1",  &sd_dev_ops, (void *)&sd1_data },
#endif

#ifdef CONFIG_VIDEO_ENABLE
    { "video0.*",  &video_dev_ops, (void *)&video0_data },
#endif

    { "spi1", &spi_dev_ops, (void *)&spi1_data },
    { "spi2", &spi_dev_ops, (void *)&spi2_data },

    {"rtc", &rtc_dev_ops, NULL},

    {"uart0", &uart_dev_ops, (void *)&uart0_data },
    {"uart1", &uart_dev_ops, (void *)&uart1_data },
    {"uart2", &uart_dev_ops, (void *)&uart2_data },

#if TCFG_USB_SLAVE_ENABLE || TCFG_USB_HOST_ENABLE
    { "otg", &usb_dev_ops, (void *)&otg_data},
#endif
#if TCFG_UDISK_ENABLE
    { "udisk0", &mass_storage_ops, NULL },
    { "udisk1", &mass_storage_ops, NULL },
#endif
#if TCFG_VIR_UDISK_ENABLE
    {"vir_udisk",  &ram_disk_dev_ops, NULL},
#endif
#if TCFG_HOST_CDC_ENABLE
    { "cdc0", &usb_cdc_ops, (void *)&cdc_data },
    { "cdc1", &usb_cdc_ops, (void *)&cdc_data },
#endif

#ifdef TCFG_GPCNT_ENABLE
    {"gpcnt", &gpcnt_dev_ops, (void *) &gpcnt_data },
#endif
};


/************************** LOW POWER config ****************************/
static const struct low_power_param power_param = {
    .config         = TCFG_LOWPOWER_LOWPOWER_SEL,
    .btosc_disable  = TCFG_LOWPOWER_BTOSC_DISABLE,         //进入低功耗时BTOSC是否保持
    .vddiom_lev     = TCFG_LOWPOWER_VDDIOM_LEVEL,          //强VDDIO等级,可选：2.2V  2.4V  2.6V  2.8V  3.0V  3.2V  3.4V  3.6V
    .vddiow_lev     = TCFG_LOWPOWER_VDDIOW_LEVEL,          //弱VDDIO等级,可选：2.1V  2.4V  2.8V  3.2V
    .vdc14_dcdc 	= TRUE,	   							   //打开内部1.4VDCDC，关闭则用外部
    .vdc14_lev		= VDC14_VOL_SEL_LEVEL, 				   //VDD1.4V配置
    .sysvdd_lev		= SYSVDD_VOL_SEL_LEVEL,				   //内核、sdram电压配置
    .vlvd_enable	= TRUE,                                //TRUE电压复位使能
    .vlvd_value		= VLVD_SEL_25V,                        //低电压复位电压值
};

/************************** PWR config ****************************/
//#define PORT_VCC33_CTRL_IO		IO_PORTA_03					//VCC33 DCDC控制引脚,该引脚控制DCDC器件输出的3.3V连接芯片HPVDD、VDDIO、VDD33
#define PORT_WAKEUP_IO			IO_PORTB_01					//软关机和休眠唤醒引脚
#define PORT_WAKEUP_NUM			(PORT_WAKEUP_IO/IO_GROUP_NUM)//默认:0-7:GPIOA-GPIOH, 可以指定0-7组

static const struct port_wakeup port0 = {
    .edge       = FALLING_EDGE,                            //唤醒方式选择,可选：上升沿\下降沿
    .attribute  = BLUETOOTH_RESUME,                        //保留参数
    .iomap      = PORT_WAKEUP_IO,                          //唤醒口选择
    .low_power	= POWER_SLEEP_WAKEUP | POWER_OFF_WAKEUP,   //低功耗IO唤醒,不需要写0
};

static const struct long_press lpres_port = {
    .enable 	= FALSE,
    .use_sec4 	= TRUE,										//enable = TRUE , use_sec4: TRUE --> 4 sec , FALSE --> 8 sec
    .edge		= FALLING_EDGE,								//长按方式,可选：FALLING_EDGE /  RISING_EDGE --> 低电平/高电平
    .iomap 		= PORT_WAKEUP_IO,							//长按复位IO和IO唤醒共用一个IO
};

static const struct sub_wakeup sub_wkup = {
    .attribute  = BLUETOOTH_RESUME,
};

static const struct charge_wakeup charge_wkup = {
    .attribute  = BLUETOOTH_RESUME,
};

static const struct wakeup_param wk_param = {
    /* PB01 已改为 UART0 TX，禁用 PB01 端口唤醒（原 port0） */
    .port[PORT_WAKEUP_NUM] = NULL,
    .sub = &sub_wkup,
    .charge = &charge_wkup,
    /* PB01 已改为 UART0 TX，长按复位/唤醒也不使用 PB01 */
    .lpres = NULL,
};

#ifdef CONFIG_PRESS_LONG_KEY_POWERON
//ad按键和开关机键复用
static unsigned int read_power_key(int dly)
{
    gpio_latch_en(adkey_data.adkey_pin, 0);
    gpio_direction_input(adkey_data.adkey_pin);
    gpio_set_die(adkey_data.adkey_pin, 0);
    gpio_set_pull_up(adkey_data.adkey_pin, 0);
    gpio_set_pull_down(adkey_data.adkey_pin, 0);

    if (dly) {
        delay_us(3000);
    }

    JL_ADC->CON = (0xf << 12) | (adkey_data.ad_channel << 8) | (1 << 6) | (1 << 4) | (1 << 3) | (6 << 0);
    while (!(JL_ADC->CON & BIT(7)));
    return (JL_ADC->RES < 50);
}

void sys_power_poweroff_wait_powerkey_up(void)
{
    JL_TIMER1->CON = 0;
    JL_TIMER1->CON = 0;
    JL_TIMER1->CON = 0;
    JL_ADC->CON = 0;
    JL_ADC->CON = 0;
    JL_ADC->CON = 0;
    while (read_power_key(1));
}
#endif

/*进软关机之前默认将IO口都设置成高阻状态，需要保留原来状态的请修改该函数*/
static void board_set_soft_poweroff(void)
{
    u32 IO_PORT;
    JL_PORT_FLASH_TypeDef *gpio[] = {JL_PORTA, JL_PORTB, JL_PORTC, JL_PORTD, JL_PORTE, JL_PORTF, JL_PORTG, JL_PORTH};

    for (u8 p = 0; p < 8; ++p) {
        //flash sdram PD PE PF PG口不能进行配置,由内部完成控制
        if (gpio[p] == JL_PORTD || gpio[p] == JL_PORTE || gpio[p] == JL_PORTF || gpio[p] == JL_PORTG) {
            continue;
        }
        for (u8 i = 0; i < 16; ++i) {
            IO_PORT = IO_PORTA_00 + p * 16 + i;
            gpio_set_pull_up(IO_PORT, 0);
            gpio_set_pull_down(IO_PORT, 0);
            gpio_set_direction(IO_PORT, 1);
            gpio_set_die(IO_PORT, 0);
            gpio_set_dieh(IO_PORT, 0);
            gpio_set_hd(IO_PORT, 0);
            gpio_set_hd1(IO_PORT, 0);
            gpio_latch_en(IO_PORT, 1);
        }
    }
#ifdef PORT_VCC33_CTRL_IO
    gpio_latch_en(PORT_VCC33_CTRL_IO, 0);
    gpio_direction_output(PORT_VCC33_CTRL_IO, 0);
    gpio_set_pull_up(PORT_VCC33_CTRL_IO, 0);
    gpio_set_pull_down(PORT_VCC33_CTRL_IO, 1);
    gpio_set_direction(PORT_VCC33_CTRL_IO, 1);
    gpio_set_die(PORT_VCC33_CTRL_IO, 0);
    gpio_set_dieh(PORT_VCC33_CTRL_IO, 0);
    gpio_latch_en(PORT_VCC33_CTRL_IO, 1);
#endif
}

/* OTA 用软关机+定时唤醒代替 system_reset：
   软关机流程会锁存 IO 状态，PB7(PW_EN) 必须保持高电平，
   否则电池供电在睡眠期间释放自锁，uboot 还没跑就断电。
   其余 IO 维持默认高阻，降低功耗。 */
static void board_set_soft_poweroff_ota(void)
{
    u32 IO_PORT;
    JL_PORT_FLASH_TypeDef *gpio[] = {JL_PORTA, JL_PORTB, JL_PORTC, JL_PORTD, JL_PORTE, JL_PORTF, JL_PORTG, JL_PORTH};

    for (u8 p = 0; p < 8; ++p) {
        if (gpio[p] == JL_PORTD || gpio[p] == JL_PORTE || gpio[p] == JL_PORTF || gpio[p] == JL_PORTG) {
            continue;
        }
        for (u8 i = 0; i < 16; ++i) {
            IO_PORT = IO_PORTA_00 + p * 16 + i;
            gpio_set_pull_up(IO_PORT, 0);
            gpio_set_pull_down(IO_PORT, 0);
            gpio_set_direction(IO_PORT, 1);
            gpio_set_die(IO_PORT, 0);
            gpio_set_dieh(IO_PORT, 0);
            gpio_set_hd(IO_PORT, 0);
            gpio_set_hd1(IO_PORT, 0);
            gpio_latch_en(IO_PORT, 1);
        }
    }

    /* PB7 = PW_EN：先取消默认高阻，改为输出高并锁存 */
    gpio_latch_en(IO_PORTB_07, 0);
    gpio_direction_output(IO_PORTB_07, 1);
    gpio_set_pull_up(IO_PORTB_07, 0);
    gpio_set_pull_down(IO_PORTB_07, 0);
    gpio_latch_en(IO_PORTB_07, 1);
}

/* 低功耗进入/退出计数：仅调试观察，不在休眠回调里打印（回调禁止打印） */
static volatile u32 power_lp_enter_cnt;
static volatile u32 power_lp_exit_cnt;

static void sleep_exit_callback(u32 usec)
{
    power_lp_exit_cnt++;
#ifdef PORT_VCC33_CTRL_IO
    gpio_direction_output(PORT_VCC33_CTRL_IO, 1);
    gpio_set_pull_up(PORT_VCC33_CTRL_IO, 1);
    gpio_set_pull_down(PORT_VCC33_CTRL_IO,0);
#endif
    /* putchar('-'); */
}

static void sleep_enter_callback(u8  step)
{
    /* 此函数禁止添加打印 */
    power_lp_enter_cnt++;
    if (step == 1) {
#if (TCFG_LOWPOWER_LOWPOWER_SEL & SYS_SLEEP_EN)
        dac_power_off();
#endif
    } else {
#ifdef PORT_VCC33_CTRL_IO
        gpio_direction_output(PORT_VCC33_CTRL_IO, 0);
        gpio_set_pull_up(PORT_VCC33_CTRL_IO, 0);
        gpio_set_pull_down(PORT_VCC33_CTRL_IO, 1);
        gpio_set_direction(PORT_VCC33_CTRL_IO, 1);
        gpio_set_die(PORT_VCC33_CTRL_IO, 0);
#endif
	}
}

static void board_power_init(void)
{
#ifdef PORT_VCC33_CTRL_IO
    gpio_direction_output(PORT_VCC33_CTRL_IO, 1);
    gpio_set_pull_up(PORT_VCC33_CTRL_IO, 1);
    gpio_set_pull_down(PORT_VCC33_CTRL_IO,0);
#endif

    power_init(&power_param);

    power_set_callback(TCFG_LOWPOWER_LOWPOWER_SEL, sleep_enter_callback, sleep_exit_callback, board_set_soft_poweroff);

#ifdef CONFIG_AUDIO_ENABLE
    power_keep_state(POWER_KEEP_RESET | POWER_KEEP_DACVDD);//0, POWER_KEEP_DACVDD | POWER_KEEP_RTC | POWER_KEEP_RESET
#else
    power_keep_state(POWER_KEEP_RESET);//0, POWER_KEEP_DACVDD | POWER_KEEP_RTC | POWER_KEEP_RESET
#endif

#ifdef CONFIG_RTC_ENABLE
    power_keep_state(POWER_KEEP_RTC);//0, POWER_KEEP_DACVDD | POWER_KEEP_RTC | POWER_KEEP_RESET
#endif

    power_wakeup_init(&wk_param);

#ifdef CONFIG_PRESS_LONG_KEY_POWERON
    if (system_reset_reason_get() == SYS_RST_PORT_WKUP) {
        for (int i = 0; i < 500; i++) {
            if (0 == read_power_key(1)) {
                sys_power_poweroff();
                break;
            }
        }
    }
#endif
    extern void clean_wakeup_source_port(void);
    clean_wakeup_source_port();
}

#ifdef CONFIG_DEBUG_ENABLE
void debug_uart_init()
{
    uart_init(&uart0_data);
}
#endif

#ifdef CONFIG_STORY_BRINGUP
#define PWR_KEY_IO          IO_PORTB_06   /* KEY_ADC_IN_IC */
#define PWR_KEY_ADC_CH      AD_CH_PB06    /* PB6 = ADC 通道 4 */
#define PWR_KEY_ADC_THRESHOLD 300         /* 实测松开~1022，按下~72 */
#define PWR_KEY_ADC_INVALID 1             /* adc_add_sample_ch() 写的占位值，扫描完成前不可用 */
#define PWR_KEY_LONG_MS     3000          /* 长按 3s 开机 */
#define PWR_KEY_OFF_MS      3000          /* 长按 3s 关机（按住期间先灭屏） */
#define PWR_KEY_SCAN_MS     10
#define PWR_KEY_ADC_VALID_MIN   2
#define PWR_KEY_ADC_VALID_MAX   0xfffe
#define PWR_KEY_RELEASE_CNT     3       /* 3 × 10ms 释放消抖 */
#define PWR_KEY_CLICK_MIN_MS    30      /* 运行态短按（单击）有效按压范围 */
#define PWR_KEY_CLICK_MAX_MS    800

/* 低电量保护：20% 自动关机；低电关机后允许再开机，开机 1 分钟内不关机
   （期间 UI 会提示电量低），1 分钟后仍未检测到充电器则再次关机，避免过放。
   检测到充电（CHR_PG）时不关机。 */
#define STORY_BATT_SHUTDOWN_PCT 20
#define STORY_BATT_GRACE_MS     60000
/* 连续 5 次（每秒一次）确认：连 WiFi 时射频发射/扫描会把电池端电压瞬间拉低，
   原来 2 次确认（约 1~2s，UI 也在刷电量滤波）容易在扫描/连接瞬间误判低电关机；
   5s 持续确认既能避开短时压降，又能在真低电时及时保护。 */
#define STORY_BATT_OFF_CONFIRM  5

enum {
    PWR_KEY_ST_WAIT,        /* 等待按下 */
    PWR_KEY_ST_HOLDING,     /* 按下计时，需连续 3s */
    PWR_KEY_ST_RUNNING,     /* 开机确认完成 */
    PWR_KEY_ST_POWEROFF,    /* 已释放 PB7，等按键松手后回到 WAIT */
};

static u8 power_key_state = PWR_KEY_ST_WAIT;
static u8 power_key_wait_release;
static u8 power_key_boot_latched;    /* setup_arch 上电时锁存了 PB7，还没被状态机接管 */
static u8 power_key_low_active;
static u32 power_key_hold_start;     /* jiffies_msec() 时间戳，避免依赖定时器回调周期 */
static u32 power_key_hold_print;
static u32 power_key_low_start;
static u8 power_key_release_cnt;
static u8 power_key_boot_decided;              /* 已完成 OTA/冷启动判定 */
static volatile u8 power_key_boot_confirmed;   /* UI 背光已亮，开机不再要求按满 3s */
static volatile u8 power_key_user_off;         /* 用户已关机（USB 供电时固件仍在跑） */
static u32 power_boot_grace_until;             /* 开机低电保护截止时间戳(ms) */
static u8  power_low_off_cnt;                  /* 低电未充电确认计数 */
static u32 power_low_print_ms;                 /* 低电提示日志节流 */
static volatile u8 power_key_short_click;      /* 1=运行态单击已抬手，待 UI 消费 */
static u8  power_key_run_release_cnt;          /* 运行态抬手消抖计数 */
static u32 power_key_release_ms;               /* 运行态首次检测到松开的时刻 */

u32 power_key_adc_value(void)
{
    return adc_get_value(PWR_KEY_ADC_CH);
}

static int power_key_adc_valid(u32 adc)
{
    /* 0/1 是 adc_add_sample_ch 占位/异常值，0xffff 是 SARADC 错误码 */
    return (adc >= PWR_KEY_ADC_VALID_MIN) && (adc <= PWR_KEY_ADC_VALID_MAX);
}

static int power_key_is_down(void)
{
    return power_key_adc_value() < PWR_KEY_ADC_THRESHOLD;
}

/* UI 把背光打开（屏幕已经可见）后调用：此时用户看到画面会松手，
   不能再按“松开时未满 3s”把刚开起来的机器关掉。
   只在开机确认窗口（WAIT/HOLDING）生效，已进入 RUNNING 或已关机后忽略，
   避免空闲轮播反复开背光时干扰下一次按键开机。 */
void power_key_boot_confirm(void)
{
    if (power_key_state == PWR_KEY_ST_HOLDING ||
        (power_key_state == PWR_KEY_ST_WAIT && power_key_boot_latched)) {
        power_key_boot_confirmed = 1;
    }
}

static void power_key_init(void)
{
    gpio_direction_input(PWR_KEY_IO);
    gpio_set_die(PWR_KEY_IO, 0);
    gpio_set_pull_up(PWR_KEY_IO, 0);
    gpio_set_pull_down(PWR_KEY_IO, 0);
    gpio_latch_en(PWR_KEY_IO, 0);
    adc_init();
    /* 注意：adc_add_sample_ch() 只是把缓存值置成 1，真正读数要等
       adc_scan 定时器扫一轮后才有效，所以这里不能立刻判断按键状态 */
    adc_add_sample_ch(PWR_KEY_ADC_CH);
}

unsigned char PWR_CTL(unsigned char on_off)
{
    /* PB7 = PW_EN，高电平保持供电，低电平断电 */
    gpio_direction_output(IO_PORTB_07, on_off ? 1 : 0);
    return 0;
}

/* 断电前先把日志缓冲刷到串口：printf 走 lbuf 异步输出，直接 PWR_CTL(0)
   会把最后一条“为什么关机”的日志丢掉，串口看起来就像无声断电 */
static void power_rail_cut(void)
{
    log_flush();
    mdelay(50);
    PWR_CTL(0);
}

/* UI 轮播会反复开背光：已关机（USB 供电时 MCU 仍在跑）后不能又被点亮 */
u8 power_key_is_user_off(void)
{
    return power_key_user_off;
}

/* UI 轮询消费：运行态单击电源键（非长按关机）事件 */
u8 power_key_take_short_click(void)
{
    u8 click = power_key_short_click;
    if (click) {
        power_key_short_click = 0;
    }
    return click;
}

/* 关机/开机时直接控制背光。按住 S1 时硬件电源仍被按键保持，
   只断 PB7 不会立即掉电，必须灭背光才能让用户看到已关机 */
static void power_key_display(u8 on)
{
#if defined(CONFIG_STORY_LCD_TEST)
    lcd_bl_pinstate(on);
#else
    (void)on;
#endif
}

/* 进入运行态（开机完成）后重新给 1 分钟低电保护窗口 */
static void power_battery_grace_reset(void)
{
    power_boot_grace_until = jiffies_msec() + STORY_BATT_GRACE_MS;
    power_low_off_cnt = 0;
    power_low_print_ms = 0;
}

/* 每秒检查一次电量：20% 且未充电自动关机；充电中不关 */
extern u16 get_vbat_level(void);    /* power_manage.c：未滤波的原始电池电压(10mV) */
static void power_battery_scan(void *priv)
{
    (void)priv;
    if (power_key_state != PWR_KEY_ST_RUNNING || power_key_user_off) {
        power_low_off_cnt = 0;
        return;
    }
    int p = sys_power_get_battery_persent();
    if (p < 0 || p > 100) {
        return;
    }
    int chg = sys_power_is_charging();
    int chg_pin = -1;
#if defined(CONFIG_BOARD_7912AB)
    chg_pin = gpio_read(IO_PORTB_03) ? 1 : 0;
#endif
    u32 now = jiffies_msec();

    /* 电量/充电诊断日志：每 5s 一条；电量 <=30%（含 WiFi 发射瞬间压降）、
       充电状态变化、低电确认时立刻打印，便于定位“连 WiFi 就断电关机”。
       vbat/raw 单位 mV；lp=休眠进入/退出计数（看是否进了 RF sleep） */
    static u32 batt_log_ms;
    static int batt_log_pct = -1;
    static int batt_log_chg = -1;
    if (p != batt_log_pct || chg != batt_log_chg || p <= 30 ||
        batt_log_ms == 0 || (now - batt_log_ms) >= 5000) {
        batt_log_pct = p;
        batt_log_chg = chg;
        batt_log_ms = now;
        printf("STORY_BATT: vbat=%umV raw=%umV pct=%d%% chg=%d pin=%d lp=%u/%u\r\n",
               (unsigned)get_vbat_value() * 10,
               (unsigned)get_vbat_level() * 10,
               p, chg, chg_pin,
               (unsigned)power_lp_enter_cnt, (unsigned)power_lp_exit_cnt);
    }

    if (chg) {
        /* 检测到充电：不关机（拔掉充电器后再按低电规则处理） */
        power_low_off_cnt = 0;
        return;
    }
    if (p > STORY_BATT_SHUTDOWN_PCT) {
        power_low_off_cnt = 0;
        return;
    }

    if ((s32)(now - power_boot_grace_until) < 0) {
        /* 低电开机：提示由 UI 负责，这里给 1 分钟宽限，期间不关机 */
        power_low_off_cnt = 0;
        if (power_low_print_ms == 0 || (now - power_low_print_ms) >= 10000) {
            power_low_print_ms = now;
            printf("STORY_BATT: low %d%%, no charger, auto off in %us\r\n",
                   p, (unsigned)((power_boot_grace_until - now) / 1000));
        }
        return;
    }

    if (++power_low_off_cnt >= STORY_BATT_OFF_CONFIRM) {
        power_low_off_cnt = 0;
        printf("STORY_BATT: low %d%% no charger, auto power off (vbat=%umV raw=%umV)\r\n",
               p, (unsigned)get_vbat_value() * 10, (unsigned)get_vbat_level() * 10);
        power_key_user_off = 1;
        power_key_display(0);
        power_rail_cut();
        power_key_state = PWR_KEY_ST_POWEROFF;
    }
}

/* 按键状态机：10ms 定时器驱动，不阻塞 board_init / app_main。
   之前是在 board_init 里 while(1) 阻塞等 3s，一旦按键检测异常，
   app_main 的心跳永远起不来，串口看起来就像死机。 */
static void power_key_scan(void *priv)
{
    u32 adc = power_key_adc_value();

    (void)priv;

    /* 跳过 ADC 首轮扫描前的占位值/错误码，避免上电瞬间误判为“按下” */
    if (!power_key_adc_valid(adc)) {
        return;     /* 无效采样：保持当前状态 */
    }

    switch (power_key_state) {
    case PWR_KEY_ST_WAIT:
        if (power_key_boot_confirmed && power_key_boot_latched) {
            /* 屏幕已经亮起（UI 已显示）：补做开机确认。
               USB 供电未锁存时忽略，避免一插 USB 就被背光“开机” */
            power_key_boot_confirmed = 0;
            power_key_boot_latched = 0;
            PWR_CTL(1);
            power_key_state = PWR_KEY_ST_RUNNING;
            power_battery_grace_reset();
            power_key_wait_release = power_key_is_down();
            power_key_low_active = 0;
            break;
        }
        if (power_key_is_down()) {
            /* 新一轮按键开机：重新按 3s 判定 */
            power_key_boot_confirmed = 0;
            /* 状态机接管供电锁存：USB 供电时上电不锁存 PB7，这里检测到按键才锁存 */
            power_key_boot_latched = 0;
            power_key_low_active = 0;
            power_key_release_cnt = 0;
            PWR_CTL(1);
            power_key_hold_start = jiffies_msec();
            power_key_hold_print = 0;
            power_key_state = PWR_KEY_ST_HOLDING;
            printf("STORY_BRINGUP: hold S1 for 3s... (adc=%d)\r\n", adc);
        } else if (power_key_boot_latched) {
            /* app_main 还没完成本次启动判定（OTA 标记/复位源）：先保持锁存，
               否则 OTA 重启会被当成“点了一下”提前关电 */
            if (!power_key_boot_decided) {
                break;
            }
            /* setup_arch 时锁存过，但 ADC 有效时按键已经松开：说明只是点了一下，
               撤销开机，避免"点一下就一直开着"；连续 3 拍确认，滤掉按键毛刺 */
            if (++power_key_release_cnt < PWR_KEY_RELEASE_CNT) {
                break;      /* 消抖期间保持 PB7 锁存 */
            }
            power_key_release_cnt = 0;
            power_key_boot_latched = 0;
            printf("STORY_BRINGUP: key released before boot, power off\r\n");
            power_rail_cut();
        }
        break;

    case PWR_KEY_ST_HOLDING: {
        u32 held_ms = jiffies_msec() - power_key_hold_start;

        if (power_key_boot_confirmed) {
            /* 画面已经显示出来，用户看到就会松手：直接确认开机，
               不能因为松开时不足 3s 再把刚开起来的机器关掉 */
            power_key_boot_confirmed = 0;
            PWR_CTL(1);
            power_key_state = PWR_KEY_ST_RUNNING;
            power_battery_grace_reset();
            /* 还按着就等松手，避免把这次开机长按算成关机短按 */
            power_key_wait_release = power_key_is_down();
            power_key_low_active = 0;
            printf("STORY_BRINGUP: display on, boot confirmed (%dms)\r\n", held_ms);
            break;
        }

        if (!power_key_is_down()) {
            /* 不足 3s 松手：撤销这次开机（点一下不能把机器开起来）。
               连续 3 拍确认松手，避免单次 ADC 毛刺误关机 */
            if (++power_key_release_cnt < PWR_KEY_RELEASE_CNT) {
                break;      /* 消抖期间保持 PB7 锁存 */
            }
            printf("STORY_BRINGUP: released <3s (%dms), power off (adc=%d)\r\n", held_ms, adc);
            power_rail_cut();
            power_key_state = PWR_KEY_ST_POWEROFF;
            break;
        }
        power_key_release_cnt = 0;
        /* 每 500ms 打印一次，跟定时器实际周期无关 */
        if (held_ms / 500 > power_key_hold_print) {
            power_key_hold_print = held_ms / 500;
            printf("STORY_BRINGUP: holding %dms adc=%d\r\n", held_ms, adc);
        }
        if (held_ms >= PWR_KEY_LONG_MS) {
            PWR_CTL(1);
            if (power_key_user_off) {
                /* USB 供电关机后再次长按开机：LVGL UI 由唤醒流程在整屏重绘完成后再开
                   背光，避免亮出关机前的旧画面；其它 UI 保持原来的立即亮背光 */
                power_key_user_off = 0;
#if !CONFIG_STORY_UI_LVGL_DEMO
                power_key_display(1);
#endif
            }
            printf("STORY_BRINGUP: 3s OK\r\n");
            power_key_state = PWR_KEY_ST_RUNNING;
            power_battery_grace_reset();
            /* 先等松手，避免把开机这次长按算成关机短按 */
            power_key_wait_release = 1;
            power_key_low_active = 0;   /* 清掉上一次关机遗留的计时 */
        }
        break;
    }

    case PWR_KEY_ST_RUNNING:
        if (power_key_wait_release) {
            if (!power_key_is_down()) {
                power_key_wait_release = 0;
            }
            break;
        }
        if (!power_key_is_down()) {
            if (power_key_low_active) {
                /* 抬手消抖后再判定短按，避免毛刺误触发休眠 */
                if (power_key_run_release_cnt == 0) {
                    power_key_release_ms = jiffies_msec();
                }
                if (++power_key_run_release_cnt < PWR_KEY_RELEASE_CNT) {
                    break;
                }
                u32 held_ms = power_key_release_ms - power_key_low_start;
                power_key_low_active = 0;
                power_key_run_release_cnt = 0;
                if (held_ms >= PWR_KEY_CLICK_MIN_MS && held_ms < PWR_KEY_CLICK_MAX_MS) {
                    power_key_short_click = 1;
                    printf("STORY_BRINGUP: short click -> sleep\r\n");
                }
            } else {
                power_key_run_release_cnt = 0;
            }
            break;
        }
        power_key_run_release_cnt = 0;
        if (!power_key_low_active) {
            power_key_low_active = 1;
            power_key_low_start = jiffies_msec();
        } else if (jiffies_msec() - power_key_low_start >= PWR_KEY_OFF_MS) {
            /* 运行中按住 3s 关机：先灭背光给用户看到关机动作，再断自锁。
               按住 S1 时电源仍被按键保持，只断 PB7 要等松手才掉电，
               所以不能等松手才灭屏，否则看起来像没关机 */
            printf("STORY_BRINGUP: power off\r\n");
            power_key_short_click = 0;
            power_key_low_active = 0;
            power_key_user_off = 1;
            power_key_display(0);
            power_rail_cut();
            power_key_state = PWR_KEY_ST_POWEROFF;
        }
        break;

    case PWR_KEY_ST_POWEROFF:
        /* PB7 已拉低：电池供电时电源轨掉电、芯片直接死在这里；
           USB 供电时等按键松手后回到 WAIT（保持关机，等下一次按键开机），
           不复位，避免复位后 setup_arch 把还按着的按键当成上电重新锁存 */
        if (!power_key_is_down()) {
            power_key_state = PWR_KEY_ST_WAIT;
        }
        break;
    }
}

void board_power_hold_init(void)
{
    /* 复位后 GPIO 输出状态会丢，PB7(PW_EN) 必须在最早阶段重新拉高：
       电池供电靠这路自锁，等按键/复位源判定再拉已经来不及。
       本次启动是否保持开机由 board_init 的 power_key_boot_decide() 决定：
       - 冷上电且没按键（USB 插电）：交给 WAIT 状态机释放 PB7 关机
       - 按键冷启动 / OTA、WDT 热复位：保持供电 */
    gpio_direction_output(IO_PORTB_07, 1);
    power_key_boot_latched = 1;
}

/* 判断本次启动能否直接进入运行态（不要求长按 3s / 等画面确认）。
   OTA 重启标记写在 VM 里，不依赖 P33 复位源解码（setup_arch 早期读不可靠）；
   复位源 SOFT/WDT 只做兜底。
   必须等系统初始化完成（app_main）再调用：此时 VM/文件系统才可用。 */
void power_key_boot_decide(void)
{
    u32 magic = 0;
    int warm = 0;

    if (power_key_boot_decided) {
        return;
    }
    power_key_boot_decided = 1;

    if (syscfg_read(VM_STORY_OTA_REBOOT_INDEX, &magic, sizeof(magic)) ==
        (int)sizeof(magic) && magic == VM_STORY_OTA_REBOOT_MAGIC) {
        magic = 0;
        syscfg_write(VM_STORY_OTA_REBOOT_INDEX, &magic, sizeof(magic));
        warm = 1;
        printf("STORY_BRINGUP: OTA reboot flag, keep power\r\n");
    }

    if (!warm) {
        int rst = system_reset_reason_get();

        printf("STORY_BRINGUP: boot rst=0x%x\r\n", rst);
        if (rst & (SYS_RST_SOFT | SYS_RST_WDT)) {
            warm = 1;
        }
    }

    if (warm) {
        PWR_CTL(1);
        power_key_boot_latched = 0;
        power_key_state = PWR_KEY_ST_RUNNING;
        power_battery_grace_reset();
        /* ADC 首轮有效采样前是占位值(1)，会误判为按下；等采样有效后再判松手 */
        power_key_wait_release = 1;
        power_key_low_active = 0;
    }
}
#endif

void board_early_init()
{
#ifdef CONFIG_AUDIO_ENABLE
    /* 原厂 SDK 默认无条件执行；bring-up 阶段曾跳过，导致 MIC ADC 在
       DAC 解码器先打开的场景下采到全零。音频已启用，恢复早期初始化。 */
    dac_early_init(0, dac_data.differ_output ? (dac_data.ch_num > 1 ? 0xf : 0x3): dac_data.hw_channel, 1000);
#endif
#ifndef SD_PW_EN_LEVEL
#define SD_PW_EN_LEVEL 1
#endif
    /* SD 卡电源 SD_PW_EN_IC = PA4，低有效（SD_PW_EN_LEVEL=0 供电） */
    gpio_direction_output(IO_PORTA_04, SD_PW_EN_LEVEL);
    mdelay(10);
    printf("SD: PW_EN PA4=%d (level=%d)\n", gpio_read(IO_PORTA_04), SD_PW_EN_LEVEL);
    devices_init();
}

#if defined(CONFIG_BOARD_7912AB)
#define STORY_CHG_DETECT_IO     IO_PORTB_03     /* SoC pin19 CHR_PG */
#ifndef TCFG_STORY_CHG_ACTIVE_LEVEL
#define TCFG_STORY_CHG_ACTIVE_LEVEL 0
#endif

static void story_charge_detect_init(void)
{
    gpio_direction_input(STORY_CHG_DETECT_IO);
    gpio_set_die(STORY_CHG_DETECT_IO, 1);
    gpio_set_pull_up(STORY_CHG_DETECT_IO, 1);
    gpio_set_pull_down(STORY_CHG_DETECT_IO, 0);
    printf("STORY_CHG: detect pin PB3 init, level=%d active_level=%d\n",
           gpio_read(STORY_CHG_DETECT_IO), TCFG_STORY_CHG_ACTIVE_LEVEL);
}

int board_charge_detected(void)
{
    int level = gpio_read(STORY_CHG_DETECT_IO) ? 1 : 0;
    return (level == TCFG_STORY_CHG_ACTIVE_LEVEL) ? 1 : 0;
}
#endif

void board_init()
{
    board_power_init();
#if defined(CONFIG_BOARD_7912AB)
    story_charge_detect_init();
#endif

#ifdef CONFIG_STORY_BRINGUP
    power_key_init();
    /* OTA 用软关机+定时唤醒代替 system_reset：覆盖默认软关机回调，
       让 PB7(PW_EN) 在软关机期间保持输出高，电池供电不断 */
    power_set_callback(TCFG_LOWPOWER_LOWPOWER_SEL, sleep_enter_callback,
                       sleep_exit_callback, board_set_soft_poweroff_ota);
#ifdef CONFIG_RTC_ENABLE
    /* bringup 分支原先跳过了 RTC 初始化：联网后的 NTP 时间无法落到 RTC，
       time() 一直是 SDK 编译时间，京东鉴权的时间戳签名会失败（code 1003） */
    rtc_early_init();
#endif
    /* 首读必然是 adc_add_sample_ch() 的占位值 1，扫描完成后才会变成实测值 */
    printf("STORY_BRINGUP: KEY_ADC=%d (1=扫描未完成)\r\n", power_key_adc_value());
#if defined(CONFIG_STORY_AUDIO_TEST) && defined(CONFIG_AUDIO_ENABLE)
    printf("STORY_BRINGUP: DAC mute port=%d val=%d auto=%d\r\n",
           dac_data.pa_mute_port, dac_data.pa_mute_value, dac_data.pa_auto_mute);
#endif

    /* 不阻塞：3s 长按/1s 关机判定放到 10ms 定时器里，
       board_init 立即返回，app_main 的心跳照常起来。
       定时器里每 500ms 打印一次 ADC，串口可以直接看到按键状态机在跑 */
    sys_timer_add(NULL, power_key_scan, PWR_KEY_SCAN_MS);
    /* 低电量保护：20% 未充电自动关机；低电开机 1 分钟后仍未充电关机 */
    sys_timer_add(NULL, power_battery_scan, 1000);
    return;
#endif

#ifdef CONFIG_RTC_ENABLE
    rtc_early_init();
#endif
#if TCFG_ADKEY_ENABLE || (defined CONFIG_BT_ENABLE || defined CONFIG_WIFI_ENABLE)
    adc_init();
#endif
    key_driver_init();
#ifdef CONFIG_AUTO_SHUTDOWN_ENABLE
    sys_power_init();
#endif
#ifdef CONFIG_BT_ENABLE
    void cfg_file_parse(void);
    cfg_file_parse();
#endif
}

#if defined(CONFIG_BOARD_7912AB)
/* 锂电池电压 -> 电量百分比（bat_val 单位 10mV）。
   线性 3.3~4.2V 映射会明显偏离锂电放电曲线（3.7V 在线性表里是 44%，
   实际约 20~30%），这里按典型 4.2V 锂电 OCV 曲线分段线性插值。 */
u8 remap_calculate_vbat_percent(u16 bat_val)
{
    static const u16 curve[][2] = {
        {330, 0},  {340, 2},  {350, 5},  {360, 10}, {370, 18}, {375, 24},
        {380, 31}, {385, 39}, {390, 47}, {395, 55}, {400, 63}, {405, 71},
        {410, 80}, {415, 89}, {420, 100},
    };
    const u8 n = (u8)(sizeof(curve) / sizeof(curve[0]));

    if (bat_val <= curve[0][0]) return 0;
    if (bat_val >= curve[n - 1][0]) return 100;

    for(u8 i = 1; i < n; i++) {
        if(bat_val <= curve[i][0]) {
            u16 v0 = curve[i - 1][0], v1 = curve[i][0];
            u16 p0 = curve[i - 1][1], p1 = curve[i][1];
            return (u8)(p0 + (u32)(bat_val - v0) * (p1 - p0) / (v1 - v0));
        }
    }
    return 100;
}
#endif

#endif
