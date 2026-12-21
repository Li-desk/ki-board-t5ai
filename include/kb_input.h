/**
 * @file kb_input.h
 * @brief Ki-board key/encoder input and gesture -> action mapping.
 */
#ifndef __KB_INPUT_H__
#define __KB_INPUT_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register K1..K6 + encoder buttons, init the rotary encoder driver and
 *        start the encoder poll task.
 */
OPERATE_RET kb_input_init(void);

#ifdef __cplusplus
}
#endif

#endif /* __KB_INPUT_H__ */
