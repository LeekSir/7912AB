#ifndef STORAGE_DEVICE_H
#define STORAGE_DEVICE_H

extern int storage_device_ready(void);

extern int sdcard_storage_device_ready(const char *sd_name);

extern int sdcard_storage_device_format(const char *sd_name);

/* 卸载+重新挂载（强制重新探测卡，用于拔插卡后恢复） */
extern int sdcard_storage_device_reprobe(const char *sd_name);

extern int udisk_storage_device_ready(int id);

extern int udisk_storage_device_format(int id);

#endif

