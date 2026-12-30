// SPDX-License-Identifier: MIT
/**
 * SD 卡媒体服务（7912AB 故事机）：
 *   - 开机延时给 TF 卡上电（PA4 低有效）并挂载 sd0
 *   - 扫描 SD 卡 photo/ 下的图片、music/ 下的 mp3
 *   - 图片解码：JPG/JPEG、PNG、BMP、GIF（首帧）-> LVGL RGB565
 *   - 本地 mp3 播放（audio_server dec）
 *
 * 注意：SD 卡在 board_early_init 阶段保持断电（PA4 高），必须等系统
 * 启动稳定后再由 sd_media_boot_init() 拉低上电；否则早期挂载会异常。
 */
#ifndef SD_MEDIA_H
#define SD_MEDIA_H

#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SD_MEDIA_PHOTO_DIR      "photo"
#define SD_MEDIA_MUSIC_DIR      "music"

#define SD_MEDIA_MAX_PHOTOS     24
#define SD_MEDIA_MAX_MUSIC      32
#define SD_MEDIA_NAME_LEN       128

#define SD_MEDIA_BROWSE_MAX     40
#define SD_MEDIA_BROWSE_NAME_LEN 128

#define SD_MEDIA_KIND_UNKNOWN   0
#define SD_MEDIA_KIND_JPG       1
#define SD_MEDIA_KIND_PNG       2
#define SD_MEDIA_KIND_BMP       3
#define SD_MEDIA_KIND_GIF       4

typedef struct {
    char     name[SD_MEDIA_NAME_LEN];   /* UTF-8 文件名（已去扩展名，用于显示） */
    char     key[SD_MEDIA_NAME_LEN];    /* UTF-8 完整文件名（用于掉电记忆匹配） */
    char     rel[SD_MEDIA_NAME_LEN * 2];/* 相对 storage/sd0/C 的路径（photo/xxx.jpg） */
    uint32_t size;
    uint16_t scan_idx;                  /* fselect(FSEL_BY_NUMBER) 用的原始序号 */
    uint8_t  kind;
} sd_media_file_t;

/* 开机延时后调用：PA4 拉低上电 + dev_manager_init 挂载 sd0（阻塞到挂载结果） */
void sd_media_boot_init(void);
/* 卡是否已挂载可读 */
int  sd_media_ready(void);
/* 息屏省电：停 SD 播放、释放扫描句柄、卸载 sd0 并拉高 PA4 断电。
   之后 sd_media_ready() 返回 0；首次扫描/浏览/reprobe 会自动重新上电挂载。 */
void sd_media_power_off(void);
int  sd_media_is_powered_off(void);
int  sd_media_is_reprobe_busy(void);
int  sd_media_is_accessible(void);   /* 1=当前可做 SD 文件 IO（未断电且不在 reprobe 中） */

/* 扫描/刷新文件列表，返回文件数（<=0 表示无文件或卡未就绪） */
int  sd_media_scan_photos(void);
int  sd_media_scan_music(void);
int  sd_media_photo_count(void);
int  sd_media_music_count(void);
const sd_media_file_t *sd_media_photo_get(int idx);
const sd_media_file_t *sd_media_music_get(int idx);

/* SD 卡目录浏览（供“SD卡”文件列表页）：rel_path 为空表示根目录；
   out 按“目录在前、文件在后”排序返回条目数 */
typedef struct {
    char     name[SD_MEDIA_BROWSE_NAME_LEN];
    uint32_t size;
    uint8_t  is_dir;
} sd_media_dir_entry_t;
int  sd_media_browse(const char *rel_path, sd_media_dir_entry_t *out, int max);

/* 把第 idx 张图片解码到 dst（dst_w x dst_h，居中裁剪铺满） */
int  sd_media_photo_decode(int idx, lv_color_t *dst, int dst_w, int dst_h);
/* 读取第 idx 张图片原始文件字节（GIF 动图背景用；尾部额外补 1KB 零防越界） */
int  sd_media_photo_read_raw(int idx, uint8_t **out_buf, uint32_t *out_size, uint32_t max_size);

/* 异步解码用文件句柄（打开/解码/关闭分开，便于后台线程工作，不占用 UI 线程） */
void *sd_media_photo_open_idx(int idx);
void *sd_media_photo_open_path(const char *rel_path);
int   sd_media_photo_decode_fh(void *fh, lv_color_t *dst, int dw, int dh);
void  sd_media_photo_close_fh(void *fh);

/* 仅解 JPEG 内嵌 EXIF 缩略图（不读整张图，速度快）；成功返回 0，无缩略图/非 JPEG 返回 <0 */
int  sd_media_photo_decode_exif_thumb_idx(int idx, lv_color_t *dst, int dw, int dh);
int  sd_media_photo_decode_exif_thumb_path(const char *rel_path, lv_color_t *dst, int dw, int dh);

/* 任意相对路径（相对 storage/sd0/C）访问：供「SD卡」文件列表点击文件用 */
uint8_t sd_media_path_image_kind(const char *rel_path);
int  sd_media_photo_decode_path(const char *rel_path, lv_color_t *dst, int dst_w, int dst_h);
int  sd_media_photo_read_raw_path(const char *rel_path, uint8_t **out_buf,
                                  uint32_t *out_size, uint32_t max_size);

/* 读取文本文件（相对 storage/sd0/C 路径）成 UTF-8 字符串（malloc 分配，调用方 free）。
   自动识别 UTF-8(BOM)/UTF-16LE/BE(BOM 或启发式)/GBK(CP936)，并规范换行/制表符；
   最多读取约 32KB，截断时末尾加提示。返回 0 成功；-1 失败。 */
int  sd_media_read_text(const char *rel_path, char **out_utf8);

/* 热插拔轮询（LVGL 任务周期调用）：返回 1=卡拔出 2=卡插入/重新挂载 0=无变化 */
int  sd_media_poll(void);
/* 强制重新探测 SD 卡（卸载+断电重上电+重新挂载，带节流）：0=成功 -1=失败/太频繁 */
int  sd_media_reprobe(void);

/* ---------------- mp3 播放（music/ 目录） ---------------- */
int  sd_music_play(int index);
int  sd_music_play_path(const char *rel_path);  /* 按路径播放（SD卡文件列表点击 mp3） */
int  sd_music_set_playing(int play);     /* 1=播放 0=暂停 */
int  sd_music_next(void);
int  sd_music_prev(void);
void sd_music_stop(void);
void sd_music_release(void);             /* 停止并关闭 audio_server dec 句柄（息屏/断电用） */
/* 周期调用（LVGL 任务）：处理一曲播完后的自动下一首 */
void sd_music_poll(void);
int  sd_music_active(void);              /* 有已打开的文件（含暂停） */
int  sd_music_is_playing(void);
int  sd_music_position(void);            /* 秒 */
int  sd_music_duration(void);            /* 秒，0=未知 */
int  sd_music_current_index(void);
const char *sd_music_current_name(void);
void sd_music_set_volume(int vol);       /* 0..100 */

#ifdef __cplusplus
}
#endif

#endif /* SD_MEDIA_H */
