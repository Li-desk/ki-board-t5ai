/**
 * @file kb_ui.h
 * @brief Ki-board LVGL UI (status bar / user text / assistant text).
 */
#ifndef __KB_UI_H__
#define __KB_UI_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KB_UI_NET_DISCONNECTED = 0,
    KB_UI_NETCFG_RUNNING,   /* BLE / AP provisioning in progress */
    KB_UI_NET_CONNECTED,    /* cloud connected */
} KB_UI_NET_STATUS_E;

/**
 * @brief Register ST7789 panel, start LVGL and build the UI.
 */
OPERATE_RET kb_ui_init(void);

/**
 * @brief Thread-safe UI message senders.
 */
OPERATE_RET kb_ui_set_net_status(KB_UI_NET_STATUS_E status);
KB_UI_NET_STATUS_E kb_ui_get_net_status(void);
OPERATE_RET kb_ui_set_state(const char *state);
OPERATE_RET kb_ui_set_mode(const char *mode);
OPERATE_RET kb_ui_set_user_text(const char *text);
OPERATE_RET kb_ui_set_assistant_text(const char *text);
OPERATE_RET kb_ui_append_assistant_text(const char *text);
OPERATE_RET kb_ui_set_volume(int volume);

#ifdef __cplusplus
}
#endif

#endif /* __KB_UI_H__ */
