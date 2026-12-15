#ifndef SIM_AVCTP_USER_H
#define SIM_AVCTP_USER_H

#include "../sim_sdk.h"

enum {
    USER_CTRL_AVCTP_OPID_PLAY = 1,
    USER_CTRL_AVCTP_OPID_PAUSE,
    USER_CTRL_AVCTP_OPID_NEXT,
    USER_CTRL_AVCTP_OPID_PREV,
    USER_CTRL_AVCTP_OPID_GET_MUSIC_INFO,
    USER_CTRL_AVCTP_OPID_GET_PLAY_TIME,
};

#define BT_STATUS_PLAYING_MUSIC 4

void user_send_cmd_prepare(int cmd, int param, void *arg);
u8 get_total_connect_dev(void);
u8 get_bt_connect_status(void);

#endif /* SIM_AVCTP_USER_H */
