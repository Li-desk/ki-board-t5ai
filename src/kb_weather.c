/**
 * @file kb_weather.c
 * @brief Weather via the Tuya cloud weather service (thing.weather.get / ATOP).
 *
 * No AI conversation and no TTS. The Tuya cloud resolves the device's
 * location from its identity (devid/seckey), so the device needs neither GPS
 * nor an IP-geolocation API. All tuya_weather_* calls block on ATOP, so they
 * run on the system work queue; the cached KB_WEATHER_T is consumed by the
 * home page (status strip, greeting card, weather page).
 *
 * A user who actually ASKs about weather still goes through the AI skill;
 * kb_weather_parse_reply() keeps that path and lets the answer be spoken.
 */
#include "tal_api.h"
#include "tuya_weather.h"

#include "kb_weather.h"
#include "kb_home.h"

#include <string.h>

/* SDK locale helper (same one kb_home / guided_wechat use). */
extern bool ai_ui_locale_is_english(void);

/* The ATOP endpoint is not ready immediately after MQTT_CONNECTED. Retry a
 * few times so weather appears automatically without tapping the tile. */
#define KB_WX_RETRY_MS   5000
#define KB_WX_RETRY_MAX  4

static KB_WEATHER_T   sg_wx         = {0};   /* cached for the home page */
static BOOL_T         sg_fetching   = FALSE;
static int            sg_retries    = 0;
static TIMER_ID       sg_retry_tmr  = NULL;

void kb_weather_refresh(void);   /* used by the retry timer below */

/** Tuya weather code -> short Chinese / English name (subset, most common).
 *  English names are kept to <=6 characters: the 20px font renders ~10px per
 *  glyph, and the forecast condition column is only 72px wide. */
static const char *__wx_name(int code, BOOL_T en)
{
    switch (code) {
    case TW_WEATHER_SUNNY:            case TW_WEATHER_CLEAR:
        return en ? "Sunny" : "晴";
    case TW_WEATHER_MOSTLY_CLEAR:     case TW_WEATHER_PARTLY_CLOUDY:
        return en ? "Cloudy" : "多云";
    case TW_WEATHER_OVERCAST:         case TW_WEATHER_CLOUDY:
        return en ? "Cloudy" : "阴";
    case TW_WEATHER_FOG:              case TW_WEATHER_FREEZING_FOG:
        return en ? "Fog" : "雾";
    case TW_WEATHER_HAZE:             case TW_WEATHER_DUST:
        return en ? "Haze" : "霾";
    case TW_WEATHER_LIGHT_SHOWER:     case TW_WEATHER_SHOWER:
    case TW_WEATHER_HEAVY_SHOWER:     case TW_WEATHER_ISOLATED_SHOWER:
    case TW_WEATHER_THUNDERSHOWER:    case TW_WEATHER_RAIN:
    case TW_WEATHER_LIGHT_RAIN:       case TW_WEATHER_MODERATE_RAIN:
    case TW_WEATHER_HEAVY_RAIN:       case TW_WEATHER_DOWNPOUR:
        return en ? "Rain" : "雨";
    case TW_WEATHER_THUNDERSTORM:     case TW_WEATHER_THUNDER_AND_LIGHTNING:
    case TW_WEATHER_THUNDERSHOWER_AND_HAIL:
        return en ? "Storm" : "雷阵雨";
    case TW_WEATHER_LIGHT_SNOW:       case TW_WEATHER_SNOW:
    case TW_WEATHER_HEAVY_SNOW:       case TW_WEATHER_SNOW_SHOWER:
    case TW_WEATHER_LIGHT_TO_MODERATE_SNOW:
        return en ? "Snow" : "雪";
    default:
        return en ? "Cloudy" : "多云";
    }
}

/** Map AQI to a quality label in the active language (same bands as the
 *  reference app). The cloud also returns a Chinese rank string, but that
 *  cannot be re-translated, so we always derive the label from the number. */
static const char *__aqi_rank(int aqi, BOOL_T en)
{
    if (aqi < 0)    return "";
    if (aqi <= 50)  return en ? "Good"        : "优";
    if (aqi <= 100) return en ? "Moderate"    : "良";
    if (aqi <= 150) return en ? "Unhealthy"   : "轻度污染";
    if (aqi <= 200) return en ? "Very Unhealthy" : "中度污染";
    if (aqi <= 300) return en ? "Hazardous"   : "重度污染";
    return en ? "Severe" : "严重污染";
}

static void __stamp(KB_WEATHER_T *w)
{
    POSIX_TM_S tm;
    if (OPRT_OK == tal_time_get_local_time_custom(0, &tm) && tm.tm_year >= 120) {
        snprintf(w->updated, sizeof(w->updated), "%02d:%02d",
                 tm.tm_hour, tm.tm_min);
    }
}

/** Fetch from Tuya cloud on the work queue; never blocks LVGL / MQTT. */
static void __wx_fetch_cb(void *arg)
{
    (void)arg;
    WEATHER_CURRENT_CONDITIONS_T cur;
    WEATHER_CURRENT_AQI_T aqi;
    int high = 0, low = 0;
    char province[24] = {0}, city[24] = {0}, area[24] = {0};
    /* Tuya's forecast API writes up to 7 entries even when asked for fewer */
    int fc_code[7] = {0}, fc_humi[7] = {0}, fc_uvi[7] = {0};
    int fc_high[7] = {0}, fc_low[7] = {0};
    KB_WEATHER_T w = {0};

    sg_fetching = FALSE;
    memset(&cur, 0, sizeof(cur));
    memset(&aqi, 0, sizeof(aqi));
    w.aqi = -1;

    if (OPRT_OK == tuya_weather_get_current_conditions(&cur)) {
        w.temp    = cur.temp;
        w.humi    = cur.humi;
        w.uvi     = cur.uvi;
        w.wx_code = cur.weather;
        snprintf(w.condition, sizeof(w.condition), "%s",
                 __wx_name(cur.weather, ai_ui_locale_is_english()));
    }
    if (OPRT_OK == tuya_weather_get_today_high_low_temp(&high, &low)) {
        w.high = high;
        w.low  = low;
    }
    if (OPRT_OK == tuya_weather_get_current_aqi_cn(&aqi)) {
        w.aqi = aqi.aqi;
        /* Always derive from the number so a language switch can retranslate;
         * the cloud's rank string is Chinese-only. */
        snprintf(w.quality, sizeof(w.quality), "%s",
                 __aqi_rank(aqi.aqi, ai_ui_locale_is_english()));
    }
    if (OPRT_OK == tuya_weather_get_city(province, sizeof(province),
                                         city, sizeof(city), area, sizeof(area))) {
        /* most specific first, like the reference app */
        const char *place = area[0] ? area : (city[0] ? city : province);
        snprintf(w.location, sizeof(w.location), "%s", place);
    }

    /* 5-day forecast: weather code / humidity / UV + high-low temperatures.
     * These ATOP calls are only reached after a successful current fetch,
     * so a cold cloud does not add needless traffic. */
    BOOL_T have_code = FALSE;
    if (OPRT_OK == tuya_weather_get_forecast_conditions_cn(
                       KB_WX_FORECAST_DAYS, fc_code, fc_humi, fc_uvi)) {
        have_code = TRUE;
    } else {
        WEATHER_FORECAST_CONDITIONS_T fc = {0};
        if (OPRT_OK == tuya_weather_get_forecast_conditions(
                           KB_WX_FORECAST_DAYS, &fc)) {
            have_code = TRUE;
            for (int i = 0; i < 7; i++) {
                fc_code[i] = fc.weather_v[i];
                fc_humi[i] = fc.humi_v[i];
                fc_uvi[i]  = fc.uvi_v[i];
            }
        }
    }
    if (OPRT_OK != tuya_weather_get_forecast_high_low_temp(
                       KB_WX_FORECAST_DAYS, fc_high, fc_low)) {
        /* fall back to today's values for the first row */
        fc_high[0] = w.high;
        fc_low[0]  = w.low;
    }
    if (have_code || fc_high[0] || fc_low[0]) {
        for (int i = 0; i < KB_WX_FORECAST_DAYS; i++) {
            int code = fc_code[i];
            if (0 == code) {
                code = (i == 0) ? cur.weather : fc_code[i - 1];
            }
            if (0 == fc_high[i] && 0 == fc_low[i] && i > 0) {
                fc_high[i] = fc_high[i - 1];
                fc_low[i]  = fc_low[i - 1];
            }
            w.fc_high[i] = (i == 0 && 0 == fc_high[i]) ? w.high : fc_high[i];
            w.fc_low[i]  = (i == 0 && 0 == fc_low[i])  ? w.low  : fc_low[i];
            w.fc_humi[i] = fc_humi[i];
            w.fc_code[i] = code;
            snprintf(w.fc_cond[i], sizeof(w.fc_cond[i]), "%s",
                     __wx_name(code, ai_ui_locale_is_english()));
        }
        w.fc_valid = TRUE;
    }

    __stamp(&w);
    w.valid = (w.temp != 0 && w.condition[0] != '\0') ? TRUE : FALSE;
    if (w.valid) {
        sg_wx = w;
        sg_retries = 0;
        PR_DEBUG("kb_weather(cloud): %s %s %d° %d°/%d° AQI%d fc=%d",
                 w.location, w.condition, w.temp, w.high, w.low, w.aqi,
                 w.fc_valid);
    } else {
        PR_WARN("kb_weather: Tuya cloud weather unavailable (retry %d/%d)",
                sg_retries, KB_WX_RETRY_MAX);
        if (sg_retries < KB_WX_RETRY_MAX && sg_retry_tmr != NULL) {
            sg_retries++;
            tal_sw_timer_start(sg_retry_tmr, KB_WX_RETRY_MS, TAL_TIMER_ONCE);
        }
    }
    kb_home_weather_updated();
}

static void __wx_retry_cb(TIMER_ID timer_id, void *arg)
{
    (void)timer_id;
    (void)arg;
    kb_weather_refresh();
}

void kb_weather_refresh(void)
{
    if (sg_fetching) {
        return;
    }
    if (sg_retry_tmr == NULL &&
        OPRT_OK != tal_sw_timer_create(__wx_retry_cb, NULL, &sg_retry_tmr)) {
        sg_retry_tmr = NULL;
    }
    sg_fetching = TRUE;
    OPERATE_RET rt = tal_workq_schedule(WORKQ_SYSTEM, __wx_fetch_cb, NULL);
    if (OPRT_OK != rt) {
        sg_fetching = FALSE;
        PR_WARN("kb_weather: workq schedule failed %d", rt);
    }
}

void kb_weather_on_mqtt_connected(void)
{
    kb_weather_refresh();
}

const KB_WEATHER_T *kb_weather_get(void)
{
    return &sg_wx;
}

void kb_weather_refresh_locale(BOOL_T english)
{
    if (!sg_wx.valid) {
        return;
    }
    if (sg_wx.wx_code) {
        snprintf(sg_wx.condition, sizeof(sg_wx.condition), "%s",
                 __wx_name(sg_wx.wx_code, english));
    }
    if (sg_wx.aqi >= 0) {
        snprintf(sg_wx.quality, sizeof(sg_wx.quality), "%s",
                 __aqi_rank(sg_wx.aqi, english));
    }
    for (int i = 0; i < KB_WX_FORECAST_DAYS; i++) {
        if (sg_wx.fc_code[i]) {
            snprintf(sg_wx.fc_cond[i], sizeof(sg_wx.fc_cond[i]), "%s",
                     __wx_name(sg_wx.fc_code[i], english));
        }
    }
    kb_home_weather_updated();
}
