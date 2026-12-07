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
    o->ctx.lowRange = offset;       /* 从 offset 续传 */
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
    o->pos = offset;
    printf("[NET_OTA] connected, offset=%u total=%u range=%d\n",
           offset, o->ctx.content_length, o->ctx.support_range);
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
    int ret;

    if (!o->busy || !len) {
        return 0;
    }

    /* loader 跳读了：按新偏移重开连接（Range 续传） */
    if (!o->connected || o->want_pos != o->pos) {
        if (net_ota_http_open_at(o, o->want_pos) < 0) {
            o->err = -1;
            return 0;
        }
    }

    ret = o->ops->read(&o->ctx, (char *)buff, len);
    if (ret < 0) {
        /* 断流：从当前位置重连续传一次 */
        printf("[NET_OTA] read err %d, reconnect at %u\n", ret, o->pos);
        net_ota_http_close(o);
        o->want_pos = o->pos;
        if (net_ota_http_open_at(o, o->pos) < 0) {
            o->err = -2;
            return 0;
        }
        ret = o->ops->read(&o->ctx, (char *)buff, len);
        if (ret < 0) {
            o->err = -3;
            return 0;
        }
    }

    o->pos += ret;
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
    return (u16)ret;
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

static u16 net_ota_fs_stop(u8 err)
{
    struct net_ota_ctx *o = &net_ota;

    net_ota_http_close(o);
    if (err) {
        printf("[NET_OTA] stop err=%d\n", err);
        o->state = NET_OTA_STATE_FAIL;
        o->err = err;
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

int net_ota_update_start(const char *url)
{
    struct net_ota_ctx *o = &net_ota;

    if (o->busy) {
        return -1;
    }
    if (!url || !url[0]) {
        return -3;
    }
    if (wifi_get_sta_connect_state() != WIFI_STA_NETWORK_STACK_DHCP_SUCC) {
        return -2;
    }

    memset(o, 0, sizeof(*o));
    snprintf(o->url, sizeof(o->url), "%s", url);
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
