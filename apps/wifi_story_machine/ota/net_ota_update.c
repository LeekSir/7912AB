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
        if (p > 100) {
            p = 100;
        }
        if (p > o->percent) {
            o->percent = p;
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
    if ((u32)p > o->percent) o->percent = (u8)p;
}

static void net_ota_task(void *priv)
{
    struct net_ota_ctx *o = &net_ota;

    /* 双备份：官方 OTA 路径。应用下载 update-ota.ufw,net_update 写入
       另一份 bank 并设置启动信息,2 秒后自动复位,uboot 直接启动新 bank。
       不能用单备份的 NET_UFW_UPDATA。 */
    if (support_dual_bank_update_en) {
        int ret;

        printf("[NET_OTA] dual-bank download: %s\n", o->url);
        o->state = NET_OTA_STATE_DOWNLOADING;
        o->percent = 0;     /* 0 表示仍在连接/准备，收到首块数据后再更新进度 */

        http_update_set_progress_cb(net_ota_dual_progress);
        ret = get_update_data(o->url);
        http_update_set_progress_cb(NULL);
        if (ret == 0) {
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
    int ret = app_active_update_task_init(&info);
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

static int net_ota_manifest_get(const char *url, char *ver, int ver_size,
                                char *fw_url, int fw_size)
{
    httpcli_ctx ctx = {0};
    http_body_obj body = {0};
    char buf[1024];
    char http_header[768];
    const char *p;
    const char *e;
    int ret;
    int i;
    int n;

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

    p = strstr(buf, "version=");
    if (!p) {
        printf("[NET_OTA] manifest no version\n");
        return -1;
    }
    p += 8;
    for (i = 0; i < 10; i++) {
        if (p[i] < '0' || p[i] > '9') {
            printf("[NET_OTA] manifest bad version\n");
            return -1;
        }
    }
    net_ota_copy_ver(ver, ver_size, p);

    p = strstr(buf, "url=");
    if (!p) {
        printf("[NET_OTA] manifest no url\n");
        return -1;
    }
    p += 4;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    e = p;
    while (*e && *e != '\r' && *e != '\n' && *e != ' ' && *e != '\t' &&
           (e - p) < fw_size - 1) {
        e++;
    }
    if (*e && *e != '\r' && *e != '\n' && *e != ' ' && *e != '\t') {
        printf("[NET_OTA] manifest url too long\n");
        return -1;
    }
    n = e - p;
    if (n <= 0) {
        return -1;
    }
    memcpy(fw_url, p, n);
    fw_url[n] = 0;
    if (strncmp(fw_url, "http://", 7) != 0 &&
        strncmp(fw_url, "https://", 8) != 0) {
        printf("[NET_OTA] manifest bad url\n");
        return -1;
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
    const char *cur;
    int ret;

    (void)priv;
    if (net_ota_is_manifest(o->check_url)) {
        ret = net_ota_manifest_get(o->check_url, server_ver,
                                   sizeof(server_ver), fw_url, sizeof(fw_url));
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
    net_ota_version_sync();

    snprintf(o->server_ver, sizeof(o->server_ver), "%s", server_ver);
    snprintf(o->fw_url, sizeof(o->fw_url), "%s", fw_url);
    o->check_err = 0;
    if (strcmp(server_ver, cur) > 0) {
        o->check_state = NET_OTA_CHECK_AVAILABLE;
    } else if (strcmp(server_ver, cur) == 0) {
        o->check_state = NET_OTA_CHECK_SAME;
    } else {
        o->check_state = NET_OTA_CHECK_OLDER;
    }
    o->check_busy = 0;
    printf("[NET_OTA] check done: server=%s current=%s state=%u\n",
           server_ver, cur, (unsigned)o->check_state);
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
    net_ota_version_sync();

    snprintf(o->check_url, sizeof(o->check_url), "%s", CONFIG_OTA_FW_URL);
    o->server_ver[0] = 0;
    o->fw_url[0] = 0;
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
}

static int net_ota_launch_download(const char *dl_url)
{
    struct net_ota_ctx *o = &net_ota;

    if (o->busy) {
        return -1;
    }
    if (!dl_url || !dl_url[0]) {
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
    snprintf(o->url, sizeof(o->url), "%s", dl_url);
    o->busy = 1;

    /* 先落 VM：单备份兜底的 uboot net_ota 也能拿到 URL */
    if (syscfg_write(VM_HTTP_SINGLE_UPDATE_URL, o->url, strlen(o->url) + 1) < 0) {
        printf("[NET_OTA] warn: save url to vm fail\n");
    }
    if (thread_fork("net_ota", 10, 12 * 1024, 0, NULL, net_ota_task, NULL) != OS_NO_ERR) {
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
    if (!o->fw_url[0] || o->check_state != NET_OTA_CHECK_AVAILABLE) {
        return -9;
    }
    if (wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
        return -2;
    }
    return net_ota_launch_download(o->fw_url);
}

int net_ota_update_start(const char *url)
{
    struct net_ota_ctx *o = &net_ota;
    char server_ver[16] = {0};
    char fw_url[512] = {0};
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
                                 fw_url, sizeof(fw_url)) != 0) {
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
    printf("[NET_OTA] version check ok: server %s, current %s\n",
           server_ver, CONFIG_OTA_FW_VERSION);

    snprintf(o->server_ver, sizeof(o->server_ver), "%s", server_ver);
    snprintf(o->fw_url, sizeof(o->fw_url), "%s", dl_url);
    return net_ota_launch_download(dl_url);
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

#endif /* CONFIG_OTA_NET_UPDATE */
