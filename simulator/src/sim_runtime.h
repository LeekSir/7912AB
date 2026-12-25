#ifndef SIM_RUNTIME_H
#define SIM_RUNTIME_H

#include <stdint.h>
#include <stdbool.h>

#define SIM_W 296
#define SIM_H 240

extern uint32_t sim_fb[SIM_W * SIM_H];

void sim_runtime_init(void);
void sim_runtime_loop(int elapsed_ms);

/* 由平台后端（SDL2 / Win32）调用：坐标已映射到 296x240 逻辑坐标 */
void sim_pointer_set(int pressed, int x, int y);

/* 帧缓冲是否有更新（供后端决定是否重绘窗口）/ 取走后清零 */
int  sim_fb_take_dirty(void);

/* 保存当前帧为 24 位 BMP，成功返回 true */
bool sim_fb_save_bmp(const char *path);

/* 通用热键：Space=唤醒词, B=切换蓝牙, W=切换 WiFi, S=截图, P=单击电源键 */
void sim_handle_hotkey(int key);

/* 桩层 */
void sim_stubs_tick(void);
void sim_stub_toggle_bt(void);
void sim_stub_toggle_wifi(void);
void sim_stub_power_key_click(void);
void sim_stub_call_next(void);
void sim_stub_call_set(int st);

#endif /* SIM_RUNTIME_H */
