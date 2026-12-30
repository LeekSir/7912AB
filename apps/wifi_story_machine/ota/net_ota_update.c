/*
 * 网络 OTA：支持双备份（当前机型 CONFIG_DOUBLE_BANK_ENABLE=1）与单备份兜底。
 *
 * 双备份数据通路：
 *   http_ops.read() -> get_update_data()/net_fwrite() -> dual_bank 写另一 bank
 *   -> burn boot info -> 2s 后自动复位，uboot 启动新 bank。
 * 单备份数据通路：
 *   http_ops.read() -> update_op_api_t.f_read() -> NET_UFW_UPDATA loader -> uboot net_ota。
 *
 * 说明：
 *   - 新升级页先异步检查 manifest（版本对比），确认新版本后再启动下载。
 *   - 旧豆包页仍可调用 net_ota_update_start() 一步完成检查+下载。
 *   - 双备份下载过程中通过 http_update_set_progress_cb() 回传百分比。
 */

#include "system/includes.h"
#include "app_config.h"
#include "asm/power_interface.h"
#include "fs/fs.h"
#include "asm/crc16.h"
#include "update/update.h"
#include "update/update_loader_download.h"
#include "update/http_update.h"
#include "http/http_cli.h"
#include "wifi/wifi_connect.h"
#include "syscfg/syscfg_id.h"
#include "net_ota_update.h"

#if CONFIG_OTA_NET_UPDATE

#define NET_OTA_RECV_BUF_SIZE   (8 * 1024)
#define NET_OTA_RECONNECT_MAX   5
#define NET_OTA_TIMEOUT_MS      15000
/* SDK 的 http_ops.read() 按自己的 4K 环形缓存长度写目标地址，不保证 <= 请求长度；
   所有网络读必须落在 >=4K 的暂存区，不能直接写 loader 的小 buffer */
#define NET_OTA_HTTP_BUF_SIZE   (4 * 1024)

struct net_ota_ctx {
    volatile u8 busy;
    volatile u8 state;
    volatile u8 percent;
    volatile int err;
    volatile u32 total;
    volatile u32 downloaded;
    volatile u32 payload_total;     /* loader 通知的升级内容大小 */
    volatile u32 payload_done;

    /* 检查更新（版本对比） */
    volatile u8 check_busy;
    volatile u8 check_state;
    volatile int check_err;
    char check_url[512];
    char fw_url[512];
    char server_ver[16];
    char ui_url[512];           /* 清单可选：界面资源包（UIPACKRES） */
    u32  ui_len;
    u16  ui_crc;
    u8   ui_crc_set;
    u8   app_need_update;       /* 本次需要升级 app */
    u8   ui_need_update;        /* 本次需要升级界面资源 */
    u8   ui_done;
    u8   ui_deferred;           /* 1=app 升级优先，UI 资源留给新固件启动后补下 */
    u8   pct_base;              /* 当前阶段进度映射起点/跨度 */
    u8   pct_span;

    char url[512];
    char http_header[768];
    httpcli_ctx ctx;
    const struct net_download_ops *ops;
    u32 pos;            /* 已交给 loader 的 HTTP 流位置 */
    u32 want_pos;       /* loader 下一次期望的偏移 */
    u8 connected;

    u8 net_buf[NET_OTA_HTTP_BUF_SIZE];  /* http_ops 读出的数据暂存 */
    u16 net_len;
    u16 net_pos;
};

static struct net_ota_ctx net_ota;
static void net_ota_version_set(const char *ver);

static int net_ota_http_cb(void *ctx, void *buf, unsigned int size, void *priv, httpin_status status)
{
    struct net_ota_ctx *o = priv;

    if (status == HTTPIN_HEADER) {
        if (o->ctx.lowRange == 0 && o->ctx.content_length > 0) {
            o->total = o->ctx.content_length;
        }
    } else if (status == HTTPIN_ERROR) {
        printf("[NET_OTA] http error\n");
    }
    return 0;
}

static void net_ota_http_close(struct net_ota_ctx *o)
{
    if (o->connected) {
        o->ops->close(&o->ctx);
        o->connected = 0;
    }
}

/* ---------------- 界面资源（UIPACKRES）在线更新 ----------------
 * UIPACKRES 是 UIPACKRES_ADR 起始的独立预留区文件，网络 OTA 的
 * db_update_files_data.bin 不包含它，所以 GIF/界面资源需要单独下载并直接
 * 写预留区。文件格式为 pack_res 的 SDFILE 文件头（32 字节）：
 *   [0..1] head_crc  [2..3] data_crc  [4..7] data_off(0x20)
 *   [8..11] file_len [16..] name="ui"
 * 写完后 head_crc/data_crc 双重校验，复位让 sdfile 重新挂载。 */
#define UI_RES_PATH        "mnt/sdfile/EXT_RESERVED/uipackres"
#define UI_RES_MAX_SIZE    (0xC0000)
#define UI_RES_SECTOR      4096
#define UI_RES_DATA_OFF    0x20
#define UI_RES_HEAD_LEN    32

static u16 net_ota_rd16(const u8 *p)
{
    return (u16)(p[0] | ((u16)p[1] << 8));
}

static u32 net_ota_rd32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

/* 校验 32 字节资源文件头；成功输出 data_crc / len */
static int net_ota_ui_head_parse(const u8 *h, u16 *data_crc, u32 *len)
{
    u16 head_crc = net_ota_rd16(h + 0);
    u16 dcrc = net_ota_rd16(h + 2);
    u32 data_off = net_ota_rd32(h + 4);
    u32 flen = net_ota_rd32(h + 8);

    if (data_off != UI_RES_DATA_OFF || flen <= data_off || flen > UI_RES_MAX_SIZE) {
        return -1;
    }
    if (memcmp(h + 16, "ui", 2) != 0) {
        return -1;
    }
    if (CRC16(h + 2, UI_RES_HEAD_LEN - 2) != head_crc) {
        return -1;
    }
    if (data_crc) *data_crc = dcrc;
    if (len) *len = flen;
    return 0;
}

/* 找 UIPACKRES 在 flash 的基址（兼容 sclust 是 CPU 地址或已是 flash 地址两种情况） */
static int net_ota_ui_find_addr(u32 *out_addr)
{
    FILE *fp;
    struct vfs_attr attr;
    u32 cand[2];
    u8 hdr[UI_RES_HEAD_LEN];
    int cnt;

#ifdef CONFIG_UI_PACKRES_ADR
    /* 固件布局已固定 UIPACKRES_ADR（7912AB 物理 flash 0x73f000）。
       注意 sdfile_reserve_zone_* 内部还会调 sdfile_cpu_addr2flash_addr()，
       所以这里必须传 CPU 映射地址（flash_addr2cpu_addr 的逆换算），
       不能再传 flash 物理偏移，否则会二次换算读到非法地址。 */
    if (CONFIG_UI_PACKRES_ADR != 0) {
        u32 cpu_addr = sdfile_flash_addr2cpu_addr((u32)CONFIG_UI_PACKRES_ADR);
        memset(hdr, 0, sizeof(hdr));
        sdfile_reserve_zone_read(hdr, cpu_addr, sizeof(hdr), 0);
        *out_addr = cpu_addr;
        if (net_ota_ui_head_parse(hdr, NULL, NULL) == 0) {
            printf("[NET_OTA] ui res addr=0x%x (fixed)\n", *out_addr);
        } else {
            /* 固定地址区空白/头损坏：仍按固定地址写回，下载过程会重建文件头 */
            printf("[NET_OTA] ui res head invalid, use fixed addr=0x%x\n", *out_addr);
        }
        return 0;
    }
#endif

    fp = fopen(UI_RES_PATH, "r");
    if (!fp) {
        printf("[NET_OTA] ui res file not found\n");
        return -1;
    }
    memset(&attr, 0, sizeof(attr));
    fget_attrs(fp, &attr);
    fclose(fp);
    if (attr.sclust == 0) {
        printf("[NET_OTA] ui res sclust=0\n");
        return -1;
    }
    /* attr.sclust 通常是 sdfile 的 CPU 映射地址；只有它落在 flash 偏移范围时才按 flash 偏移再试一次 */
    cand[0] = attr.sclust;
    cnt = 1;
    if ((u32)attr.sclust < (u32)__FLASH_SIZE__) {
        u32 conv = sdfile_flash_addr2cpu_addr(attr.sclust);
        if (conv != attr.sclust) {
            cand[1] = conv;
            cnt = 2;
        }
    }
    for (int i = 0; i < cnt; i++) {
        memset(hdr, 0, sizeof(hdr));
        sdfile_reserve_zone_read(hdr, cand[i], sizeof(hdr), 0);
        if (net_ota_ui_head_parse(hdr, NULL, NULL) == 0) {
            *out_addr = cand[i];
            printf("[NET_OTA] ui res addr=0x%x (sclust=0x%x)\n",
                   cand[i], attr.sclust);
            return 0;
        }
    }
    /* 头损坏时仍按正确地址写回，下载过程会重建文件头 */
#ifdef CONFIG_UI_PACKRES_ADR
    if (CONFIG_UI_PACKRES_ADR != 0) {
        *out_addr = sdfile_flash_addr2cpu_addr((u32)CONFIG_UI_PACKRES_ADR);
    } else
#endif
    {
        *out_addr = attr.sclust;
    }
    printf("[NET_OTA] ui res head invalid, use addr=0x%x\n", *out_addr);
    return 0;
}

static int net_ota_ui_get_current(u32 *len, u16 *crc)
{
    u32 addr;
    u8 hdr[UI_RES_HEAD_LEN];

    if (net_ota_ui_find_addr(&addr) != 0) {
        return -1;
    }
    memset(hdr, 0, sizeof(hdr));
    sdfile_reserve_zone_read(hdr, addr, sizeof(hdr), 0);
    return net_ota_ui_head_parse(hdr, crc, len);
}

/* 回读 flash 校验 packres 文件头 CRC 与内容 CRC（同 expand_zone_file_update.c） */
static int net_ota_ui_verify_flash(u32 file_addr, u8 *buf, u32 buf_size)
{
    u32 file_offset, file_len, pos, read_len;
    u16 head_crc, file_crc, calc;

    if (!buf || buf_size < UI_RES_SECTOR) {
        return -1;
    }
    sdfile_reserve_zone_read(buf, file_addr, UI_RES_SECTOR, 0);
    head_crc = net_ota_rd16(buf + 0);
    file_crc = net_ota_rd16(buf + 2);
    file_offset = net_ota_rd32(buf + 4);
    file_len = net_ota_rd32(buf + 8);
    if (file_offset != UI_RES_DATA_OFF || file_len <= file_offset ||
        file_len > UI_RES_MAX_SIZE) {
        return -1;
    }
    calc = CRC16(buf + 2, file_offset - 2);
    if (calc != head_crc) {
        return -1;
    }
    read_len = UI_RES_SECTOR - file_offset;
    if (read_len > file_len - file_offset) {
        read_len = file_len - file_offset;
    }
    calc = CRC16(buf + file_offset, read_len);
    pos = file_offset + read_len;
    while (pos < file_len) {
        u32 want = UI_RES_SECTOR;
        if (want > file_len - pos) {
            want = file_len - pos;
        }
        sdfile_reserve_zone_read(buf, file_addr + pos, UI_RES_SECTOR, 0);
        calc = CRC16_with_initval(buf, want, calc);
        pos += want;
    }
    return (calc == file_crc) ? 0 : -1;
}

static int net_ota_ui_sector_write(u32 addr, const u8 *data)
{
    sdfile_reserve_zone_erase(addr, UI_RES_SECTOR, 0);
    sdfile_reserve_zone_write((void *)data, addr, UI_RES_SECTOR, 0);
    return 0;
}

static void net_ota_ui_progress(struct net_ota_ctx *o, u32 done, u32 total)
{
    u32 p;
    if (!total) return;
    p = (u32)((unsigned long long)done * 100ULL / total);
    if (p > 99) p = 99;
    p = o->pct_base + (p * o->pct_span) / 100;
    if (p > o->percent) {
        o->percent = (u8)p;
    }
}

static int net_ota_ui_http_cb(void *ctx, void *buf, unsigned int size, void *priv,
                              httpin_status status)
{
    (void)ctx; (void)buf; (void)size; (void)priv;
    if (status == HTTPIN_ERROR) {
        printf("[NET_OTA] ui http error\n");
    }
    return 0;
}

/* 下载清单里的 ui_url 并写入 UIPACKRES 预留区。
 * 先校验文件头/长度，再逐 4K 写扇区；全部收完校验 data_crc 后最后写第 0 扇区
 * （避免中途断电时文件头指向未写完的数据）。返回 0 成功。 */
static int net_ota_ui_download(struct net_ota_ctx *o)
{
    u8 *s0 = NULL, *sec = NULL, *io = NULL;
    u32 base_addr = 0;
    u32 file_len = o->ui_len;
    u16 expect_crc = o->ui_crc;
    int ret = -1;
    int attempt;

    if (!o->ui_url[0] || file_len <= UI_RES_DATA_OFF || file_len > UI_RES_MAX_SIZE) {
        printf("[NET_OTA] ui manifest invalid len=%u\n", file_len);
        return -3;
    }
    if (net_ota_ui_find_addr(&base_addr) != 0) {
        return -10;     /* 界面资源区地址查找失败（与“未联网 -2”区分） */
    }
    if (base_addr & (UI_RES_SECTOR - 1)) {
        printf("[NET_OTA] ui addr unaligned 0x%x\n", base_addr);
        return -11;
    }
    s0 = (u8 *)malloc(UI_RES_SECTOR);
    sec = (u8 *)malloc(UI_RES_SECTOR);
    io = (u8 *)malloc(UI_RES_SECTOR);
    if (!s0 || !sec || !io) {
        printf("[NET_OTA] ui buf alloc fail\n");
        goto out;
    }

    for (attempt = 0; attempt < 3; attempt++) {
        httpcli_ctx ctx;
        char http_header[768];
        u32 got = 0;
        u32 crc_calc = 0;
        u32 sec_fill = 0;
        u32 sec_idx = 0;
        u8 hdr_ok = 0;
        u16 hdr_crc = 0;
        int crc_started = 0;
        int empty_retry = 0;
        int stream_ok = 1;

        memset(&ctx, 0, sizeof(ctx));
        ctx.url = o->ui_url;
        ctx.connection = "close";
        ctx.cb = net_ota_ui_http_cb;
        ctx.user_http_header = ota_http_build_get_header(o->ui_url, http_header,
                                                         sizeof(http_header));
        ctx.timeout_millsec = 20000;
        if (o->ops->init(&ctx) != HERROR_OK) {
            o->ops->close(&ctx);
            printf("[NET_OTA] ui connect fail (try %d)\n", attempt + 1);
            msleep(500);
            continue;
        }
        if (ctx.content_length > 0 && (u32)ctx.content_length != file_len) {
            printf("[NET_OTA] ui content_length %d != %u\n", ctx.content_length, file_len);
            o->ops->close(&ctx);
            ret = -3;
            goto out;
        }
        printf("[NET_OTA] ui download %s len=%u\n", o->ui_url, file_len);

        while (got < file_len && stream_ok) {
            int r = o->ops->read(&ctx, (char *)io, UI_RES_SECTOR);
            u32 pos;

            if (r == 0) {
                if (++empty_retry > 50) {
                    stream_ok = 0;
                    break;
                }
                msleep(10);
                continue;
            }
            if (r < 0) {
                stream_ok = 0;
                break;
            }
            empty_retry = 0;
            pos = 0;
            while (pos < (u32)r && got < file_len) {
                u32 take = (u32)r - pos;
                u32 room = UI_RES_SECTOR - sec_fill;
                u8 *dst;

                if (take > room) take = room;
                if (take > file_len - got) take = file_len - got;
                dst = (sec_idx == 0) ? (s0 + sec_fill) : (sec + sec_fill);
                memcpy(dst, io + pos, take);
                sec_fill += take;
                got += take;
                pos += take;

                if (sec_fill == UI_RES_SECTOR) {
                    if (sec_idx == 0) {
                        u32 parsed_len = 0;
                        u16 parsed_crc = 0;
                        if (net_ota_ui_head_parse(s0, &parsed_crc, &parsed_len) != 0 ||
                            parsed_len != file_len ||
                            (o->ui_crc_set && parsed_crc != expect_crc)) {
                            printf("[NET_OTA] ui header mismatch len=%u crc=0x%x\n",
                                   parsed_len, parsed_crc);
                            stream_ok = 0;
                            break;
                        }
                        hdr_crc = parsed_crc;
                        hdr_ok = 1;
                        crc_calc = CRC16(s0 + UI_RES_DATA_OFF,
                                         UI_RES_SECTOR - UI_RES_DATA_OFF);
                        crc_started = 1;
                    } else {
                        if (!hdr_ok) {
                            stream_ok = 0;
                            break;
                        }
                        crc_calc = CRC16_with_initval(sec, UI_RES_SECTOR, crc_calc);
                        net_ota_ui_sector_write(base_addr + sec_idx * UI_RES_SECTOR, sec);
                    }
                    sec_idx++;
                    sec_fill = 0;
                    net_ota_ui_progress(o, got, file_len);
                }
            }
        }
        o->ops->close(&ctx);

        if (!stream_ok || got != file_len) {
            printf("[NET_OTA] ui download interrupted %u/%u (try %d)\n",
                   got, file_len, attempt + 1);
            msleep(300);
            continue;
        }
        if (!hdr_ok) {
            /* file_len < 4K 的异常情况，不常见 */
            printf("[NET_OTA] ui file too small\n");
            continue;
        }
        if (sec_fill > 0) {
            memset(sec + sec_fill, 0xFF, UI_RES_SECTOR - sec_fill);
            crc_calc = CRC16_with_initval(sec, sec_fill, crc_calc);
            net_ota_ui_sector_write(base_addr + sec_idx * UI_RES_SECTOR, sec);
        }
        if (crc_calc != hdr_crc) {
            printf("[NET_OTA] ui data crc mismatch 0x%x != 0x%x\n", crc_calc, hdr_crc);
            continue;
        }
        /* 数据全部写完且校验通过，最后写第 0 扇区（文件头） */
        net_ota_ui_sector_write(base_addr, s0);
        if (net_ota_ui_verify_flash(base_addr, io, UI_RES_SECTOR) != 0) {
            printf("[NET_OTA] ui flash verify failed\n");
            msleep(200);
            continue;
        }
        o->percent = o->pct_base + o->pct_span;
        if (o->percent > 100) o->percent = 100;
        printf("[NET_OTA] ui resource written at 0x%x, %u bytes, crc=0x%x\n",
               base_addr, file_len, hdr_crc);
        ret = 0;
        break;
    }

out:
    if (s0) free(s0);
    if (sec) free(sec);
    if (io) free(io);
    return ret;
}

static int net_ota_http_open_at(struct net_ota_ctx *o, u32 offset)
{
    int ret = HERROR_UNKNOWN;
    int retry = 0;

    net_ota_http_close(o);
    o->net_len = 0;
    o->net_pos = 0;
    memset(&o->ctx, 0, sizeof(o->ctx));
    o->ctx.url = o->url;
    o->ctx.cb = net_ota_http_cb;
    o->ctx.priv = o;
    o->ctx.connection = "close";
    /* user_http_header 是完整请求头，不能只传 Authorization 一行 */
    o->ctx.user_http_header = ota_http_build_get_header(o->url, o->http_header,
                                                       sizeof(o->http_header));
    o->ctx.timeout_millsec = NET_OTA_TIMEOUT_MS;
    /* 不用 HTTP Range：SDK http_ops 对 206 分片流的处理有问题，
       loader 二次 seek 后会立刻报错。这里每次 seek 重新整文件 GET，
       再本地丢弃到 offset，保证 loader 始终读普通 200 流。 */
    o->ctx.lowRange = 0;
    o->ctx.highRange = 0;

    do {
        ret = o->ops->init(&o->ctx);
        if (ret == HERROR_OK) {
            break;
        }
        os_time_dly(20);
    } while (++retry < NET_OTA_RECONNECT_MAX);

    if (ret != HERROR_OK) {
        printf("[NET_OTA] connect %s fail: %d\n", o->url, ret);
        return -1;
    }

    o->connected = 1;

    if (offset > 0) {
        u32 left = offset;
        int empty_retry = 0;

        printf("[NET_OTA] skip to %u ...\n", offset);
        while (left > 0) {
            /* 必须用 4K 暂存区：http_ops 可能无视请求长度一次写满 4K */
            int r = o->ops->read(&o->ctx, (char *)o->net_buf,
                                 sizeof(o->net_buf));

            if (r == 0) {
                if (++empty_retry > 200) {
                    printf("[NET_OTA] skip to %u no data at %u\n",
                           offset, offset - left);
                    net_ota_http_close(o);
                    return -1;
                }
                msleep(10);
                continue;
            }
            if (r < 0) {
                printf("[NET_OTA] skip to %u fail at %u (%d)\n",
                       offset, offset - left, r);
                net_ota_http_close(o);
                return -1;
            }
            if ((u32)r >= left) {
                /* 最后一次读越过目标偏移：多出来的数据留给 loader 第一次读 */
                o->net_pos = (u16)left;
                o->net_len = (u16)r;
                left = 0;
            } else {
                left -= r;
            }
        }
    }

    o->pos = offset;
    printf("[NET_OTA] connected, offset=%u total=%u\n",
           offset, o->ctx.content_length);
    return 0;
}

/* ---------------- update_op_api_t ---------------- */

static u16 net_ota_fs_open(void)
{
    struct net_ota_ctx *o = &net_ota;

    o->pos = 0;
    o->want_pos = 0;
    o->downloaded = 0;
    o->percent = 0;
    o->err = 0;
    o->connected = 0;
    o->payload_total = 0;
    o->payload_done = 0;
    o->net_len = 0;
    o->net_pos = 0;
    o->state = NET_OTA_STATE_DOWNLOADING;
    printf("[NET_OTA] open: %s\n", o->url);
    return 1;
}

static u16 net_ota_fs_read(void *fp, u8 *buff, u16 len)
{
    struct net_ota_ctx *o = &net_ota;
    int total = 0;
    int ret;
    int empty_retry = 0;
    int reconnect = 0;

    if (!o->busy || !len) {
        return 0;
    }

    /* loader 跳读了：先在已读出的暂存区里跳过，否则重开连接并丢弃到 want_pos */
    if (!o->connected || o->want_pos != o->pos) {
        u32 buffered_end = o->pos + (u32)(o->net_len - o->net_pos);

        if (o->connected && o->want_pos > o->pos &&
            o->want_pos <= buffered_end) {
            o->net_pos += (u16)(o->want_pos - o->pos);
            o->pos = o->want_pos;
        } else if (net_ota_http_open_at(o, o->want_pos) < 0) {
            o->err = -1;
            return 0;
        }
    }

    /* 和原厂 http_update.c 一样，把本次请求的 len 读满；
       短读不能直接返回，否则 UFW loader 会拿不完整的头/数据。 */
    while (total < (int)len) {
        /* 先消费暂存区 */
        if (o->net_pos < o->net_len) {
            u16 n = o->net_len - o->net_pos;

            if (n > len - total) {
                n = len - total;
            }
            memcpy(buff + total, o->net_buf + o->net_pos, n);
            o->net_pos += n;
            o->pos += n;
            total += n;
            continue;
        }

        /* 暂存区空：统一读到 4K 暂存区，避免写穿 loader 的小 buffer */
        ret = o->ops->read(&o->ctx, (char *)o->net_buf, sizeof(o->net_buf));
        if (ret > 0) {
            o->net_pos = 0;
            o->net_len = (u16)ret;
            empty_retry = 0;
            continue;
        }

        if (ret == 0) {
            /* 只有到整个 UFW 末尾才是正常 EOF；连接提前结束则重连续传 */
            if (o->total && o->pos >= o->total) {
                break;
            }
            if (++empty_retry > 3) {
                printf("[NET_OTA] stream end at %u/%u, reconnect\n",
                       o->pos, o->total);
                net_ota_http_close(o);
                o->want_pos = o->pos;
                if (++reconnect > NET_OTA_RECONNECT_MAX ||
                    net_ota_http_open_at(o, o->want_pos) < 0) {
                    o->err = -4;
                    break;
                }
                empty_retry = 0;
            } else {
                msleep(10);
            }
            continue;
        }

        /* 断流：从当前位置重连续传（已交给 loader 的部分不回退） */
        printf("[NET_OTA] read err %d, reconnect at %u\n", ret, o->pos);
        net_ota_http_close(o);
        o->want_pos = o->pos;
        if (++reconnect > NET_OTA_RECONNECT_MAX ||
            net_ota_http_open_at(o, o->want_pos) < 0) {
            o->err = -3;
            break;
        }
    }

    if (total <= 0) {
        return 0;
    }

    o->downloaded = o->pos;
    o->want_pos = o->pos;

    /* 进度按 loader 通知的升级内容大小算，不能拿 UFW 文件偏移除以它 */
    if (o->payload_total) {
        u32 done = o->payload_done + (u32)total;
        u32 p;

        o->payload_done = done;
        p = (u32)((unsigned long long)done * 100 / o->payload_total);
        if (p > 99) {
            p = 99;
        }
        p = o->pct_base + (p * o->pct_span) / 100;
        if (p > o->percent) {
            o->percent = (u8)p;
        }
    }
    return (u16)total;
}

static int net_ota_fs_seek(void *fp, u8 type, u32 offset)
{
    struct net_ota_ctx *o = &net_ota;

    if (type == SEEK_SET) {
        o->want_pos = offset;
    } else {
        o->want_pos += offset;
    }
    return 0;
}

/* loader 的结果码用 BIT(7) 标记“带结果位图”，低 7 位才是具体原因
   （实测 f_stop 收到 0xA1 = BIT(7) | UPDATE_RESULT_UPDATE_FILE_SAME） */
static int net_ota_err_is_file_same(int err)
{
    return (err & 0x7F) == UPDATE_RESULT_UPDATE_FILE_SAME;
}

static u16 net_ota_fs_stop(u8 err)
{
    struct net_ota_ctx *o = &net_ota;

    net_ota_http_close(o);
    if (err) {
        printf("[NET_OTA] stop err=%d\n", err);
        if (net_ota_err_is_file_same(err)) {
            /* UFW 和本机完全相同：loader 报 error，但对用户只是“已是最新” */
            printf("[NET_OTA] firmware is same, no update needed\n");
            o->state = NET_OTA_STATE_SAME;
            o->percent = 100;
            o->err = 0;
        } else {
            o->state = NET_OTA_STATE_FAIL;
            o->err = err;
        }
        o->busy = 0;
    }
    return 1;
}

static int net_ota_fs_need_size(void *p, u32 len)
{
    if (!len) {
        return -1;
    }
    /* 这是 loader 本次要下载的升级内容大小，不是 UFW 文件总大小；
       total 保留 HTTP Content-Length，用于判断正常的流结束 */
    net_ota.payload_total = len;
    net_ota.payload_done = 0;
    net_ota.percent = 0;
    printf("[NET_OTA] payload size = %u\n", len);
    return 0;
}

static const update_op_api_t net_ota_fs_ops = {
    .f_open = net_ota_fs_open,
    .f_read = net_ota_fs_read,
    .f_seek = net_ota_fs_seek,
    .f_stop = net_ota_fs_stop,
    .notify_update_content_size = net_ota_fs_need_size,
};

/* ---------------- 升级状态 ---------------- */

static void net_ota_state_cbk(int type, u32 state, void *priv)
{
    update_ret_code_t *ret_code = (update_ret_code_t *)priv;
    struct net_ota_ctx *o = &net_ota;

    if (state != UPDATE_CH_EXIT) {
        return;
    }

    net_ota_http_close(o);

    if (0 == ret_code->stu && 0 == ret_code->err_code) {
        if (!o->ui_deferred) {
            net_ota_version_set(o->server_ver);
        }
        o->percent = 100;
        o->state = NET_OTA_STATE_DONE;
        printf("[NET_OTA] payload ok, reboot to uboot\n");
        /* 复位后电源自锁要靠这个标记保持：setup_arch 早期读 P33 复位源
           实测不可靠，热复位会被当成冷启动把 PB7 拉低，电池供电直接断电 */
        {
            u32 boot_flag = VM_STORY_OTA_REBOOT_MAGIC;
            if (syscfg_write(VM_STORY_OTA_REBOOT_INDEX, &boot_flag,
                             sizeof(boot_flag)) < 0) {
                printf("[NET_OTA] warn: write reboot flag fail\n");
            }
        }
        /* URL 已在启动时写入 VM，uboot 的 net_ota 用它对 UFW 收尾 */
        update_mode_api_v2(NET_UFW_UPDATA, NULL, NULL);
        os_time_dly(200);
        /* 必须用软复位进 uboot：实测“软关机 + 定时唤醒”的复位源是
           LPTMR WKUP,uboot 不会走升级流程,结果直接进了旧固件。
           电源保持由 board_power_hold_init() 无条件拉高 PB7 +
           VM_STORY_OTA_REBOOT 标记保证,软复位不会掉电。 */
        printf("[NET_OTA] soft reset to uboot\n");
        system_reset();
    } else if (net_ota_err_is_file_same(ret_code->err_code) ||
               net_ota_err_is_file_same(ret_code->stu)) {
        /* 有些路径不经过 f_stop，同样按“已是最新”处理 */
        o->state = NET_OTA_STATE_SAME;
        o->percent = 100;
        o->err = 0;
        o->busy = 0;
        printf("[NET_OTA] firmware is same, no update needed\n");
    } else {
        o->state = NET_OTA_STATE_FAIL;
        o->err = ret_code->err_code ? ret_code->err_code : ret_code->stu;
        o->busy = 0;
        printf("[NET_OTA] update fail: stu=%d err=%d\n",
               ret_code->stu, ret_code->err_code);
    }
}

static void net_ota_dual_progress(unsigned int done, unsigned int total)
{
    struct net_ota_ctx *o = &net_ota;
    unsigned long long p;

    if (!total) return;
    o->total = total;
    o->downloaded = done;
    p = (unsigned long long)done * 100ULL / total;
    if (p > 99) p = 99;     /* 100% 留给写启动信息/校验完成 */
    p = o->pct_base + (p * o->pct_span) / 100;
    if ((u32)p > o->percent) o->percent = (u8)p;
}

static void net_ota_ui_reboot_cb(void *priv)
{
    u32 boot_flag = VM_STORY_OTA_REBOOT_MAGIC;
    (void)priv;
    /* 资源已写入：记下当前固件版本，下次开机不再重复自动检查 */
    net_ota_version_set(CONFIG_OTA_FW_VERSION);
    syscfg_write(VM_STORY_OTA_REBOOT_INDEX, &boot_flag, sizeof(boot_flag));
    printf("[NET_OTA] ui resource done, soft reset\n");
    system_reset();
}

static void net_ota_task(void *priv)
{
    struct net_ota_ctx *o = &net_ota;
    int ret;

    int ui_deferred = (o->ui_need_update && o->app_need_update) ? 1 : 0;

    o->state = NET_OTA_STATE_DOWNLOADING;
    o->percent = 0;
    o->ui_done = 0;
    o->ui_deferred = (u8)ui_deferred;

    /* 只有“纯 UI 更新”才在网络 OTA 里先写 UIPACKRES；
       同时有 app 更新时优先保证 app 下载/双备份升级成功，UI 资源交给
       新固件启动后的 ota_auto_after_upgrade() 补下。旧固件这里先下 UI
       一旦失败会导致 app 永远升级不了（且错误码会误报网络问题）。 */
    if (o->ui_need_update && !o->app_need_update) {
        o->pct_base = 0;
        o->pct_span = 100;
        printf("[NET_OTA] ui-only resource update: %s\n", o->ui_url);
        ret = net_ota_ui_download(o);
        if (ret != 0) {
            o->state = NET_OTA_STATE_FAIL;
            o->err = ret;
            o->busy = 0;
            printf("[NET_OTA] ui resource update fail: %d\n", ret);
            return;
        }
        o->ui_need_update = 0;
        o->ui_done = 1;
        o->state = NET_OTA_STATE_DONE;
        o->percent = 100;
        printf("[NET_OTA] ui resource written, reset pending\n");
        sys_timeout_add_to_task("sys_timer", NULL, net_ota_ui_reboot_cb, 1500);
        return;
    }
    if (ui_deferred) {
        printf("[NET_OTA] ui deferred: app first, ui after reboot\n");
    }

    if (!o->app_need_update) {
        o->state = NET_OTA_STATE_DONE;
        o->percent = 100;
        o->busy = 0;
        return;
    }

    o->pct_base = o->ui_done ? 25 : 0;
    o->pct_span = o->ui_done ? 75 : 100;

    /* 双备份：官方 OTA 路径。应用下载 update-ota.ufw,net_update 写入
       另一份 bank 并设置启动信息,2 秒后自动复位,uboot 直接启动新 bank。
       不能用单备份的 NET_UFW_UPDATA。 */
    if (support_dual_bank_update_en) {
        printf("[NET_OTA] dual-bank download: %s\n", o->url);
        http_update_set_progress_cb(net_ota_dual_progress);
        ret = get_update_data(o->url);
        http_update_set_progress_cb(NULL);
        if (ret == 0) {
            /* 新固件版本记入 VM：若本次同时更新了 UI 资源，重启后无需再补下；
               若 UI 已延后，则保留 check 任务记下的旧版本号，让新固件开机
               自动识别“刚升级”并补下 UI 资源 */
            if (!ui_deferred) {
                net_ota_version_set(o->server_ver);
            }
            o->state = NET_OTA_STATE_DONE;
            o->percent = 100;
            printf("[NET_OTA] dual-bank image written, reset pending\n");
        } else {
            o->state = NET_OTA_STATE_FAIL;
            o->err = ret;
            o->busy = 0;
            printf("[NET_OTA] dual-bank download fail: %d\n", ret);
        }
        return;
    }

    update_mode_info_t info = {
        .type = NET_UFW_UPDATA,
        .state_cbk = net_ota_state_cbk,
        .p_op_api = &net_ota_fs_ops,
        .task_en = 0,       /* 在本线程同步跑，栈由 net_ota 线程保证 */
    };

    /* 本线程栈要放得下 TLS 握手，12K 见 net_ota_update_start() */
    ret = app_active_update_task_init(&info);
    if (ret) {
        printf("[NET_OTA] update init fail: %d\n", ret);
        net_ota_http_close(o);
        o->state = NET_OTA_STATE_FAIL;
        o->err = ret;
        o->busy = 0;
    }
}

#define NET_OTA_FW_PREFIX "WB-AC79-01_R01_"

/* 拷贝 10 位版本号。不能用 snprintf("%.10s")：SDK 打印库对精度支持不稳，
   会把后面的 "\nurl=" 一起写进来，导致 UI 的“新版本 v...”多出一行 url 压到进度条。 */
static void net_ota_copy_ver(char *ver, int ver_size, const char *p)
{
    int n = ver_size - 1;
    if (n > 10) n = 10;
    if (n > 0) {
        memcpy(ver, p, n);
        ver[n] = 0;
    } else if (ver_size > 0) {
        ver[0] = 0;
    }
}

/* 从 URL 文件名解析服务器版本：WB-AC79-01_R01_YYMMDDHHMM.ufw */
static int net_ota_parse_version(const char *url, char *ver, int ver_size)
{
    const char *name = strrchr(url, '/');
    const char *p;
    int i;

    name = name ? name + 1 : url;
    if (strncmp(name, NET_OTA_FW_PREFIX, sizeof(NET_OTA_FW_PREFIX) - 1) != 0) {
        return -1;
    }
    p = name + sizeof(NET_OTA_FW_PREFIX) - 1;
    for (i = 0; i < 10; i++) {
        if (p[i] < '0' || p[i] > '9') {
            return -1;
        }
    }
    if (p[10] != '.' && p[10] != '\0' && p[10] != '?') {
        return -1;
    }
    net_ota_copy_ver(ver, ver_size, p);
    return 0;
}

/* 把当前运行固件版本写入 VM；升级前用它和服务器版本比较 */
static void net_ota_version_sync(void)
{
    const char *cur = CONFIG_OTA_FW_VERSION;
    char saved[16] = {0};
    int n;

    if (!cur[0]) {
        return;
    }
    n = syscfg_read(VM_STORY_OTA_VERSION_INDEX, saved, sizeof(saved) - 1);
    if (n <= 0 || strcmp(saved, cur) != 0) {
        if (syscfg_write(VM_STORY_OTA_VERSION_INDEX, (void *)cur, strlen(cur) + 1) < 0) {
            printf("[NET_OTA] warn: save current version fail\n");
        } else {
            printf("[NET_OTA] current version %s\n", cur);
        }
    }
}

static void net_ota_version_set(const char *ver)
{
    if (!ver || !ver[0]) return;
    if (syscfg_write(VM_STORY_OTA_VERSION_INDEX, (void *)ver, strlen(ver) + 1) < 0) {
        printf("[NET_OTA] warn: save version %s fail\n", ver);
    } else {
        printf("[NET_OTA] saved version %s\n", ver);
    }
}

/* URL 以 .txt/.json 结尾时按稳定清单处理：
 *   version=YYMMDDHHMM
 *   url=https://.../WB-AC79-01_R01_YYMMDDHHMM.ufw
 */
static int net_ota_is_manifest(const char *url)
{
    int len = strlen(url);

    if (len >= 4 && !strcmp(url + len - 4, ".txt")) {
        return 1;
    }
    if (len >= 5 && !strcmp(url + len - 5, ".json")) {
        return 1;
    }
    return 0;
}

/* 按行找 key（避免 "url=" 误命中 "ui_url="）；兼容 CRLF 与行首空格 */
static const char *net_ota_manifest_field(const char *buf, const char *key)
{
    const char *p = buf;
    size_t klen = strlen(key);

    while (p && *p) {
        const char *q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (!strncmp(q, key, klen)) {
            return q + klen;
        }
        p = strchr(p, '\n');
        if (!p) break;
        p++;
    }
    return NULL;
}

static int net_ota_manifest_copy(const char *buf, const char *key,
                                 char *out, int out_size)
{
    const char *p = net_ota_manifest_field(buf, key);
    const char *e;
    int n;

    if (!p || out_size <= 0) return -1;
    while (*p == ' ' || *p == '\t') p++;
    e = p;
    while (*e && *e != '\r' && *e != '\n' && *e != ' ' && *e != '\t' &&
           (e - p) < out_size - 1) {
        e++;
    }
    if (*e && *e != '\r' && *e != '\n' && *e != ' ' && *e != '\t') {
        return -1;      /* 过长 */
    }
    n = (int)(e - p);
    if (n <= 0) return -1;
    memcpy(out, p, n);
    out[n] = 0;
    return 0;
}

static int net_ota_parse_dec_u32(const char *buf, const char *key, u32 *out)
{
    const char *p = net_ota_manifest_field(buf, key);
    u32 v = 0;
    int digits = 0;

    if (!p) return -1;
    while (*p == ' ' || *p == '\t') p++;
    while (*p >= '0' && *p <= '9') {
        v = v * 10u + (u32)(*p - '0');
        p++;
        digits++;
        if (digits > 9) return -1;
    }
    if (!digits) return -1;
    *out = v;
    return 0;
}

static int net_ota_parse_hex_u16(const char *buf, const char *key, u16 *out)
{
    const char *p = net_ota_manifest_field(buf, key);
    u32 v = 0;
    int digits = 0;

    if (!p) return -1;
    while (*p == ' ' || *p == '\t') p++;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    for (;; p++) {
        char c = *p;
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else break;
        v = (v << 4) | (u32)d;
        digits++;
        if (digits > 4) return -1;
    }
    if (!digits) return -1;
    *out = (u16)v;
    return 0;
}

/* 稳定清单：
 *   version=YYMMDDHHMM
 *   url=https://.../WB-AC79-01_R01_YYMMDDHHMM.ufw
 * 可选界面资源（UIPACKRES）更新字段：
 *   ui_url=https://.../WB-AC79-01_R01_YYMMDDHHMM_ui.bin
 *   ui_len=<字节数>
 *   ui_crc=<UIPACKRES 头 data_crc，十六进制>
 */
static int net_ota_manifest_get(const char *url, char *ver, int ver_size,
                                char *fw_url, int fw_size,
                                char *ui_url, int ui_url_size,
                                u32 *ui_len, u16 *ui_crc, u8 *ui_crc_set)
{
    httpcli_ctx ctx = {0};
    http_body_obj body = {0};
    char buf[1536];
    char http_header[768];
    const char *p;
    int ret;
    int i;
    int n;

    if (ui_url && ui_url_size > 0) ui_url[0] = 0;
    if (ui_len) *ui_len = 0;
    if (ui_crc) *ui_crc = 0;
    if (ui_crc_set) *ui_crc_set = 0;

    memset(buf, 0, sizeof(buf));
    body.buf_len = sizeof(buf);
    body.buf_count = 1;
    body.p = buf;
    body.recv_len = 0;

    ctx.url = url;
    ctx.timeout_millsec = 8000;
    ctx.priv = &body;
    ctx.connection = "close";
    ctx.user_http_header = ota_http_build_get_header(url, http_header, sizeof(http_header));

    ret = httpcli_get(&ctx);
    httpcli_close(&ctx);
    if (ret != HERROR_OK || body.recv_len == 0) {
        printf("[NET_OTA] manifest get fail %d (%s)\n", ret, url);
        if (ctx.user_http_header) {
            printf("[NET_OTA] req hdr=[%s]\n", ctx.user_http_header);
        }
        if (body.p != buf) {
            free(body.p);
        }
        return -1;
    }
    if (body.p != buf) {
        n = body.recv_len < sizeof(buf) - 1 ? body.recv_len : sizeof(buf) - 1;
        memcpy(buf, body.p, n);
        buf[n] = 0;
        free(body.p);
    } else {
        n = body.recv_len < sizeof(buf) - 1 ? body.recv_len : sizeof(buf) - 1;
        buf[n] = 0;
    }

    p = net_ota_manifest_field(buf, "version=");
    if (!p) {
        printf("[NET_OTA] manifest no version\n");
        return -1;
    }
    while (*p == ' ' || *p == '\t') p++;
    for (i = 0; i < 10; i++) {
        if (p[i] < '0' || p[i] > '9') {
            printf("[NET_OTA] manifest bad version\n");
            return -1;
        }
    }
    net_ota_copy_ver(ver, ver_size, p);

    if (net_ota_manifest_copy(buf, "url=", fw_url, fw_size) != 0) {
        printf("[NET_OTA] manifest no/invalid url\n");
        return -1;
    }
    if (strncmp(fw_url, "http://", 7) != 0 &&
        strncmp(fw_url, "https://", 8) != 0) {
        printf("[NET_OTA] manifest bad url\n");
        return -1;
    }

    /* 可选 UI 资源字段；缺失时不更新资源（兼容旧清单） */
    if (ui_url && ui_url_size > 0 &&
        net_ota_manifest_copy(buf, "ui_url=", ui_url, ui_url_size) == 0) {
        if (strncmp(ui_url, "http://", 7) != 0 &&
            strncmp(ui_url, "https://", 8) != 0) {
            printf("[NET_OTA] manifest bad ui_url\n");
            ui_url[0] = 0;
        } else if (net_ota_parse_dec_u32(buf, "ui_len=", ui_len) == 0 &&
                   net_ota_parse_hex_u16(buf, "ui_crc=", ui_crc) == 0) {
            *ui_crc_set = 1;
            printf("[NET_OTA] manifest ui_len=%u ui_crc=0x%x ui_url=%s\n",
                   (unsigned)*ui_len, (unsigned)*ui_crc, ui_url);
        } else {
            printf("[NET_OTA] manifest ui fields incomplete, ignore ui update\n");
            ui_url[0] = 0;
        }
    }
    printf("[NET_OTA] manifest version=%s url=%s\n", ver, fw_url);
    return 0;
}

/* ---------------- 版本检查 + 新升级页 API ---------------- */

const char *net_ota_get_current_version(void)
{
    static char vm_ver[16];
    int n;

    if (CONFIG_OTA_FW_VERSION[0]) {
        return CONFIG_OTA_FW_VERSION;
    }
    memset(vm_ver, 0, sizeof(vm_ver));
    n = syscfg_read(VM_STORY_OTA_VERSION_INDEX, vm_ver, sizeof(vm_ver) - 1);
    if (n > 0) {
        if (n > (int)sizeof(vm_ver) - 1) n = (int)sizeof(vm_ver) - 1;
        vm_ver[n] = 0;
        if (vm_ver[0]) return vm_ver;
    }
    return "";
}

static void net_ota_check_task(void *priv)
{
    struct net_ota_ctx *o = &net_ota;
    char server_ver[16] = {0};
    char fw_url[512] = {0};
    char ui_url[512] = {0};
    u32 ui_len = 0;
    u16 ui_crc = 0;
    u8 ui_crc_set = 0;
    u8 app_need = 0;
    u8 ui_need = 0;
    const char *cur;
    int ret;

    (void)priv;
    if (net_ota_is_manifest(o->check_url)) {
        ret = net_ota_manifest_get(o->check_url, server_ver,
                                   sizeof(server_ver), fw_url, sizeof(fw_url),
                                   ui_url, sizeof(ui_url), &ui_len, &ui_crc,
                                   &ui_crc_set);
        if (ret != 0) {
            printf("[NET_OTA] check manifest fail\n");
            o->check_err = -8;
            o->check_state = NET_OTA_CHECK_FAIL;
            o->check_busy = 0;
            return;
        }
    } else {
        if (net_ota_parse_version(o->check_url, server_ver, sizeof(server_ver)) != 0) {
            printf("[NET_OTA] no version in url: %s\n", o->check_url);
            o->check_err = -6;
            o->check_state = NET_OTA_CHECK_FAIL;
            o->check_busy = 0;
            return;
        }
        snprintf(fw_url, sizeof(fw_url), "%s", o->check_url);
    }

    cur = net_ota_get_current_version();
    if (!cur || !cur[0]) {
        printf("[NET_OTA] current version not configured\n");
        o->check_err = -7;
        o->check_state = NET_OTA_CHECK_FAIL;
        o->check_busy = 0;
        return;
    }

    snprintf(o->server_ver, sizeof(o->server_ver), "%s", server_ver);
    snprintf(o->fw_url, sizeof(o->fw_url), "%s", fw_url);
    snprintf(o->ui_url, sizeof(o->ui_url), "%s", ui_url);
    o->ui_len = ui_len;
    o->ui_crc = ui_crc;
    o->ui_crc_set = ui_crc_set;

    app_need = (strcmp(server_ver, cur) > 0) ? 1 : 0;
    if (ui_url[0] && ui_crc_set && ui_len > 0 &&
        strcmp(server_ver, cur) >= 0) {
        u32 cur_len = 0;
        u16 cur_crc = 0;
        if (net_ota_ui_get_current(&cur_len, &cur_crc) != 0 ||
            cur_len != ui_len || cur_crc != ui_crc) {
            ui_need = 1;
            printf("[NET_OTA] ui res differ: cur len=%u crc=0x%x -> new len=%u crc=0x%x\n",
                   (unsigned)cur_len, (unsigned)cur_crc,
                   (unsigned)ui_len, (unsigned)ui_crc);
        }
    }
    o->app_need_update = app_need;
    o->ui_need_update = ui_need;
    o->ui_done = 0;
    o->check_err = 0;
    /* 有 app 升级时记下当前（旧）版本，升级重启后新固件据此识别“刚升级”，
       自动补下不在网络 OTA 包里的界面资源；纯 UI 待更新时先不覆盖旧版本，
       失败重启后还能再触发一次。 */
    if (app_need || !ui_need) {
        net_ota_version_sync();
    }
    if (app_need) {
        o->check_state = NET_OTA_CHECK_AVAILABLE;
    } else if (ui_need) {
        o->check_state = NET_OTA_CHECK_AVAILABLE_UI;
    } else if (strcmp(server_ver, cur) == 0) {
        o->check_state = NET_OTA_CHECK_SAME;
    } else {
        o->check_state = NET_OTA_CHECK_OLDER;
    }
    o->check_busy = 0;
    printf("[NET_OTA] check done: server=%s current=%s app=%u ui=%u state=%u\n",
           server_ver, cur, (unsigned)app_need, (unsigned)ui_need,
           (unsigned)o->check_state);
}

int net_ota_check_latest(void)
{
    struct net_ota_ctx *o = &net_ota;

    if (o->busy || o->check_busy) {
        return -1;
    }
    if (!CONFIG_OTA_FW_URL[0]) {
        return -3;
    }
    if (wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
        return -2;
    }
    if (!net_ota_get_current_version()[0]) {
        printf("[NET_OTA] current version not configured\n");
        return -7;
    }

    snprintf(o->check_url, sizeof(o->check_url), "%s", CONFIG_OTA_FW_URL);
    o->server_ver[0] = 0;
    o->fw_url[0] = 0;
    o->ui_url[0] = 0;
    o->ui_len = 0;
    o->ui_crc = 0;
    o->ui_crc_set = 0;
    o->app_need_update = 0;
    o->ui_need_update = 0;
    o->ui_done = 0;
    o->check_err = 0;
    o->check_state = NET_OTA_CHECK_BUSY;
    o->check_busy = 1;
    if (thread_fork("net_ota_chk", 10, 16 * 1024, 0, NULL,
                    net_ota_check_task, NULL) != OS_NO_ERR) {
        o->check_busy = 0;
        o->check_state = NET_OTA_CHECK_FAIL;
        o->check_err = -4;
        return -4;
    }
    return 0;
}

void net_ota_get_check_status(u8 *state, int *err, char *server_ver, int server_ver_size)
{
    struct net_ota_ctx *o = &net_ota;

    if (state) *state = o->check_state;
    if (err) *err = o->check_err;
    if (server_ver && server_ver_size > 0) {
        snprintf(server_ver, server_ver_size, "%s", o->server_ver);
    }
}

void net_ota_check_reset(void)
{
    struct net_ota_ctx *o = &net_ota;

    if (o->check_busy || o->busy) return;
    o->check_state = NET_OTA_CHECK_IDLE;
    o->check_err = 0;
    o->server_ver[0] = 0;
    o->fw_url[0] = 0;
    o->ui_url[0] = 0;
    o->ui_len = 0;
    o->ui_crc = 0;
    o->ui_crc_set = 0;
    o->app_need_update = 0;
    o->ui_need_update = 0;
    o->ui_done = 0;
}

static int net_ota_launch_download(const char *dl_url)
{
    struct net_ota_ctx *o = &net_ota;

    if (o->busy) {
        return -1;
    }
    if ((!dl_url || !dl_url[0]) && !o->ui_need_update) {
        return -3;
    }

    o->state = NET_OTA_STATE_DOWNLOADING;
    o->percent = 0;
    o->err = 0;
    o->total = 0;
    o->downloaded = 0;
    o->payload_total = 0;
    o->payload_done = 0;
    o->pos = 0;
    o->want_pos = 0;
    o->connected = 0;
    o->net_len = 0;
    o->net_pos = 0;
    o->ops = &http_ops;
    snprintf(o->url, sizeof(o->url), "%s", dl_url ? dl_url : "");
    o->busy = 1;

    /* 先落 VM：单备份兜底的 uboot net_ota 也能拿到 URL（仅 app 升级需要） */
    if (o->app_need_update && o->url[0] &&
        syscfg_write(VM_HTTP_SINGLE_UPDATE_URL, o->url, strlen(o->url) + 1) < 0) {
        printf("[NET_OTA] warn: save url to vm fail\n");
    }
    if (thread_fork("net_ota", 10, 16 * 1024, 0, NULL, net_ota_task, NULL) != OS_NO_ERR) {
        printf("[NET_OTA] thread create fail\n");
        o->busy = 0;
        o->state = NET_OTA_STATE_FAIL;
        o->err = -4;
        return -4;
    }
    return 0;
}

int net_ota_update_download(void)
{
    struct net_ota_ctx *o = &net_ota;

    if (o->busy || o->check_busy) {
        return -1;
    }
    if ((o->check_state != NET_OTA_CHECK_AVAILABLE &&
         o->check_state != NET_OTA_CHECK_AVAILABLE_UI) ||
        (!o->app_need_update && !o->ui_need_update) ||
        (o->app_need_update && !o->fw_url[0])) {
        return -9;
    }
    if (wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
        return -2;
    }
    return net_ota_launch_download(o->app_need_update ? o->fw_url : NULL);
}

int net_ota_update_start(const char *url)
{
    struct net_ota_ctx *o = &net_ota;
    char server_ver[16] = {0};
    char fw_url[512] = {0};
    char ui_url[512] = {0};
    u32 ui_len = 0;
    u16 ui_crc = 0;
    u8 ui_crc_set = 0;
    u8 ui_need = 0;
    u8 app_need = 0;
    const char *dl_url = url;

    if (o->busy) {
        return -1;
    }
    if (!url || !url[0]) {
        return -3;
    }
    if (wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
        return -2;
    }

    net_ota_version_sync();
    if (!CONFIG_OTA_FW_VERSION[0]) {
        printf("[NET_OTA] current version not configured\n");
        return -7;
    }
    if (net_ota_is_manifest(url)) {
        if (net_ota_manifest_get(url, server_ver, sizeof(server_ver),
                                 fw_url, sizeof(fw_url),
                                 ui_url, sizeof(ui_url), &ui_len, &ui_crc,
                                 &ui_crc_set) != 0) {
            return -8;
        }
        dl_url = fw_url;
    } else {
        if (net_ota_parse_version(url, server_ver, sizeof(server_ver)) != 0) {
            printf("[NET_OTA] no version in url: %s\n", url);
            return -6;
        }
    }
    if (strcmp(server_ver, CONFIG_OTA_FW_VERSION) < 0) {
        printf("[NET_OTA] server %s older than current %s, reject\n",
               server_ver, CONFIG_OTA_FW_VERSION);
        return -5;
    }
    app_need = (strcmp(server_ver, CONFIG_OTA_FW_VERSION) >= 0) ? 1 : 0;
    if (ui_url[0] && ui_crc_set && ui_len > 0) {
        u32 cur_len = 0;
        u16 cur_crc = 0;
        if (net_ota_ui_get_current(&cur_len, &cur_crc) != 0 ||
            cur_len != ui_len || cur_crc != ui_crc) {
            ui_need = 1;
        }
    }
    printf("[NET_OTA] version check ok: server %s, current %s app=%u ui=%u\n",
           server_ver, CONFIG_OTA_FW_VERSION, (unsigned)app_need, (unsigned)ui_need);

    snprintf(o->server_ver, sizeof(o->server_ver), "%s", server_ver);
    snprintf(o->fw_url, sizeof(o->fw_url), "%s", dl_url);
    snprintf(o->ui_url, sizeof(o->ui_url), "%s", ui_url);
    o->ui_len = ui_len;
    o->ui_crc = ui_crc;
    o->ui_crc_set = ui_crc_set;
    o->app_need_update = app_need;
    o->ui_need_update = ui_need;
    o->ui_done = 0;
    return net_ota_launch_download(app_need ? dl_url : NULL);
}

void net_ota_update_get_status(u8 *state, u8 *percent, int *err)
{
    if (state) {
        *state = net_ota.state;
    }
    if (percent) {
        *percent = net_ota.percent;
    }
    if (err) {
        *err = net_ota.err;
    }
}

int net_ota_update_busy(void)
{
    return net_ota.busy;
}

void net_ota_update_reset(void)
{
    if (!net_ota.busy) {
        net_ota.state = NET_OTA_STATE_IDLE;
        net_ota.err = 0;
        net_ota.percent = 0;
    }
}

int net_ota_was_just_upgraded(void)
{
    char saved[16] = {0};
    const char *cur = CONFIG_OTA_FW_VERSION;
    int n;

    if (!cur[0]) {
        return 0;
    }
    n = syscfg_read(VM_STORY_OTA_VERSION_INDEX, saved, sizeof(saved) - 1);
    if (n <= 0) {
        return 0;
    }
    saved[n < (int)sizeof(saved) ? n : (int)sizeof(saved) - 1] = 0;
    if (!saved[0]) {
        return 0;
    }
    return strcmp(saved, cur) != 0;
}

#endif /* CONFIG_OTA_NET_UPDATE */
