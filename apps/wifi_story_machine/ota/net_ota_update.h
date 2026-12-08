#ifndef _NET_OTA_UPDATE_H_
#define _NET_OTA_UPDATE_H_

#include "typedef.h"

enum {
    NET_OTA_STATE_IDLE = 0,
    NET_OTA_STATE_DOWNLOADING,
    NET_OTA_STATE_DONE,     /* 已交给 uboot，即将复位 */
    NET_OTA_STATE_FAIL,
    NET_OTA_STATE_SAME,     /* 服务器固件与本机相同，无需升级（非失败） */
};

/*
 * 启动网络 OTA：从 url 直链拉取 UFW，走单备份 NET_UFW_UPDATA 升级。
 * 升级前会从 URL 文件名解析版本（WB-AC79-01_R01_YYMMDDHHMM.ufw），
 * 与 VM 中保存的当前版本比较，服务器版本更旧则拒绝。
 * 返回 0 成功启动；<0 失败：
 *   -1 正在升级、-2 未连网、-3 URL 为空、-4 线程创建失败、
 *   -5 服务器版本比当前旧、-6 URL 文件名无版本号、-7 本机版本未配置、
 *   -8 latest.txt 清单获取/解析失败。
 * 升级成功后会写 VM 并复位，由 uboot 收尾，本函数不返回。
 */
int net_ota_update_start(const char *url);

/* UI 轮询用：取当前状态/进度/错误码 */
void net_ota_update_get_status(u8 *state, u8 *percent, int *err);

int net_ota_update_busy(void);

/* 失败提示显示完后清回 IDLE，允许用户再次点升级 */
void net_ota_update_reset(void);

#endif
