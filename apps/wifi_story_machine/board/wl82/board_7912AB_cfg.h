#ifndef CONFIG_BOARD_7912AB_CFG_H
#define CONFIG_BOARD_7912AB_CFG_H

#ifdef CONFIG_BOARD_7912AB

#define __FLASH_SIZE__    (8 * 1024 * 1024)
#define __SDRAM_SIZE__    (8 * 1024 * 1024)

#define CONFIG_ALL_USB_ENABLE

//7911B
#include "board_7911B_develop_cfg.h"
#include "board_7911B_dui_cfg.h"

/* 7912AB 故事机不使用思必驰 DUI 云平台：
 * board_7911B_dui_cfg.h 在 CONFIG_BOARD_DUI 下会定义 CONFIG_DUI_SDK_ENABLE，
 * 从而编译 app_music_dui.c 并启动 libdui 的 ai_server / IoT MQTT
 * （连 iot-hub.duiopen.com，硬编码 topic/apikey，且 uid 为空会每 500ms
 *  重连一次、疯狂打印 MQTTConnect success / password 日志）。
 * 本项目语音走 story_voice（豆包/千问/京东），音乐走 app_music.c，
 * 因此这里只关掉 DUI SDK，保留该板级头里的 MIC/SD/IO 等配置。 */
#undef CONFIG_DUI_SDK_ENABLE

/* WB-AC79-01 原理图（7912AB 故事机）修正：
   - 功放 mute = AMP_MUTE_OUT = SoC pin18 = PB5（AC7912A datasheet：
     pin18 PB5 = PLNK0_DAT1/PLNK1_DAT1/SPI1_DIA/FPIN2/CAP0；PB3 是 pin19 CHR_PG）
   - 功放 SD 极性：低 = 输出使能，高 = 切断（mute 电平 = 1）
   - 3V3_M 由 4V2_SUB 经 RD36 10K 上拉常开，没有 MCU 控制脚；
     PA9 实际是 SD0_DAT0，不能当 VCC33 控制脚 */
#undef TCFG_DAC_MUTE_PORT
#define TCFG_DAC_MUTE_PORT      IO_PORTB_05
#undef TCFG_DAC_MUTE_VALUE
#define TCFG_DAC_MUTE_VALUE     1
#undef PORT_VCC33_CTRL_IO

/* SD 卡电源：SD_PW_EN_IC = PA4，低电平给 TF 卡供电（高电平时卡不上电，
   旧卡仅靠 I/O 寄生半应答、新卡完全无响应）。
   注意：开机 early init 阶段先保持高，等系统启动后再拉低；提前拉低会在
   开机 0.44s 触发早期 SD 事件挂载，日志停在容量识别后不再继续。 */
#undef SD_PW_EN_LEVEL
#define SD_PW_EN_LEVEL          1

/* SD0 组修正：本板 SD0 接 PA5..PA10，按 SDK 组表属于 B 组
     cmd=PA7  clk=PA8  dat0=PA9  dat1=PA10  dat2=PA5  dat3=PA6
   原理图确认 PA9=SD0_DAT0；D 组(PC5..PC10)是开发板/摄像头参考板的接法，
   本板未接，之前选 D 导致 CMD1/CMD8/CMD55 全部无响应。
   1 线模式只用 CMD/CLK/DAT0 = PA7/PA8/PA9。 */
#undef TCFG_SD_PORTS
#define TCFG_SD_PORTS           'B'
/* 卡检测改用命令检测：本板 SD 座没有把卡检测开关接到 CLK，用 SD_CLK_DECT
   时 CLK(PA8) 读为低，probe 还没发命令就判“无卡”(sd add fail)。
   SD_CMD_DECT 恒为“有卡”，靠 CMD0/CMD8/ACMD41 的应答判断，和已验证的
   wifi_camera DEVELOP 板一致。 */
#undef TCFG_SD_DET_MODE
#define TCFG_SD_DET_MODE        SD_CMD_DECT

/* 板上 MIC：MIC0 差分（PA1/PA2）为主 mic；MIC1 差分（PH8/PH9）是功放回采 AEC，
   没有 MIC2。AISP 单麦打断唤醒使用 MIC0 主麦 + MIC1 回采做 AEC 参考。 */
#undef TCFG_MIC_CHANNEL_MAP
#undef TCFG_MIC_CHANNEL_NUM
#define TCFG_MIC_CHANNEL_MAP    (LADC_CH_MIC0_P_N | LADC_CH_MIC1_P_N)
#define TCFG_MIC_CHANNEL_NUM    2
#define CONFIG_AISP_DUAL_MIC_ALGORITHM 0    /* 本板只有 1 个主麦，走单麦打断唤醒 */
#undef CONFIG_AISP_LINEIN_ADC_CHANNEL
#define CONFIG_AISP_LINEIN_ADC_CHANNEL 1    /* MIC1(PH8/PH9) 差分回采作 AEC 参考 */

/* 阶段3：NT1137G0020-V2 屏，240x296，JD9853（ST7789 兼容），4L1P SPI
   - 触摸靶测试：面板原生竖屏 240x296，5 个靶环全部可见，触摸 1:1 便于标定
   - DUI 故事机 UI：横屏 320x240（MADCTL 0x60，面板实际可见 296x240，右侧 24 列不可见）
   注：本文件在 app_config.h 之前展开，不能判断 CONFIG_STORY_UI_TOUCH_TARGET，
       故单独用 CONFIG_STORY_TOUCH_TEST_NATIVE_PORTRAIT 控制。 */
#define CONFIG_STORY_TOUCH_TEST_NATIVE_PORTRAIT  1

#if CONFIG_STORY_TOUCH_TEST_NATIVE_PORTRAIT
#define LCD_W                   240
#define LCD_H                   296
#else
#define LCD_W                   320
#define LCD_H                   240
#endif

/* LVGL 横屏：LVGL 逻辑分辨率 296x240，但面板保持原生竖屏 MADCTL 0x00 扫描；
   lv_port_disp.c 在 flush 时把横屏脏行带转置成原生 240x296 再按行推送，
   写入顺序与面板栅极扫描一致，TE 同步才能消除撕裂（MADCTL MV 硬件横屏会交叉扫描）。
   LCD_W/LCD_H 保持面板原生 240x296（触摸标定/驱动仍用原生坐标）。 */
#define CONFIG_STORY_LCD_LANDSCAPE               1

/* 充电检测：SoC pin19 = PB3 = CHR_PG（充电管理芯片状态脚）。
   先按常见开漏输出、低电平=充电中尝试；若插拔表现相反，
   把 TCFG_STORY_CHG_ACTIVE_LEVEL 改成 1 即可（板级会开内部上拉）。 */
#define TCFG_STORY_CHG_ACTIVE_LEVEL              0

/* SPT5113C 触摸坐标映射：默认按原厂屏幕坐标。
   实测 raw 为 12bit 时把 RAW_MAX 改成 4096；方向不对时改 SWAP/INVERT。 */
#define SPT_RAW_MAX_X           LCD_W
#define SPT_RAW_MAX_Y           LCD_H
#define SPT_TOUCH_SWAP_XY       0
#define SPT_TOUCH_INVERT_X      0
#define SPT_TOUCH_INVERT_Y      0

#ifdef CONFIG_BOARD_MUTEX
#error "board config can not enable at the same time, just select one!!!"
#else
#define CONFIG_BOARD_MUTEX
#endif

#endif

#endif
