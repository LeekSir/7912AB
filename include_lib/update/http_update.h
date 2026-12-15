#ifndef __HTTP_UPDATE_H__
#define __HTTP_UPDATE_H__

int get_update_data(const char *url);

/* 双备份下载进度回调：done/total 为 HTTP 内容已下载/总字节数 */
typedef void (*http_update_progress_cb_t)(unsigned int done, unsigned int total);
void http_update_set_progress_cb(http_update_progress_cb_t cb);

/*
 * 构造带 Basic 认证的完整 HTTP GET 请求头。
 * SDK http_cli 的 user_http_header 是整段请求头（库不再自动生成请求行/Host），
 * 只传一行 "Authorization: ..." 会被服务器判 400 Bad Request。
 * 返回 buf；未配置 CONFIG_OTA_HTTP_AUTH 时返回 NULL（走库默认请求头）。
 */
const char *ota_http_build_get_header(const char *url, char *buf, int buf_size);

#endif

