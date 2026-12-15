#include "system/includes.h"
#include "app_config.h"
#include "update/update.h"
#include "fs/fs.h"
#include "update/update_loader_download.h"
#include "update/net_update.h"
#include "update/http_update.h"

#ifdef CONFIG_NET_ENABLE

#include "http/http_cli.h"

#ifndef CONFIG_OTA_HTTP_AUTH
#define CONFIG_OTA_HTTP_AUTH ""
#endif

#define PER_RECV_SIZE   (8 * 1024)

static int __httpcli_cb(void *ctx, void *buf, unsigned int size, void *priv, httpin_status status)
{
    return 0;
}

static http_update_progress_cb_t update_progress_cb;

void http_update_set_progress_cb(http_update_progress_cb_t cb)
{
    update_progress_cb = cb;
}

const char *ota_http_build_get_header(const char *url, char *buf, int buf_size)
{
    const char *p;
    const char *host;
    const char *path;
    char host_buf[128];
    int host_len;
    int n;

    if (!url || !buf || buf_size <= 0) {
        return NULL;
    }
    if (!CONFIG_OTA_HTTP_AUTH[0]) {
        return NULL;
    }

    p = strstr(url, "://");
    host = p ? p + 3 : url;
    path = strchr(host, '/');
    if (path) {
        host_len = (int)(path - host);
    } else {
        path = "/";
        host_len = (int)strlen(host);
    }
    if (host_len >= (int)sizeof(host_buf)) {
        host_len = (int)sizeof(host_buf) - 1;
    }
    memcpy(host_buf, host, host_len);
    host_buf[host_len] = 0;

    /* 不用 %.*s：SDK 打印库对精度 * 支持不稳，Host 用截断后的普通字符串 */
    n = snprintf(buf, buf_size,
                 "GET %s HTTP/1.1\r\n"
                 "Host: %s\r\n"
                 "%s\r\n"
                 "Connection: close\r\n"
                 "\r\n",
                 path, host_buf, CONFIG_OTA_HTTP_AUTH);
    if (n <= 0 || n >= buf_size) {
        return NULL;
    }
    return buf;
}

int get_update_data(const char *url)
{
    int error = 0;
    int ret = 0;
    int offset = 0;
    int remain = 0;
    void *fd = NULL;
    u8 *buffer = NULL;
    int data_offset = 0;
    int total_len = 0;
    int content_total = 0;
    const struct net_download_ops *ops = &http_ops;
    void *update_fd = NULL;
    char http_header[768];

    httpcli_ctx *ctx = (httpcli_ctx *)calloc(1, sizeof(httpcli_ctx));
    if (NULL == ctx) {
        return -1;
    }

    ctx->url = url;
    ctx->connection = "close";
    /* user_http_header 必须是完整请求头（含请求行/Host/空行），不能只传 Authorization 行 */
    ctx->user_http_header = ota_http_build_get_header(url, http_header, sizeof(http_header));
    ctx->timeout_millsec = 10000;
    ctx->cb = __httpcli_cb;

    error = ops->init(ctx);
    if (error != HERROR_OK) {
        goto __exit;
    }

    error = -1;

    update_fd = net_fopen(CONFIG_UPGRADE_OTA_FILE_NAME, "w");
    if (!update_fd) {
        goto __exit;
    }

    buffer = (u8 *)malloc(PER_RECV_SIZE);
    if (!buffer) {
        goto __exit;
    }

    total_len = ctx->content_length;
    if (total_len <= 0) {
        goto __exit;
    }
    content_total = total_len;
    if (update_progress_cb) {
        update_progress_cb(0, (unsigned int)content_total);
    }

    while (total_len > 0) {
        if (total_len >= PER_RECV_SIZE) {
            remain = PER_RECV_SIZE;
            total_len -= PER_RECV_SIZE;
        } else {
            remain = total_len;
            total_len = 0;
        }

        do {
            ret = ops->read(ctx, (char *)buffer + offset, remain - offset);
            if (ret < 0) {
                goto __exit;
            }
            offset += ret;
        } while (remain != offset);

        /* 原 SDK 在这里 os_time_dly(500)（5 秒）等开机提示音播完，
           避免刷 flash 卡音；OTA 页触发前已停语音，这里不再空等，
           否则进度会长时间停在 1% 像是卡死。 */
        ret = net_fwrite(update_fd, buffer, offset, 0);
        if (ret != offset) {
            log_e("upgrade core error : 0x%x\n", ret);
            goto __exit;
        }
        data_offset += offset;
        offset = 0;
        if (update_progress_cb) {
            update_progress_cb((unsigned int)data_offset, (unsigned int)content_total);
        }
    }

    error = 0;

__exit:
    if (buffer) {
        free(buffer);
    }
    if (update_fd) {
        net_fclose(update_fd, error);
    }
    ops->close(ctx);
    free(ctx);

    return error;
}

#endif

