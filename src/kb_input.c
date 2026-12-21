/**
 * @file kb_input.c
 * @brief Ki-board input: 6 keys + EC11 encoder, gesture -> action mapping.
 *
 * Keymap (chat state; see kb_home.c / kb_games.c for home / game states):
 *  All actions fire on PRESS_DOWN (zero delay, fast repeat presses are never
 *  swallowed by the click/repeat arbitration window).
 *  - K5      : push-to-talk in HOLD mode (tap <400ms = interrupt, hold >=400ms
 *              = talk, release = upload); ONE_SHOT starts on single click;
 *              WAKEUP/FREE only interrupt on press.
 *  - K1      : next AI chat mode
 *  - K2 / K3 : no-op in chat (selection and volume live on the home page)
 *  - K4      : interrupt AI output
 *  - K6      : return to the home page (games are opened from Home > Games)
 *  - K1+K6   : held together 5s = reset network config (re-provision)
 *  - Encoder : rotate = scroll chat history, press = return to home page
 *
 *  Keys are routed by state: home -> kb_home, games -> kb_games (while active
 *  ALL key events go to the game UI), otherwise the chat keymap above applies.
 */
#include "tal_api.h"

#include "kb_board_io.h"
#include "kb_input.h"
#include "kb_ai.h"
#include "kb_ui.h"
#include "kb_leds.h"
#include "kb_games.h"
#include "kb_home.h"

#include "tuya_iot.h"
#include "tdl_button_manage.h"
#include "tdd_button_gpio.h"
#if defined(ENABLE_KB_ENCODER) && (ENABLE_KB_ENCODER == 1)
#include "kb_encoder.h"
#endif

#include "ai_manage_mode.h"
#include "tuya_ai_agent.h"
#if defined(ENABLE_COMP_AI_AUDIO) && (ENABLE_COMP_AI_AUDIO == 1)
#include "ai_audio_player.h"
#endif

/* SDK wechat chat page (declared here to avoid pulling its internal lvgl
 * header into the app): rotate scrolls the message history */
extern BOOL_T ai_ui_wechat_chat_scroll(int steps);

#define KB_COMBO_RESET_MS     5000
#define KB_ENC_POLL_MS        50
/* kb_encoder.c counts exactly 1 per detent (not degrees) — one detent
 * = one menu step / +/-2 volume */
#define KB_ENC_STEP_ANGLE     1
#define KB_VOL_STEP_KEY       10
#define KB_VOL_STEP_ENC       2

typedef struct {
    TDL_BUTTON_HANDLE hdl;
} KB_KEY_T;

typedef struct {
    KB_KEY_T  key[6];
    TIMER_ID  combo_timer;
    TIMER_ID  enc_timer;
    int32_t   enc_last_angle;
    uint8_t   enc_last_pressed;
    uint8_t   key_ever_up[6]; /* saw PRESS_UP at least once (guards stuck-low pins at boot) */
} KB_INPUT_T;

static KB_INPUT_T sg_input = {0};

static const char *s_key_names[6] = {
    "kb_k1", "kb_k2", "kb_k3", "kb_k4", "kb_k5", "kb_k6",
};

static const TUYA_GPIO_NUM_E s_key_pins[6] = {
    KB_KEY1_PIN, KB_KEY2_PIN, KB_KEY3_PIN, KB_KEY4_PIN, KB_KEY5_PIN, KB_KEY6_PIN,
};

static void __kb_interrupt_ai(void)
{
#if defined(ENABLE_COMP_AI_AUDIO) && (ENABLE_COMP_AI_AUDIO == 1)
    ai_audio_player_stop(AI_AUDIO_PLAYER_ALL);
#endif
    tuya_ai_agent_event(AI_EVENT_CHAT_BREAK, 0);
    kb_leds_set_mode(KB_LED_MODE_OFF);
}

static void __kb_combo_timer_cb(TIMER_ID timer_id, void *arg)
{
    /* K1+K6 held for 5s -> reset network configuration (re-enter provisioning).
     * Only when both keys have been seen released before: if a pin reads low
     * from boot (nothing connected / wiring issue), never trigger a reset. */
    uint8_t k1_down = 0, k6_down = 0;

    if (NULL == sg_input.key[0].hdl || NULL == sg_input.key[5].hdl) {
        return;
    }

    if (!sg_input.key_ever_up[0] || !sg_input.key_ever_up[5]) {
        return;
    }

    tdl_button_read_status(sg_input.key[0].hdl, &k1_down);
    tdl_button_read_status(sg_input.key[5].hdl, &k6_down);

    if (k1_down && k6_down) {
        PR_NOTICE("K1+K6 held 5s: reset network config!");
        kb_ui_set_state("RESET");
        kb_leds_set_mode(KB_LED_MODE_NETCFG);
        tuya_iot_reset(tuya_iot_client_get());
    }
}

#if defined(ENABLE_KB_ENCODER) && (ENABLE_KB_ENCODER == 1)
static void __kb_enc_timer_cb(TIMER_ID timer_id, void *arg)
{
    int32_t angle = kb_encoder_get_angle();
    int32_t diff = angle - sg_input.enc_last_angle;
    uint8_t pressed = kb_encoder_get_pressed();

    /* rotate -> home selection / game input / chat history scroll */
    if (abs(diff) >= KB_ENC_STEP_ANGLE) {
        int steps = diff / KB_ENC_STEP_ANGLE;
        sg_input.enc_last_angle += steps * KB_ENC_STEP_ANGLE;
        if (kb_home_is_visible()) {
            kb_home_encoder_rotate(steps);
        } else if (kb_games_active()) {
            kb_games_encoder_rotate(steps);
        } else {
            /* Volume is adjusted on the HOME page only (K2/K5 there). In chat
             * the encoder is purely a history scroller; no silent volume change. */
            ai_ui_wechat_chat_scroll(steps);
        }
    }

    /* press -> home confirm / game menu step / chat return-to-home.
     * AI interrupt is on K4 (K6 returns to home). */
    if (pressed && !sg_input.enc_last_pressed) {
        if (kb_home_is_visible()) {
            kb_home_key(0);            /* encoder press = confirm on home */
        } else if (kb_games_active()) {
            kb_games_encoder_press();  /* in-game: back to game menu */
        } else {
            /* From chat the encoder press ALWAYS returns to the home page.
             * Games are only reachable via Home -> Games, never directly. */
            kb_home_show();
        }
    }
    sg_input.enc_last_pressed = pressed;
}
#endif /* ENABLE_KB_ENCODER */

static void __kb_button_cb(char *name, TDL_BUTTON_TOUCH_EVENT_E event, void *arg)
{
    int key_idx = -1;

    for (int i = 0; i < 6; i++) {
        if (0 == strcmp(name, s_key_names[i])) {
            key_idx = i;
            break;
        }
    }
    if (key_idx < 0) {
        return;
    }

    /* game console active: PRESS_DOWN goes to the game UI, every other
     * event is swallowed (otherwise K5 long-press would reach the AI PTT
     * handler while gaming). key_ever_up/combo logic lives below and is
     * skipped on purpose — the reset combo only applies to the chat UI. */
    if (kb_home_is_visible()) {
        if (TDL_BUTTON_PRESS_DOWN == event) {
            kb_home_key(key_idx);
        }
        return;
    }

    if (kb_games_active()) {
        /* track the physical hold state so games can auto-repeat
         * (long-press = fast move); only PRESS_DOWN is a one-shot action */
        kb_games_key_hold(key_idx,
            (TDL_BUTTON_PRESS_DOWN == event ||
             TDL_BUTTON_PRESS_REPEAT == event ||
             TDL_BUTTON_LONG_PRESS_START == event ||
             TDL_BUTTON_LONG_PRESS_HOLD == event));
        if (TDL_BUTTON_PRESS_DOWN == event) {
            kb_games_key(key_idx);
        }
        return;
    }

    /* K5 = push-to-talk, only in HOLD mode. In ONE_SHOT / WAKEUP / FREE the
     * press-to-talk key must NOT start a conversation (the SDK mode handlers
     * would otherwise enter LISTEN on every key press). */
    if (4 == key_idx) {
        AI_CHAT_MODE_E mode = AI_CHAT_MODE_HOLD;
        (void)ai_mode_get_curr_mode(&mode);

        /* K5 behaviour is explicitly split per chat mode:
         *
         *  HOLD      : tap(<400ms) = interrupt, hold(>=400ms) = push-to-talk,
         *              release = upload. Events are forwarded to the SDK
         *              mode handler (SINGLE_CLICK / LONG_PRESS_START / PRESS_UP).
         *  ONE_SHOT  : SINGLE_CLICK triggers a one-shot conversation (this is
         *              the ONLY way to start it), other events are ignored by
         *              the SDK handler.
         *  WAKEUP      voice/wake-word driven and always listening, so K5
         *  FREE        must NOT start a conversation: only a press interrupts
         *              the current playback/answer, long press and release are
         *              ignored.
         */
        switch (mode) {
        case AI_CHAT_MODE_HOLD:
        case AI_CHAT_MODE_ONE_SHOT:
            PR_DEBUG("K5 fwd: event=%d mode=%d", event, mode);
            ai_mode_handle_key(event, arg);
            break;

        case AI_CHAT_MODE_WAKEUP:
        case AI_CHAT_MODE_FREE:
        default:
            if (TDL_BUTTON_PRESS_DOWN == event) {
                __kb_interrupt_ai();
            }
            break;
        }
        return;
    }

    switch (event) {
    case TDL_BUTTON_PRESS_DOWN:
        /* Fire immediately on press: no 300ms click-arbitration wait, and
         * fast consecutive presses are never merged into a "repeat" click. */
        switch (key_idx) {
        case 0: /* K1: next AI chat mode */
            ai_mode_switch_next();
            break;
        case 1: /* K2: no-op in chat (selection is on the home page) */
            break;
        case 2: /* K3: no-op in chat (volume moved to home page) */
            break;
        case 3: /* K4: interrupt AI (K6 is now "back to home") */
            __kb_interrupt_ai();
            break;
        case 5: /* K6: return to the home page (no direct chat->games) */
            kb_home_show();
            break;
        default:
            break;
        }
        /* start the combo watcher on K1 press (K1+K6 held 5s -> reset) */
        if (0 == key_idx && sg_input.combo_timer) {
            tal_sw_timer_start(sg_input.combo_timer, KB_COMBO_RESET_MS, TAL_TIMER_ONCE);
        }
        break;
    case TDL_BUTTON_PRESS_UP:
        sg_input.key_ever_up[key_idx] = 1;
        if (0 == key_idx && sg_input.combo_timer) {
            tal_sw_timer_stop(sg_input.combo_timer);
        }
        break;
    default:
        break;
    }
}

OPERATE_RET kb_input_init(void)
{
    OPERATE_RET rt = OPRT_OK;

    TDL_BUTTON_CFG_T cfg = {
        /* 400ms matches the SDK ai_chat_main PTT long-press threshold */
        .long_start_valid_time    = 400,
        .long_keep_timer          = 0,
        .button_debounce_time     = 50,
        .button_repeat_valid_count = 2,
        .button_repeat_valid_time = 300,
    };

    tdl_button_set_task_stack_size(4096);

    for (int i = 0; i < 6; i++) {
        /* Keys are active-low with pull-up. NOTE: BUTTON_IRQ_MODE derives the
         * pull from the active level (LOW -> PULLDOWN!), which holds the pin
         * low and makes every key read "pressed" forever. SCAN mode lets us
         * set the pull explicitly and matches active-low wiring. */
        BUTTON_GPIO_CFG_T hw_cfg = {
            .pin   = s_key_pins[i],
            .level = TUYA_GPIO_LEVEL_LOW,
            .mode  = BUTTON_TIMER_SCAN_MODE,
            .pin_type.gpio_pull = TUYA_GPIO_PULLUP,
        };
        TUYA_CALL_ERR_RETURN(tdd_gpio_button_register((char *)s_key_names[i], &hw_cfg));
        TUYA_CALL_ERR_RETURN(tdl_button_create((char *)s_key_names[i], &cfg, &sg_input.key[i].hdl));

        tdl_button_event_register(sg_input.key[i].hdl, TDL_BUTTON_PRESS_DOWN, __kb_button_cb);
        tdl_button_event_register(sg_input.key[i].hdl, TDL_BUTTON_PRESS_UP, __kb_button_cb);
        tdl_button_event_register(sg_input.key[i].hdl, TDL_BUTTON_PRESS_SINGLE_CLICK, __kb_button_cb);
        tdl_button_event_register(sg_input.key[i].hdl, TDL_BUTTON_PRESS_DOUBLE_CLICK, __kb_button_cb);
        tdl_button_event_register(sg_input.key[i].hdl, TDL_BUTTON_LONG_PRESS_START, __kb_button_cb);
    }

    /* K5 needs the AI hold-mode long-press timing (400ms), like ai_chat_main */
    /* (its own cfg above uses 600ms for menu keys; PTT long start uses the same
     *  tdl instance so we keep one common value) */

    TUYA_CALL_ERR_RETURN(tal_sw_timer_create(__kb_combo_timer_cb, NULL, &sg_input.combo_timer));

#if defined(ENABLE_KB_ENCODER) && (ENABLE_KB_ENCODER == 1)
    TUYA_CALL_ERR_RETURN(kb_encoder_init());
    sg_input.enc_last_angle = kb_encoder_get_angle();
    TUYA_CALL_ERR_RETURN(tal_sw_timer_create(__kb_enc_timer_cb, NULL, &sg_input.enc_timer));
    TUYA_CALL_ERR_RETURN(tal_sw_timer_start(sg_input.enc_timer, KB_ENC_POLL_MS, TAL_TIMER_CYCLE));
#endif

    PR_DEBUG("kb input init success");

    return rt;
}

