#ifndef _WIFI_CONNECT_H_
#define _WIFI_CONNECT_H_

#include "../sim_sdk.h"

enum WIFI_MODE {
    STA_MODE = 1,
    AP_MODE,
    P2P_MODE,
    SMP_CFG_MODE,
    MP_TEST_MODE,
    NONE_MODE,
};

#ifndef NETWORK_SSID_INFO_CNT
#define NETWORK_SSID_INFO_CNT 6
#endif

struct wifi_stored_sta_info {
    u8 pwd[64];
    u8 ssid[33];
};

struct wifi_scan_ssid_info {
    unsigned char ssid_len;
    char ssid[33];
    unsigned char mac_addr[6];
    char rssi;
    char snr;
    char rssi_db;
    char rssi_rsv;
    char channel_number;
    unsigned char SignalStrength;
    unsigned char SignalQuality;
    unsigned char SupportedRates[16];
    u8 auth_mode;
};

enum wifi_sta_connect_state {
    WIFI_STA_DISCONNECT = 0,
    WIFI_STA_CONNECT_SUCC,
    WIFI_STA_CONNECT_TIMEOUT_NOT_FOUND_SSID,
    WIFI_STA_CONNECT_ASSOCIAT_FAIL,
    WIFI_STA_CONNECT_ASSOCIAT_TIMEOUT,
    WIFI_STA_NETWORK_STACK_DHCP_SUCC,
    WIFI_STA_NETWORK_STACK_DHCP_TIMEOUT,
};

struct wifi_mode_info {
    enum WIFI_MODE mode;
    char *ssid;
    char *pwd;
};

void wifi_sta_connect(char *ssid, char *pwd, char save);
void wifi_and_network_on(void);
void wifi_and_network_off(void);
int  wifi_is_on(void);

int wifi_scan_req(void);
struct wifi_scan_ssid_info *wifi_get_scan_result(u32 *cnt);
void wifi_clear_scan_result(void);

enum wifi_sta_connect_state wifi_get_sta_connect_state(void);
void wifi_get_mode_cur_info(struct wifi_mode_info *info);
int  wifi_store_mode_info(enum WIFI_MODE mode, char *ssid, char *pwd);
int  wifi_get_stored_sta_info(struct wifi_stored_sta_info stored[]);
int  wifi_del_stored_sta_info(char *ssid);
void wifi_set_sta_connect_timeout(int sec);

#endif /* _WIFI_CONNECT_H_ */
