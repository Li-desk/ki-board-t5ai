/**
 * @file kb_leds.h
 * @brief Ki-board 7x WS2812 key LEDs.
 */
#ifndef __KB_LEDS_H__
#define __KB_LEDS_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KB_LEDS_GAME_NUM   7    /* LED1..LED6 = K1..K6, LED7 = encoder ring */

typedef enum {
    KB_LED_MODE_OFF = 0,     /* all dark */
    KB_LED_MODE_NETCFG,      /* provisioning: yellow fast blink */
    KB_LED_MODE_LISTEN,      /* push-to-talk active: K5 slot blue, breathing */
    KB_LED_MODE_SPEAK,       /* AI speaking: green breathing */
    KB_LED_MODE_THINK,       /* AI thinking: cyan slow blink */
    KB_LED_MODE_GAME,        /* game-driven frame, see kb_leds_game_paint() */
} KB_LED_MODE_E;

/**
 * @brief Register ws2812 driver (SPI1) and start the effect engine.
 */
OPERATE_RET kb_leds_init(void);

/**
 * @brief Switch the LED effect mode.
 */
OPERATE_RET kb_leds_set_mode(KB_LED_MODE_E mode);

/**
 * @brief Paint one game frame onto the 7 key LEDs and the external strip.
 *
 * @param rgb        KB_LEDS_GAME_NUM entries of {R,G,B} for the on-board LEDs.
 *                   NULL leaves game mode and hands the chain back to the AI
 *                   indication (the strip is cleared).
 * @param strip      KB_STRIP_NUM entries of {R,G,B} for the daisy-chained
 *                   external strip, in chain order (index 0 = first strip LED).
 *                   NULL or strip_num == 0 leaves the strip dark.
 * @param strip_num  number of valid entries in @p strip.
 *
 * The caller owns the colour decision; the driver only rescales to the LED
 * current budget. Paint from the game tick so the physical chain mirrors what
 * is on screen.
 */
OPERATE_RET kb_leds_game_paint(const uint8_t (*rgb)[3],
                               const uint8_t (*strip)[3], uint16_t strip_num);

#ifdef __cplusplus
}
#endif

#endif /* __KB_LEDS_H__ */
