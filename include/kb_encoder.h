/**
 * @file kb_encoder.h
 * @brief EC11 rotary encoder driver for Ki-board (A/B interrupts + SW poll).
 */
#ifndef __KB_ENCODER_H__
#define __KB_ENCODER_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

int32_t kb_encoder_get_angle(void);
uint8_t kb_encoder_get_pressed(void);
OPERATE_RET kb_encoder_init(void);

#ifdef __cplusplus
}
#endif

#endif /* __KB_ENCODER_H__ */
