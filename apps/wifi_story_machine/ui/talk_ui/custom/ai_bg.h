// SPDX-License-Identifier: MIT
/**
 * 主页 AI 表情动态背景（AIBG 紧凑动画格式）
 *
 * 资源放在 UI 资源包（flash UIPACKRES）：
 *   mnt/sdfile/EXT_RESERVED/uipackres/ui/bg_cat.bg   星光猫
 *   mnt/sdfile/EXT_RESERVED/uipackres/ui/bg_dog.bg   蜜桃犬
 *   mnt/sdfile/EXT_RESERVED/uipackres/ui/bg_rab.bg   薄荷兔
 * 由 ui_project/GIF/gen_ai_face_bg.py 生成。
 *
 * 后期扩展 SD 卡图片/GIF：在 ai_bg.c 的 load 分派里按扩展名/文件头接入新的
 * 解码器即可，上层（相册/主页）接口不变。
 */
#ifndef AI_BG_H
#define AI_BG_H

#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AI_BG_OFF        0
#define AI_BG_CAT        1
#define AI_BG_DOG        2
#define AI_BG_RAB        3
#define AI_BG_BUILTIN_CNT 4
#define AI_BG_SD         0xFE   /* SD 卡静态照片背景（掉电记忆文件名） */

#define AI_BG_THUMB_W    84
#define AI_BG_THUMB_H    68

int  ai_bg_init(lv_obj_t *parent);          /* 在主页创建背景层（放在最底层） */
uint8_t ai_bg_current(void);                   /* 当前选择（AI_BG_*），掉电保持 */
int  ai_bg_select(uint8_t id);                   /* 切换内置背景并保存，0=关闭 */
const char *ai_bg_name(uint8_t id);              /* 显示名称 */
const lv_img_dsc_t *ai_bg_thumb(uint8_t id);     /* 内置背景缩略图（懒加载，NULL=不可用） */

void ai_bg_resume(void);                    /* 主页显示时恢复动画 */
void ai_bg_pause(void);                     /* 离开主页/息屏时暂停，省 CPU/总线 */

/* 后期 SD：从任意路径加载 AIBG 文件（目前先提供底层入口，不做持久化） */
int  ai_bg_set_from_file(const char *path);

/* SD 静态照片背景：pixels 为 296x240 RGB565。
   sd_key 非空时把文件名写入 VM 掉电保持；开机恢复时传 NULL 不覆盖记忆。 */
int  ai_bg_set_static_image(const lv_color_t *pixels, const char *sd_key);
/* SD 卡 GIF 动图背景：data 需为 malloc 分配（尾部带 1KB 零填充）；成功时接管所有权 */
int  ai_bg_set_gif_data(uint8_t *data, uint32_t size, const char *sd_key);
int  ai_bg_sd_pending(void);    /* 1=开机待恢复 SD 背景 */
void ai_bg_sd_fail(void);       /* 恢复失败 -> 退回原表盘 */
void ai_bg_set_dim_opa(uint8_t opa);    /* 亮度遮罩 alpha（0~255）变化时同步给 GIF 抖动 */

#ifdef __cplusplus
}
#endif

#endif /* AI_BG_H */
