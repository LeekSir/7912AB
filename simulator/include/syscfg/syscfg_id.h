#ifndef SIM_SYSCFG_ID_H
#define SIM_SYSCFG_ID_H

#include "../sim_sdk.h"

#ifndef NETWORK_SSID_INFO_CNT
#define NETWORK_SSID_INFO_CNT       6
#endif
#define WIFI_STA_INFO_IDX_START     180
#define WIFI_STA_INFO_IDX_END       (WIFI_STA_INFO_IDX_START + NETWORK_SSID_INFO_CNT)
#define VM_STORY_WIFI_RECONFIG_INDEX 172
#define VM_STORY_BG_INDEX          173
#define VM_STORY_BG_SD_INDEX       174
#define VM_STORY_ALARM_INDEX       175
#define CFG_MUSIC_VOL               83
#define CFG_BT_MAC_ADDR             102

int syscfg_read(u16 id, void *buf, u16 len);
int syscfg_write(u16 id, void *buf, u16 len);

#endif /* SIM_SYSCFG_ID_H */
