// SPDX-License-Identifier: MIT
/**
 * SD 卡媒体服务实现（详见 sd_media.h）。
 *
 * 目录约定（FAT32）：
 *   storage/sd0/C/photo/  JPG/PNG/BMP/GIF 图片
 *   storage/sd0/C/music/  MP3 音乐
 *   storage/sd0/C/update.ufw  升级包（保持在根目录）
 */
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"

#define BOOL_DEFINE_CONFLICT
#include "system/includes.h"
#include "fs/fs.h"
#include "app_config.h"
#include "asm/gpio.h"
#include "dev_manager.h"
#include "storage_device.h"
#include "server/audio_server.h"
#include "server/server_core.h"
#include "syscfg/syscfg_id.h"
#include "sd_media.h"
#include "../../../bt_ble/bt_text_enc.h"

#if LV_USE_SJPG
#include "src/extra/libs/sjpg/tjpgd.h"
#endif
#if LV_USE_PNG
#include "src/extra/libs/png/lodepng.h"
#endif
#if LV_USE_GIF
#include "src/extra/libs/gif/gifdec.h"
#endif

/* 7912AB：TF 卡电源 SD_PW_EN_IC = PA4，低电平供电 */
#define SD_POWER_GPIO       IO_PORTA_04
#define SD_POWER_ON_LEVEL   0

static volatile u8 g_boot_inited;

/* 扫描结果缓存（文件句柄通过 fselect 按序号重新获取，避免路径编码问题） */
static struct vfscan *g_photo_fs;
static sd_media_file_t g_photos[SD_MEDIA_MAX_PHOTOS];
static int g_photo_cnt;

static struct vfscan *g_music_fs;
static sd_media_file_t g_music[SD_MEDIA_MAX_MUSIC];
static int g_music_cnt;
static sd_media_dir_entry_t g_browse_tmp[SD_MEDIA_BROWSE_MAX];

/* ---------------- 通用工具 ---------------- */

static inline u16 rd16le(const u8 *p)
{
    return (u16)(p[0] | ((u16)p[1] << 8));
}

static inline u32 rd32le(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline u32 rd32be(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

/* 比较扩展名（不区分大小写） */
static int ext_equal(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return (*a == 0 && *b == 0);
}

static u8 classify_image_ext(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot || !dot[1]) return SD_MEDIA_KIND_UNKNOWN;
    dot++;
    if (ext_equal(dot, "jpg") || ext_equal(dot, "jpeg")) return SD_MEDIA_KIND_JPG;
    if (ext_equal(dot, "png")) return SD_MEDIA_KIND_PNG;
    if (ext_equal(dot, "bmp")) return SD_MEDIA_KIND_BMP;
    if (ext_equal(dot, "gif")) return SD_MEDIA_KIND_GIF;
    return SD_MEDIA_KIND_UNKNOWN;
}

/* jlfat 的 fget_name 对长文件名返回 "\U" 前缀 + UTF-16LE 字节；
   短文件名（<16 字节 buffer 情况）为 ASCII/GBK 内码。
   旧实现按"0 字节 >=2"判断 UTF-16LE，纯中文目录名/无扩展名文件名会被误判成
   ASCII 原样拷贝，LVGL 收到 UTF-16 字节就显示乱码；这里统一按格式解码。 */
static int utf16le_plausible(const u8 *raw, int len)
{
    if (len < 2 || (len & 1)) return 0;
    int n = len / 2;
    int zeros = 0, ok = 0, wide = 0;
    for (int i = 0; i < n; i++) {
        u16 cp = (u16)(raw[i * 2] | ((u16)raw[i * 2 + 1] << 8));
        if (cp == 0) break;
        if (cp < 0x20) return 0;
        if (cp < 0x80) {
            ok++;
            if (raw[i * 2 + 1] == 0) zeros++;
        } else if ((cp >= 0x4E00 && cp <= 0x9FFF) ||    /* CJK 统一汉字 */
                   (cp >= 0x3000 && cp <= 0x30FF) ||    /* 中文标点 / 假名 */
                   (cp >= 0xFF00 && cp <= 0xFFEF) ||    /* 全角字符 */
                   (cp >= 0x2000 && cp <= 0x2FFF) ||    /* 标点 / 符号 */
                   (cp >= 0x00A0 && cp <= 0x24FF)) {    /* 拉丁扩展 / 常用符号 */
            ok++;
            wide++;
        } else {
            return 0;
        }
    }
    if (ok <= 0 || ok < n - 1) return 0;
    /* 纯 ASCII 短名（如 "01"）也可能凑出合法 UTF-16 码点：
       必须真的有宽字符，或 ASCII 高字节 0 达到 >=2 个，才认为是 UTF-16LE */
    return (wide >= 1) || (zeros >= 2);
}

static int utf8_emit(char *out, int oi, int out_sz, u32 cp)
{
    if (cp == 0) return oi;
    if (cp < 0x80) {
        if (oi + 1 >= out_sz) return oi;
        out[oi++] = (char)cp;
    } else if (cp < 0x800) {
        if (oi + 2 >= out_sz) return oi;
        out[oi++] = (char)(0xC0 | (cp >> 6));
        out[oi++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        if (oi + 3 >= out_sz) return oi;
        out[oi++] = (char)(0xE0 | (cp >> 12));
        out[oi++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[oi++] = (char)(0x80 | (cp & 0x3F));
    } else {
        if (oi + 4 >= out_sz) return oi;
        out[oi++] = (char)(0xF0 | (cp >> 18));
        out[oi++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[oi++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[oi++] = (char)(0x80 | (cp & 0x3F));
    }
    return oi;
}

static void utf16le_decode(const u8 *raw, int len, char *out, int out_sz)
{
    int oi = 0;
    int n = len / 2;
    for (int i = 0; i < n; i++) {
        u32 cp = (u32)(raw[i * 2] | ((u16)raw[i * 2 + 1] << 8));
        if (cp == 0) break;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) {
            u16 lo = (u16)(raw[(i + 1) * 2] | ((u16)raw[(i + 1) * 2 + 1] << 8));
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                i++;
            }
        }
        int ni = utf8_emit(out, oi, out_sz, cp);
        if (ni == oi) break;        /* 输出缓冲满 */
        oi = ni;
    }
    out[oi] = 0;
}

static void raw_name_to_utf8(const u8 *raw, int len, char *out, int out_sz)
{
    if (out_sz <= 0) return;
    out[0] = 0;
    if (len <= 0) return;

    if (len > 2 && raw[0] == '\\' && raw[1] == 'U') {
        utf16le_decode(raw + 2, len - 2, out, out_sz);
        return;
    }
    if (utf16le_plausible(raw, len)) {
        utf16le_decode(raw, len, out, out_sz);
        return;
    }
    /* 短文件名：纯 ASCII 直接拷贝；有高位字节按 GBK(内码) 解码。
       不能先按 UTF-8 猜：部分 GBK 双字节恰好是合法 UTF-8 序列（如 C4B3），
       会被误当 UTF-8 显示成乱码。 */
    int has_high = 0;
    for (int i = 0; i < len && raw[i]; i++) {
        if (raw[i] >= 0x80) { has_high = 1; break; }
    }
    if (has_high) {
        bt_gbk_to_utf8(out, out_sz, raw, len);
    } else {
        int n = len;
        if (n > out_sz - 1) n = out_sz - 1;
        for (int i = 0; i < n; i++) {
            if (raw[i] == 0) { n = i; break; }
            out[i] = (char)raw[i];
        }
        out[n] = 0;
    }
}

static void strip_ext(char *name)
{
    char *dot = strrchr(name, '.');
    if (dot && dot != name) {
        *dot = 0;
    }
}

/* UTF-8 安全截断拷贝：不会把一个多字节汉字切成半截（截断的半截就是乱码） */
static void utf8_copy(char *dst, int dst_size, const char *src)
{
    if (!dst || dst_size <= 0) return;
    dst[0] = 0;
    if (!src) return;
    int n = (int)strlen(src);
    if (n > dst_size - 1) {
        n = dst_size - 1;
        while (n > 0 && ((u8)src[n] & 0xC0) == 0x80) n--;   /* 退到字符边界 */
    }
    memcpy(dst, src, (size_t)n);
    dst[n] = 0;
}

/* 居中裁剪铺满映射：把源 src_w x src_h 映射到 dst_w x dst_h */
typedef struct {
    int src_w, src_h;
    int dst_w, dst_h;
    int crop_x, crop_y, crop_w, crop_h;
} cover_map_t;

static void cover_map_init(cover_map_t *m, int sw, int sh, int dw, int dh)
{
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    m->src_w = sw;
    m->src_h = sh;
    m->dst_w = dw;
    m->dst_h = dh;
    if ((long long)sw * dh >= (long long)sh * dw) {
        /* 源更宽：裁剪左右 */
        m->crop_h = sh;
        m->crop_w = (int)(((long long)sh * dw) / dh);
        if (m->crop_w < 1) m->crop_w = 1;
        if (m->crop_w > sw) m->crop_w = sw;
        m->crop_x = (sw - m->crop_w) / 2;
        m->crop_y = 0;
    } else {
        /* 源更高：裁剪上下 */
        m->crop_w = sw;
        m->crop_h = (int)(((long long)sw * dh) / dw);
        if (m->crop_h < 1) m->crop_h = 1;
        if (m->crop_h > sh) m->crop_h = sh;
        m->crop_x = 0;
        m->crop_y = (sh - m->crop_h) / 2;
    }
}

static inline int map_dst_to_src(int d, int crop, int crop_len, int dst_len)
{
    return crop + (int)(((long long)d * crop_len) / dst_len);
}

/* ---------------- 目录扫描 ---------------- */

static const char *const k_photo_dirs[] = {
    "storage/sd0/C/" SD_MEDIA_PHOTO_DIR,
    "storage/sd0/C/PHOTO",
    "storage/sd0/C/Photo",
};

static const char *const k_music_dirs[] = {
    "storage/sd0/C/" SD_MEDIA_MUSIC_DIR,
    "storage/sd0/C/MUSIC",
    "storage/sd0/C/Music",
};

/* 从已打开的 vfscan 填充文件列表 */
static int scan_fill_list(struct vfscan *fs, sd_media_file_t *out, int max,
                          int want_image)
{
    int cnt = 0;
    int total = fs->file_number;
    for (int i = 1; i <= total && cnt < max; i++) {
        FILE *f = fselect(fs, FSEL_BY_NUMBER, i);
        if (!f) continue;

        struct vfs_attr attr = {0};
        fget_attrs(f, &attr);

        /* 长文件名最多 255 个 UTF-16 字符：buffer 要够大，否则 fget_name
           只返回 "LFN~xxx" 短名（显示不全） */
        u8 raw[512] = {0};
        int rawlen = fget_name(f, raw, sizeof(raw) - 1);
        fclose(f);

        if (rawlen <= 0) continue;
        if (rawlen > (int)sizeof(raw) - 1) rawlen = sizeof(raw) - 1;
        if (attr.attr & F_ATTR_DIR) continue;

        char full[SD_MEDIA_NAME_LEN * 3] = {0};
        raw_name_to_utf8(raw, rawlen, full, sizeof(full));
        if (full[0] == 0) continue;

        u8 kind = SD_MEDIA_KIND_UNKNOWN;
        if (want_image) {
            kind = classify_image_ext(full);
            if (kind == SD_MEDIA_KIND_UNKNOWN) continue;
        }

        sd_media_file_t *e = &out[cnt];
        memset(e, 0, sizeof(*e));
        /* key 保存完整文件名（含扩展名，用于掉电记忆匹配） */
        utf8_copy(e->key, sizeof(e->key), full);
        /* name 去掉扩展名用于显示 */
        utf8_copy(e->name, sizeof(e->name), full);
        strip_ext(e->name);
        e->size = attr.fsize;
        e->scan_idx = (uint16_t)i;   /* fselect 要用原始序号（可能过滤过非图片） */
        e->kind = kind;
        cnt++;
    }
    return cnt;
}

/* 扫描单个目录：返回 >0 文件数；0=目录存在但无匹配；-1=fscan 失败 */
static int scan_try_dir(const char *dir, const char *arg, u8 depth,
                        int want_image, sd_media_file_t *out, int max,
                        struct vfscan **fs_out)
{
    struct vfscan *fs = fscan(dir, arg, depth);
    if (!fs) return -1;
    int total = fs->file_number;
    int n = scan_fill_list(fs, out, max, want_image);
    printf("[SD_MEDIA] scan %s total=%d matched=%d\n", dir, total, n);
    if (n > 0) {
        *fs_out = fs;
        return n;
    }
    fscan_release(fs);
    return 0;
}

/* 先扫约定的 photo/music 目录；都没有时递归扫整张卡（用户可能放在根目录/其他目录）。
   返回 >0 文件数；0=卡可读但没匹配文件；-1=所有 fscan 都失败（卡挂载已失效） */
static int scan_candidates(const char *const *dirs, int dir_cnt, const char *scan_arg,
                           int want_image, sd_media_file_t *out, int max,
                           const char *root_arg, struct vfscan **fs_out)
{
    int all_fail = 1;
    for (int d = 0; d < dir_cnt; d++) {
        int r = scan_try_dir(dirs[d], scan_arg, 1, want_image, out, max, fs_out);
        if (r > 0) return r;
        if (r == 0) all_fail = 0;
    }
    if (root_arg) {
        int r = scan_try_dir("storage/sd0/C", root_arg, 4, want_image, out, max, fs_out);
        if (r > 0) return r;
        if (r == 0) all_fail = 0;
    }
    *fs_out = NULL;
    return all_fail ? -1 : 0;
}

/* ---------------- 图片解码 ---------------- */

#if LV_USE_SJPG
typedef struct {
    FILE *fp;
    cover_map_t map;
    lv_color_t *dst;
} jpeg_dec_ctx_t;

static size_t jpeg_in_cb(JDEC *jd, uint8_t *buf, size_t len)
{
    jpeg_dec_ctx_t *c = (jpeg_dec_ctx_t *)jd->device;
    if (buf) {
        int r = fread(buf, 1, (u32)len, c->fp);
        return (r > 0) ? (size_t)r : 0;
    }
    u32 pos = ftell(c->fp);
    fseek(c->fp, pos + (u32)len, SEEK_SET);
    return len;
}

static int jpeg_out_cb(JDEC *jd, void *bitmap, JRECT *rect)
{
    jpeg_dec_ctx_t *c = (jpeg_dec_ctx_t *)jd->device;
    const cover_map_t *m = &c->map;
    int rw = rect->right - rect->left + 1;
    int rh = rect->bottom - rect->top + 1;
    if (rw <= 0 || rh <= 0) return 1;

    int crop_r = m->crop_x + m->crop_w - 1;
    int crop_b = m->crop_y + m->crop_h - 1;
    if (rect->right < m->crop_x || rect->left > crop_r ||
        rect->bottom < m->crop_y || rect->top > crop_b) {
        return 1;
    }

    int L = rect->left < m->crop_x ? m->crop_x : rect->left;
    int R = rect->right > crop_r ? crop_r : rect->right;
    int T = rect->top < m->crop_y ? m->crop_y : rect->top;
    int B = rect->bottom > crop_b ? crop_b : rect->bottom;

    long long k;
    int dx0, dx1, dy0, dy1;
    k = (long long)(L - m->crop_x) * m->dst_w;
    dx0 = (int)((k + m->crop_w - 1) / m->crop_w);
    k = (long long)(R + 1 - m->crop_x) * m->dst_w;
    dx1 = (int)((k + m->crop_w - 1) / m->crop_w);
    k = (long long)(T - m->crop_y) * m->dst_h;
    dy0 = (int)((k + m->crop_h - 1) / m->crop_h);
    k = (long long)(B + 1 - m->crop_y) * m->dst_h;
    dy1 = (int)((k + m->crop_h - 1) / m->crop_h);

    if (dx0 < 0) dx0 = 0;
    if (dy0 < 0) dy0 = 0;
    if (dx1 > m->dst_w) dx1 = m->dst_w;
    if (dy1 > m->dst_h) dy1 = m->dst_h;
    if (dx0 >= dx1 || dy0 >= dy1) return 1;

    const u8 *src = (const u8 *)bitmap;
    for (int dy = dy0; dy < dy1; dy++) {
        int sy = map_dst_to_src(dy, m->crop_y, m->crop_h, m->dst_h);
        if (sy < rect->top || sy > rect->bottom) continue;
        const u8 *srow = src + (u32)(sy - rect->top) * (u32)rw * 3;
        lv_color_t *drow = c->dst + (u32)dy * m->dst_w;
        for (int dx = dx0; dx < dx1; dx++) {
            int sx = map_dst_to_src(dx, m->crop_x, m->crop_w, m->dst_w);
            if (sx < rect->left || sx > rect->right) continue;
            const u8 *p = srow + (u32)(sx - rect->left) * 3;
            drow[dx] = lv_color_make(p[0], p[1], p[2]);
        }
    }
    return 1;
}

/* 选择 tjpgd 降采样级别：尽量大但仍能覆盖目标尺寸 */
static u8 jpeg_pick_scale(int w, int h, int dw, int dh)
{
    for (int s = 3; s >= 1; s--) {
        int sw = w >> s;
        int sh = h >> s;
        if (sw >= dw && sh >= dh && sw > 0 && sh > 0) {
            return (u8)s;
        }
    }
    return 0;
}

static int decode_jpeg_fp(FILE *fp, lv_color_t *dst, int dw, int dh)
{
    jpeg_dec_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.fp = fp;
    ctx.dst = dst;

    void *work = malloc(4096);
    if (!work) return -1;

    JDEC jd;
    memset(&jd, 0, sizeof(jd));
    JRESULT rc = jd_prepare(&jd, jpeg_in_cb, work, 4096, &ctx);
    if (rc != JDR_OK) {
        printf("[SD_IMG] jpg prepare err=%d\n", (int)rc);
        free(work);
        return -2;
    }

    int w = jd.width;
    int h = jd.height;
    if (w <= 0 || h <= 0 || (long long)w * h > 30000000LL) {
        free(work);
        return -3;
    }

    u8 scale = jpeg_pick_scale(w, h, dw, dh);
    int sw = w >> scale;
    int sh = h >> scale;
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    cover_map_init(&ctx.map, sw, sh, dw, dh);

    rc = jd_decomp(&jd, jpeg_out_cb, scale);
    free(work);
    if (rc != JDR_OK) {
        printf("[SD_IMG] jpg decomp err=%d (w=%d h=%d scale=%u)\n", (int)rc, w, h, scale);
        return -4;
    }
    return 0;
}
#endif /* LV_USE_SJPG */

#if LV_USE_PNG
static int decode_png_fp(FILE *fp, lv_color_t *dst, int dw, int dh)
{
    u32 fsize = flen(fp);
    if (fsize < 33 || fsize > 1536 * 1024) {
        printf("[SD_IMG] png size bad %u\n", (unsigned)fsize);
        return -1;
    }

    /* 先只读 33 字节头校验 IHDR，避免为超大/非法 PNG 分配整文件缓冲 */
    u8 hdr[33];
    fseek(fp, 0, SEEK_SET);
    if (fread(hdr, 1, sizeof(hdr), fp) != (int)sizeof(hdr)) return -1;

    static const u8 sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (memcmp(hdr, sig, 8) != 0) return -2;

    u32 w = rd32be(hdr + 16);
    u32 h = rd32be(hdr + 20);
    u8 ctype = hdr[25];
    if (w == 0 || h == 0 || w > 16384 || h > 16384) return -3;
    int has_alpha = (ctype == 4 || ctype == 6);
    unsigned long long pixels = (unsigned long long)w * h;
    /* 全图解码到内存：输入缓冲 + RGB(A) 缓冲峰值控制在几 MB 内 */
    if (pixels > (has_alpha ? 350000ULL : 800000ULL)) {
        printf("[SD_IMG] png too large %ux%u\n", (unsigned)w, (unsigned)h);
        return -4;
    }

    u8 *in = (u8 *)malloc(fsize);
    if (!in) {
        printf("[SD_IMG] png no mem %u\n", (unsigned)fsize);
        return -1;
    }
    memcpy(in, hdr, sizeof(hdr));
    u32 got = sizeof(hdr);
    while (got < fsize) {
        int r = fread(in + got, 1, fsize - got, fp);
        if (r <= 0) break;
        got += (u32)r;
    }
    if (got != fsize) {
        free(in);
        return -1;
    }

    unsigned char *dec = NULL;
    unsigned out_w = 0, out_h = 0;
    unsigned err = lodepng_decode_memory(&dec, &out_w, &out_h, in, fsize,
                                         has_alpha ? LCT_RGBA : LCT_RGB, 8);
    free(in);
    if (err || !dec) {
        printf("[SD_IMG] png decode err=%u\n", err);
        if (dec) lv_mem_free(dec);
        return -5;
    }

    cover_map_t map;
    cover_map_init(&map, (int)out_w, (int)out_h, dw, dh);
    int bpp = has_alpha ? 4 : 3;
    for (int dy = 0; dy < dh; dy++) {
        int sy = map_dst_to_src(dy, map.crop_y, map.crop_h, dh);
        const u8 *srow = dec + (u32)sy * out_w * bpp;
        lv_color_t *drow = dst + (u32)dy * dw;
        for (int dx = 0; dx < dw; dx++) {
            int sx = map_dst_to_src(dx, map.crop_x, map.crop_w, dw);
            const u8 *p = srow + (u32)sx * bpp;
            if (has_alpha) {
                u32 a = p[3];
                u8 r = (u8)(((u32)p[0] * a) / 255);
                u8 g = (u8)(((u32)p[1] * a) / 255);
                u8 b = (u8)(((u32)p[2] * a) / 255);
                drow[dx] = lv_color_make(r, g, b);
            } else {
                drow[dx] = lv_color_make(p[0], p[1], p[2]);
            }
        }
    }
    lv_mem_free(dec);
    return 0;
}
#endif /* LV_USE_PNG */

static int decode_bmp_fp(FILE *fp, lv_color_t *dst, int dw, int dh)
{
    u8 hdr[54];
    fseek(fp, 0, SEEK_SET);
    if (fread(hdr, 1, sizeof(hdr), fp) != (int)sizeof(hdr)) return -1;
    if (hdr[0] != 'B' || hdr[1] != 'M') return -2;

    u32 off = rd32le(hdr + 10);
    u32 bi_size = rd32le(hdr + 14);
    s32 bw = (s32)rd32le(hdr + 18);
    s32 bh = (s32)rd32le(hdr + 22);
    u16 bpp = rd16le(hdr + 28);
    u32 comp = rd32le(hdr + 30);
    if (comp != 0) {
        printf("[SD_IMG] bmp compression=%u unsupported\n", (unsigned)comp);
        return -3;
    }
    if (bw <= 0 || bh == 0 || bw > 16384) return -4;
    int topdown = bh < 0;
    int w = (int)bw;
    int h = topdown ? -(int)bh : (int)bh;
    if (h > 16384) return -4;
    if (bpp != 24 && bpp != 32 && bpp != 8) {
        printf("[SD_IMG] bmp bpp=%u unsupported\n", (unsigned)bpp);
        return -5;
    }

    u8 pal[256 * 3];
    memset(pal, 0, sizeof(pal));
    if (bpp == 8) {
        u32 clr_used = rd32le(hdr + 46);
        if (clr_used == 0 || clr_used > 256) clr_used = 256;
        u8 pb[1024];
        fseek(fp, 14 + bi_size, SEEK_SET);
        if (fread(pb, 1, clr_used * 4, fp) != (int)(clr_used * 4)) return -6;
        for (u32 i = 0; i < clr_used; i++) {
            pal[i * 3 + 0] = pb[i * 4 + 2];
            pal[i * 3 + 1] = pb[i * 4 + 1];
            pal[i * 3 + 2] = pb[i * 4 + 0];
        }
    }

    u32 stride = (((u32)w * bpp + 31) / 32) * 4;
    int row_bytes = w * bpp / 8;
    u8 *row = (u8 *)malloc((u32)row_bytes);
    if (!row) return -1;

    cover_map_t map;
    cover_map_init(&map, w, h, dw, dh);
    int last_sy = -1;

    for (int dy = 0; dy < dh; dy++) {
        int sy = map_dst_to_src(dy, map.crop_y, map.crop_h, dh);
        if (sy != last_sy) {
            u32 row_off = off + (topdown ? (u32)sy : (u32)(h - 1 - sy)) * stride;
            fseek(fp, row_off, SEEK_SET);
            if (fread(row, 1, (u32)row_bytes, fp) != row_bytes) {
                free(row);
                return -7;
            }
            last_sy = sy;
        }
        lv_color_t *drow = dst + (u32)dy * dw;
        for (int dx = 0; dx < dw; dx++) {
            int sx = map_dst_to_src(dx, map.crop_x, map.crop_w, dw);
            if (bpp == 24) {
                const u8 *p = row + (u32)sx * 3;
                drow[dx] = lv_color_make(p[2], p[1], p[0]);
            } else if (bpp == 32) {
                const u8 *p = row + (u32)sx * 4;
                drow[dx] = lv_color_make(p[2], p[1], p[0]);
            } else {
                u8 idx = row[sx];
                drow[dx] = lv_color_make(pal[idx * 3 + 0], pal[idx * 3 + 1], pal[idx * 3 + 2]);
            }
        }
    }
    free(row);
    return 0;
}

#if LV_USE_GIF
static int decode_gif_fp(FILE *fp, lv_color_t *dst, int dw, int dh)
{
    u32 fsize = flen(fp);
    if (fsize < 13 || fsize > 1536 * 1024) {
        printf("[SD_IMG] gif size bad %u\n", (unsigned)fsize);
        return -1;
    }

    /* gifdec 的 data 模式读取没有边界检查，先校验头/尺寸/GCT，再在尾部补零缓冲兜底 */
    const u32 pad = 1024;
    u8 *in = (u8 *)malloc(fsize + pad);
    if (!in) return -1;
    fseek(fp, 0, SEEK_SET);
    u32 got = 0;
    while (got < fsize) {
        int r = fread(in + got, 1, fsize - got, fp);
        if (r <= 0) break;
        got += (u32)r;
    }
    if (got != fsize) {
        free(in);
        return -1;
    }
    memset(in + fsize, 0, pad);

    if (memcmp(in, "GIF", 3) != 0) {
        free(in);
        return -2;
    }
    if (memcmp(in + 3, "89a", 3) == 0) {
        /* ok */
    } else if (memcmp(in + 3, "87a", 3) == 0) {
        /* gifdec 只认 89a；87a 结构基本兼容，就地改写版本号后按 89a 解析 */
        memcpy(in + 3, "89a", 3);
    } else {
        free(in);
        return -2;
    }

    int gw = in[6] | ((int)in[7] << 8);
    int gh = in[8] | ((int)in[9] << 8);
    if (gw <= 0 || gh <= 0 || gw > 2048 || gh > 2048 ||
        (unsigned long long)gw * gh > 300000ULL) {
        printf("[SD_IMG] gif too large %dx%d\n", gw, gh);
        free(in);
        return -3;
    }
    u8 fdsz = in[10];
    if (!(fdsz & 0x80)) {           /* gifdec 要求有全局调色板 */
        free(in);
        return -3;
    }
    u32 gct_bytes = 3u * (1u << ((fdsz & 0x07) + 1));
    if (13u + gct_bytes > fsize) {
        free(in);
        return -3;
    }

    gd_GIF *gif = gd_open_gif_data(in);
    if (!gif) {
        printf("[SD_IMG] gif open fail\n");
        free(in);
        return -2;
    }
    int w = gif->width;
    int h = gif->height;
    if (gd_get_frame(gif) != 1) {
        printf("[SD_IMG] gif first frame fail\n");
        gd_close_gif(gif);
        free(in);
        return -4;
    }
    gd_render_frame(gif, (u8 *)gif->canvas);

    cover_map_t map;
    cover_map_init(&map, w, h, dw, dh);
    const u8 *canvas = (const u8 *)gif->canvas;     /* RGB565(小端) + alpha 3字节/像素 */
    for (int dy = 0; dy < dh; dy++) {
        int sy = map_dst_to_src(dy, map.crop_y, map.crop_h, dh);
        const u8 *srow = canvas + (u32)sy * (u32)w * 3;
        lv_color_t *drow = dst + (u32)dy * dw;
        for (int dx = 0; dx < dw; dx++) {
            int sx = map_dst_to_src(dx, map.crop_x, map.crop_w, dw);
            const u8 *p = srow + (u32)sx * 3;
            lv_color_t c;
            c.full = (u16)(p[0] | ((u16)p[1] << 8));
            drow[dx] = c;
        }
    }
    gd_close_gif(gif);
    free(in);
    return 0;
}
#endif /* LV_USE_GIF */

/* ---------------- SD 初始化 / 列表 API ---------------- */

void sd_media_boot_init(void)
{
    if (g_boot_inited) return;

    /* PA4 低有效：系统启动稳定后再给 TF 卡供电 */
    gpio_direction_output(SD_POWER_GPIO, SD_POWER_ON_LEVEL);
    mdelay(50);

    printf("[SD_MEDIA] power on -> dev_manager_init\n");
    dev_manager_init();
    g_boot_inited = 1;
    printf("[SD_MEDIA] boot init done ready=%d\n", sd_media_ready());
}

int sd_media_ready(void)
{
    if (!g_boot_inited) return 0;
    return sdcard_storage_device_ready("sd0") ? 1 : 0;
}

static void sd_media_drop_scans(void);

/* 强制重新探测卡：停播放、卸载旧挂载、TF 卡断电再上电、重新 mount 触发
   dev_open -> sdx_init_card。返回 0 成功。带节流避免短时间反复重试。 */
static u32 g_last_reprobe_ms;
int sd_media_reprobe(void)
{
    u32 now = timer_get_ms();
    if (g_last_reprobe_ms != 0 && (now - g_last_reprobe_ms) < 1200) {
        return -1;
    }
    g_last_reprobe_ms = now ? now : 1;

    printf("[SD_MEDIA] reprobe sd0\n");
    if (sd_music_active()) {
        sd_music_stop();
    }
    sd_media_drop_scans();

    /* PA4 低有效：先断电让卡复位，再上电 */
    gpio_direction_output(SD_POWER_GPIO, 1);
    mdelay(120);
    gpio_direction_output(SD_POWER_GPIO, SD_POWER_ON_LEVEL);
    mdelay(150);

    int ret = sdcard_storage_device_reprobe("sd0");
    printf("[SD_MEDIA] reprobe ret=%d ready=%d\n", ret, sd_media_ready());
    return (ret == 0) ? 0 : -1;
}

int sd_media_scan_photos(void)
{
    if (g_photo_fs) {
        fscan_release(g_photo_fs);
        g_photo_fs = NULL;
    }
    g_photo_cnt = 0;
    if (!sd_media_ready()) {
        if (sd_media_reprobe() != 0) return 0;
    }

    int n = scan_candidates(k_photo_dirs, ARRAY_SIZE(k_photo_dirs),
                            "-tJPGPNGBMPGIF -sn", 1,
                            g_photos, SD_MEDIA_MAX_PHOTOS,
                            "-r -tJPGPNGBMPGIF -sn", &g_photo_fs);
    if (n < 0) {
        /* 挂载状态还在但卡读不出（拔插过卡）：重新探测后重试一次 */
        if (sd_media_reprobe() == 0) {
            n = scan_candidates(k_photo_dirs, ARRAY_SIZE(k_photo_dirs),
                                "-tJPGPNGBMPGIF -sn", 1,
                                g_photos, SD_MEDIA_MAX_PHOTOS,
                                "-r -tJPGPNGBMPGIF -sn", &g_photo_fs);
        }
    }
    if (n < 0) n = 0;
    g_photo_cnt = n;
    return n;
}

int sd_media_scan_music(void)
{
    if (sd_music_active()) {
        return g_music_cnt;     /* 播放中不释放 vfscan */
    }
    if (g_music_fs) {
        fscan_release(g_music_fs);
        g_music_fs = NULL;
    }
    g_music_cnt = 0;
    if (!sd_media_ready()) {
        if (sd_media_reprobe() != 0) return 0;
    }

    int n = scan_candidates(k_music_dirs, ARRAY_SIZE(k_music_dirs),
                            "-tMP3 -sn", 0,
                            g_music, SD_MEDIA_MAX_MUSIC,
                            "-r -tMP3 -sn", &g_music_fs);
    if (n < 0) {
        if (sd_media_reprobe() == 0) {
            n = scan_candidates(k_music_dirs, ARRAY_SIZE(k_music_dirs),
                                "-tMP3 -sn", 0,
                                g_music, SD_MEDIA_MAX_MUSIC,
                                "-r -tMP3 -sn", &g_music_fs);
        }
    }
    if (n < 0) n = 0;
    g_music_cnt = n;
    return n;
}

int sd_media_photo_count(void)
{
    return g_photo_cnt;
}

int sd_media_music_count(void)
{
    return g_music_cnt;
}

const sd_media_file_t *sd_media_photo_get(int idx)
{
    if (idx < 0 || idx >= g_photo_cnt) return NULL;
    return &g_photos[idx];
}

const sd_media_file_t *sd_media_music_get(int idx)
{
    if (idx < 0 || idx >= g_music_cnt) return NULL;
    return &g_music[idx];
}

static int build_sd_path(const char *rel_path, char *path, int path_sz)
{
    const char *root = "storage/sd0/C";
    int len = (int)strlen(root);
    if (len >= path_sz) return -1;
    memcpy(path, root, (size_t)len + 1);
    if (rel_path && rel_path[0]) {
        int rl = (int)strlen(rel_path);
        if (len + 1 + rl >= path_sz) return -1;
        path[len++] = '/';
        memcpy(path + len, rel_path, (size_t)rl + 1);
    }
    return 0;
}

int sd_media_browse(const char *rel_path, sd_media_dir_entry_t *out, int max)
{
    if (!out || max <= 0) return 0;
    if (max > SD_MEDIA_BROWSE_MAX) max = SD_MEDIA_BROWSE_MAX;
    if (!sd_media_ready()) {
        if (sd_media_reprobe() != 0) return 0;
    }

    char path[128];
    if (build_sd_path(rel_path, path, sizeof(path)) != 0) return 0;

    struct vfscan *fs = fscan(path, "-tALL -d -sn", 1);
    if (!fs) {
        /* 挂载看着还在但实际扫不出（拔插过卡/卡复位）：重探测后再试一次 */
        if (sd_media_reprobe() == 0) {
            fs = fscan(path, "-tALL -d -sn", 1);
        }
    }
    if (!fs) {
        printf("[SD_MEDIA] browse fail %s\n", path);
        return 0;
    }
    int total = fs->file_number;
    int tn = 0;
    for (int i = 1; i <= total && tn < SD_MEDIA_BROWSE_MAX; i++) {
        FILE *f = fselect(fs, FSEL_BY_NUMBER, i);
        if (!f) continue;
        struct vfs_attr attr = {0};
        fget_attrs(f, &attr);
        u8 raw[512] = {0};
        int rawlen = fget_name(f, raw, sizeof(raw) - 1);
        fclose(f);
        if (rawlen <= 0) continue;
        if (rawlen > (int)sizeof(raw) - 1) rawlen = (int)sizeof(raw) - 1;
        if (attr.attr & F_ATTR_VOL) continue;      /* 卷标不显示 */

        char full[SD_MEDIA_BROWSE_NAME_LEN * 3] = {0};
        raw_name_to_utf8(raw, rawlen, full, sizeof(full));
        if (full[0] == 0) continue;

        sd_media_dir_entry_t *e = &g_browse_tmp[tn++];
        memset(e, 0, sizeof(*e));
        utf8_copy(e->name, sizeof(e->name), full);
        e->size = attr.fsize;
        e->is_dir = (attr.attr & F_ATTR_DIR) ? 1 : 0;
    }
    fscan_release(fs);

    int cnt = 0;
    for (int i = 0; i < tn && cnt < max; i++) {
        if (g_browse_tmp[i].is_dir) out[cnt++] = g_browse_tmp[i];
    }
    for (int i = 0; i < tn && cnt < max; i++) {
        if (!g_browse_tmp[i].is_dir) out[cnt++] = g_browse_tmp[i];
    }
    /* 注意：这里不再逐条 printf —— 115200 串口打印几十行会把 LVGL 线程卡住几百 ms */
    printf("[SD_MEDIA] browse %s entries=%d (total=%d)\n", path, cnt, total);
    return cnt;
}

static int name_eq_fat(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return (*a == 0 && *b == 0);
}

/* 相对路径（相对 storage/sd0/C）打开文件：SD 卡文件列表点击图片/音乐用。
   *fs_out 非空表示通过父目录 vfscan 选中，调用方 fclose 后需 fscan_release。
   中文名不能直接走 fopen_by_utf8（jlfat 下 long_file_name_encode 仅支持 ASCII），
   路径方式失败时回退为扫描父目录按文件名匹配。 */
static FILE *open_rel_file_ex(const char *rel_path, struct vfscan **fs_out)
{
    if (fs_out) *fs_out = NULL;
    if (!rel_path || !rel_path[0]) return NULL;
    if (!sd_media_ready()) return NULL;

    char path[192];
    if (build_sd_path(rel_path, path, sizeof(path)) != 0) return NULL;
    FILE *fp = fopen_by_utf8(path, "r");
    if (!fp) fp = fopen(path, "r");
    if (fp) return fp;

    const char *slash = strrchr(rel_path, '/');
    const char *base = slash ? (slash + 1) : rel_path;
    char dir[128];
    memcpy(dir, "storage/sd0/C", 13);
    int dlen = 13;
    if (slash && slash > rel_path) {
        int rlen = (int)(slash - rel_path);
        if (dlen + 1 + rlen >= (int)sizeof(dir)) return NULL;
        dir[dlen++] = '/';
        memcpy(dir + dlen, rel_path, (size_t)rlen);
        dlen += rlen;
    }
    dir[dlen] = 0;

    struct vfscan *fs = fscan(dir, "-tALL -sn", 1);
    if (!fs) return NULL;
    int total = fs->file_number;
    for (int i = 1; i <= total; i++) {
        FILE *f = fselect(fs, FSEL_BY_NUMBER, i);
        if (!f) continue;
        struct vfs_attr attr = {0};
        fget_attrs(f, &attr);
        u8 raw[512] = {0};
        int rawlen = fget_name(f, raw, sizeof(raw) - 1);
        if (rawlen <= 0) {
            fclose(f);
            continue;
        }
        if (rawlen > (int)sizeof(raw) - 1) rawlen = (int)sizeof(raw) - 1;
        if (attr.attr & F_ATTR_DIR) {
            fclose(f);
            continue;
        }
        char name[SD_MEDIA_BROWSE_NAME_LEN * 3] = {0};
        raw_name_to_utf8(raw, rawlen, name, sizeof(name));
        if (name[0] && name_eq_fat(name, base)) {
            if (fs_out) *fs_out = fs;
            else fscan_release(fs);
            return f;
        }
        fclose(f);
    }
    fscan_release(fs);
    return NULL;
}

static int read_fp_all_padded(FILE *fp, uint8_t **out_buf, uint32_t *out_size, uint32_t max_size)
{
    u32 fsize = flen(fp);
    if (fsize == 0 || fsize > max_size) return -1;
    const u32 pad = 1024;
    u8 *buf = (u8 *)malloc(fsize + pad);
    if (!buf) return -1;
    fseek(fp, 0, SEEK_SET);
    u32 got = 0;
    while (got < fsize) {
        int r = fread(buf + got, 1, fsize - got, fp);
        if (r <= 0) break;
        got += (u32)r;
    }
    if (got != fsize) {
        free(buf);
        return -1;
    }
    memset(buf + fsize, 0, pad);
    *out_buf = buf;
    *out_size = fsize;
    return 0;
}

int sd_media_photo_read_raw(int idx, uint8_t **out_buf, uint32_t *out_size, uint32_t max_size)
{
    if (!out_buf || !out_size) return -1;
    *out_buf = NULL;
    *out_size = 0;
    if (!g_photo_fs || idx < 0 || idx >= g_photo_cnt) return -1;
    int sidx = g_photos[idx].scan_idx ? g_photos[idx].scan_idx : (idx + 1);
    FILE *fp = fselect(g_photo_fs, FSEL_BY_NUMBER, sidx);
    if (!fp) return -1;
    int ret = read_fp_all_padded(fp, out_buf, out_size, max_size);
    fclose(fp);
    return ret;
}

int sd_media_photo_read_raw_path(const char *rel_path, uint8_t **out_buf, uint32_t *out_size,
                                 uint32_t max_size)
{
    if (!out_buf || !out_size) return -1;
    *out_buf = NULL;
    *out_size = 0;
    struct vfscan *fs = NULL;
    FILE *fp = open_rel_file_ex(rel_path, &fs);
    if (!fp) return -1;
    int ret = read_fp_all_padded(fp, out_buf, out_size, max_size);
    fclose(fp);
    if (fs) fscan_release(fs);
    return ret;
}

static int decode_fp_auto(FILE *fp, lv_color_t *dst, int dst_w, int dst_h)
{
    u8 hdr[8] = {0};
    int n = fread(hdr, 1, sizeof(hdr), fp);
    fseek(fp, 0, SEEK_SET);

    if (n >= 2 && hdr[0] == 0xFF && hdr[1] == 0xD8) {
#if LV_USE_SJPG
        return decode_jpeg_fp(fp, dst, dst_w, dst_h);
#else
        return -2;
#endif
    } else if (n >= 8 && hdr[0] == 0x89 && hdr[1] == 'P' && hdr[2] == 'N' && hdr[3] == 'G') {
#if LV_USE_PNG
        return decode_png_fp(fp, dst, dst_w, dst_h);
#else
        return -2;
#endif
    } else if (n >= 2 && hdr[0] == 'B' && hdr[1] == 'M') {
        return decode_bmp_fp(fp, dst, dst_w, dst_h);
    } else if (n >= 6 && (memcmp(hdr, "GIF87a", 6) == 0 || memcmp(hdr, "GIF89a", 6) == 0)) {
#if LV_USE_GIF
        return decode_gif_fp(fp, dst, dst_w, dst_h);
#else
        return -2;
#endif
    }
    printf("[SD_IMG] unknown format\n");
    return -2;
}

int sd_media_photo_decode(int idx, lv_color_t *dst, int dst_w, int dst_h)
{
    if (!dst || dst_w <= 0 || dst_h <= 0) return -1;
    if (!g_photo_fs || idx < 0 || idx >= g_photo_cnt) return -1;

    int sidx = g_photos[idx].scan_idx ? g_photos[idx].scan_idx : (idx + 1);
    FILE *fp = fselect(g_photo_fs, FSEL_BY_NUMBER, sidx);
    if (!fp) {
        printf("[SD_IMG] select %d fail\n", idx);
        return -1;
    }
    int ret = decode_fp_auto(fp, dst, dst_w, dst_h);
    fclose(fp);
    if (ret == 0) {
        printf("[SD_IMG] decoded %s (%ux%u)\n", g_photos[idx].name, dst_w, dst_h);
    } else {
        printf("[SD_IMG] decode fail idx=%d name=%s ret=%d\n", idx, g_photos[idx].name, ret);
    }
    return ret;
}

int sd_media_photo_decode_path(const char *rel_path, lv_color_t *dst, int dst_w, int dst_h)
{
    if (!dst || dst_w <= 0 || dst_h <= 0) return -1;
    struct vfscan *fs = NULL;
    FILE *fp = open_rel_file_ex(rel_path, &fs);
    if (!fp) {
        printf("[SD_IMG] open fail %s\n", rel_path ? rel_path : "");
        return -1;
    }
    int ret = decode_fp_auto(fp, dst, dst_w, dst_h);
    fclose(fp);
    if (fs) fscan_release(fs);
    if (ret != 0) {
        printf("[SD_IMG] decode fail %s ret=%d\n", rel_path ? rel_path : "", ret);
    }
    return ret;
}

uint8_t sd_media_path_image_kind(const char *rel_path)
{
    if (!rel_path || !rel_path[0]) return SD_MEDIA_KIND_UNKNOWN;
    return classify_image_ext(rel_path);
}

/* ---------------- mp3 播放 ---------------- */

static void *g_dec_server;
static FILE *g_music_file;
static volatile int g_music_end;        /* 1=收到 END/ERR 事件，待 poll 处理 */
static volatile int g_music_err;
static volatile int g_music_paused;
static volatile int g_music_pos_sec;
static volatile u8  g_music_progressed;   /* 当前曲目收到过 >0 的播放时间 */
static int g_music_total_sec;
static int g_music_cur_idx = -1;
static struct vfscan *g_music_extra_fs;   /* 按路径播放时的父目录 vfscan，stop 时释放 */
static u8  g_music_standalone;            /* 1=按路径直接播放（不在 music/ 列表里） */
static char g_music_cur_name[SD_MEDIA_NAME_LEN * 2];
static int g_music_volume = 62;
static int g_music_fail_streak;           /* 连续 ERR/立即结束计数，防止坏文件死循环 */

static void sd_music_dec_event(void *priv, int argc, int *argv)
{
    (void)priv;
    (void)argc;
    if (!argv) return;

    switch (argv[0]) {
    case AUDIO_SERVER_EVENT_CURR_TIME:
        g_music_pos_sec = argv[1];
        if (argv[1] > 0) g_music_progressed = 1;
        break;
    case AUDIO_SERVER_EVENT_END:
    case AUDIO_SERVER_EVENT_ERR:
        if (g_music_file && (FILE *)argv[1] == g_music_file) {
            if (argv[0] == AUDIO_SERVER_EVENT_ERR) {
                printf("[SD_MUSIC] AUDIO_SERVER_EVENT_ERR\n");
                g_music_err = 1;
            }
            g_music_end = 1;
        }
        break;
    default:
        break;
    }
}

static int sd_music_ensure_server(void)
{
    if (g_dec_server) return 0;
    g_dec_server = server_open("audio_server", "dec");
    if (!g_dec_server) {
        printf("[SD_MUSIC] open audio_server dec fail\n");
        return -1;
    }
    server_register_event_handler_to_task(g_dec_server, NULL,
                                          sd_music_dec_event, "app_core");
    return 0;
}

void sd_music_stop(void)
{
    union audio_req req;

    memset(&req, 0, sizeof(req));
    if (g_dec_server && g_music_file) {
        req.dec.cmd = AUDIO_DEC_STOP;
        server_request(g_dec_server, AUDIO_REQ_DEC, &req);

        int argv[2];
        argv[0] = AUDIO_SERVER_EVENT_END;
        argv[1] = (int)g_music_file;
        server_event_handler_del(g_dec_server, 2, argv);

        fclose(g_music_file);
    }
    g_music_file = NULL;
    g_music_cur_idx = -1;
    g_music_standalone = 0;
    g_music_cur_name[0] = 0;
    if (g_music_extra_fs) {
        fscan_release(g_music_extra_fs);
        g_music_extra_fs = NULL;
    }
    g_music_paused = 0;
    g_music_end = 0;
    g_music_err = 0;
    g_music_progressed = 0;
    g_music_pos_sec = 0;
    g_music_total_sec = 0;
}

static int sd_music_start_file(FILE *f, int idx, const char *disp_name)
{
    union audio_req req;

    if (!f) return -1;
    if (sd_music_ensure_server() != 0) {
        fclose(f);
        return -1;
    }

    memset(&req, 0, sizeof(req));
    req.dec.cmd            = AUDIO_DEC_OPEN;
    req.dec.volume         = (u8)g_music_volume;
    req.dec.digital_volume = 100;
    req.dec.output_buf_len = 12 * 1024;
    req.dec.file           = f;
    req.dec.channel        = 0;
    req.dec.sample_rate    = 0;
    req.dec.priority       = 1;
    req.dec.sample_source  = CONFIG_AUDIO_DEC_PLAY_SOURCE;

    if (server_request(g_dec_server, AUDIO_REQ_DEC, &req)) {
        printf("[SD_MUSIC] dec open fail idx=%d\n", idx);
        fclose(f);
        return -1;
    }
    int total = (int)req.dec.total_time;
    if (total < 0) total = 0;

    g_music_file = f;           /* START 之前挂上，避免漏掉早期事件 */
    g_music_total_sec = total;
    g_music_pos_sec = 0;
    g_music_paused = 0;
    g_music_end = 0;
    g_music_err = 0;
    g_music_progressed = 0;

    req.dec.cmd = AUDIO_DEC_START;
    if (server_request(g_dec_server, AUDIO_REQ_DEC, &req)) {
        printf("[SD_MUSIC] dec start fail idx=%d\n", idx);
        memset(&req, 0, sizeof(req));
        req.dec.cmd = AUDIO_DEC_STOP;
        server_request(g_dec_server, AUDIO_REQ_DEC, &req);
        g_music_file = NULL;
        fclose(f);
        return -1;
    }

    g_music_cur_idx = idx;
    g_music_cur_name[0] = 0;
    if (disp_name && disp_name[0]) {
        strncpy(g_music_cur_name, disp_name, sizeof(g_music_cur_name) - 1);
    }
    printf("[SD_MUSIC] play %s (idx=%d/%d) total=%ds\n",
           g_music_cur_name, idx + 1, g_music_cnt, total);
    return 0;
}

static int sd_music_open_index(int idx)
{
    sd_music_stop();
    if (!sd_media_ready()) return -1;
    if (idx < 0 || idx >= g_music_cnt) return -1;

    int sidx = g_music[idx].scan_idx ? g_music[idx].scan_idx : (idx + 1);
    FILE *f = fselect(g_music_fs, FSEL_BY_NUMBER, sidx);
    if (!f) {
        printf("[SD_MUSIC] select %d fail\n", idx);
        return -1;
    }
    g_music_standalone = 0;
    return sd_music_start_file(f, idx, g_music[idx].name);
}

int sd_music_play(int index)
{
    if (!sd_media_ready()) return -1;
    if (g_music_cnt <= 0) {
        if (sd_media_scan_music() <= 0) return -1;
    }
    if (index < 0 || index >= g_music_cnt) index = 0;
    g_music_fail_streak = 0;
    return sd_music_open_index(index);
}

int sd_music_play_path(const char *rel_path)
{
    if (!rel_path || !rel_path[0]) return -1;
    if (!sd_media_ready()) return -1;

    const char *base = strrchr(rel_path, '/');
    base = base ? (base + 1) : rel_path;
    char disp[SD_MEDIA_NAME_LEN] = {0};
    strncpy(disp, base, sizeof(disp) - 1);
    strip_ext(disp);

    /* 在 music/ 扫描列表里能找到就按列表播放，上一首/下一首/曲目计数可用 */
    if (g_music_cnt <= 0 && !sd_music_active()) {
        sd_media_scan_music();
    }
    for (int i = 0; i < g_music_cnt; i++) {
        if (strcmp(g_music[i].key, base) == 0) {
            return sd_music_play(i);
        }
    }

    /* 其它目录的 mp3：按路径直接单曲播放 */
    struct vfscan *fs = NULL;
    FILE *f = open_rel_file_ex(rel_path, &fs);
    if (!f) {
        printf("[SD_MUSIC] open fail %s\n", rel_path);
        return -1;
    }
    sd_music_stop();
    g_music_standalone = 1;
    g_music_fail_streak = 0;
    int ret = sd_music_start_file(f, -1, disp);   /* 失败时内部会 fclose(f) */
    if (ret != 0) {
        if (fs) fscan_release(fs);
        return ret;
    }
    g_music_extra_fs = fs;
    return 0;
}

int sd_music_set_playing(int play)
{
    union audio_req req;

    if (!g_dec_server || !g_music_file) return -1;
    int want_pause = play ? 0 : 1;
    if (g_music_paused == want_pause) return 0;

    memset(&req, 0, sizeof(req));
    req.dec.cmd = AUDIO_DEC_PP;
    if (server_request(g_dec_server, AUDIO_REQ_DEC, &req)) {
        return -1;
    }
    g_music_paused = want_pause;
    return 0;
}

int sd_music_next(void)
{
    if (!sd_media_ready() || g_music_standalone) return -1;
    if (g_music_cnt <= 0) return -1;
    int cur = g_music_cur_idx;
    int next = (cur < 0) ? 0 : ((cur + 1) % g_music_cnt);
    g_music_fail_streak = 0;
    return sd_music_open_index(next);
}

int sd_music_prev(void)
{
    if (!sd_media_ready() || g_music_standalone) return -1;
    if (g_music_cnt <= 0) return -1;
    int cur = g_music_cur_idx;
    int prev = (cur <= 0) ? (g_music_cnt - 1) : (cur - 1);
    g_music_fail_streak = 0;
    return sd_music_open_index(prev);
}

void sd_music_poll(void)
{
    if (!g_music_file) return;
    if (!sd_media_ready()) {
        printf("[SD_MUSIC] card removed, stop\n");
        sd_music_stop();
        return;
    }
    if (!g_music_end) return;
    g_music_end = 0;
    int err = g_music_err;
    g_music_err = 0;

    int cnt = g_music_cnt;
    int cur = g_music_cur_idx;
    if (err || !g_music_progressed) {
        g_music_fail_streak++;
    } else {
        g_music_fail_streak = 0;
    }
    g_music_progressed = 0;
    if (cnt <= 0 || g_music_standalone ||
        g_music_fail_streak >= 3 || g_music_fail_streak >= cnt) {
        printf("[SD_MUSIC] stop (standalone=%d, fail=%d)\n",
               (int)g_music_standalone, g_music_fail_streak);
        sd_music_stop();
        return;
    }
    int next = (cur < 0 ? 0 : (cur + 1)) % cnt;
    printf("[SD_MUSIC] track end%s next=%d/%d\n", err ? "(err)" : "", next + 1, cnt);
    if (sd_music_open_index(next) != 0) {
        sd_music_stop();
    }
}

int sd_music_active(void)
{
    return g_music_file != NULL;
}

int sd_music_is_playing(void)
{
    return (g_music_file != NULL) && !g_music_paused && !g_music_end;
}

int sd_music_position(void)
{
    return g_music_pos_sec;
}

int sd_music_duration(void)
{
    return g_music_total_sec;
}

int sd_music_current_index(void)
{
    return g_music_cur_idx;
}

const char *sd_music_current_name(void)
{
    return g_music_cur_name;
}

void sd_music_set_volume(int vol)
{
    union audio_req req;

    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    g_music_volume = vol;

    if (g_dec_server && g_music_file) {
        memset(&req, 0, sizeof(req));
        req.dec.cmd = AUDIO_DEC_SET_VOLUME;
        req.dec.volume = (u8)vol;
        server_request(g_dec_server, AUDIO_REQ_DEC, &req);
    }
}

/* ---------------- 热插拔检测 ---------------- */

static void sd_media_drop_scans(void)
{
    if (g_photo_fs) {
        fscan_release(g_photo_fs);
        g_photo_fs = NULL;
    }
    g_photo_cnt = 0;
    if (g_music_fs) {
        fscan_release(g_music_fs);
        g_music_fs = NULL;
    }
    g_music_cnt = 0;
}

int sd_media_poll(void)
{
    static int8_t last_ready = 0;
    int ready = sd_media_ready() ? 1 : 0;
    if (ready == last_ready) return 0;
    last_ready = (int8_t)ready;

    if (!ready) {
        /* 卡拔出：停播放、释放 vfscan 句柄，重新插入后再重新扫描 */
        if (sd_music_active()) {
            printf("[SD_MEDIA] card out -> stop music\n");
            sd_music_stop();
        }
        sd_media_drop_scans();
        printf("[SD_MEDIA] card out\n");
        return 1;
    }
    /* 卡插入/重新挂载：清掉旧句柄，界面进入时重新扫描 */
    sd_media_drop_scans();
    printf("[SD_MEDIA] card in -> scans dropped\n");
    return 2;
}
