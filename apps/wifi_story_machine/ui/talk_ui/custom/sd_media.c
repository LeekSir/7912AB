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
#include "system/spinlock.h"
#include "sd_media.h"
#include "../../../bt_ble/bt_text_enc.h"
#include "zliblite/zlib.h"

#if LV_USE_SJPG
#include "src/extra/libs/sjpg/tjpgd.h"
#endif
#if LV_USE_GIF
#include "src/extra/libs/gif/gifdec.h"
#endif

/* 7912AB：TF 卡电源 SD_PW_EN_IC = PA4，低电平供电 */
#define SD_POWER_GPIO       IO_PORTA_04
#define SD_POWER_ON_LEVEL   0

static volatile u8 g_boot_inited;
static volatile u8 g_sd_power_off;      /* 1=息屏已断电；访问 SD 前需 reprobe 重新上电挂载 */
static volatile u8 g_reprobe_busy;      /* 防止 UI/唤醒线程并发 reprobe */
static int8_t      g_sd_last_ready;
static u32         g_last_reprobe_ms;
static DEFINE_SPINLOCK(g_sd_state_lock); /* 保护上面断电/reprobe 状态切换（双核并发） */

/* 扫描结果缓存（文件句柄通过 fselect 按序号重新获取，避免路径编码问题） */
static struct vfscan *g_photo_fs;
static sd_media_file_t g_photos[SD_MEDIA_MAX_PHOTOS];
static int g_photo_cnt;

static struct vfscan *g_music_fs;
static sd_media_file_t g_music[SD_MEDIA_MAX_MUSIC];
static int g_music_cnt;
static sd_media_dir_entry_t g_browse_tmp[SD_MEDIA_BROWSE_MAX];

/* 相册文件列表/句柄保护：UI 任务可能重扫释放 vfscan，后台缩略图/预览线程
   可能同时按 idx 打开文件，统一用这把锁串行化 g_photo_fs / g_photos 访问 */
static OS_MUTEX g_photo_fs_lock;
static u8 g_photo_fs_lock_ready;

static void photo_fs_lock(void)
{
    if (!g_photo_fs_lock_ready) {
        os_mutex_create(&g_photo_fs_lock);
        __asm_csync();
        g_photo_fs_lock_ready = 1;
    }
    os_mutex_pend(&g_photo_fs_lock, 0);
}

static void photo_fs_unlock(void)
{
    os_mutex_post(&g_photo_fs_lock);
}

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

static void make_rel_path(char *out, int out_sz, const char *prefix, const char *key)
{
    if (out_sz <= 0) return;
    out[0] = 0;
    int oi = 0;
    if (prefix && prefix[0]) {
        int pl = (int)strlen(prefix);
        if (pl > out_sz - 2) pl = out_sz - 2;
        memcpy(out, prefix, (size_t)pl);
        oi = pl;
        out[oi++] = '/';
    }
    int kl = (int)strlen(key);
    if (oi + kl >= out_sz) kl = out_sz - 1 - oi;
    if (kl > 0) memcpy(out + oi, key, (size_t)kl);
    oi += kl;
    out[oi] = 0;
}

/* 从已打开的 vfscan 填充文件列表 */
static int scan_fill_list(struct vfscan *fs, sd_media_file_t *out, int max,
                          int want_image, const char *rel_prefix)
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
        make_rel_path(e->rel, sizeof(e->rel), rel_prefix, e->key);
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
    const char *rel_prefix = NULL;
    static const char k_root[] = "storage/sd0/C/";
    if (strncmp(dir, k_root, sizeof(k_root) - 1) == 0) {
        rel_prefix = dir + sizeof(k_root) - 1;
    }
    int n = scan_fill_list(fs, out, max, want_image, rel_prefix);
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

static void img_skip_bytes(FILE *fp, u32 n)
{
    u8 tmp[128];
    while (n > 0) {
        u32 chunk = n > sizeof(tmp) ? (u32)sizeof(tmp) : n;
        int r = fread(tmp, 1, chunk, fp);
        if (r <= 0) break;
        n -= (u32)r;
    }
}

#if LV_USE_SJPG
typedef struct {
    FILE *fp;
    const u8 *pre;
    int pre_len;
    int pre_pos;
    u8 *fbuf;               /* 4KB 顺序读缓冲：减少 VFS fread 次数 */
    u32 fbuf_len;
    u32 fbuf_pos;
    u8 fbuf_eof;
    const u8 *mem;          /* 内存 JPEG 源（EXIF 缩略图） */
    u32 mem_len;
    u32 mem_pos;
    cover_map_t map;
    lv_color_t *dst;
} jpeg_dec_ctx_t;

#define JPEG_FBUF_SIZE 4096

static size_t jpeg_in_cb(JDEC *jd, uint8_t *buf, size_t len)
{
    jpeg_dec_ctx_t *c = (jpeg_dec_ctx_t *)jd->device;
    size_t done = 0;

    if (c->mem) {
        size_t avail = c->mem_len > c->mem_pos ? (size_t)(c->mem_len - c->mem_pos) : 0;
        size_t n = len < avail ? len : avail;
        if (buf && n > 0) memcpy(buf, c->mem + c->mem_pos, n);
        c->mem_pos += (u32)n;
        return n;
    }

    if (c->pre_pos < c->pre_len) {
        size_t n = (size_t)(c->pre_len - c->pre_pos);
        if (n > len) n = len;
        if (buf) memcpy(buf, c->pre + c->pre_pos, n);
        c->pre_pos += (int)n;
        done = n;
    }
    if (done >= len) return len;
    if (!c->fbuf) return done;

    if (buf) {
        while (done < len) {
            if (c->fbuf_pos >= c->fbuf_len) {
                if (c->fbuf_eof) break;
                int r = fread(c->fbuf, 1, JPEG_FBUF_SIZE, c->fp);
                if (r <= 0) {
                    c->fbuf_eof = 1;
                    break;
                }
                c->fbuf_len = (u32)r;
                c->fbuf_pos = 0;
            }
            size_t n = len - done;
            size_t avail = (size_t)(c->fbuf_len - c->fbuf_pos);
            if (n > avail) n = avail;
            memcpy(buf + done, c->fbuf + c->fbuf_pos, n);
            c->fbuf_pos += (u32)n;
            done += n;
        }
        return done;
    }

    /* 跳过字节：从顺序读缓冲里丢弃，不用 fseek，兼容 FAT 文件流 */
    size_t left = len - done;
    while (left > 0) {
        if (c->fbuf_pos >= c->fbuf_len) {
            if (c->fbuf_eof) break;
            int r = fread(c->fbuf, 1, JPEG_FBUF_SIZE, c->fp);
            if (r <= 0) {
                c->fbuf_eof = 1;
                break;
            }
            c->fbuf_len = (u32)r;
            c->fbuf_pos = 0;
        }
        size_t avail = (size_t)(c->fbuf_len - c->fbuf_pos);
        size_t n = left < avail ? left : avail;
        c->fbuf_pos += (u32)n;
        done += n;
        left -= n;
    }
    return done;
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

static int jpeg_decode_core(jpeg_dec_ctx_t *ctx, lv_color_t *dst, int dw, int dh)
{
    int ret = -1;
    ctx->dst = dst;
    if (!ctx->mem) {
        ctx->fbuf = (u8 *)malloc(JPEG_FBUF_SIZE);
        if (!ctx->fbuf) return -1;
    }

    void *work = malloc(4096);
    if (!work) goto __exit;

    JDEC jd;
    memset(&jd, 0, sizeof(jd));
    JRESULT rc = jd_prepare(&jd, jpeg_in_cb, work, 4096, ctx);
    if (rc != JDR_OK) {
        if (rc == JDR_FMT3) {
            printf("[SD_IMG] jpg unsupported format (progressive/arithmetic/CMYK) err=%d\n", (int)rc);
        } else {
            printf("[SD_IMG] jpg prepare err=%d\n", (int)rc);
        }
        ret = -2;
        goto __exit;
    }

    int w = jd.width;
    int h = jd.height;
    if (w <= 0 || h <= 0 || (long long)w * h > 64000000LL) {
        printf("[SD_IMG] jpg too large %dx%d\n", w, h);
        ret = -3;
        goto __exit;
    }

    u8 scale = jpeg_pick_scale(w, h, dw, dh);
    int sw = w >> scale;
    int sh = h >> scale;
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    cover_map_init(&ctx->map, sw, sh, dw, dh);

    rc = jd_decomp(&jd, jpeg_out_cb, scale);
    if (rc != JDR_OK) {
        printf("[SD_IMG] jpg decomp err=%d (w=%d h=%d scale=%u)\n", (int)rc, w, h, scale);
        ret = -4;
        goto __exit;
    }
    ret = 0;

__exit:
    if (work) free(work);
    if (ctx->fbuf) {
        free(ctx->fbuf);
        ctx->fbuf = NULL;
    }
    return ret;
}

static int decode_jpeg_fp(FILE *fp, const u8 *pre, int pre_len,
                          lv_color_t *dst, int dw, int dh)
{
    jpeg_dec_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.fp = fp;
    ctx.pre = pre;
    ctx.pre_len = pre_len;
    ctx.pre_pos = 0;
    ctx.dst = dst;
    return jpeg_decode_core(&ctx, dst, dw, dh);
}

static int decode_jpeg_mem(const u8 *data, u32 len, lv_color_t *dst, int dw, int dh)
{
    jpeg_dec_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem = data;
    ctx.mem_len = len;
    ctx.mem_pos = 0;
    ctx.dst = dst;
    return jpeg_decode_core(&ctx, dst, dw, dh);
}

/* 从 JPEG 文件头部 APP1 Exif 段里提取内嵌缩略图 JPEG（不读整张大图）。
   成功返回 malloc 的缩略图字节（尾部补 1KB 0 防越界）。 */
static int jpeg_extract_exif_thumb(FILE *fp, u8 **out_buf, u32 *out_size)
{
    if (!out_buf || !out_size) return -1;
    *out_buf = NULL;
    *out_size = 0;

    u8 b0, b1;
    if (fread(&b0, 1, 1, fp) != 1 || fread(&b1, 1, 1, fp) != 1) return -1;
    if (b0 != 0xFF || b1 != 0xD8) return -1;

    u32 scanned = 2;
    while (scanned < 256u * 1024u) {
        u8 m = 0;
        for (;;) {
            u8 c;
            if (fread(&c, 1, 1, fp) != 1) return -1;
            scanned++;
            if (c != 0xFF) return -1;
            if (fread(&m, 1, 1, fp) != 1) return -1;
            scanned++;
            if (m == 0xFF) continue;      /* 填充 FF */
            break;
        }
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;
        if (m == 0xD9 || m == 0xDA) return -1;

        u8 lb[2];
        if (fread(lb, 1, 2, fp) != 2) return -1;
        scanned += 2;
        u32 seg_len = ((u32)lb[0] << 8) | lb[1];
        if (seg_len < 2) return -1;
        u32 payload = seg_len - 2;

        if (m == 0xE1 && payload >= 6 && payload <= 65533u) {
            u8 *buf = (u8 *)malloc(payload);
            if (!buf) return -1;
            if (fread(buf, 1, payload, fp) != (int)payload) {
                free(buf);
                return -1;
            }
            scanned += payload;
            if (memcmp(buf, "Exif\0\0", 6) == 0) {
                for (u32 i = 6; i + 3 < payload; i++) {
                    if (buf[i] == 0xFF && buf[i + 1] == 0xD8 && buf[i + 2] == 0xFF) {
                        for (u32 j = i + 2; j + 1 < payload; j++) {
                            if (buf[j] == 0xFF && buf[j + 1] == 0xD9) {
                                u32 tsz = j + 2 - i;
                                if (tsz >= 128) {
                                    u8 *t = (u8 *)malloc(tsz + 1024);
                                    if (!t) {
                                        free(buf);
                                        return -1;
                                    }
                                    memcpy(t, buf + i, tsz);
                                    memset(t + tsz, 0, 1024);
                                    free(buf);
                                    *out_buf = t;
                                    *out_size = tsz;
                                    return 0;
                                }
                                break;
                            }
                        }
                    }
                }
            }
            free(buf);
        } else {
            img_skip_bytes(fp, payload);
            scanned += payload;
        }
    }
    return -1;
}

static int decode_exif_thumb_fp(FILE *fp, lv_color_t *dst, int dw, int dh)
{
    u8 *thumb = NULL;
    u32 tsz = 0;
    if (jpeg_extract_exif_thumb(fp, &thumb, &tsz) != 0) return -1;
    int ret = decode_jpeg_mem(thumb, tsz, dst, dw, dh);
    free(thumb);
    return ret;
}
#endif /* LV_USE_SJPG */

#if 1 /* 流式 PNG 解码（zliblite，独立于 LVGL 的 LV_USE_PNG） */
/* 流式 PNG 解码：只保留当前/上一行，解压由 zliblite 流式完成，
   大图（4000x3000 等手机照片）也不占整图内存，且不依赖 fseek 回绕。 */
typedef struct {
    u32  width, height;
    u8   bit_depth, color_type, interlace;
    u8   channels;
    int  stride;
    int  filter_bpp;
    int  bpp_bits;
    u8   plte[256 * 3];
    int  plte_cnt;
    u8   trns[256];
    int  trns_len;
} png_dec_t;

typedef struct {
    FILE *fp;
    u32  rem;
    u8   buf[4096];
    u8   eof;
    u8   err;
} png_zin_t;

static void *png_zalloc(void *opaque, unsigned items, unsigned size)
{
    (void)opaque;
    return malloc((size_t)items * (size_t)size);
}

static void png_zfree(void *opaque, void *ptr)
{
    (void)opaque;
    free(ptr);
}

static void png_zin_refill(z_stream *strm, png_zin_t *z)
{
    while (strm->avail_in == 0 && !z->eof && !z->err) {
        if (z->rem == 0) {
            u8 crc[4];
            if (fread(crc, 1, 4, z->fp) != 4) { z->eof = 1; break; }
            u8 hdr[8];
            if (fread(hdr, 1, 8, z->fp) != 8) { z->eof = 1; break; }
            u32 len = ((u32)hdr[0] << 24) | ((u32)hdr[1] << 16) |
                      ((u32)hdr[2] << 8) | (u32)hdr[3];
            if (memcmp(hdr + 4, "IDAT", 4) != 0) { z->eof = 1; break; }
            z->rem = len;
            if (len == 0) continue;
        }
        u32 n = z->rem > sizeof(z->buf) ? (u32)sizeof(z->buf) : z->rem;
        int r = fread(z->buf, 1, n, z->fp);
        if (r <= 0) { z->err = 1; break; }
        z->rem -= (u32)r;
        strm->next_in = z->buf;
        strm->avail_in = (uInt)r;
        return;
    }
}

static inline int png_paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

static inline u32 png_get_bits(const u8 *row, int x, int bit_depth)
{
    int bit = x * bit_depth;
    u8 b = row[bit >> 3];
    int shift = 8 - bit_depth - (bit & 7);
    return (u32)((b >> shift) & ((1u << bit_depth) - 1u));
}

static inline void png_emit_pixel(const png_dec_t *p, const u8 *row, int sx, lv_color_t *out)
{
    u8 r = 0, g = 0, b = 0, a = 255;

    switch (p->color_type) {
    case 0: {
        u32 v;
        int bd = p->bit_depth;
        if (bd == 16) {
            v = row[sx * 2];
        } else if (bd == 8) {
            v = row[sx];
        } else {
            u32 raw = png_get_bits(row, sx, bd);
            v = raw * 255u / ((1u << bd) - 1u);
        }
        r = g = b = (u8)v;
        if (p->trns_len >= 2) {
            u32 key = ((u32)p->trns[0] << 8) | p->trns[1];
            u32 cur = (bd == 16) ? (((u32)row[sx * 2] << 8) | row[sx * 2 + 1]) :
                      (bd == 8) ? row[sx] : png_get_bits(row, sx, bd);
            if (cur == key) a = 0;
        }
        break;
    }
    case 2: {
        if (p->bit_depth == 16) {
            r = row[sx * 6 + 0]; g = row[sx * 6 + 2]; b = row[sx * 6 + 4];
        } else {
            r = row[sx * 3 + 0]; g = row[sx * 3 + 1]; b = row[sx * 3 + 2];
        }
        break;
    }
    case 3: {
        u32 idx = (p->bit_depth == 8) ? row[sx] : png_get_bits(row, sx, p->bit_depth);
        if ((int)idx < p->plte_cnt) {
            r = p->plte[idx * 3 + 0];
            g = p->plte[idx * 3 + 1];
            b = p->plte[idx * 3 + 2];
        }
        if ((int)idx < p->trns_len) a = p->trns[idx];
        break;
    }
    case 4: {
        if (p->bit_depth == 16) {
            g = r = b = row[sx * 4 + 0];
            a = row[sx * 4 + 2];
        } else {
            g = r = b = row[sx * 2 + 0];
            a = row[sx * 2 + 1];
        }
        break;
    }
    case 6: {
        if (p->bit_depth == 16) {
            r = row[sx * 8 + 0]; g = row[sx * 8 + 2];
            b = row[sx * 8 + 4]; a = row[sx * 8 + 6];
        } else {
            r = row[sx * 4 + 0]; g = row[sx * 4 + 1];
            b = row[sx * 4 + 2]; a = row[sx * 4 + 3];
        }
        break;
    }
    default:
        break;
    }

    if (a != 255) {
        r = (u8)(((u32)r * a) / 255u);
        g = (u8)(((u32)g * a) / 255u);
        b = (u8)(((u32)b * a) / 255u);
    }
    *out = lv_color_make(r, g, b);
}

static int decode_png_fp(FILE *fp, const u8 *sig, lv_color_t *dst, int dw, int dh)
{
    static const u8 png_sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (sig == NULL || memcmp(sig, png_sig, 8) != 0) return -2;

    png_dec_t p;
    memset(&p, 0, sizeof(p));
    u8 ihdr[13];
    int ihdr_ok = 0, idat_found = 0;
    u32 idat_len = 0;

    /* fp 已位于 8 字节 PNG 签名之后；顺序解析块，不回绕 */
    for (;;) {
        u8 ch[8];
        if (fread(ch, 1, 8, fp) != 8) break;
        u32 len = ((u32)ch[0] << 24) | ((u32)ch[1] << 16) |
                  ((u32)ch[2] << 8) | (u32)ch[3];
        if (memcmp(ch + 4, "IHDR", 4) == 0) {
            if (len != 13 || fread(ihdr, 1, 13, fp) != 13) return -3;
            img_skip_bytes(fp, 4);
            p.width  = ((u32)ihdr[0] << 24) | ((u32)ihdr[1] << 16) |
                       ((u32)ihdr[2] << 8) | ihdr[3];
            p.height = ((u32)ihdr[4] << 24) | ((u32)ihdr[5] << 16) |
                       ((u32)ihdr[6] << 8) | ihdr[7];
            p.bit_depth = ihdr[8];
            p.color_type = ihdr[9];
            u8 comp = ihdr[10], flt = ihdr[11];
            p.interlace = ihdr[12];
            if (comp != 0 || flt != 0) return -3;
            if (p.width == 0 || p.height == 0 || p.width > 16384 || p.height > 16384) return -3;
            if (p.interlace != 0) {
                printf("[SD_IMG] png interlace=%u unsupported\n", p.interlace);
                return -6;
            }
            switch (p.color_type) {
            case 0:
                p.channels = 1;
                if (!(p.bit_depth == 1 || p.bit_depth == 2 || p.bit_depth == 4 ||
                      p.bit_depth == 8 || p.bit_depth == 16)) return -3;
                break;
            case 2:
                p.channels = 3;
                if (!(p.bit_depth == 8 || p.bit_depth == 16)) return -3;
                break;
            case 3:
                p.channels = 1;
                if (!(p.bit_depth == 1 || p.bit_depth == 2 || p.bit_depth == 4 ||
                      p.bit_depth == 8)) return -3;
                break;
            case 4:
                p.channels = 2;
                if (!(p.bit_depth == 8 || p.bit_depth == 16)) return -3;
                break;
            case 6:
                p.channels = 4;
                if (!(p.bit_depth == 8 || p.bit_depth == 16)) return -3;
                break;
            default:
                return -3;
            }
            p.bpp_bits = (int)p.channels * (int)p.bit_depth;
            unsigned long long st = ((unsigned long long)p.width * (unsigned)p.bpp_bits + 7) / 8;
            if (st > 512 * 1024) return -3;
            p.stride = (int)st;
            p.filter_bpp = (p.bpp_bits + 7) / 8;
            if (p.filter_bpp < 1) p.filter_bpp = 1;
            ihdr_ok = 1;
        } else if (memcmp(ch + 4, "PLTE", 4) == 0) {
            if (len > sizeof(p.plte)) return -3;
            if (len > 0 && fread(p.plte, 1, len, fp) != (int)len) return -3;
            p.plte_cnt = (int)(len / 3);
            img_skip_bytes(fp, 4);
        } else if (memcmp(ch + 4, "tRNS", 4) == 0) {
            if (len > sizeof(p.trns)) return -3;
            if (len > 0 && fread(p.trns, 1, len, fp) != (int)len) return -3;
            p.trns_len = (int)len;
            img_skip_bytes(fp, 4);
        } else if (memcmp(ch + 4, "IDAT", 4) == 0) {
            if (!ihdr_ok) return -3;
            idat_found = 1;
            idat_len = len;
            break;      /* fp 停在第一个 IDAT 数据起始处 */
        } else if (memcmp(ch + 4, "IEND", 4) == 0) {
            break;
        } else {
            img_skip_bytes(fp, len);
            img_skip_bytes(fp, 4);
        }
    }
    if (!ihdr_ok || !idat_found) {
        printf("[SD_IMG] png no idat\n");
        return -3;
    }
    if (p.color_type == 3 && p.plte_cnt <= 0) return -3;

    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    strm.zalloc = png_zalloc;
    strm.zfree = png_zfree;
    if (inflateInit(&strm) != Z_OK) return -2;

    png_zin_t zin;
    memset(&zin, 0, sizeof(zin));
    zin.fp = fp;
    zin.rem = idat_len;

    int rb = p.stride;
    u8 *prev = (u8 *)malloc((size_t)rb + 1);
    u8 *cur  = (u8 *)malloc((size_t)rb + 1);
    u8 *raw  = (u8 *)malloc((size_t)rb + 2);
    if (!prev || !cur || !raw) {
        free(prev); free(cur); free(raw);
        inflateEnd(&strm);
        return -1;
    }
    memset(prev, 0, (size_t)rb + 1);

    cover_map_t map;
    cover_map_init(&map, (int)p.width, (int)p.height, dw, dh);

    /* 预计算目标行列到源行列的映射，避免每行/每像素做 64 位除法 */
    int *xmap = (int *)malloc((size_t)dw * sizeof(int));
    int *ymap = (int *)malloc((size_t)dh * sizeof(int));
    if (!xmap || !ymap) {
        free(xmap); free(ymap);
        free(prev); free(cur); free(raw);
        inflateEnd(&strm);
        return -1;
    }
    for (int dx = 0; dx < dw; dx++) xmap[dx] = map_dst_to_src(dx, map.crop_x, map.crop_w, dw);
    for (int dy = 0; dy < dh; dy++) ymap[dy] = map_dst_to_src(dy, map.crop_y, map.crop_h, dh);
    int y_stop = map.crop_y + map.crop_h;
    int dy_cursor = 0;

    int ret = 0;
    u32 need = (u32)rb + 1;
    for (u32 y = 0; y < p.height && ret == 0; y++) {
        if ((int)y >= y_stop) break;      /* 裁剪区以下的行不再需要，省解压/过滤时间 */
        u32 got = 0;
        while (got < need) {
            png_zin_refill(&strm, &zin);
            if (strm.avail_in == 0 && (zin.eof || zin.err)) { ret = -5; break; }
            strm.next_out = raw + got;
            strm.avail_out = need - got;
            int zr = inflate(&strm, Z_NO_FLUSH);
            u32 produced = (need - got) - strm.avail_out;
            got += produced;
            if (zr == Z_STREAM_END) {
                if (got < need) ret = -5;
                break;
            }
            if (zr != Z_OK && zr != Z_BUF_ERROR) { ret = -5; break; }
            if (produced == 0 && zr == Z_BUF_ERROR && strm.avail_in > 0) { ret = -5; break; }
        }
        if (ret) break;

        u8 ftype = raw[0];
        if (ftype > 4) { ret = -5; break; }
        int fb = p.filter_bpp;
        const u8 *src = raw + 1;
        /* 把 filter 类型提到循环外：PNG 逐字节过滤改成分类型紧凑循环，明显提速 */
        switch (ftype) {
        case 0:
            memcpy(cur, src, (size_t)rb);
            break;
        case 1:
            for (int i = 0; i < fb && i < rb; i++) cur[i] = src[i];
            for (int i = fb; i < rb; i++) cur[i] = (u8)(src[i] + cur[i - fb]);
            break;
        case 2:
            for (int i = 0; i < rb; i++) cur[i] = (u8)(src[i] + prev[i]);
            break;
        case 3:
            for (int i = 0; i < fb && i < rb; i++) cur[i] = (u8)(src[i] + (prev[i] >> 1));
            for (int i = fb; i < rb; i++) {
                cur[i] = (u8)(src[i] + (((int)cur[i - fb] + (int)prev[i]) >> 1));
            }
            break;
        case 4:
            for (int i = 0; i < fb && i < rb; i++) {
                /* a=0, c=0 时 Paeth 恒为 b=prev[i] */
                cur[i] = (u8)(src[i] + prev[i]);
            }
            for (int i = fb; i < rb; i++) {
                int a = cur[i - fb];
                int b = prev[i];
                int c = prev[i - fb];
                cur[i] = (u8)(src[i] + (u8)png_paeth(a, b, c));
            }
            break;
        default:
            ret = -5;
            break;
        }
        if (ret) break;

        while (dy_cursor < dh && ymap[dy_cursor] < (int)y) dy_cursor++;
        while (dy_cursor < dh && ymap[dy_cursor] == (int)y) {
            lv_color_t *drow = dst + (u32)dy_cursor * dw;
            for (int dx = 0; dx < dw; dx++) {
                png_emit_pixel(&p, cur, xmap[dx], &drow[dx]);
            }
            dy_cursor++;
        }
        u8 *t = prev; prev = cur; cur = t;
    }

    free(xmap); free(ymap);
    free(prev); free(cur); free(raw);
    inflateEnd(&strm);
    if (ret == 0) {
        printf("[SD_IMG] png ok %ux%u ct=%u bd=%u\n", (unsigned)p.width, (unsigned)p.height,
               p.color_type, p.bit_depth);
    } else {
        printf("[SD_IMG] png fail ret=%d %ux%u ct=%u bd=%u\n", ret,
               (unsigned)p.width, (unsigned)p.height, p.color_type, p.bit_depth);
    }
    return ret;
}
#endif /* SD 流式 PNG 解码 */

static int decode_bmp_fp(FILE *fp, const u8 *pre, int pre_len, lv_color_t *dst, int dw, int dh)
{
    u8 hdr[54];
    memset(hdr, 0, sizeof(hdr));
    int have = pre_len < 54 ? pre_len : 54;
    memcpy(hdr, pre, (size_t)have);
    if (fread(hdr + have, 1, (u32)(54 - have), fp) != (int)(54 - have)) return -1;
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
    u32 cur_off = 54;
    if (bpp == 8) {
        u32 clr_used = rd32le(hdr + 46);
        if (clr_used == 0 || clr_used > 256) clr_used = 256;
        u32 pal_off = 14 + bi_size;
        if (pal_off < cur_off) return -6;
        img_skip_bytes(fp, pal_off - cur_off);
        cur_off = pal_off;
        u8 pb[1024];
        u32 pal_bytes = clr_used * 4;
        if (fread(pb, 1, pal_bytes, fp) != (int)pal_bytes) return -6;
        cur_off += pal_bytes;
        for (u32 i = 0; i < clr_used; i++) {
            pal[i * 3 + 0] = pb[i * 4 + 2];
            pal[i * 3 + 1] = pb[i * 4 + 1];
            pal[i * 3 + 2] = pb[i * 4 + 0];
        }
    }

    if (off < cur_off) return -6;
    img_skip_bytes(fp, off - cur_off);

    u32 stride = (((u32)w * bpp + 31) / 32) * 4;
    int row_bytes = w * bpp / 8;
    if (row_bytes <= 0 || stride < (u32)row_bytes) return -7;
    u8 *row = (u8 *)malloc(stride);
    if (!row) return -1;

    cover_map_t map;
    cover_map_init(&map, w, h, dw, dh);

    for (int r = 0; r < h; r++) {
        int sy = topdown ? r : (h - 1 - r);
        int need_row = 0;
        for (int dy = 0; dy < dh; dy++) {
            if (map_dst_to_src(dy, map.crop_y, map.crop_h, dh) == sy) { need_row = 1; break; }
        }
        if (!need_row) {
            img_skip_bytes(fp, stride);
            continue;
        }
        if (fread(row, 1, stride, fp) != (int)stride) {
            free(row);
            return -7;
        }
        for (int dy = 0; dy < dh; dy++) {
            if (map_dst_to_src(dy, map.crop_y, map.crop_h, dh) != sy) continue;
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
    }
    free(row);
    return 0;
}

#if LV_USE_GIF
static int decode_gif_fp(FILE *fp, const u8 *pre, int pre_len, lv_color_t *dst, int dw, int dh)
{
    const u32 pad = 1024;
    const u32 max_size = 1536 * 1024;
    u32 cap = 16 * 1024;
    u8 *in = (u8 *)malloc(cap + pad);
    if (!in) return -1;
    u32 got = 0;
    if (pre && pre_len > 0) {
        if ((u32)pre_len > cap) pre_len = (int)cap;
        memcpy(in, pre, (size_t)pre_len);
        got = (u32)pre_len;
    }
    while (got < max_size) {
        if (got + 4096 > cap) {
            u32 ncap = cap * 2;
            if (ncap > max_size + 4096) ncap = max_size + 4096;
            if (ncap <= cap) break;
            u8 *nb = (u8 *)realloc(in, ncap + pad);
            if (!nb) { free(in); return -1; }
            in = nb;
            cap = ncap;
        }
        u32 want = cap - got;
        if (want > 4096) want = 4096;
        if (want > max_size - got) want = max_size - got;
        if (want == 0) break;
        int r = fread(in + got, 1, want, fp);
        if (r <= 0) break;
        got += (u32)r;
    }
    u32 fsize = got;
    if (fsize < 13) {
        printf("[SD_IMG] gif size bad %u\n", (unsigned)fsize);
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

    gd_set_bg_color(0, 0, 0);   /* 透明区域按页面黑底合成（与背景播放一致） */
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
    if (!g_photo_fs_lock_ready) {
        os_mutex_create(&g_photo_fs_lock);
        g_photo_fs_lock_ready = 1;
    }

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
    if (!g_boot_inited || g_sd_power_off || g_reprobe_busy) return 0;
    return sdcard_storage_device_ready("sd0") ? 1 : 0;
}

static void sd_media_drop_scans(void);

int sd_media_is_powered_off(void)
{
    return g_sd_power_off ? 1 : 0;
}

int sd_media_is_reprobe_busy(void)
{
    return g_reprobe_busy ? 1 : 0;
}

/* 1=SD 当前可做文件 IO（已启动、未断电、不在 reprobe 上电/挂载过程中） */
int sd_media_is_accessible(void)
{
    int ok;
    spin_lock(&g_sd_state_lock);
    ok = (g_boot_inited && !g_sd_power_off && !g_reprobe_busy) ? 1 : 0;
    spin_unlock(&g_sd_state_lock);
    return ok;
}

/* 息屏省电：停播放 -> 释放扫描句柄 -> 卸载文件系统 -> PA4 拉高断电。
   唤醒后首次 sd_media_reprobe()/扫描会自动上电并重新挂载。 */
void sd_media_power_off(void)
{
    u8 busy;

    spin_lock(&g_sd_state_lock);
    busy = (!g_boot_inited || g_sd_power_off || g_reprobe_busy) ? 1 : 0;
    if (!busy) {
        g_sd_power_off = 1;     /* 先占位，防止与 reprobe 并发 */
        g_sd_last_ready = 0;    /* 重新上电后 poll 会报“卡插入”，触发界面刷新 */
        g_last_reprobe_ms = 0;  /* 唤醒后立即允许 reprobe */
    }
    spin_unlock(&g_sd_state_lock);
    if (busy) return;

    printf("[SD_MEDIA] power off\n");
    sd_music_release();
    sd_media_drop_scans();
    unmount("storage/sd0");
    gpio_direction_output(SD_POWER_GPIO, 1);   /* PA4 高 = 断电 */
}

/* 强制重新探测卡：停播放、卸载旧挂载、TF 卡断电再上电、重新 mount 触发
   dev_open -> sdx_init_card。返回 0 成功。带节流避免短时间反复重试。 */
int sd_media_reprobe(void)
{
    u32 now;
    int ret;
    u8 from_power_off;

    spin_lock(&g_sd_state_lock);
    if (g_reprobe_busy) {
        spin_unlock(&g_sd_state_lock);
        return -1;
    }
    now = timer_get_ms();
    if (g_last_reprobe_ms != 0 && (now - g_last_reprobe_ms) < 1200) {
        spin_unlock(&g_sd_state_lock);
        return -1;
    }
    g_reprobe_busy = 1;
    g_last_reprobe_ms = now ? now : 1;
    from_power_off = g_sd_power_off;
    g_sd_power_off = 0;         /* 由 g_reprobe_busy 继续挡住期间的 SD 访问 */
    spin_unlock(&g_sd_state_lock);

    printf("[SD_MEDIA] reprobe sd0%s\n", from_power_off ? " (from power off)" : "");
    if (sd_music_active()) {
        sd_music_stop();
    }
    sd_media_drop_scans();

    /* PA4 低有效：先断电让卡复位，再上电 */
    gpio_direction_output(SD_POWER_GPIO, 1);
    mdelay(120);
    gpio_direction_output(SD_POWER_GPIO, SD_POWER_ON_LEVEL);
    mdelay(150);

    ret = sdcard_storage_device_reprobe("sd0");
    spin_lock(&g_sd_state_lock);
    g_reprobe_busy = 0;
    spin_unlock(&g_sd_state_lock);
    printf("[SD_MEDIA] reprobe ret=%d ready=%d\n", ret, sd_media_ready());
    return (ret == 0) ? 0 : -1;
}

int sd_media_scan_photos(void)
{
    if (!sd_media_ready()) {
        if (sd_media_reprobe() != 0) return 0;
    }

    sd_media_file_t *tmp = (sd_media_file_t *)malloc(sizeof(*tmp) * SD_MEDIA_MAX_PHOTOS);
    if (!tmp) return 0;

    struct vfscan *new_fs = NULL;
    int n = scan_candidates(k_photo_dirs, ARRAY_SIZE(k_photo_dirs),
                            "-tJPGPNGBMPGIF -sn", 1,
                            tmp, SD_MEDIA_MAX_PHOTOS,
                            "-r -tJPGPNGBMPGIF -sn", &new_fs);
    if (n < 0) {
        /* 挂载状态还在但卡读不出（拔插过卡）：重新探测后重试一次 */
        if (sd_media_reprobe() == 0) {
            n = scan_candidates(k_photo_dirs, ARRAY_SIZE(k_photo_dirs),
                                "-tJPGPNGBMPGIF -sn", 1,
                                tmp, SD_MEDIA_MAX_PHOTOS,
                                "-r -tJPGPNGBMPGIF -sn", &new_fs);
        }
    }
    if (n < 0) n = 0;

    photo_fs_lock();
    if (g_photo_fs) {
        fscan_release(g_photo_fs);
        g_photo_fs = NULL;
    }
    g_photo_cnt = 0;
    if (n > 0) {
        memcpy(g_photos, tmp, (size_t)n * sizeof(*tmp));
        g_photo_cnt = n;
        g_photo_fs = new_fs;
    } else if (new_fs) {
        fscan_release(new_fs);
    }
    photo_fs_unlock();
    free(tmp);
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
    if (fp) {
        printf("[SD_IMG] open_rel direct ok %s\n", rel_path);
        return fp;
    }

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
    photo_fs_lock();
    if (!g_photo_fs || idx < 0 || idx >= g_photo_cnt) {
        photo_fs_unlock();
        return -1;
    }
    int sidx = g_photos[idx].scan_idx ? g_photos[idx].scan_idx : (idx + 1);
    FILE *fp = fselect(g_photo_fs, FSEL_BY_NUMBER, sidx);
    photo_fs_unlock();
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
    /* 预读 8 字节后保持顺序读取（不回绕/不依赖 fseek），各解码器接着已读位置继续 */
    u8 hdr[8] = {0};
    int n = fread(hdr, 1, sizeof(hdr), fp);

    if (n >= 2 && hdr[0] == 0xFF && hdr[1] == 0xD8) {
#if LV_USE_SJPG
        return decode_jpeg_fp(fp, hdr, n, dst, dst_w, dst_h);
#else
        return -2;
#endif
    } else if (n >= 8 && hdr[0] == 0x89 && hdr[1] == 'P' && hdr[2] == 'N' && hdr[3] == 'G') {
#if 1
        return decode_png_fp(fp, hdr, dst, dst_w, dst_h);
#else
        return -2;
#endif
    } else if (n >= 2 && hdr[0] == 'B' && hdr[1] == 'M') {
        return decode_bmp_fp(fp, hdr, n, dst, dst_w, dst_h);
    } else if (n >= 6 && (memcmp(hdr, "GIF87a", 6) == 0 || memcmp(hdr, "GIF89a", 6) == 0)) {
#if LV_USE_GIF
        return decode_gif_fp(fp, hdr, n, dst, dst_w, dst_h);
#else
        return -2;
#endif
    }
    printf("[SD_IMG] unknown format n=%d hdr=%02X %02X %02X %02X %02X %02X %02X %02X\n",
           n, hdr[0], hdr[1], hdr[2], hdr[3], hdr[4], hdr[5], hdr[6], hdr[7]);
    return -2;
}

int sd_media_photo_decode(int idx, lv_color_t *dst, int dst_w, int dst_h)
{
    if (!dst || dst_w <= 0 || dst_h <= 0) return -1;
    char name_log[SD_MEDIA_NAME_LEN] = {0};
    photo_fs_lock();
    if (!g_photo_fs || idx < 0 || idx >= g_photo_cnt) {
        photo_fs_unlock();
        return -1;
    }
    int sidx = g_photos[idx].scan_idx ? g_photos[idx].scan_idx : (idx + 1);
    memcpy(name_log, g_photos[idx].name, sizeof(name_log) - 1);
    FILE *fp = fselect(g_photo_fs, FSEL_BY_NUMBER, sidx);
    photo_fs_unlock();
    if (!fp) {
        printf("[SD_IMG] select %d fail\n", idx);
        return -1;
    }
    int ret = decode_fp_auto(fp, dst, dst_w, dst_h);
    fclose(fp);
    if (ret == 0) {
        printf("[SD_IMG] decoded %s (%ux%u)\n", name_log, dst_w, dst_h);
    } else {
        printf("[SD_IMG] decode fail idx=%d name=%s ret=%d\n", idx, name_log, ret);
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

/* ---------------- 后台异步解码句柄 / EXIF 快速缩略图 ---------------- */
typedef struct {
    FILE *fp;
    struct vfscan *fs;
    char name[SD_MEDIA_NAME_LEN];
} sd_photo_fh_t;

void *sd_media_photo_open_idx(int idx)
{
    photo_fs_lock();
    if (!g_photo_fs || idx < 0 || idx >= g_photo_cnt) {
        photo_fs_unlock();
        return NULL;
    }
    int sidx = g_photos[idx].scan_idx ? g_photos[idx].scan_idx : (idx + 1);
    FILE *fp = fselect(g_photo_fs, FSEL_BY_NUMBER, sidx);
    char name[SD_MEDIA_NAME_LEN] = {0};
    memcpy(name, g_photos[idx].key, sizeof(name) - 1);
    photo_fs_unlock();
    if (!fp) return NULL;
    sd_photo_fh_t *h = (sd_photo_fh_t *)malloc(sizeof(*h));
    if (!h) {
        fclose(fp);
        return NULL;
    }
    h->fp = fp;
    h->fs = NULL;
    memcpy(h->name, name, sizeof(h->name));
    return h;
}

void *sd_media_photo_open_path(const char *rel_path)
{
    if (!rel_path || !rel_path[0] || !sd_media_ready()) return NULL;
    struct vfscan *fs = NULL;
    FILE *fp = open_rel_file_ex(rel_path, &fs);
    if (!fp) return NULL;
    sd_photo_fh_t *h = (sd_photo_fh_t *)malloc(sizeof(*h));
    if (!h) {
        fclose(fp);
        if (fs) fscan_release(fs);
        return NULL;
    }
    h->fp = fp;
    h->fs = fs;
    strncpy(h->name, rel_path, sizeof(h->name) - 1);
    h->name[sizeof(h->name) - 1] = 0;
    return h;
}

int sd_media_photo_decode_fh(void *fh, lv_color_t *dst, int dst_w, int dst_h)
{
    sd_photo_fh_t *h = (sd_photo_fh_t *)fh;
    if (!h || !h->fp || !dst || dst_w <= 0 || dst_h <= 0) return -1;
    u32 t0 = lv_tick_get();
    int ret = decode_fp_auto(h->fp, dst, dst_w, dst_h);
    printf("[SD_IMG] decode_fh %s %ux%u ret=%d cost=%ums\n",
           h->name, dst_w, dst_h, ret, (unsigned)(lv_tick_get() - t0));
    return ret;
}

void sd_media_photo_close_fh(void *fh)
{
    sd_photo_fh_t *h = (sd_photo_fh_t *)fh;
    if (!h) return;
    if (h->fp) fclose(h->fp);
    if (h->fs) fscan_release(h->fs);
    free(h);
}

int sd_media_photo_decode_exif_thumb_idx(int idx, lv_color_t *dst, int dst_w, int dst_h)
{
#if LV_USE_SJPG
    if (!dst || dst_w <= 0 || dst_h <= 0) return -1;
    photo_fs_lock();
    if (!g_photo_fs || idx < 0 || idx >= g_photo_cnt) {
        photo_fs_unlock();
        return -1;
    }
    int sidx = g_photos[idx].scan_idx ? g_photos[idx].scan_idx : (idx + 1);
    FILE *fp = fselect(g_photo_fs, FSEL_BY_NUMBER, sidx);
    photo_fs_unlock();
    if (!fp) return -1;
    int ret = decode_exif_thumb_fp(fp, dst, dst_w, dst_h);
    fclose(fp);
    return ret;
#else
    (void)idx; (void)dst; (void)dst_w; (void)dst_h;
    return -1;
#endif
}

int sd_media_photo_decode_exif_thumb_path(const char *rel_path, lv_color_t *dst, int dst_w, int dst_h)
{
#if LV_USE_SJPG
    if (!rel_path || !rel_path[0] || !dst || dst_w <= 0 || dst_h <= 0) return -1;
    struct vfscan *fs = NULL;
    FILE *fp = open_rel_file_ex(rel_path, &fs);
    if (!fp) return -1;
    int ret = decode_exif_thumb_fp(fp, dst, dst_w, dst_h);
    fclose(fp);
    if (fs) fscan_release(fs);
    return ret;
#else
    (void)rel_path; (void)dst; (void)dst_w; (void)dst_h;
    return -1;
#endif
}

uint8_t sd_media_path_image_kind(const char *rel_path)
{
    if (!rel_path || !rel_path[0]) return SD_MEDIA_KIND_UNKNOWN;
    return classify_image_ext(rel_path);
}

/* ---------------- 文本文件读取（TXT 查看器） ---------------- */
#define SD_TXT_IN_MAX    (32 * 1024)
#define SD_TXT_CONV_MAX  (48 * 1024)
#define SD_TXT_OUT_MAX   (12 * 1024)

static int txt_utf8_valid(const u8 *s, int len)
{
    int i = 0;
    while (i < len) {
        u8 c = s[i];
        if (c == 0) break;
        if (c < 0x80) { i++; continue; }
        int n;
        u32 cp;
        if ((c & 0xE0) == 0xC0) {
            n = 1; cp = c & 0x1Fu;
            if (cp < 2) return 0;
        } else if ((c & 0xF0) == 0xE0) {
            n = 2; cp = c & 0x0Fu;
        } else if ((c & 0xF8) == 0xF0) {
            n = 3; cp = c & 0x07u;
        } else {
            return 0;
        }
        if (i + n >= len) return 0;
        for (int k = 1; k <= n; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (u32)(s[i + k] & 0x3F);
        }
        if (n == 1 && cp < 0x80) return 0;
        if (n == 2 && cp < 0x800) return 0;
        if (n == 2 && cp >= 0xD800 && cp <= 0xDFFF) return 0;
        if (n == 3 && (cp < 0x10000 || cp > 0x10FFFF)) return 0;
        i += n + 1;
    }
    return 1;
}

static int txt_utf16_to_utf8(const u8 *src, int len, int be, char *out, int out_sz)
{
    int oi = 0;
    if (out == NULL || out_sz <= 0) return 0;
    for (int i = 0; i + 1 < len; i += 2) {
        u32 cp = be ? (((u32)src[i] << 8) | src[i + 1])
                    : (((u32)src[i + 1] << 8) | src[i]);
        if (cp == 0) break;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < len) {
            u16 lo = be ? (u16)(((u16)src[i + 2] << 8) | src[i + 3])
                        : (u16)(((u16)src[i + 3] << 8) | src[i + 2]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (u32)(lo - 0xDC00u));
                i += 2;
            }
        }
        if (cp >= 0xD800 && cp <= 0xDFFF) cp = '?';
        int ni = utf8_emit(out, oi, out_sz, cp);
        if (ni == oi) break;
        oi = ni;
    }
    out[oi] = 0;
    return oi;
}

static int txt_trim_utf8_tail(char *s, int n)
{
    int k = n - 1;
    while (k >= 0 && ((u8)s[k] & 0xC0) == 0x80) k--;
    if (k < 0) return 0;
    u8 lead = (u8)s[k];
    int seq = ((lead & 0xE0) == 0xC0) ? 2 :
              ((lead & 0xF0) == 0xE0) ? 3 :
              ((lead & 0xF8) == 0xF0) ? 4 : 1;
    if (n - k < seq) n = k;
    return n;
}

static int txt_normalize(const char *src, int src_len, char *dst, int dst_sz, int *truncated)
{
    int si = 0, di = 0;
    *truncated = 0;
    while (si < src_len) {
        u8 c = (u8)src[si];
        if (c == 0) break;
        if (di >= dst_sz - 1) { *truncated = 1; break; }
        if (c == '\r') {
            if (si + 1 < src_len && src[si + 1] == '\n') si++;
            dst[di++] = '\n';
            si++;
        } else if (c == '\t') {
            for (int k = 0; k < 2; k++) {
                if (di >= dst_sz - 1) { *truncated = 1; break; }
                dst[di++] = ' ';
            }
            si++;
        } else if (c < 0x20 || c == 0x7F) {
            dst[di++] = ' ';
            si++;
        } else if (c < 0x80) {
            dst[di++] = (char)c;
            si++;
        } else {
            int n = ((c & 0xE0) == 0xC0) ? 2 :
                    ((c & 0xF0) == 0xE0) ? 3 :
                    ((c & 0xF8) == 0xF0) ? 4 : 0;
            if (n == 0 || si + n > src_len) { si++; continue; }
            int ok = 1;
            for (int k = 1; k < n; k++) {
                if (((u8)src[si + k] & 0xC0) != 0x80) { ok = 0; break; }
            }
            if (!ok) { si++; continue; }
            if (di + n > dst_sz - 1) { *truncated = 1; break; }
            memcpy(dst + di, src + si, (size_t)n);
            di += n;
            si += n;
        }
    }
    dst[di] = 0;
    return di;
}

int sd_media_read_text(const char *rel_path, char **out_utf8)
{
    if (out_utf8 == NULL || rel_path == NULL) return -1;
    *out_utf8 = NULL;

    struct vfscan *fs = NULL;
    FILE *fp = open_rel_file_ex(rel_path, &fs);
    if (!fp) return -1;

    u8 *raw = (u8 *)malloc(SD_TXT_IN_MAX + 1);
    if (!raw) {
        fclose(fp);
        if (fs) fscan_release(fs);
        return -1;
    }
    int total = 0;
    while (total < SD_TXT_IN_MAX) {
        int r = fread(raw + total, 1, (u32)(SD_TXT_IN_MAX - total), fp);
        if (r <= 0) break;
        total += r;
    }
    int input_truncated = 0;
    if (total >= SD_TXT_IN_MAX) {
        u8 extra[4];
        if (fread(extra, 1, 1, fp) > 0) input_truncated = 1;
    }
    fclose(fp);
    if (fs) fscan_release(fs);
    raw[total] = 0;

    char *conv = (char *)malloc(SD_TXT_CONV_MAX);
    if (!conv) {
        free(raw);
        return -1;
    }
    conv[0] = 0;

    if (total >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        int n = total - 3;
        if (n > SD_TXT_CONV_MAX - 1) n = SD_TXT_CONV_MAX - 1;
        memcpy(conv, raw + 3, (size_t)n);
        n = txt_trim_utf8_tail(conv, n);
        conv[n] = 0;
    } else if (total >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        txt_utf16_to_utf8(raw + 2, total - 2, 0, conv, SD_TXT_CONV_MAX - 1);
    } else if (total >= 2 && raw[0] == 0xFE && raw[1] == 0xFF) {
        txt_utf16_to_utf8(raw + 2, total - 2, 1, conv, SD_TXT_CONV_MAX - 1);
    } else if (txt_utf8_valid(raw, total)) {
        int n = total;
        if (n > SD_TXT_CONV_MAX - 1) n = SD_TXT_CONV_MAX - 1;
        memcpy(conv, raw, (size_t)n);
        n = txt_trim_utf8_tail(conv, n);
        conv[n] = 0;
    } else if (utf16le_plausible(raw, total & ~1)) {
        txt_utf16_to_utf8(raw, total & ~1, 0, conv, SD_TXT_CONV_MAX - 1);
    } else {
        bt_gbk_to_utf8(conv, SD_TXT_CONV_MAX, raw, total);
    }
    free(raw);

    char *out = (char *)malloc(SD_TXT_OUT_MAX + 64);
    if (!out) {
        free(conv);
        return -1;
    }
    int out_truncated = 0;
    int oi = txt_normalize(conv, (int)strlen(conv), out, SD_TXT_OUT_MAX, &out_truncated);
    free(conv);
    if (input_truncated || out_truncated) {
        static const char note[] = "\n...(内容过长，已截断)";
        int nl = (int)sizeof(note) - 1;
        if (oi + nl < SD_TXT_OUT_MAX) {
            memcpy(out + oi, note, (size_t)nl);
            oi += nl;
        }
    }
    out[oi] = 0;
    *out_utf8 = out;
    printf("[SD_TXT] read %s -> %d bytes%s\n", rel_path, oi,
           (input_truncated || out_truncated) ? " (truncated)" : "");
    return 0;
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
static volatile u32 g_music_start_ms;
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
    case AUDIO_SERVER_EVENT_CURR_TIME: {
        int t = argv[1];
        if (t < 0) break;
        /* 切歌瞬间旧曲目残留的 CURR_TIME 可能大于新曲目总时长，
           直接采用会让进度条短暂跳到满格，这里过滤掉 */
        if (g_music_total_sec > 0 && t > g_music_total_sec + 2) break;
        /* 新曲目刚打开的前 1.2s 内，旧曲目排队中的 CURR_TIME 可能偏大，丢弃 */
        if ((u32)(timer_get_ms() - g_music_start_ms) < 1200 && t > 5) break;
        g_music_pos_sec = t;
        if (t > 0) g_music_progressed = 1;
        break;
    }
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

/* 停止并释放 audio_server dec 句柄（息屏/断电/拔卡等真正结束播放时用）。
   切歌路径仍用 sd_music_stop() 复用同一个 server，避免每首重开。 */
void sd_music_release(void)
{
    sd_music_stop();
    if (g_dec_server) {
        server_close(g_dec_server);
        g_dec_server = NULL;
    }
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
    g_music_start_ms = timer_get_ms();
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
    if (!sd_media_ready()) {
        /* 息屏断电后唤醒：按需重新上电挂载，避免播放按钮直接失败 */
        if (sd_media_reprobe() != 0) return -1;
    }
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
    if (!sd_media_ready()) {
        if (sd_media_reprobe() != 0) return -1;
    }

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
    photo_fs_lock();
    if (g_photo_fs) {
        fscan_release(g_photo_fs);
        g_photo_fs = NULL;
    }
    g_photo_cnt = 0;
    photo_fs_unlock();
    if (g_music_fs) {
        fscan_release(g_music_fs);
        g_music_fs = NULL;
    }
    g_music_cnt = 0;
}

int sd_media_poll(void)
{
    int ready;

    if (g_sd_power_off) return 0;
    ready = sd_media_ready() ? 1 : 0;
    if (ready == g_sd_last_ready) return 0;
    g_sd_last_ready = (int8_t)ready;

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
