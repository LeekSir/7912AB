/*
 * 网络 OTA（单备份）：从 URL 直链流式拉取 update.ufw，交给升级 loader，
 * 成功后复位由 uboot 收尾。
 *
 * 数据通路：
 *   http_ops.read() -> update_op_api_t.f_read() -> ota.bin 升级 loader -> flash
 *
 * 说明：
 *   - 本工程是单备份（CONFIG_DOUBLE_BANK_ENABLE=0），走 NET_UFW_UPDATA；
 *     不能用 http_update.c + net_update.c 那条 dual_bank 路径。
 *   - http_ops 支持 http/https 和 Range，服务端支持时 seek/重连可续传。
 *   - 复位前把 URL 写入 VM(VM_HTTP_SINGLE_UPDATE_URL)，uboot 的 net_ota 要用。
 */

#include "system/includes.h"
#include "app_config.h"
#include "fs/fs.h"
#include "update/update.h"
#include "update/update_loader_download.h"
#include "http/http_cli.h"
#include "wifi/wifi_connect.h"
#include "syscfg/syscfg_id.h"
#include "net_ota_update.h"

#if CONFIG_OTA_NET_UPDATE

#define NET_OTA_RECV_BUF_SIZE   (8 * 1024)
#define NET_OTA_RECONNECT_MAX   5
#define NET_OTA_TIMEOUT_MS      15000

struct net_ota_ctx {
    volatile u8 busy;
    volatile u8 state;
    volatile u8 percent;
    volatile int err;
    volatile u32 total;
    volatile u32 downloaded;

    char url[512];
    httpcli_ctx ctx;
    const struct net_download_ops *ops;
    u32 pos;            /* 当前 HTTP 流位置 */
    u32 want_pos;       /* loader 下一次期望的偏移 */
    u8 connected;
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
    memset(&o->ctx, 0, sizeof(o->ctx));
    o->ctx.url = o->url;
    o->ctx.cb = net_ota_http_cb;
    o->ctx.priv = o;
    o->ctx.connection = "close";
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
        u8 tmp[1024];
        u32 left = offset;
        int empty_retry = 0;

        while (left > 0) {
            u32 n = left > sizeof(tmp) ? sizeof(tmp) : left;
            int r = o->ops->read(&o->ctx, (char *)tmp, n);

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
            left -= r;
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
    o->state = NET_OTA_STATE_DOWNLOADING;
    printf("[NET_OTA] open: %s\n", o->url);
    return 1;
}

static u16 net_ota_fs_read(void *fp, u8 *buff, u16 len)
{
    struct net_ota_ctx *o = &net_ota;
    u32 base;
    int total = 0;
    int ret;
    int empty_retry = 0;
    int reconnect = 0;

    if (!o->busy || !len) {
        return 0;
    }

    base = o->pos;

    /* loader 跳读了：按新偏移重开连接，并本地丢弃到 want_pos */
    if (!o->connected || o->want_pos != o->pos) {
        if (net_ota_http_open_at(o, o->want_pos) < 0) {
            o->err = -1;
            return 0;
        }
        base = o->pos;
    }

    /* 和原厂 http_update.c 一样，把本次请求的 len 读满；
       短读不能直接返回，否则 UFW loader 会拿不完整的头/数据。 */
    while (total < (int)len) {
        ret = o->ops->read(&o->ctx, (char *)buff + total, len - total);
        if (ret > 0) {
            total += ret;
            empty_retry = 0;
            continue;
        }

        if (ret == 0) {
            if (o->total && base + total >= o->total) {
                break;      /* 正常 EOF */
            }
            if (++empty_retry > 200) {
                printf("[NET_OTA] read no data at %u\n", base + total);
                o->err = -4;
                break;
            }
            msleep(10);
            continue;
        }

        /* 断流：从 base+total 重连续传（已读进 buff 的部分保留） */
        printf("[NET_OTA] read err %d, reconnect at %u\n", ret, base + total);
        net_ota_http_close(o);
        o->want_pos = base + total;
        if (++reconnect > NET_OTA_RECONNECT_MAX ||
            net_ota_http_open_at(o, o->want_pos) < 0) {
            o->err = -3;
            break;
        }
    }

    if (total <= 0) {
        return 0;
    }

    o->pos = base + total;
    o->downloaded = o->pos;
    o->want_pos = o->pos;

    if (o->total) {
        u32 p = (u32)((unsigned long long)o->pos * 100 / o->total);
        if (p > 99) {
            p = 99;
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
    net_ota.total = len;
    net_ota.downloaded = 0;
    printf("[NET_OTA] ufw size = %u\n", len);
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
        /* URL 已在启动时写入 VM，uboot 的 net_ota 用它对 UFW 收尾 */
        update_mode_api_v2(NET_UFW_UPDATA, NULL, NULL);
        os_time_dly(200);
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

static void net_ota_task(void *priv)
{
    struct net_ota_ctx *o = &net_ota;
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
    snprintf(ver, ver_size, "%.10s", p);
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

    ret = httpcli_get(&ctx);
    httpcli_close(&ctx);
    if (ret != HERROR_OK || body.recv_len == 0) {
        printf("[NET_OTA] manifest get fail %d (%s)\n", ret, url);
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
    snprintf(ver, ver_size, "%.10s", p);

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

    memset(o, 0, sizeof(*o));
    snprintf(o->url, sizeof(o->url), "%s", dl_url);
    o->ops = &http_ops;
    o->busy = 1;
    o->state = NET_OTA_STATE_DOWNLOADING;

    /* 先落 VM：即使升级中途异常，uboot 也能拿到 URL */
    if (syscfg_write(VM_HTTP_SINGLE_UPDATE_URL, o->url, strlen(o->url) + 1) < 0) {
        printf("[NET_OTA] warn: save url to vm fail\n");
    }

    if (thread_fork("net_ota", 10, 12 * 1024, 0, NULL, net_ota_task, NULL) != OS_NO_ERR) {
        printf("[NET_OTA] thread create fail\n");
        o->busy = 0;
        o->state = NET_OTA_STATE_FAIL;
        return -4;
    }
    return 0;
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
