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
    int error = -1;
    int ret = 0;
    u8 *buffer = NULL;
    int data_offset = 0;
    int content_total = 0;
    int reconnect = 0;
    int log_pct = -1;
    const struct net_download_ops *ops = &http_ops;
    void *update_fd = NULL;
    char http_header[768];
    httpcli_ctx *ctx = NULL;

    update_fd = net_fopen(CONFIG_UPGRADE_OTA_FILE_NAME, "w");
    if (!update_fd) {
        printf("[OTA_HTTP] net_fopen fail\n");
        return -1;
    }

    buffer = (u8 *)malloc(PER_RECV_SIZE);
    if (!buffer) {
        printf("[OTA_HTTP] no mem for recv buf\n");
        goto __exit;
    }

    while (1) {
        int connect_retry = 0;
        int skip;

        /* 建立/重建 HTTP(S) 连接；连接失败先短重试，不计入数据断流重连次数 */
        while (1) {
            ctx = (httpcli_ctx *)calloc(1, sizeof(httpcli_ctx));
            if (!ctx) {
                printf("[OTA_HTTP] ctx alloc fail\n");
                goto __exit;
            }
            ctx->url = url;
            ctx->connection = "close";
            /* user_http_header 必须是完整请求头（含请求行/Host/空行），不能只传 Authorization 行 */
            ctx->user_http_header = ota_http_build_get_header(url, http_header, sizeof(http_header));
            ctx->timeout_millsec = 20000;
            ctx->cb = __httpcli_cb;
            if (ops->init(ctx) == HERROR_OK) {
                break;
            }
            ops->close(ctx);
            free(ctx);
            ctx = NULL;
            if (++connect_retry > 3) {
                printf("[OTA_HTTP] connect fail\n");
                goto __exit;
            }
            printf("[OTA_HTTP] connect retry %d\n", connect_retry);
            msleep(300);
        }

        if (content_total == 0) {
            content_total = ctx->content_length;
            if (content_total <= 0) {
                printf("[OTA_HTTP] bad content_length %d\n", content_total);
                goto __exit;
            }
            if (update_progress_cb) {
                update_progress_cb(0, (unsigned int)content_total);
            }
        } else if (ctx->content_length > 0 && ctx->content_length != content_total) {
            printf("[OTA_HTTP] content_length changed %d -> %d\n",
                   content_total, ctx->content_length);
            goto __exit;
        }

        /* 断流重连后重新 GET，需要把已经写入 flash 的前缀在本地丢掉 */
        skip = data_offset;
        while (skip > 0) {
            int want = skip > PER_RECV_SIZE ? PER_RECV_SIZE : skip;
            int r = ops->read(ctx, (char *)buffer, want);
            if (r <= 0) {
                printf("[OTA_HTTP] skip %s r=%d at %d/%d\n",
                       r == 0 ? "eof" : "err", r, data_offset - skip, content_total);
                goto reconnect;
            }
            if (r > want) {
                r = want;
            }
            skip -= r;
        }

        /* 逐块读满再交给双备份写入（和原实现一致） */
        while (data_offset < content_total) {
            int want = content_total - data_offset;
            int offset = 0;

            if (want > PER_RECV_SIZE) {
                want = PER_RECV_SIZE;
            }
            while (offset < want) {
                ret = ops->read(ctx, (char *)buffer + offset, want - offset);
                if (ret <= 0) {
                    /* ret==0：https_ssl_read 把 PEER_CLOSE_NOTIFY 转成了 0（对端提前关连接）；
                       ret<0：socket/TLS 错误。原代码只判 ret<0，遇到 0 会死循环把整机拖到 WDT 重启 */
                    printf("[OTA_HTTP] read %s r=%d at %d/%d\n",
                           ret == 0 ? "eof" : "err", ret,
                           data_offset + offset, content_total);
                    goto reconnect;
                }
                offset += ret;
            }

            /* 原 SDK 在这里 os_time_dly(500)（5 秒）等开机提示音播完，
               避免刷 flash 卡音；OTA 页触发前已停语音，这里不再空等，
               否则进度会长时间停在 1% 像是卡死。 */
            ret = net_fwrite(update_fd, buffer, offset, 0);
            if (ret != offset) {
                log_e("upgrade core error : 0x%x\n", ret);
                goto __exit;     /* flash/升级状态错误，重连无意义 */
            }
            data_offset += offset;
            if (update_progress_cb) {
                update_progress_cb((unsigned int)data_offset, (unsigned int)content_total);
            }
            {
                int pct = (int)((unsigned long long)data_offset * 100 / content_total);
                if (log_pct < 0 || pct / 10 != log_pct / 10) {
                    log_pct = pct;
                    printf("[OTA_HTTP] %d%% (%d/%d)\n", pct, data_offset, content_total);
                }
            }
        }

        error = 0;
        break;

reconnect:
        if (++reconnect > 4) {
            printf("[OTA_HTTP] reconnect exhausted at %d/%d\n",
                   data_offset, content_total);
            goto __exit;
        }
        printf("[OTA_HTTP] reconnect %d from %d/%d\n",
               reconnect, data_offset, content_total);
        if (ctx) {
            ops->close(ctx);
            free(ctx);
            ctx = NULL;
        }
        msleep(300);
    }

__exit:
    if (buffer) {
        free(buffer);
    }
    if (update_fd) {
        net_fclose(update_fd, error);
    }
    if (ctx) {
        ops->close(ctx);
        free(ctx);
    }

    return error;
}

#endif

