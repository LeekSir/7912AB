// SPDX-License-Identifier: MIT
/**
 * 主页 AI 表情动态背景（AIBG v2 紧凑动画）实现
 *
 * 文件格式见 ui_project/GIF/gen_ai_face_bg.py 顶部注释：
 *   42 字节头 + 调色板(RGB888) + 帧延时 + 缩略图 + zlib(raw: frame0+增量命令流)。
 * 加载时一次性把 zlib 负载解压到 SDRAM，播放时只解码增量像素并刷脏矩形；
 * 只在表盘首页可见时运行，尽量不抢占 LVGL / 语音 / 网络任务的 CPU 与总线。
 */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"

#define BOOL_DEFINE_CONFLICT
#include "system/includes.h"
#include "syscfg/syscfg_id.h"
#include "zliblite/zlib.h"
#include "ai_bg.h"
#if LV_USE_GIF
#include "src/extra/libs/gif/gifdec.h"
#endif

#define AIBG_W              296
#define AIBG_H              240
#define AIBG_HDR_LEN        42
#define AIBG_VERSION        2
#define AIBG_MAX_COLORS     256
#define AIBG_MAX_FRAMES     256
#define AIBG_MAX_FILE_SIZE  (512 * 1024)
#define AIBG_TIMER_MS       5

#define AI_BG_RES_ROOT      "mnt/sdfile/EXT_RESERVED/uipackres/ui/"

static const char *const k_paths[AI_BG_BUILTIN_CNT] = {
    NULL,
    AI_BG_RES_ROOT "bg_cat.bg",
    AI_BG_RES_ROOT "bg_dog.bg",
    AI_BG_RES_ROOT "bg_rab.bg",
};

static const char *const k_names[AI_BG_BUILTIN_CNT] = {
    "原表盘",
    "星光猫",
    "蜜桃犬",
    "薄荷兔",
};

typedef struct {
    u8 bits;
    u8 colors;
    u16 w, h, frames;
    u16 thumb_w, thumb_h;
    u32 total_size;
    u32 thumb_off, thumb_size;
    u32 raw_size;
    u32 comp_off, comp_size;
    u32 frame0_size;
    u32 delta_cursor;
    u16 cur_frame;
    u32 next_ms;

    const u8 *frame0;
    lv_color_t pal[AIBG_MAX_COLORS];
    u16 delays[AIBG_MAX_FRAMES];

    u8 *raw;
    lv_color_t *fb;
    lv_img_dsc_t dsc;
    lv_obj_t *img;
    lv_timer_t *timer;
#if LV_USE_GIF
    gd_GIF *gif;            /* SD 卡 GIF 动图背景 */
    u8 *gif_data;
    u32 gif_next_ms;
    u16 gif_w, gif_h;
#endif
    bool active;
    bool sd_pending;        /* 开机待恢复 SD 照片背景 */
    u8 current;
    bool inited;
} ai_bg_ctx_t;

static ai_bg_ctx_t g_bg;

typedef struct {
    lv_img_dsc_t dsc;
    lv_color_t *buf;
    u8 state;       /* 0 未加载 1 成功 2 失败 */
} ai_thumb_t;

static ai_thumb_t g_thumbs[AI_BG_BUILTIN_CNT];

static inline u16 rd16(const u8 *p)
{
    return (u16)(p[0] | ((u16)p[1] << 8));
}

static inline u32 rd32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

/* 按位读取像素索引（LSB first；bits<=8） */
static inline u8 read_bits_at(const u8 *buf, u32 bitpos, u8 bits)
{
    u32 byte = bitpos >> 3;
    u32 sh = bitpos & 7;
    u32 v = buf[byte];
    if (sh + bits > 8) {
        v |= (u32)buf[byte + 1] << 8;
    }
    return (u8)((v >> sh) & ((1u << bits) - 1u));
}

static void *ai_bg_zalloc(void *opaque, unsigned int items, unsigned int size)
{
    (void)opaque;
    return malloc((size_t)items * size);
}

static void ai_bg_zfree(void *opaque, void *ptr)
{
    (void)opaque;
    free(ptr);
}

static int zlib_inflate_buf(const u8 *src, u32 src_len, u8 *dst, u32 dst_len)
{
    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    strm.zalloc = ai_bg_zalloc;
    strm.zfree = ai_bg_zfree;
    strm.opaque = NULL;
    if (inflateInit(&strm) != Z_OK) {
        return -1;
    }
    strm.next_in = (Bytef *)src;
    strm.avail_in = (uInt)src_len;
    strm.next_out = (Bytef *)dst;
    strm.avail_out = (uInt)dst_len;
    int ret = inflate(&strm, Z_FINISH);
    int out = (ret == Z_STREAM_END) ? (int)(dst_len - strm.avail_out) : -1;
    inflateEnd(&strm);
    return out;
}

/* 读取文件头并校验公共字段，返回 total_size */
static int parse_header(const u8 *hdr, u32 *out_total)
{
    if (memcmp(hdr, "AIBG", 4) != 0 || hdr[4] != AIBG_VERSION) {
        return -1;
    }
    u8 bits = hdr[5];
    u8 colors = hdr[6];
    u16 w = rd16(hdr + 8);
    u16 h = rd16(hdr + 10);
    u16 frames = rd16(hdr + 12);
    u16 tw = rd16(hdr + 14);
    u16 th = rd16(hdr + 16);
    u32 total = rd32(hdr + 18);
    u32 thumb_off = rd32(hdr + 22);
    u32 thumb_size = rd32(hdr + 26);
    u32 raw_size = rd32(hdr + 30);
    u32 comp_off = rd32(hdr + 34);
    u32 comp_size = rd32(hdr + 38);

    u32 f0_size = ((u32)w * h * bits + 7) / 8;
    u32 delays_off = AIBG_HDR_LEN + (u32)colors * 3;

    if (bits == 0 || bits > 8 || colors == 0 || colors > AIBG_MAX_COLORS ||
        w != AIBG_W || h != AIBG_H || frames == 0 || frames > AIBG_MAX_FRAMES ||
        tw != AI_BG_THUMB_W || th != AI_BG_THUMB_H ||
        thumb_off != delays_off + (u32)frames * 2 ||
        thumb_size != ((u32)tw * th * bits + 7) / 8 ||
        comp_off != thumb_off + thumb_size ||
        comp_size == 0 ||
        total != comp_off + comp_size ||
        total <= AIBG_HDR_LEN || total > AIBG_MAX_FILE_SIZE ||
        raw_size <= f0_size || raw_size > 1024 * 1024) {
        printf("AI_BG: bad hdr ver=%u bits=%u colors=%u %ux%u f=%u total=%u raw=%u\n",
               hdr[4], bits, colors, w, h, frames, total, raw_size);
        return -1;
    }
    *out_total = total;
    return 0;
}

static u8 *read_bg_file(const char *path, u32 *out_size)
{
    FILE *fp = fopen(path, "r");
    if (!fp) {
        printf("AI_BG: open %s fail\n", path);
        return NULL;
    }

    u8 hdr[AIBG_HDR_LEN];
    int n = fread(hdr, 1, sizeof(hdr), fp);
    u32 total = 0;
    if (n != (int)sizeof(hdr) || parse_header(hdr, &total) != 0) {
        printf("AI_BG: bad file %s (%d)\n", path, n);
        fclose(fp);
        return NULL;
    }

    u8 *blob = (u8 *)malloc(total);
    if (!blob) {
        printf("AI_BG: alloc %u fail\n", total);
        fclose(fp);
        return NULL;
    }
    memcpy(blob, hdr, sizeof(hdr));

    u32 rest = total - sizeof(hdr);
    u32 got = 0;
    while (got < rest) {
        int r = fread(blob + sizeof(hdr) + got, 1, rest - got, fp);
        if (r <= 0) {
            break;
        }
        got += (u32)r;
    }
    fclose(fp);
    if (got != rest) {
        printf("AI_BG: short read %u/%u\n", got, rest);
        free(blob);
        return NULL;
    }
    *out_size = total;
    return blob;
}

/* 校验 blob 并解压 raw payload；成功返回 raw 指针 */
static u8 *prepare_raw(const u8 *blob)
{
    u8 bits = blob[5];
    u8 colors = blob[6];
    u16 w = rd16(blob + 8);
    u16 h = rd16(blob + 10);
    u16 frames = rd16(blob + 12);
    u32 raw_size = rd32(blob + 30);
    u32 comp_off = rd32(blob + 34);
    u32 comp_size = rd32(blob + 38);

    u8 *raw = (u8 *)malloc(raw_size);
    if (!raw) {
        printf("AI_BG: raw alloc %u fail\n", raw_size);
        return NULL;
    }
    int out = zlib_inflate_buf(blob + comp_off, comp_size, raw, raw_size);
    if (out != (int)raw_size) {
        printf("AI_BG: inflate fail %d/%u\n", out, raw_size);
        free(raw);
        return NULL;
    }
    (void)bits; (void)colors; (void)w; (void)h; (void)frames;
    return raw;
}

/* 解析头/调色板/帧延时到 ctx；解析完调用方即可释放 blob（只保留 raw + delays），
   避免常驻一份 ~200KB 压缩包，切换时也不必同时持有新旧两份资源。 */
static void parse_ctx(ai_bg_ctx_t *b, const u8 *blob, u8 *raw, u8 cur_id)
{
    b->raw = raw;
    b->bits = blob[5];
    b->colors = blob[6];
    b->w = rd16(blob + 8);
    b->h = rd16(blob + 10);
    b->frames = rd16(blob + 12);
    b->thumb_w = rd16(blob + 14);
    b->thumb_h = rd16(blob + 16);
    b->total_size = rd32(blob + 18);
    b->thumb_off = rd32(blob + 22);
    b->thumb_size = rd32(blob + 26);
    b->raw_size = rd32(blob + 30);
    b->comp_off = rd32(blob + 34);
    b->comp_size = rd32(blob + 38);

    {
        const u8 *pal_rgb = blob + AIBG_HDR_LEN;
        const u8 *delays = pal_rgb + b->colors * 3;
        for (int i = 0; i < (int)b->colors; i++) {
            const u8 *c = pal_rgb + i * 3;
            b->pal[i] = lv_color_make(c[0], c[1], c[2]);
        }
        u16 n = b->frames;
        if (n > AIBG_MAX_FRAMES) n = AIBG_MAX_FRAMES;
        for (u16 i = 0; i < n; i++) {
            b->delays[i] = rd16(delays + (u32)i * 2);
        }
    }
    b->frame0 = raw;
    b->frame0_size = ((u32)b->w * b->h * b->bits + 7) / 8;
    b->delta_cursor = b->frame0_size;
    b->cur_frame = 0;
    b->current = cur_id;
}

static inline u16 frame_delay(const ai_bg_ctx_t *b, u16 idx)
{
    u16 d = (idx < b->frames) ? b->delays[idx] : 0;
    return d ? d : 70;
}

static void mark_dirty(lv_area_t *a, lv_coord_t x1, lv_coord_t y1,
                       lv_coord_t x2, lv_coord_t y2)
{
    if (x1 < a->x1) a->x1 = x1;
    if (y1 < a->y1) a->y1 = y1;
    if (x2 > a->x2) a->x2 = x2;
    if (y2 > a->y2) a->y2 = y2;
}

static void invalidate_bg(ai_bg_ctx_t *b, const lv_area_t *a)
{
    if (b->img && a->x2 >= a->x1 && a->y2 >= a->y1) {
        lv_obj_invalidate_area(b->img, a);
    }
}

/* 整帧：第 0 帧 / 循环回绕 */
static void apply_frame0(ai_bg_ctx_t *b, bool track)
{
    const u32 N = (u32)b->w * b->h;
    lv_area_t dirty = { AIBG_W, AIBG_H, -1, -1 };
    u32 bitpos = 0;
    for (u32 pos = 0; pos < N; pos++) {
        u8 idx = read_bits_at(b->frame0, bitpos, b->bits);
        bitpos += b->bits;
        lv_color_t c = b->pal[idx];
        if (track && b->fb[pos].full != c.full) {
            lv_coord_t x = (lv_coord_t)(pos % b->w);
            lv_coord_t y = (lv_coord_t)(pos / b->w);
            mark_dirty(&dirty, x, y, x, y);
        }
        b->fb[pos] = c;
    }
    if (track) {
        invalidate_bg(b, &dirty);
    }
}

/* 增量帧：命令流解码并刷新脏矩形 */
static void apply_delta(ai_bg_ctx_t *b)
{
    const u8 *raw = b->raw;
    u32 p = b->delta_cursor;
    u32 pos = 0;
    const u32 N = (u32)b->w * b->h;
    lv_area_t dirty = { AIBG_W, AIBG_H, -1, -1 };

    while (p < b->raw_size) {
        u8 cmd = raw[p++];
        if (cmd == 0) {
            break;
        }
        if (cmd & 0x80) {
            pos += (u32)(cmd & 0x7F);
            continue;
        }
        u32 n = cmd;
        u32 nbytes = (n * b->bits + 7) / 8;
        if (p + nbytes > b->raw_size || pos + n > N) {
            printf("AI_BG: delta overflow p=%u pos=%u\n", p, pos);
            b->delta_cursor = b->raw_size;
            return;
        }
        u32 last = pos + n - 1;
        lv_coord_t x0 = (lv_coord_t)(pos % b->w);
        lv_coord_t y0 = (lv_coord_t)(pos / b->w);
        lv_coord_t x1 = (lv_coord_t)(last % b->w);
        lv_coord_t y1 = (lv_coord_t)(last / b->w);
        if (y0 == y1) {
            mark_dirty(&dirty, x0, y0, x1, y1);
        } else {
            mark_dirty(&dirty, 0, y0, b->w - 1, y1);
        }

        const u8 *src = raw + p;
        u32 bitpos = 0;
        for (u32 k = 0; k < n; k++) {
            u8 idx = read_bits_at(src, bitpos, b->bits);
            bitpos += b->bits;
            b->fb[pos + k] = b->pal[idx];
        }
        pos += n;
        p += nbytes;
    }
    b->delta_cursor = p;
    invalidate_bg(b, &dirty);
}

static void free_source(ai_bg_ctx_t *b)
{
    if (b->raw) {
        free(b->raw);
        b->raw = NULL;
    }
#if LV_USE_GIF
    if (b->gif) {
        gd_close_gif(b->gif);
        b->gif = NULL;
    }
    if (b->gif_data) {
        free(b->gif_data);
        b->gif_data = NULL;
    }
    b->gif_w = b->gif_h = 0;
#endif
}

#if LV_USE_GIF
static void gif_scale_to_fb(ai_bg_ctx_t *b, const u8 *canvas, int sw, int sh)
{
    int dw = AIBG_W, dh = AIBG_H;
    int crop_x = 0, crop_y = 0, crop_w = sw, crop_h = sh;
    if ((long long)sw * dh >= (long long)sh * dw) {
        crop_h = sh;
        crop_w = (int)(((long long)sh * dw) / dh);
        if (crop_w < 1) crop_w = 1;
        if (crop_w > sw) crop_w = sw;
        crop_x = (sw - crop_w) / 2;
    } else {
        crop_w = sw;
        crop_h = (int)(((long long)sw * dh) / dw);
        if (crop_h < 1) crop_h = 1;
        if (crop_h > sh) crop_h = sh;
        crop_y = (sh - crop_h) / 2;
    }
    for (int dy = 0; dy < dh; dy++) {
        int sy = crop_y + (int)(((long long)dy * crop_h) / dh);
        const u8 *srow = canvas + (u32)sy * (u32)sw * 3;
        lv_color_t *drow = b->fb + (u32)dy * dw;
        for (int dx = 0; dx < dw; dx++) {
            int sx = crop_x + (int)(((long long)dx * crop_w) / dw);
            const u8 *p = srow + (u32)sx * 3;
            lv_color_t c;
            c.full = (u16)(p[0] | ((u16)p[1] << 8));
            drow[dx] = c;
        }
    }
}
#endif

static void ai_bg_timer_cb(lv_timer_t *t)
{
    (void)t;
    ai_bg_ctx_t *b = &g_bg;
    if (!b->active || b->img == NULL) {
        return;
    }
#if LV_USE_GIF
    if (b->gif) {
        u32 now = lv_tick_get();
        if ((int32_t)(now - b->gif_next_ms) < 0) {
            return;
        }
        int has = gd_get_frame(b->gif);
        if (has <= 0) {
            gd_rewind(b->gif);
            has = gd_get_frame(b->gif);
        }
        if (has > 0) {
            gd_render_frame(b->gif, (u8 *)b->gif->canvas);
            gif_scale_to_fb(b, (const u8 *)b->gif->canvas, b->gif->width, b->gif->height);
            lv_obj_invalidate(b->img);
        }
        u16 delay = b->gif->gce.delay;
        if (delay == 0) delay = 10;
        b->gif_next_ms = now + (u32)delay * 10;
        return;
    }
#endif
    if (b->raw == NULL) {
        return;
    }
    u32 now = lv_tick_get();
    if ((int32_t)(now - b->next_ms) < 0) {
        return;
    }

    if ((u32)b->cur_frame + 1 < b->frames) {
        apply_delta(b);
        b->cur_frame++;
    } else {
        b->cur_frame = 0;
        b->delta_cursor = b->frame0_size;
        apply_frame0(b, true);
    }
    u16 d = frame_delay(b, b->cur_frame);
    b->next_ms += d;
    if ((int32_t)(now - b->next_ms) > (int32_t)(d * 2)) {
        /* 落后太多（如系统繁忙）不追帧，避免尖峰 */
        b->next_ms = now + d;
    }
}

/* 替换当前动画资源（不持久化）。成功返回 0 */
static int apply_blob(ai_bg_ctx_t *b, u8 *newblob, u8 cur_id)
{
    u32 total = 0;
    u8 *newraw;

    if (!newblob || b->fb == NULL) {
        free(newblob);
        return -1;
    }
    /* 先校验新文件头，再释放旧资源解压新 raw：避免新旧两份 raw 同时在堆上
       （新 255 色素材 raw 约 480~556KB，两份叠加容易 malloc 失败） */
    if (parse_header(newblob, &total) != 0) {
        free(newblob);
        return -1;
    }
    free_source(b);
    b->current = AI_BG_OFF;
    if (b->timer) lv_timer_pause(b->timer);
    if (b->img) {
        lv_obj_add_flag(b->img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(b->img);
    }

    newraw = prepare_raw(newblob);
    if (!newraw) {
        free(newblob);
        printf("AI_BG: prepare raw fail\n");
        return -1;
    }
    parse_ctx(b, newblob, newraw, cur_id);
    free(newblob);          /* blob 仅解析期需要；播放靠 raw + delays */

    apply_frame0(b, false);

    if (b->img) {
        lv_obj_clear_flag(b->img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(b->img);
    }
    if (b->active && b->timer) {
        b->next_ms = lv_tick_get() + frame_delay(b, 0);
        lv_timer_resume(b->timer);
    }
    return 0;
}

int ai_bg_init(lv_obj_t *parent)
{
    ai_bg_ctx_t *b = &g_bg;
    if (b->inited) {
        return 0;
    }
    memset(b, 0, sizeof(*b));
    b->current = 0xFF;

    b->fb = (lv_color_t *)malloc((size_t)AIBG_W * AIBG_H * sizeof(lv_color_t));
    if (b->fb == NULL) {
        printf("AI_BG: fb alloc fail\n");
        return -1;
    }
    memset(b->fb, 0, (size_t)AIBG_W * AIBG_H * sizeof(lv_color_t));

    b->dsc.header.always_zero = 0;
    b->dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    b->dsc.header.w = AIBG_W;
    b->dsc.header.h = AIBG_H;
    b->dsc.data_size = (uint32_t)AIBG_W * AIBG_H * sizeof(lv_color_t);
    b->dsc.data = (const uint8_t *)b->fb;

    b->img = lv_img_create(parent);
    lv_obj_clear_flag(b->img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(b->img, 0, 0);
    lv_img_set_src(b->img, &b->dsc);
    lv_obj_add_flag(b->img, LV_OBJ_FLAG_HIDDEN);

    b->timer = lv_timer_create(ai_bg_timer_cb, AIBG_TIMER_MS, NULL);
    if (b->timer) {
        lv_timer_pause(b->timer);
    }
    b->inited = true;

    u8 saved = 0xFF;
    int n = syscfg_read(VM_STORY_BG_INDEX, &saved, sizeof(saved));
    if (n != (int)sizeof(saved) || (saved >= AI_BG_BUILTIN_CNT && saved != AI_BG_SD)) {
        saved = AI_BG_OFF;      /* 默认保持原表盘；在相册里点选 GIF 后才启用 */
    }
    if (saved == AI_BG_SD) {
        /* SD 卡此时还没上电（3s 后才由 sd_media 初始化），先挂起；
           运行态保持原表盘（不遮住表盘），等 watch_ui 轮询到 SD 就绪后再解码恢复图片。
           VM 记忆保持不变，卡不在/解码失败也不会擦除用户设置。 */
        b->current = AI_BG_OFF;
        b->sd_pending = true;
        if (b->img) lv_obj_add_flag(b->img, LV_OBJ_FLAG_HIDDEN);
        printf("AI_BG: init img=%p saved=SD(pending)\n", b->img);
    } else {
        ai_bg_select(saved);
        printf("AI_BG: init img=%p saved=%u ok=%d\n", b->img, saved, b->raw != NULL);
    }
    return 0;
}

u8 ai_bg_current(void)
{
    return g_bg.inited ? g_bg.current : AI_BG_OFF;
}

const char *ai_bg_name(u8 id)
{
    if (id == AI_BG_SD) return "SD图片";
    return (id < AI_BG_BUILTIN_CNT) ? k_names[id] : "未知";
}

int ai_bg_select(u8 id)
{
    ai_bg_ctx_t *b = &g_bg;
    if (!b->inited || id >= AI_BG_BUILTIN_CNT) {
        return -1;
    }
    if (id == b->current) {
        if (id == AI_BG_OFF) {
            /* 挂起的 SD 背景恢复失败时运行态是原表盘，但 VM 仍记着 SD；
               用户在相册明确点「原表盘」时要把它覆盖掉 */
            u8 saved = 0xFF;
            b->sd_pending = false;
            if (syscfg_read(VM_STORY_BG_INDEX, &saved, sizeof(saved)) != (int)sizeof(saved) ||
                saved != AI_BG_OFF) {
                syscfg_write(VM_STORY_BG_INDEX, &id, sizeof(id));
            }
        }
        return 0;
    }
    b->sd_pending = false;

    if (id == AI_BG_OFF) {
        free_source(b);
        b->cur_frame = 0;
        b->delta_cursor = b->frame0_size;
        b->current = AI_BG_OFF;
        if (b->timer) {
            lv_timer_pause(b->timer);
        }
        if (b->img) {
            lv_obj_add_flag(b->img, LV_OBJ_FLAG_HIDDEN);
            lv_obj_invalidate(b->img);
        }
        syscfg_write(VM_STORY_BG_INDEX, &id, sizeof(id));
        printf("AI_BG: off\n");
        return 0;
    }

    u32 size = 0;
    u8 *newblob = read_bg_file(k_paths[id], &size);
    if (newblob == NULL) {
        return -1;
    }
    int ret = apply_blob(b, newblob, id);
    if (ret == 0) {
        syscfg_write(VM_STORY_BG_INDEX, &id, sizeof(id));
        printf("AI_BG: select %u (%s) %u bytes\n", id, k_names[id], size);
    }
    return ret;
}

int ai_bg_set_from_file(const char *path)
{
    ai_bg_ctx_t *b = &g_bg;
    if (!b->inited || path == NULL) {
        return -1;
    }
    u32 size = 0;
    u8 *newblob = read_bg_file(path, &size);
    if (newblob == NULL) {
        return -1;
    }
    return apply_blob(b, newblob, 0xFF);
}

int ai_bg_set_static_image(const lv_color_t *pixels, const char *sd_key)
{
    ai_bg_ctx_t *b = &g_bg;
    if (!b->inited || pixels == NULL || b->fb == NULL) {
        return -1;
    }

    free_source(b);
    if (b->timer) {
        lv_timer_pause(b->timer);
    }

    memcpy(b->fb, pixels, (size_t)AIBG_W * AIBG_H * sizeof(lv_color_t));
    b->w = AIBG_W;
    b->h = AIBG_H;
    b->frames = 1;
    b->cur_frame = 0;
    b->frame0 = NULL;
    b->frame0_size = 0;
    b->delta_cursor = 0;
    b->current = AI_BG_SD;
    b->sd_pending = false;

    if (b->img) {
        lv_obj_clear_flag(b->img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(b->img);
    }

    if (sd_key != NULL && sd_key[0] != 0) {
        /* 用户主动选择：先写文件名再写背景索引，文件名限制在 62 字节以内
           （写 len+1 <= 63，读取缓冲 64 字节），掉电时不会出现索引指向空 key */
        char key[64] = {0};
        size_t len = strlen(sd_key);
        if (len > sizeof(key) - 2) {
            len = sizeof(key) - 2;
        }
        memcpy(key, sd_key, len);
        key[len] = 0;
        syscfg_write(VM_STORY_BG_SD_INDEX, key, (u16)(len + 1));
        u8 id = AI_BG_SD;
        syscfg_write(VM_STORY_BG_INDEX, &id, sizeof(id));
    }
    printf("AI_BG: set static SD image key=%s\n",
           (sd_key && sd_key[0]) ? sd_key : "(restore)");
    return 0;
}

#if LV_USE_GIF
int ai_bg_set_gif_data(uint8_t *data, uint32_t size, const char *sd_key)
{
    ai_bg_ctx_t *b = &g_bg;
    if (!b->inited || data == NULL || size < 13 || b->fb == NULL) {
        return -1;
    }

    /* 先校验新 GIF，成功后再替换旧资源，失败不破坏当前背景 */
    gd_set_bg_color(0, 0, 0);   /* 透明区域按页面黑底合成，避免局部调色板 index0 残影 */
    gd_GIF *gif = gd_open_gif_data(data);
    if (!gif) {
        printf("AI_BG: gif open fail\n");
        return -1;
    }
    int w = gif->width;
    int h = gif->height;
    if (w <= 0 || h <= 0 || (unsigned long long)w * h > 250000ULL) {
        printf("AI_BG: gif too large %dx%d\n", w, h);
        gd_close_gif(gif);
        return -1;
    }
    if (gd_get_frame(gif) != 1) {
        printf("AI_BG: gif first frame fail\n");
        gd_close_gif(gif);
        return -1;
    }
    gd_render_frame(gif, (u8 *)gif->canvas);

    free_source(b);
    if (b->timer) {
        lv_timer_pause(b->timer);
    }

    b->gif = gif;
    b->gif_data = data;
    b->gif_w = (u16)w;
    b->gif_h = (u16)h;
    b->raw = NULL;
    b->frames = 0;
    b->current = AI_BG_SD;
    b->sd_pending = false;

    gif_scale_to_fb(b, (const u8 *)gif->canvas, w, h);

    if (b->img) {
        lv_obj_clear_flag(b->img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(b->img);
    }

    if (sd_key != NULL && sd_key[0] != 0) {
        char key[64] = {0};
        size_t len = strlen(sd_key);
        if (len > sizeof(key) - 2) {
            len = sizeof(key) - 2;
        }
        memcpy(key, sd_key, len);
        key[len] = 0;
        syscfg_write(VM_STORY_BG_SD_INDEX, key, (u16)(len + 1));
        u8 id = AI_BG_SD;
        syscfg_write(VM_STORY_BG_INDEX, &id, sizeof(id));
    }

    u16 delay = gif->gce.delay ? gif->gce.delay : 10;
    b->gif_next_ms = lv_tick_get() + (u32)delay * 10;
    if (b->active && b->timer) {
        lv_timer_resume(b->timer);
    }
    printf("AI_BG: set SD gif %dx%d key=%s\n", w, h,
           (sd_key && sd_key[0]) ? sd_key : "(restore)");
    return 0;
}
#else
int ai_bg_set_gif_data(uint8_t *data, uint32_t size, const char *sd_key)
{
    (void)data;
    (void)size;
    (void)sd_key;
    return -1;
}
#endif

int ai_bg_sd_pending(void)
{
    return (g_bg.inited && g_bg.sd_pending) ? 1 : 0;
}

/* UI 亮度遮罩变化时通知 GIF 渲染器：RGB565 反向抖动需要知道遮罩 alpha，
   并重绘当前帧让新亮度下立即生效。 */
void ai_bg_set_dim_opa(uint8_t opa)
{
#if LV_USE_GIF
    gd_set_dim_opa(opa);
    ai_bg_ctx_t *b = &g_bg;
    if (b->inited && b->gif && b->img) {
        gd_render_frame(b->gif, (u8 *)b->gif->canvas);
        gif_scale_to_fb(b, (const u8 *)b->gif->canvas, b->gif->width, b->gif->height);
        lv_obj_invalidate(b->img);
    }
#else
    (void)opa;
#endif
}

void ai_bg_sd_fail(void)
{
    ai_bg_ctx_t *b = &g_bg;
    if (!b->inited) {
        return;
    }
    b->sd_pending = false;
    b->current = AI_BG_OFF;
    if (b->img) {
        lv_obj_add_flag(b->img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(b->img);
    }
    /* 不覆盖 VM：卡临时不在/文件读失败时保留用户上次选择，下次开机再试 */
    printf("AI_BG: SD bg restore fail -> runtime off (keep VM)\n");
}

void ai_bg_resume(void)
{
    ai_bg_ctx_t *b = &g_bg;
    if (!b->inited || b->img == NULL) {
        return;
    }
#if LV_USE_GIF
    if (b->raw == NULL && b->gif == NULL) {
        return;
    }
#else
    if (b->raw == NULL) {
        return;
    }
#endif
    if (lv_obj_has_flag(b->img, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    b->active = true;
#if LV_USE_GIF
    if (b->gif) {
        u16 delay = b->gif->gce.delay ? b->gif->gce.delay : 10;
        b->gif_next_ms = lv_tick_get() + (u32)delay * 10;
    } else
#endif
    {
        b->next_ms = lv_tick_get() + frame_delay(b, b->cur_frame);
    }
    if (b->timer) {
        lv_timer_resume(b->timer);
    }
}

void ai_bg_pause(void)
{
    ai_bg_ctx_t *b = &g_bg;
    if (!b->inited) {
        return;
    }
    b->active = false;
    if (b->timer) {
        lv_timer_pause(b->timer);
    }
}

const lv_img_dsc_t *ai_bg_thumb(u8 id)
{
    if (id == AI_BG_OFF || id >= AI_BG_BUILTIN_CNT) {
        return NULL;
    }
    ai_thumb_t *t = &g_thumbs[id];
    if (t->state == 1) {
        return &t->dsc;
    }
    if (t->state == 2) {
        return NULL;
    }

    FILE *fp = fopen(k_paths[id], "r");
    if (!fp) {
        t->state = 2;
        return NULL;
    }
    u8 hdr[AIBG_HDR_LEN];
    int n = fread(hdr, 1, sizeof(hdr), fp);
    u32 total = 0;
    if (n != (int)sizeof(hdr) || parse_header(hdr, &total) != 0) {
        fclose(fp);
        t->state = 2;
        return NULL;
    }
    u8 bits = hdr[5];
    u8 colors = hdr[6];
    u16 tw = rd16(hdr + 14);
    u16 th = rd16(hdr + 16);
    u32 thumb_off = rd32(hdr + 22);
    u32 thumb_size = rd32(hdr + 26);

    u8 pal_bytes[AIBG_MAX_COLORS * 3];
    if (fread(pal_bytes, 1, colors * 3, fp) != (int)(colors * 3)) {
        fclose(fp);
        t->state = 2;
        return NULL;
    }
    lv_color_t pal[AIBG_MAX_COLORS];
    for (int i = 0; i < (int)colors; i++) {
        pal[i] = lv_color_make(pal_bytes[i * 3], pal_bytes[i * 3 + 1], pal_bytes[i * 3 + 2]);
    }
    if (fseek(fp, thumb_off, SEEK_SET) != 0) {
        fclose(fp);
        t->state = 2;
        return NULL;
    }
    u8 *tb = (u8 *)malloc(thumb_size);
    lv_color_t *out = (lv_color_t *)malloc((size_t)tw * th * sizeof(lv_color_t));
    if (!tb || !out) {
        free(tb);
        free(out);
        fclose(fp);
        t->state = 2;
        return NULL;
    }
    int r = fread(tb, 1, thumb_size, fp);
    fclose(fp);
    if (r != (int)thumb_size) {
        free(tb);
        free(out);
        t->state = 2;
        return NULL;
    }
    for (u32 i = 0; i < (u32)tw * th; i++) {
        u8 idx = read_bits_at(tb, i * bits, bits);
        out[i] = (idx < colors) ? pal[idx] : pal[0];
    }
    free(tb);

    t->buf = out;
    t->dsc.header.always_zero = 0;
    t->dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    t->dsc.header.w = tw;
    t->dsc.header.h = th;
    t->dsc.data_size = (uint32_t)tw * th * sizeof(lv_color_t);
    t->dsc.data = (const uint8_t *)out;
    t->state = 1;
    return &t->dsc;
}
