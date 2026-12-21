/**
 * @file kb_ai.h
 * @brief AI chat (ASR / LLM / TTS via Tuya AI cloud) glue for Ki-board.
 */
#ifndef __KB_AI_H__
#define __KB_AI_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize AI chat with HOLD (push-to-talk) as default mode.
 */
OPERATE_RET kb_ai_init(void);

/**
 * @brief Set speaker volume (0-100), also updates the UI.
 */
OPERATE_RET kb_ai_set_volume(int volume);

/**
 * @brief Get current volume (0-100).
 */
int kb_ai_get_volume(void);

/**
 * @brief Toggle mute (volume 0 <-> previous volume).
 */
OPERATE_RET kb_ai_toggle_mute(void);

#ifdef __cplusplus
}
#endif

#endif /* __KB_AI_H__ */
