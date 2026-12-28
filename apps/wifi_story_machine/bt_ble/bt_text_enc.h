#ifndef __BT_TEXT_ENC_H__
#define __BT_TEXT_ENC_H__

#include "generic/typedef.h"

/* Convert phone-reported BT metadata bytes (UTF-8 / GBK / UTF-16) to UTF-8. */
void bt_text_to_utf8(char *dst, int dst_size, const u8 *src, int src_len);

/* Decode CP936/GBK bytes to UTF-8 directly (short FAT 8.3 names are GBK 内码). */
void bt_gbk_to_utf8(char *dst, int dst_size, const u8 *src, int src_len);

#endif
