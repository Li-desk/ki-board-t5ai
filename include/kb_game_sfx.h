/**
 * @file kb_game_sfx.h
 * @brief Embedded MP3 sound effects for the LED tile-matching game.
 */
#ifndef __KB_GAME_SFX_H__
#define __KB_GAME_SFX_H__

#include <stdint.h>

extern const uint8_t sfx_laser[1080];   /* fire a bullet */
extern const uint8_t sfx_xiaochu[1512];   /* same-colour clear */
extern const uint8_t sfx_cuowuwengweng[6048];   /* wrong colour / miss */
extern const uint8_t sfx_readygo[6156];   /* game start */
extern const uint8_t sfx_kaishi[13500];   /* victory */
extern const uint8_t sfx_jingbao[6804];   /* 9-combo laser alarm */
extern const uint8_t sfx_bibibi[5616];   /* 3-combo +1 life */
extern const uint8_t sfx_dududu[6048];   /* level up */
extern const uint8_t sfx_cuowu[1296];   /* game over */

#endif /* __KB_GAME_SFX_H__ */
