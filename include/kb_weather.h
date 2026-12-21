/**
 * @file kb_weather.h
 * @brief Weather via the Tuya cloud weather service (thing.weather.get,
 *        ATOP). No AI conversation, no TTS: the device identity is resolved
 *        to a location by the Tuya cloud, so no GPS / IP lookup is needed.
 *
 * kb_weather_refresh() fetches current conditions, today's high/low, AQI
 * and city via tuya_weather_* APIs on the work queue, caches them in
 * KB_WEATHER_T for the home page greeting card / weather page.
 */
#ifndef __KB_WEATHER_H__
#define __KB_WEATHER_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Tuya cloud exposes 1..7 forecast days; 5 rows fit the scrollable weather
 * page nicely without pulling in more parsing code than we need. */
#define KB_WX_FORECAST_DAYS 5

typedef struct {
    char  location[32];   /* "余杭区" / "" if the cloud did not report it */
    char  condition[16];  /* "晴" / "多云" / "雨" ... (active language) */
    int   wx_code;        /* raw Tuya weather code, for locale retranslation */
    int   temp;           /* current temperature, 0 if unknown */
    int   high;           /* today's high, 0 if unknown */
    int   low;            /* today's low, 0 if unknown */
    int   aqi;            /* AQI, -1 if unknown */
    char  quality[16];    /* "优" / "良" / "轻度污染" ... */
    char  updated[16];    /* "16:58" local fetch time */
    int   humi;           /* current relative humidity, % */
    int   uvi;            /* current UV index */
    BOOL_T valid;         /* at least condition + temp were fetched */

    /* multi-day forecast (index 0 = today) */
    char  fc_cond[KB_WX_FORECAST_DAYS][16];  /* short weather name (active language) */
    int   fc_code[KB_WX_FORECAST_DAYS];      /* raw codes, for locale retranslation */
    int   fc_high[KB_WX_FORECAST_DAYS];
    int   fc_low[KB_WX_FORECAST_DAYS];
    int   fc_humi[KB_WX_FORECAST_DAYS];      /* humidity / rain chance hint */
    BOOL_T fc_valid;
} KB_WEATHER_T;

/** Fetch from the Tuya cloud weather service on the system work queue.
 *  Called automatically on MQTT connect; also when the Weather tile opens. */
void kb_weather_refresh(void);

/** Alias used on MQTT connect (same as kb_weather_refresh). */
void kb_weather_on_mqtt_connected(void);

/** Latest cached weather (valid==FALSE before the first successful fetch). */
const KB_WEATHER_T *kb_weather_get(void);

/** Rebuild the cached condition / quality / forecast strings in the given
 *  language from the stored raw weather codes. Call on a language switch:
 *  the cloud strings are cached once, so they would otherwise stay Chinese. */
void kb_weather_refresh_locale(BOOL_T english);

#ifdef __cplusplus
}
#endif

#endif /* __KB_WEATHER_H__ */
