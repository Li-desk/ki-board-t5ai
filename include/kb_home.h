/**
 * @file kb_home.h
 * @brief Ki-board home page: choose Chat / Games, switch UI language.
 *
 * The home page is an LVGL top-layer overlay shown at boot. While visible
 * it owns the encoder and K1..K6 input; hiding it reveals the SDK chat
 * screen (or the game console overlay).
 */
#ifndef __KB_HOME_H__
#define __KB_HOME_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the overlay and load the saved language. Call after kb_ui_init(). */
void kb_home_init(void);

/** Show the home page on top of every other UI layer. */
void kb_home_show(void);

/** Hide the home page (chat / games become visible). */
void kb_home_hide(void);

/** TRUE while the home page owns input. */
BOOL_T kb_home_is_visible(void);

/** Encoder rotation: move the highlighted item. */
void kb_home_encoder_rotate(int steps);

/** Key press (0..5 = K1..K6): K2/K5 move, K1/confirm, K6 back. */
void kb_home_key(int key_idx);

/** Re-render all texts after the language changes. */
void kb_home_refresh_locale(void);

/** Fresh weather data arrived: refresh the greeting card / weather page. */
void kb_home_weather_updated(void);

/** Battery level / charging state changed: refresh the status-bar battery
 *  glyph immediately. Safe to call from any thread (takes the display lock)
 *  and a no-op while the home page is not built yet. */
void kb_home_battery_updated(void);

#ifdef __cplusplus
}
#endif

#endif /* __KB_HOME_H__ */
