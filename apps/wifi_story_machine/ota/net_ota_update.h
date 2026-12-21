#ifndef _NET_OTA_UPDATE_H_
#define _NET_OTA_UPDATE_H_

#include "typedef.h"

/* 下载/升级状态（旧豆包页 + 新升级页共用） */
enum {
    NET_OTA_STATE_IDLE = 0,
    NET_OTA_STATE_DOWNLOADING,
    NET_OTA_STATE_DONE,     /* 升级包已写入，等待 uboot/自动重启 */
    NET_OTA_STATE_FAIL,
    NET_OTA_STATE_SAME,     /* 服务器固件与本机相同，无需升级（非失败） */
};

/* 检查更新状态（新升级页：先异步检查版本，再按需启动下载） */
enum {
    NET_OTA_CHECK_IDLE = 0,
    NET_OTA_CHECK_BUSY,
    NET_OTA_CHECK_AVAILABLE,    /* app 或 app+UI 资源可升级 */
    NET_OTA_CHECK_SAME,         /* 服务器版本 == 当前版本 */
    NET_OTA_CHECK_OLDER,        /* 服务器版本 < 当前版本 */
    NET_OTA_CHECK_FAIL,
    NET_OTA_CHECK_AVAILABLE_UI, /* app 已是最新，仅界面资源（UIPACKRES）有更新 */
};

/* 当前运行固件版本（YYMMDDHHMM）；未注入时尝试读 VM，最后返回 "" */
const char *net_ota_get_current_version(void);

/*
 * 异步检查更新：拉取 CONFIG_OTA_FW_URL 清单（或直链解析文件名），
 * 比较服务器版本与当前版本。返回 0 表示检查线程已启动，
 * 之后用 net_ota_get_check_status() 轮询；<0 为立即失败：
 *   -1 正在升级/检查中、-2 未连网、-3 URL 为空、-4 线程创建失败、
 *   -7 本机版本未配置。
 */
int net_ota_check_latest(void);
void net_ota_get_check_status(u8 *state, int *err, char *server_ver, int server_ver_size);
void net_ota_check_reset(void);

/*
 * 用检查成功后的固件 URL 启动下载（双备份下由 get_update_data 写另一 bank），
 * 返回 0 已启动；<0：-1 忙、-2 未连网、-3 无固件地址、-4 线程失败、
 * -9 当前没有可升级版本（未检查或已是最新）。
 */
int net_ota_update_download(void);

/*
 * 兼容旧豆包页：同步拉清单/校验版本后直接启动下载。
 * 升级前会从 URL 文件名解析版本（WB-AC79-01_R01_YYMMDDHHMM.ufw），
 * 与当前版本比较，服务器版本更旧则拒绝。
 * 返回 0 成功启动；<0 失败：
 *   -1 正在升级、-2 未连网、-3 URL 为空、-4 线程创建失败、
 *   -5 服务器版本比当前旧、-6 URL 文件名无版本号、-7 本机版本未配置、
 *   -8 latest.txt 清单获取/解析失败。
 */
int net_ota_update_start(const char *url);

/* UI 轮询下载/升级状态：state 取 NET_OTA_STATE_*，percent 0..100，err 为错误码 */
void net_ota_update_get_status(u8 *state, u8 *percent, int *err);

int net_ota_update_busy(void);

/* 失败/已是最新提示显示完后清回 IDLE，允许用户再次点升级 */
void net_ota_update_reset(void);

/* 上次运行固件版本与本机当前版本不同（刚通过 OTA 升级上来）时返回 1；
   用于升级后首次联网自动检查是否需要补下界面资源。 */
int net_ota_was_just_upgraded(void);

#endif
