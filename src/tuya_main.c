/**
 * @file tuya_main.c
 * @brief Ki-board (T5AI-Core agentic keyboard) main entry.
 *
 * Ported from TuyaOpen your_chat_bot demo: Tuya IoT lifecycle, BLE+AP
 * provisioning (netcfg), triple-reboot reset-netconfig, volume DP, OTA.
 * Ki-board specific: ST7789 UI, 7x WS2812, 6 keys + EC11 encoder, AI chat.
 */
#include "tuya_cloud_types.h"

#include <assert.h>
#include "cJSON.h"
#include "tal_api.h"
#include "tuya_config.h"
#include "tuya_iot.h"
#include "tuya_iot_dp.h"
#include "netmgr.h"
#include "tkl_output.h"
#include "tkl_ota.h"
#include "tal_cli.h"
#include "tuya_authorize.h"
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
#include "netconn_wifi.h"
#include "tkl_wifi.h"
#endif
#if defined(ENABLE_LIBLWIP) && (ENABLE_LIBLWIP == 1)
#include "lwip_init.h"
#endif

#include "board_com_api.h"

#include "kb_ui.h"
#include "kb_leds.h"
#include "kb_input.h"
#include "kb_ai.h"
#include "kb_games.h"
#include "kb_home.h"
#include "kb_weather.h"
#include "kb_battery.h"
#include "reset_netcfg.h"
#if defined(ENABLE_COMP_AI_AUDIO) && (ENABLE_COMP_AI_AUDIO == 1)
#include "ai_audio_player.h"
#include "ai_ui_manage.h"     /* AI_UI_DISP_NETWORK: chat-page WiFi glyph */
#endif

/* Tuya device handle */
tuya_iot_client_t ai_client;

/* Tuya license information (uuid authkey) */
tuya_iot_license_t license;

#ifndef PROJECT_VERSION
#define PROJECT_VERSION "1.0.0"
#endif

#define DPID_VOLUME 3

void user_log_output_cb(const char *str)
{
    tal_uart_write(TUYA_UART_NUM_0, (const uint8_t *)str, strlen(str));
}

void user_upgrade_notify_on(tuya_iot_client_t *client, cJSON *upgrade)
{
    PR_INFO("----- Upgrade information -----");
    if (!upgrade) {
        PR_WARN("upgrade JSON is NULL");
        return;
    }

    cJSON *version_item = cJSON_GetObjectItem(upgrade, "version");
    cJSON *url_item     = cJSON_GetObjectItem(upgrade, "url");

    PR_INFO("Version: %s", cJSON_IsString(version_item) ? version_item->valuestring : "N/A");
    PR_INFO("URL: %s", cJSON_IsString(url_item) ? url_item->valuestring : "N/A");
}

OPERATE_RET audio_dp_obj_proc(dp_obj_recv_t *dpobj)
{
    uint32_t index = 0;
    for (index = 0; index < dpobj->dpscnt; index++) {
        dp_obj_t *dp = dpobj->dps + index;

        switch (dp->id) {
        case DPID_VOLUME: {
            uint8_t volume = dp->value.dp_value;
            PR_DEBUG("volume:%d", volume);
            kb_ai_set_volume(volume);
            break;
        }
        default:
            break;
        }
    }

    return OPRT_OK;
}

OPERATE_RET ai_audio_volume_upload(void)
{
    tuya_iot_client_t *client = tuya_iot_client_get();
    dp_obj_t           dp_obj = {0};

    dp_obj.id             = DPID_VOLUME;
    dp_obj.type           = PROP_VALUE;
    dp_obj.value.dp_value = kb_ai_get_volume();

    return tuya_iot_dp_obj_report(client, client->activate.devid, &dp_obj, 1, 0);
}

void user_event_handler_on(tuya_iot_client_t *client, tuya_event_msg_t *event)
{
    PR_DEBUG("Tuya Event ID:%d(%s)", event->id, EVENT_ID2STR(event->id));

    switch (event->id) {
    case TUYA_EVENT_BIND_START:
        PR_INFO("Device Bind Start! Please use Tuya APP (BLE or AP) to provision.");
        kb_ui_set_net_status(KB_UI_NETCFG_RUNNING);
        kb_leds_set_mode(KB_LED_MODE_NETCFG);
        /* Not connected yet: keep the WiFi glyph hidden on both screens. */
        {
            AI_UI_WIFI_STATUS_E ws = AI_UI_WIFI_STATUS_DISCONNECTED;
            ai_ui_disp_msg(AI_UI_DISP_NETWORK, (uint8_t *)&ws, sizeof(ws));
        }
        /* Voice prompt on entering provisioning. The alert pack follows the
         * Kconfig language choice, so this is Chinese with the zh pack. */
#if defined(ENABLE_COMP_AI_AUDIO) && (ENABLE_COMP_AI_AUDIO == 1)
        ai_audio_player_alert(AI_AUDIO_ALERT_NETWORK_CFG);
#endif
        break;

    case TUYA_EVENT_BIND_TOKEN_ON:
        PR_INFO("Device Bind Token Received!");
        break;

    /* MQTT with tuya cloud is connected, device online */
    case TUYA_EVENT_MQTT_CONNECTED:
        PR_INFO("Device MQTT Connected!");
        kb_ui_set_net_status(KB_UI_NET_CONNECTED);
        kb_leds_set_mode(KB_LED_MODE_OFF);
        ai_audio_volume_upload();
        kb_weather_on_mqtt_connected();
        /* Cloud link is up: now the WiFi glyph may appear. */
        {
            AI_UI_WIFI_STATUS_E ws = AI_UI_WIFI_STATUS_GOOD;
            ai_ui_disp_msg(AI_UI_DISP_NETWORK, (uint8_t *)&ws, sizeof(ws));
        }
        /* Play the "network connected" prompt only on the first uplink of
         * this boot, not on every reconnect. */
        {
            static uint8_t s_connected_prompted = 0;
            if (!s_connected_prompted) {
                s_connected_prompted = 1;
#if defined(ENABLE_COMP_AI_AUDIO) && (ENABLE_COMP_AI_AUDIO == 1)
                ai_audio_player_alert(AI_AUDIO_ALERT_NETWORK_CONNECTED);
#endif
            }
        }
        break;

    /* MQTT with tuya cloud is disconnected, device offline */
    case TUYA_EVENT_MQTT_DISCONNECT:
        PR_INFO("Device MQTT DisConnected!");
        kb_ui_set_net_status(KB_UI_NET_DISCONNECTED);
        {
            AI_UI_WIFI_STATUS_E ws = AI_UI_WIFI_STATUS_DISCONNECTED;
            ai_ui_disp_msg(AI_UI_DISP_NETWORK, (uint8_t *)&ws, sizeof(ws));
        }
        break;

    /* RECV upgrade request */
    case TUYA_EVENT_UPGRADE_NOTIFY:
        user_upgrade_notify_on(client, event->value.asJSON);
        break;

    /* Sync time with tuya Cloud */
    case TUYA_EVENT_TIMESTAMP_SYNC:
        tal_event_publish("app.time.sync", NULL);
        break;

    case TUYA_EVENT_RESET: {
        tuya_reset_type_t reset_type = (tuya_reset_type_t)event->value.asInteger;
        PR_INFO("Device Reset:%d", reset_type);
    } break;

    case TUYA_EVENT_RESET_COMPLETE: {
        PR_INFO("Device Reset Complete!");
        /* Restart the device, it will re-enter provisioning */
        tal_system_reset();
    } break;

    /* RECV OBJ DP */
    case TUYA_EVENT_DP_RECEIVE_OBJ: {
        dp_obj_recv_t *dpobj = event->value.dpobj;

        audio_dp_obj_proc(dpobj);

        tuya_iot_dp_obj_report(client, dpobj->devid, dpobj->dps, dpobj->dpscnt, 0);
    } break;

    default:
        break;
    }
}

bool user_network_check(void)
{
    netmgr_status_e status = NETMGR_LINK_DOWN;
    netmgr_conn_get(NETCONN_AUTO, NETCONN_CMD_STATUS, &status);
    return status == NETMGR_LINK_DOWN ? false : true;
}

/* Platform OTA callbacks injected into core; without them tal_ota_* reports
 * OPRT_NOT_SUPPORTED. */
static const TAL_OTA_CBS_T s_ota_cbs = {
    .start_notify = tkl_ota_start_notify,
    .data_process = tkl_ota_data_process,
    .end_notify   = tkl_ota_end_notify,
};

/* ---------------- license: firmware default vs serial override ---------- */

#define KB_LIC_FW_KEY "kb_lic_fw"

/** FNV-1a hash of the compile-time UUID + AUTHKEY (the "firmware license"). */
static uint32_t __lic_fw_hash(void)
{
    uint32_t h = 2166136261u;
    const char *s;

    for (s = TUYA_OPENSDK_UUID; *s; s++) {
        h ^= (uint8_t)*s;
        h *= 16777619u;
    }
    for (s = TUYA_OPENSDK_AUTHKEY; *s; s++) {
        h ^= (uint8_t)*s;
        h *= 16777619u;
    }
    return h;
}

/**
 * Keep the stored license in sync with the firmware:
 *  - first boot, or the firmware's UUID/AUTHKEY was edited and re-flashed
 *    -> write the compile-time pair, so the serial `auth` value is replaced;
 *  - any other boot -> leave KV alone, so a serial override survives reboot.
 *
 * The fingerprint hashes only the compile-time strings, so rebuilding with
 * the same license never clobbers a serial override.
 */
static void __license_sync_fw(void)
{
    uint32_t fw = __lic_fw_hash();
    uint8_t *buf = NULL;
    size_t   len = 0;
    uint32_t stored = 0;
    BOOL_T   same = FALSE;

    if (OPRT_OK == tal_kv_get(KB_LIC_FW_KEY, &buf, &len) &&
        NULL != buf && len == sizeof(stored)) {
        memcpy(&stored, buf, sizeof(stored));
        same = (stored == fw) ? TRUE : FALSE;
    }
    if (NULL != buf) {
        tal_kv_free(buf);
    }
    if (TRUE == same) {
        return;
    }

    if (OPRT_OK == tuya_authorize_write(TUYA_OPENSDK_UUID, TUYA_OPENSDK_AUTHKEY)) {
        tal_kv_set(KB_LIC_FW_KEY, (const uint8_t *)&fw, sizeof(fw));
        PR_NOTICE("license: firmware UUID/AUTHKEY applied (fp %08x)", fw);
    } else {
        PR_ERR("license: failed to apply firmware UUID/AUTHKEY");
    }
}

void user_main(void)
{
    int ret = OPRT_OK;

#if defined(ENABLE_EXT_RAM) && (ENABLE_EXT_RAM == 1)
    cJSON_InitHooks(&(cJSON_Hooks){.malloc_fn = tal_psram_malloc, .free_fn = tal_psram_free});
#else
    cJSON_InitHooks(&(cJSON_Hooks){.malloc_fn = tal_malloc, .free_fn = tal_free});
#endif

    tal_log_init(TAL_LOG_LEVEL_DEBUG, 1024, (TAL_LOG_OUTPUT_CB)tkl_log_output);

    PR_NOTICE("Application information:");
    PR_NOTICE("Project name:        %s", PROJECT_NAME);
    PR_NOTICE("App version:         %s", PROJECT_VERSION);
    PR_NOTICE("Platform chip:       %s", PLATFORM_CHIP);
    PR_NOTICE("Platform board:      %s", PLATFORM_BOARD);

    tal_kv_init(&(tal_kv_cfg_t){
        .seed = "vmlkasdh93dlvlcy",
        .key  = "dflfuap134ddlduq",
    });
    tal_sw_timer_init();
    tal_workq_init();
    tal_time_service_init();
    kb_battery_init();
    tal_cli_init();
    tuya_authorize_init();
    /* If this image carries a different UUID/AUTHKEY than the one whose KV
     * value we last synced, the firmware copy wins (re-flash replaces a
     * serial override). Same firmware -> KV (serial override) is kept. */
    __license_sync_fw();

    /* Register before the cloud connection so OTA commands reach the platform. */
    tal_ota_register_cbs(&s_ota_cbs);

    reset_netconfig_start();

    if (OPRT_OK != tuya_authorize_read(&license)) {
        license.uuid    = TUYA_OPENSDK_UUID;
        license.authkey = TUYA_OPENSDK_AUTHKEY;
        PR_WARN("Replace the TUYA_OPENSDK_UUID and TUYA_OPENSDK_AUTHKEY contents, otherwise the demo cannot work.\n \
                Visit https://platform.tuya.com/purchase/index?type=6 to get the open-sdk uuid and authkey.");
    }

    /* Initialize Tuya device configuration */
    ret = tuya_iot_init(&ai_client, &(const tuya_iot_config_t){
                                        .software_ver = PROJECT_VERSION,
                                        .productkey   = TUYA_PRODUCT_ID,
                                        .uuid         = license.uuid,
                                        .authkey      = license.authkey,
                                        .event_handler = user_event_handler_on,
                                        .network_check = user_network_check,
                                    });
    assert(ret == OPRT_OK);

#if defined(ENABLE_LIBLWIP) && (ENABLE_LIBLWIP == 1)
    TUYA_LwIP_Init();
#endif

    // network init
    netmgr_type_e type = 0;
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
    type |= NETCONN_WIFI;
#endif
    netmgr_init(type);
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
    /* Provisioning: Tuya APP over BLE + WiFi-AP fallback, same as your_chat_bot */
    netmgr_conn_set(NETCONN_WIFI, NETCONN_CMD_NETCFG, &(netcfg_args_t){.type = NETCFG_TUYA_BLE | NETCFG_TUYA_WIFI_AP});
#endif

    PR_DEBUG("tuya_iot_init success");

    ret = board_register_hardware();
    if (ret != OPRT_OK) {
        PR_ERR("board_register_hardware failed");
    }

    /* Ki-board expansion board peripherals + UI + LEDs */
    ret = kb_ui_init();
    if (ret != OPRT_OK) {
        PR_ERR("kb_ui_init failed");
    }

    ret = kb_leds_init();
    if (ret != OPRT_OK) {
        PR_ERR("kb_leds_init failed");
    }

    ret = kb_input_init();
    if (ret != OPRT_OK) {
        PR_ERR("kb_input_init failed");
    }

    ret = kb_ai_init();
    if (ret != OPRT_OK) {
        PR_ERR("kb_ai_init failed");
    }

    kb_ui_set_net_status(KB_UI_NET_DISCONNECTED);
    kb_ui_set_state("IDLE");

    /* Home page owns the screen at boot: pick Chat or Games, or change the
     * UI language. kb_games_init() is lazy (called from the menu entry). */
    kb_home_init();
    kb_home_show();

    /* Start tuya iot task */
    tuya_iot_start(&ai_client);

#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
    tkl_wifi_set_lp_mode(0, 0);
#endif

    reset_netconfig_check();

    for (;;) {
        /* Loop to receive packets, and handles client keepalive */
        tuya_iot_yield(&ai_client);
    }
}

/**
 * @brief main
 *
 * @param argc
 * @param argv
 * @return void
 */
#if OPERATING_SYSTEM == SYSTEM_LINUX
void main(int argc, char *argv[])
{
    user_main();
}
#else

/* Tuya thread handle */
static THREAD_HANDLE ty_app_thread = NULL;

static void tuya_app_thread(void *arg)
{
    user_main();

    tal_thread_delete(ty_app_thread);
    ty_app_thread = NULL;
}

void tuya_app_main(void)
{
    THREAD_CFG_T thrd_param = {0};
    thrd_param.stackDepth   = 4096;
    thrd_param.priority     = 4;
    thrd_param.thrdname     = "tuya_app_main";
    tal_thread_create_and_start(&ty_app_thread, NULL, NULL, tuya_app_thread, NULL, &thrd_param);
}
#endif
