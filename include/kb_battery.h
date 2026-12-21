/**
 * @file kb_battery.h
 * @brief Real Li-ion battery monitor (P28 ADC divider + P38 charger detect).
 */
#ifndef __KB_BATTERY_H__
#define __KB_BATTERY_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Init ADC/GPIO and start the periodic battery sampler. */
void kb_battery_init(void);

/** @return last measured charge percentage 0..100 */
uint8_t kb_battery_get_percent(void);

/** @return TRUE while the charger is plugged in */
BOOL_T kb_battery_is_charging(void);

#ifdef __cplusplus
}
#endif

#endif /* __KB_BATTERY_H__ */
