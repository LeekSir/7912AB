#ifndef __ASSIGN_MACADDR_H__
#define __ASSIGN_MACADDR_H__

extern char is_server_assign_macaddr_ok(void);
extern int server_assign_macaddr(void (*callback)(void));
extern void cancel_server_assign_macaddr(void);
/* 暂停/恢复后台 MAC 分配请求（OTA 升级期间避免抢带宽/重启 STA） */
extern void server_assign_macaddr_pause(int pause);

#endif // __ASSIGN_MACADDR_H__
