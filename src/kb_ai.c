/**
 * @file kb_ai.c
 * @brief AI chat glue (Tuya AI cloud ASR / LLM / TTS) for Ki-board.
 */
#include "tal_api.h"

#include "kb_ai.h"
#include "kb_ui.h"
#include "kb_leds.h"



#include "netmgr.h"
#include "ai_chat_main.h"
#include "ai_manage_mode.h"

#if defined(ENABLE_COMP_AI_AUDIO) && (ENABLE_COMP_AI_AUDIO == 1)
#include "ai_audio_player.h"
#endif

#define KB_AI_DEFAULT_VOLUME 70

typedef struct {
    int volume;
    int volume_before_mute;
} KB_AI_T;

static KB_AI_T sg_ai = {
    .volume             = KB_AI_DEFAULT_VOLUME,
    .volume_before_mute = KB_AI_DEFAULT_VOLUME,
};

static void __kb_ai_handle_event(AI_NOTIFY_EVENT_T *event)
{
    AI_NOTIFY_TEXT_T *text = NULL;

    if (NULL == event) {
        return;
    }

    switch (event->type) {
    case AI_USER_EVT_ASR_OK:
        text = (AI_NOTIFY_TEXT_T *)event->data;
        if (text && text->datalen > 0 && text->data) {
            kb_ui_set_user_text(text->data);
        }
        break;

    case AI_USER_EVT_ASR_EMPTY:
        kb_ui_set_user_text("...");
        break;

    case AI_USER_EVT_TEXT_STREAM_START:
        kb_ui_set_assistant_text("");
        break;

    case AI_USER_EVT_TEXT_STREAM_DATA:
        text = (AI_NOTIFY_TEXT_T *)event->data;
        if (text && text->datalen > 0 && text->data) {
            kb_ui_append_assistant_text(text->data);
        }
        break;

    case AI_USER_EVT_TEXT_STREAM_STOP:
        text = (AI_NOTIFY_TEXT_T *)event->data;
        if (text && text->datalen > 0 && text->data) {
            kb_ui_append_assistant_text(text->data);
        }
        break;

    case AI_USER_EVT_TTS_START:
        kb_leds_set_mode(KB_LED_MODE_SPEAK);
        break;

    case AI_USER_EVT_TTS_STOP:
    case AI_USER_EVT_TTS_ABORT:
    case AI_USER_EVT_TTS_ERROR:
        kb_leds_set_mode(KB_LED_MODE_OFF);
        break;

    case AI_USER_EVT_MODE_STATE_UPDATE: {
        AI_MODE_STATE_E state = (AI_MODE_STATE_E)(int)(intptr_t)event->data;

        switch (state) {
        case AI_MODE_STATE_LISTEN:
            kb_leds_set_mode(KB_LED_MODE_LISTEN);
            kb_ui_set_state("LISTEN");
            break;
        case AI_MODE_STATE_UPLOAD:
        case AI_MODE_STATE_THINK:
            kb_leds_set_mode(KB_LED_MODE_THINK);
            kb_ui_set_state("THINK");
            break;
        case AI_MODE_STATE_SPEAK:
            kb_leds_set_mode(KB_LED_MODE_SPEAK);
            kb_ui_set_state("SPEAK");
            break;
        case AI_MODE_STATE_IDLE:
        default:
            kb_leds_set_mode(KB_LED_MODE_OFF);
            kb_ui_set_state("IDLE");
            break;
        }

        AI_CHAT_MODE_E mode = AI_CHAT_MODE_HOLD;
        if (OPRT_OK == ai_mode_get_curr_mode(&mode)) {
            kb_ui_set_mode(ai_get_mode_name_str(mode));
        }
    } break;

    case AI_USER_EVT_MODE_SWITCH:
        kb_leds_set_mode(KB_LED_MODE_OFF);
        {
            AI_CHAT_MODE_E mode = AI_CHAT_MODE_HOLD;
            if (OPRT_OK == ai_mode_get_curr_mode(&mode)) {
                kb_ui_set_mode(ai_get_mode_name_str(mode));
            }
        }
        break;

    default:
        break;
    }
}

OPERATE_RET kb_ai_init(void)
{
    OPERATE_RET rt = OPRT_OK;

    AI_CHAT_MODE_CFG_T ai_chat_cfg = {
        .default_mode = AI_CHAT_MODE_HOLD, /* push-to-talk */
        .default_vol  = KB_AI_DEFAULT_VOLUME,
        .evt_cb       = __kb_ai_handle_event,
    };
    TUYA_CALL_ERR_RETURN(ai_chat_init(&ai_chat_cfg));

    PR_DEBUG("kb ai init success");

    return rt;
}

OPERATE_RET kb_ai_set_volume(int volume)
{
    if (volume < 0) {
        volume = 0;
    }
    if (volume > 100) {
        volume = 100;
    }

    if (volume > 0) {
        sg_ai.volume_before_mute = volume;
    }
    sg_ai.volume = volume;

    kb_ui_set_volume(volume);

    return ai_chat_set_volume(volume);
}

int kb_ai_get_volume(void)
{
    return sg_ai.volume;
}

OPERATE_RET kb_ai_toggle_mute(void)
{
    if (sg_ai.volume > 0) {
        return kb_ai_set_volume(0);
    }

    return kb_ai_set_volume(sg_ai.volume_before_mute > 0 ? sg_ai.volume_before_mute : KB_AI_DEFAULT_VOLUME);
}


