/**
 * @file kb_games.h
 * @brief Ki-board mini game console (LVGL top-layer UI on top of the AI chat
 *        screen; the chat screen itself is never modified).
 */
#ifndef __KB_GAMES_H__
#define __KB_GAMES_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Whether the game console UI is currently active (menu or in-game).
 * @return TRUE when active
 */
BOOL_T kb_games_active(void);

/** Open the game menu directly (used by the home page's Games entry). */
void kb_games_open_menu(void);

/** Re-render menu/game titles after a runtime language change. */
void kb_games_refresh_locale(void);

/**
 * @brief Encoder pressed: menu -> start selected game; in-game -> back to menu.
 *        (Games are entered from the home page; chat never opens them directly.)
 */
void kb_games_encoder_press(void);

/**
 * @brief Encoder rotated by steps detents (+ clockwise / - counter-clockwise).
 *        Menu: move selection; Snake: turn; Breakout: move paddle.
 * @param steps signed detent count
 */
void kb_games_encoder_rotate(int steps);

/**
 * @brief Route a key press (key_idx 0..5 = K1..K6) to the game UI.
 *        Only meaningful on PRESS_DOWN.
 *        Menu: K2/K5 select, K1 start, K6 return to home page.
 *        In-game: K3 = pause/resume, K6 = back to menu (while paused);
 *        K2/K5/K4/K6 = directions, K1 = action (varies per game).
 *        Exit in-game = encoder press -> menu -> K6 -> home page.
 * @param key_idx pressed key index
 * @return TRUE if the key was consumed by the game UI
 */
BOOL_T kb_games_key(int key_idx);

/**
 * @brief Update a key's live hold state (long-press auto-repeat).
 *        Call on PRESS_DOWN (held=TRUE) and PRESS_UP (held=FALSE).
 * @param key_idx key index 0..5 = K1..K6
 * @param held TRUE while the key is physically held down
 */
void kb_games_key_hold(int key_idx, BOOL_T held);

#ifdef __cplusplus
}
#endif

#endif /* __KB_GAMES_H__ */
