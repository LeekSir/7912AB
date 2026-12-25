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
    USER_CTRL_HFP_CALL_ANSWER,
    USER_CTRL_HFP_CALL_HANGUP,
    USER_CTRL_HFP_CALL_LAST_NO,
    USER_CTRL_HFP_CALL_CURRENT,
    USER_CTRL_HFP_CALL_SET_VOLUME,
    USER_CTRL_HFP_CMD_BEGIN,
    USER_CTRL_HFP_DISCONNECT,
    USER_CTRL_PAGE_CANCEL,
    USER_CTRL_CONNECTION_CANCEL,
    USER_CTRL_DISCONNECTION_HCI,
    USER_CTRL_DEL_ALL_REMOTE_INFO,
};

#define BT_STATUS_PLAYING_MUSIC 4
#define BT_CALL_HANGUP   0
#define BT_CALL_INCOMING 1
#define BT_CALL_OUTGOING 2
#define BT_CALL_ACTIVE   3
#define BT_CALL_ALERT    4

void user_send_cmd_prepare(int cmd, int param, void *arg);
u8 get_total_connect_dev(void);
u8 get_bt_connect_status(void);
u8 get_call_status(void);
const char *bt_music_get_income_phone_num(void);
u8 bt_music_is_inband_ringtone(void);

#endif /* SIM_AVCTP_USER_H */
