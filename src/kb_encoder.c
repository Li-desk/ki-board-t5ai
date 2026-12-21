/**
 * @file kb_encoder.c
 * @brief EC11 rotary encoder driver for Ki-board.
 *
 * Adapted from TuyaOpen drv_encoder with ki-board pins:
 * A=P20 (falling-edge IRQ), B=P21, SW=P22 (active low).
 */
#include "tal_api.h"
#include "tkl_gpio.h"

#include "kb_encoder.h"
#include "kb_board_io.h"

static int32_t s_encoder_angle = 0;

static SEM_HANDLE s_enc_sem_hdl = NULL;
static THREAD_HANDLE s_enc_thrd_hdl = NULL;
static MUTEX_HANDLE s_enc_mutex_hdl = NULL;

static void __encoder_gpio_irq_cb(void *args)
{
    (void)args;

    tal_semaphore_post(s_enc_sem_hdl);
}

static void __encoder_wait_task(void *args)
{
    (void)args;

    uint32_t cnt = 0;
    TUYA_GPIO_LEVEL_E a_level = TUYA_GPIO_LEVEL_HIGH;
    TUYA_GPIO_LEVEL_E b_level = TUYA_GPIO_LEVEL_HIGH;

    while (1) {
        tal_semaphore_wait(s_enc_sem_hdl, SEM_WAIT_FOREVER);

        tkl_gpio_read(KB_ENC_A_PIN, &a_level);
        tkl_gpio_read(KB_ENC_B_PIN, &b_level);

        if (a_level == TUYA_GPIO_LEVEL_LOW && b_level == TUYA_GPIO_LEVEL_LOW) {
            tal_system_sleep(3);
            tkl_gpio_read(KB_ENC_A_PIN, &a_level);
            tkl_gpio_read(KB_ENC_B_PIN, &b_level);

            if (a_level == TUYA_GPIO_LEVEL_LOW && b_level == TUYA_GPIO_LEVEL_LOW) {
                tal_mutex_lock(s_enc_mutex_hdl);
                s_encoder_angle += 1;
                tal_mutex_unlock(s_enc_mutex_hdl);
            }
        } else if (a_level == TUYA_GPIO_LEVEL_LOW && b_level == TUYA_GPIO_LEVEL_HIGH) {
            tal_system_sleep(3);
            tkl_gpio_read(KB_ENC_A_PIN, &a_level);
            tkl_gpio_read(KB_ENC_B_PIN, &b_level);

            if (a_level == TUYA_GPIO_LEVEL_LOW && b_level == TUYA_GPIO_LEVEL_HIGH) {
                tal_mutex_lock(s_enc_mutex_hdl);
                s_encoder_angle -= 1;
                tal_mutex_unlock(s_enc_mutex_hdl);
            }
        }

        cnt = 0;
        while (1) {
            tkl_gpio_read(KB_ENC_A_PIN, &a_level);
            tkl_gpio_read(KB_ENC_B_PIN, &b_level);

            if (a_level == TUYA_GPIO_LEVEL_HIGH && b_level == TUYA_GPIO_LEVEL_HIGH) {
                break;
            }

            tal_system_sleep(10);
            cnt++;
            if (cnt > 100) {
                PR_ERR("encoder wait timeout");
                break;
            }
        }

        if (THREAD_STATE_STOP == tal_thread_get_state(s_enc_thrd_hdl)) {
            break;
        }
    }

    s_enc_thrd_hdl = NULL;
}

int32_t kb_encoder_get_angle(void)
{
    int32_t value;

    tal_mutex_lock(s_enc_mutex_hdl);
    value = s_encoder_angle;
    tal_mutex_unlock(s_enc_mutex_hdl);

    return value;
}

uint8_t kb_encoder_get_pressed(void)
{
    TUYA_GPIO_LEVEL_E read_level = TUYA_GPIO_LEVEL_LOW;

    tkl_gpio_read(KB_ENC_SW_PIN, &read_level);
    if (read_level == TUYA_GPIO_LEVEL_LOW) {
        tal_system_sleep(5);
        tkl_gpio_read(KB_ENC_SW_PIN, &read_level);
        if (read_level == TUYA_GPIO_LEVEL_LOW) {
            return 1;
        }
    }

    return 0;
}

OPERATE_RET kb_encoder_init(void)
{
    OPERATE_RET rt = OPRT_OK;

    TUYA_CALL_ERR_RETURN(tal_semaphore_create_init(&s_enc_sem_hdl, 0, 1));
    TUYA_CALL_ERR_RETURN(tal_mutex_create_init(&s_enc_mutex_hdl));

    THREAD_CFG_T thread_cfg = {
        .thrdname   = "kb_encoder",
        .stackDepth = 2048,
        .priority   = THREAD_PRIO_2,
    };

    if (NULL == s_enc_thrd_hdl) {
        TUYA_CALL_ERR_RETURN(
            tal_thread_create_and_start(&s_enc_thrd_hdl, NULL, NULL, __encoder_wait_task, NULL, &thread_cfg));
    }

    /* A/B: external 10k pull-up + RC filter on board -> floating input
     * (T5 tkl_gpio only supports PULLUP/PULLDOWN/FLOATING) */
    TUYA_GPIO_BASE_CFG_T ab_pin_cfg = {
        .mode   = TUYA_GPIO_FLOATING,
        .direct = TUYA_GPIO_INPUT,
    };
    TUYA_GPIO_BASE_CFG_T sw_pin_cfg = {
        .mode   = TUYA_GPIO_PULLUP,
        .direct = TUYA_GPIO_INPUT,
    };

    TUYA_CALL_ERR_LOG(tkl_gpio_init(KB_ENC_A_PIN, &ab_pin_cfg));
    TUYA_CALL_ERR_LOG(tkl_gpio_init(KB_ENC_B_PIN, &ab_pin_cfg));
    TUYA_CALL_ERR_LOG(tkl_gpio_init(KB_ENC_SW_PIN, &sw_pin_cfg));

    TUYA_GPIO_IRQ_T irq_cfg = {
        .cb   = __encoder_gpio_irq_cb,
        .arg  = NULL,
        .mode = TUYA_GPIO_IRQ_FALL,
    };
    TUYA_CALL_ERR_LOG(tkl_gpio_irq_init(KB_ENC_A_PIN, &irq_cfg));
    TUYA_CALL_ERR_LOG(tkl_gpio_irq_enable(KB_ENC_A_PIN));

    return rt;
}
