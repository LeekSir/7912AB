#ifndef __HTTP_UPDATE_H__
#define __HTTP_UPDATE_H__

int get_update_data(const char *url);

/* 双备份下载进度回调：done/total 为 HTTP 内容已下载/总字节数 */
typedef void (*http_update_progress_cb_t)(unsigned int done, unsigned int total);
void http_update_set_progress_cb(http_update_progress_cb_t cb);

#endif

