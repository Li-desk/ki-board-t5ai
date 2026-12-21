/**
 * @file kb_home.c
 * @brief Ki-board home page — WeChat-style "Discover" screen.
 *
 * Layout follows the supplied reference screenshot: blue status bar with
 * clock + signal/WiFi/battery glyphs, a greeting card with the AI avatar and
 * today's greeting, a 2x3 grid of large icon tiles, and a bottom hint strip
 * with a green robot bubble. All actions reuse the physical K1..K6 keys and
 * the rotary encoder; nothing new is required on the hardware.
 *
 * Language comes from ai_ui_locale_*(), the SAME KV preference the AI chat
 * UI uses, so switching to English updates home / games / chat together.
 */
#include "tal_api.h"

#include "lv_vendor.h"
#include "lvgl.h"
#include "ai_ui_icon_font.h"
#include "font_awesome_symbols.h"

#include "kb_home.h"
#include "kb_games.h"
#include "kb_battery.h"
#include "kb_ai.h"
#include "kb_weather.h"
#include "kb_ui.h"
#include "kb_leds.h"
#include "cJSON.h"
#include "tuya_iot.h"
#include "matop_service.h"

/* Real build / device information for the About page. The generated config
 * header is under .build/include, which is already on the include path. */
#if __has_include("tuya_kconfig.h")
#include "tuya_kconfig.h"
#endif
#if __has_include("tuya_config.h")
#include "tuya_config.h"
#endif
#ifndef TUYA_OPENSDK_UUID
#define TUYA_OPENSDK_UUID "uuid--"
#endif

/* Flash usage row: linker-script symbols delimit the built image in the XIP
 * flash region, so the used size always matches THIS build (no stale
 * hard-coded number). FLASH LENGTH in bk7258_ap_out.ld is
 * (0x3b8000/34*32) = 0x380000 = 3584 KB, the same total tos.py reports. */
#ifndef KB_ABOUT_FLASH_TOTAL_KB
#define KB_ABOUT_FLASH_TOTAL_KB 3584
#endif
extern const char _stext[];      /* ld: start of .text in FLASH */
extern const char s_rom_end[];   /* ld: LOADADDR(.data) + SIZEOF(.data) */

#define KB_ABOUT_ROWS 6
#define KB_ABOUT_ROW_UPGRADE 1
#define KB_ABOUT_ROW_FLASH   2
#define KB_ABOUT_ROW_RESET   5

/* About-page row keys, kept at file scope so a runtime language switch can
 * retext the static key labels (the values are rebuilt by __update_about_page). */
static const char *s_about_zh[KB_ABOUT_ROWS] = {
    "固件版本", "系统升级", "Flash", "ID", "UUID", "重置设备"
};
static const char *s_about_en[KB_ABOUT_ROWS] = {
    "Firmware", "Upgrade", "Flash", "ID", "UUID", "Reset"
};

/* get_gw_dev_id() lives in tuyaopen-core/agent-core/port; already linked */
extern const char *get_gw_dev_id(void);

/* SDK-internal declarations (mirrors kb_battery.c / guided_wechat). */
extern bool ai_ui_locale_is_english(void);
extern void ai_ui_locale_set_english(bool english);
extern const char *ai_ui_locale_tr(const char *zh, const char *en);
extern void ai_ui_locale_load(void);
extern void ai_chat_ui_refresh_locale(void);
extern void ai_ui_wechat_chat_refresh_locale(void);

LV_IMG_DECLARE(icon_ai_icon);     /* the little yellow duck used in chat */
LV_IMG_DECLARE(icon_weather_app);

typedef enum {
    HOME_PAGE_MAIN = 0,
    HOME_PAGE_LANG,
    HOME_PAGE_VOL,
    HOME_PAGE_WEATHER,
    HOME_PAGE_ABOUT,
} HOME_PAGE_E;

enum {
    HOME_ITEM_CHAT = 0,
    HOME_ITEM_GAMES,
    HOME_ITEM_WEATHER,
    HOME_ITEM_LANG,
    HOME_ITEM_VOLUME,
    HOME_ITEM_SETTINGS,
    HOME_ITEM_MAX,
};

typedef struct {
    lv_obj_t *root;
    lv_obj_t *time_label;
    lv_obj_t *date_label;     /* centre of the status strip, fills the gap */
    lv_obj_t *bat_shell;      /* battery outline, chat-page style */
    lv_obj_t *bat_fill;       /* level bar inside the shell */
    lv_obj_t *bat_bolt;       /* yellow Z-shaped lightning while charging */
    lv_obj_t *wifi_label;     /* WiFi glyph: hidden until the cloud is connected */
    lv_obj_t *greet_card;     /* whole greeting card, hidden on sub-pages */
    lv_obj_t *greet_label;
    lv_obj_t *greet_sub;
    lv_timer_t *tmr;
    lv_obj_t *tiles[HOME_ITEM_MAX];
    lv_obj_t *tile_labels[HOME_ITEM_MAX];
    lv_obj_t *tile_icons[HOME_ITEM_MAX];
    lv_obj_t *vol_bar, *vol_fill, *vol_text;  /* volume sub-page, visible feedback */
    /* weather detail page: wx_box is the fixed viewport, wx_scroll holds
     * all cards and is moved by hand (K2/K5 or encoder) so scrolling never
     * depends on LVGL's scroll-extent calculation. */
    lv_obj_t *wx_box, *wx_scroll;
    int16_t   wx_scroll_y;
    lv_obj_t *wx_title, *wx_location, *wx_temp, *wx_range, *wx_condition;
    lv_obj_t *wx_aqi_text, *wx_aqi_desc, *wx_aqi_bar, *wx_aqi_dot;
    lv_obj_t *wx_stat_text;
    lv_obj_t *wx_cond_title, *wx_fc_title;  /* static card titles, retexted on locale change */
    lv_obj_t *fc_day[KB_WX_FORECAST_DAYS];
    lv_obj_t *fc_cond[KB_WX_FORECAST_DAYS];
    lv_obj_t *fc_humi[KB_WX_FORECAST_DAYS];
    lv_obj_t *fc_low[KB_WX_FORECAST_DAYS];
    lv_obj_t *fc_high[KB_WX_FORECAST_DAYS];
    lv_obj_t *fc_bar[KB_WX_FORECAST_DAYS];
    lv_obj_t *about_box;
    lv_obj_t *about_title;
    lv_obj_t *about_row[KB_ABOUT_ROWS];
    lv_obj_t *about_key[KB_ABOUT_ROWS];
    lv_obj_t *about_val[KB_ABOUT_ROWS];
    int about_sel;              /* highlighted row on the About page */
    BOOL_T about_reset_armed;  /* first K1 on 重置 only arms the reset */
    BOOL_T upgrade_busy;       /* cloud upgrade check in flight */
    int  upgrade_wait;         /* seconds until the check times out */
    lv_obj_t *hint;
    lv_obj_t *hint_bar;        /* bottom key-hints strip, shown on home only */
    HOME_PAGE_E page;
    int sel;
    BOOL_T visible;
} KB_HOME_T;

static KB_HOME_T sg_home = {0};

#define T(zh, en) ai_ui_locale_tr((zh), (en))

static const char *__greet(void)
{
    POSIX_TM_S tm;
    if (OPRT_OK != tal_time_get_local_time_custom(0, &tm) || tm.tm_year < 120) {
        return T("你好呀~", "Hello there~");
    }
    if (tm.tm_hour < 6)  return T("夜深了~", "Still up~");
    if (tm.tm_hour < 11) return T("早上好呀~", "Good morning~");
    if (tm.tm_hour < 14) return T("中午好呀~", "Good afternoon~");
    if (tm.tm_hour < 18) return T("下午好呀~", "Good afternoon~");
    return T("晚上好呀~", "Good evening~");
}

static const char *__tile_name(int i)
{
    switch (i) {
    case HOME_ITEM_CHAT:     return T("AI 聊天", "AI Chat");
    case HOME_ITEM_GAMES:    return T("小游戏", "Games");
    case HOME_ITEM_WEATHER:  return T("天气", "Weather");
    case HOME_ITEM_LANG:     return T("语言", "Language");
    case HOME_ITEM_VOLUME:   return T("音量", "Volume");
    default:                 return T("系统信息", "System Info");
    }
}

/* Symbol for each tile: FontAwesome uses the icon font; PNG icons use lv_img. */
static const char *__tile_symbol(int i)
{
    switch (i) {
    case HOME_ITEM_CHAT:    return FONT_AWESOME_COMMENT;
    case HOME_ITEM_GAMES:   return FONT_AWESOME_PLAY;       /* play triangle */
    case HOME_ITEM_LANG:    return FONT_AWESOME_GLOBE;
    case HOME_ITEM_VOLUME:  return FONT_AWESOME_VOLUME_HIGH;
    case HOME_ITEM_SETTINGS:return FONT_AWESOME_GEAR;
    default:                return NULL;                    /* PNG icons */
    }
}

static void __tile_set_icon(int i)
{
    if (!sg_home.tile_icons[i]) {
        return;
    }
    lv_obj_clean(sg_home.tile_icons[i]);
    if (HOME_ITEM_WEATHER == i) {
        lv_obj_t *img = lv_img_create(sg_home.tile_icons[i]);
        lv_img_set_src(img, &icon_weather_app);
        lv_img_set_zoom(img, 160);     /* 24px source scaled to ~20px */
        lv_obj_center(img);
    } else if (HOME_ITEM_VOLUME == i) {
        lv_obj_t *lb = lv_label_create(sg_home.tile_icons[i]);
        lv_obj_set_style_text_font(lb, ai_ui_get_icon_font(), 0);
        lv_obj_set_style_text_color(lb, lv_color_hex(0x6B7C8C), 0);
        lv_label_set_text(lb, FONT_AWESOME_VOLUME_HIGH);
        lv_obj_center(lb);
    } else {
        const char *sym = __tile_symbol(i);
        if (sym) {
            lv_obj_t *lb = lv_label_create(sg_home.tile_icons[i]);
            lv_obj_set_style_text_font(lb, ai_ui_get_icon_font(), 0);
            lv_obj_set_style_text_color(lb, lv_color_hex(0x6B7C8C), 0);
            lv_label_set_text(lb, sym);
            lv_obj_center(lb);
        }
    }
}

/** Volume sub-page: a real bar + number so K2/K5 changes are visible. */
static void __update_volume(void)
{
    if (!sg_home.vol_fill || !sg_home.vol_text) {
        return;
    }
    int vol = kb_ai_get_volume();
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    lv_obj_set_width(sg_home.vol_fill, (200 * vol) / 100);
    char buf[16];
    snprintf(buf, sizeof(buf), T("音量 %d", "Volume %d"), vol);
    lv_label_set_text(sg_home.vol_text, buf);
}

#ifndef PROJECT_VERSION
#define PROJECT_VERSION "1.0.0"   /* from tuya_kconfig.h / board config */
#endif

/* Small LVGL helpers for the weather cards (plain rectangles + labels). */
static lv_obj_t *__wx_rect(lv_obj_t *parent, int x, int y, int w, int h,
                           uint32_t color, int radius, uint8_t opa)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, w, h);
    lv_obj_set_pos(r, x, y);
    lv_obj_set_style_bg_color(r, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(r, opa, 0);
    lv_obj_set_style_radius(r, radius, 0);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return r;
}

static lv_obj_t *__wx_card(lv_obj_t *parent, int y, int h,
                           uint32_t color, uint8_t opa)
{
    return __wx_rect(parent, 4, y, 296, h, color, 12, opa);
}

/* Cards live in wx_scroll (height 398px); wx_box is the 210px viewport that
 * clips them. Moving the inner container by hand is deterministic and works
 * even though the cards are absolutely positioned. dy > 0 shows LOWER cards. */
#define KB_WX_VIEW_H     210
#define KB_WX_CONTENT_H  398
static void __wx_scroll_by(int dy)
{
    int y = (int)sg_home.wx_scroll_y - dy;
    int min = KB_WX_VIEW_H - KB_WX_CONTENT_H;   /* -188 */
    if (y < min) y = min;
    if (y > 0)   y = 0;
    sg_home.wx_scroll_y = (int16_t)y;
    lv_obj_set_y(sg_home.wx_scroll, y);
}
static void __wx_scroll_reset(void)
{
    sg_home.wx_scroll_y = 0;
    lv_obj_set_y(sg_home.wx_scroll, 0);
}

static lv_obj_t *__wx_lb(lv_obj_t *parent, const char *txt, int x, int y,
                         uint32_t color, BOOL_T mid)
{
    lv_obj_t *lb = lv_label_create(parent);
    lv_obj_set_style_text_font(lb, ai_ui_get_text_font(), 0);
    lv_obj_set_style_text_color(lb, lv_color_hex(color), 0);
    lv_label_set_text(lb, txt);
    if (mid) {
        lv_obj_align(lb, LV_ALIGN_TOP_MID, 0, y);
    } else {
        lv_obj_set_pos(lb, x, y);
    }
    return lb;
}

/** Short weekday / today label for a forecast row. */
static void __fc_day_label(int i, char *buf, size_t n)
{
    static const char *zh[] = { "日", "一", "二", "三", "四", "五", "六" };
    static const char *enw[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    POSIX_TM_S tm;
    int wday = 0;
    if (OPRT_OK == tal_time_get_local_time_custom(0, &tm) && tm.tm_year >= 120) {
        wday = tm.tm_wday;
    }
    if (ai_ui_locale_is_english()) {
        /* Short 3-letter labels only: the day column is 44px wide and
         * "Today"/"Tomorrow" at 20px got clipped to "Toda"/"Tom". */
        if (0 == i)      snprintf(buf, n, "Now");
        else             snprintf(buf, n, "%s", enw[(wday + i) % 7]);
        return;
    }
    if (0 == i) {
        snprintf(buf, n, T("今天", "Today"));
    } else if (1 == i) {
        snprintf(buf, n, T("明天", "Tomorrow"));
    } else if (ai_ui_locale_is_english()) {
        snprintf(buf, n, "%s", enw[(wday + i) % 7]);
    } else {
        snprintf(buf, n, "周%s", zh[(wday + i) % 7]);
    }
}

/** Weather detail screen, iOS-weather-app style: current conditions card,
 *  AQI card with gradient bar, conditions strip and a 5-day forecast list.
 *  The whole page scrolls with K2/K5 or the rotary encoder. */
static void __update_weather_page(void)
{
    const KB_WEATHER_T *wx = kb_weather_get();
    if (!wx || !sg_home.wx_temp) {
        return;
    }
    char buf[64];

    lv_label_set_text(sg_home.wx_title, T("我的位置", "My Location"));
    /* The Tuya weather API only returns Chinese place names (c.province /
     * c.city / c.area), so in English mode showing the raw name leaves
     * Chinese text on screen. Show a generic label instead. */
    if (ai_ui_locale_is_english()) {
        lv_label_set_text(sg_home.wx_location,
            (wx->valid && wx->location[0]) ? "Current location" : "Locating...");
    } else {
        lv_label_set_text(sg_home.wx_location,
            (wx->valid && wx->location[0]) ? wx->location : "正在获取位置...");
    }
    if (wx->valid) {
        snprintf(buf, sizeof(buf), "%d°", wx->temp);
        lv_label_set_text(sg_home.wx_temp, buf);
        snprintf(buf, sizeof(buf), T("最高 %d° 最低 %d°", "High %d° Low %d°"),
                 wx->high, wx->low);
        lv_label_set_text(sg_home.wx_range, buf);
        lv_label_set_text(sg_home.wx_condition,
            wx->condition[0] ? wx->condition : "--");
    } else {
        lv_label_set_text(sg_home.wx_temp, "--°");
        lv_label_set_text(sg_home.wx_range,
            T("联网后自动获取", "Available when online"));
        lv_label_set_text(sg_home.wx_condition,
            T("等待天气数据...", "Waiting for weather..."));
    }

    /* AQI card: value + rank, gradient bar with a marker, footnote */
    if (wx->aqi >= 0) {
        snprintf(buf, sizeof(buf), "%d - %s", wx->aqi,
            wx->quality[0] ? wx->quality : T("优", "Good"));
        lv_label_set_text(sg_home.wx_aqi_text, buf);
        snprintf(buf, sizeof(buf),
            T("当前 AQI (CN) 为 %d。", "AQI (CN) is %d."), wx->aqi);
        lv_label_set_text(sg_home.wx_aqi_desc, buf);
        int x = wx->aqi * 96 / 300;
        if (x > 94) x = 94;
        if (x < 0)  x = 0;
        lv_obj_clear_flag(sg_home.wx_aqi_dot, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_x(sg_home.wx_aqi_dot, x);
    } else {
        lv_label_set_text(sg_home.wx_aqi_text, T("空气质量 --", "Air quality --"));
        lv_label_set_text(sg_home.wx_aqi_desc,
            T("等待空气质量数据...", "Waiting for AQI..."));
        lv_obj_add_flag(sg_home.wx_aqi_dot, LV_OBJ_FLAG_HIDDEN);
    }

    /* conditions strip (Tuya cloud has daily but no hourly forecast) */
    snprintf(buf, sizeof(buf),
        T("湿度 %d%%   紫外线 %d   %s", "Humidity %d%%  UV %d  %s"),
        wx->humi, wx->uvi, wx->updated[0] ? wx->updated : "--:--");
    lv_label_set_text(sg_home.wx_stat_text, buf);

    /* 5-day rows: day / condition / humidity / low / temp bar / high */
    int gmin = 0, gmax = 0;
    if (wx->fc_valid) {
        gmin = wx->fc_low[0];
        gmax = wx->fc_high[0];
        for (int i = 1; i < KB_WX_FORECAST_DAYS; i++) {
            if (wx->fc_low[i]  < gmin) gmin = wx->fc_low[i];
            if (wx->fc_high[i] > gmax) gmax = wx->fc_high[i];
        }
    }
    if (gmax <= gmin) gmax = gmin + 1;
    for (int i = 0; i < KB_WX_FORECAST_DAYS; i++) {
        __fc_day_label(i, buf, sizeof(buf));
        lv_label_set_text(sg_home.fc_day[i], buf);
        if (!wx->fc_valid) {
            lv_label_set_text(sg_home.fc_cond[i], "--");
            lv_label_set_text(sg_home.fc_low[i],  "--°");
            lv_label_set_text(sg_home.fc_high[i], "--°");
            lv_obj_add_flag(sg_home.fc_bar[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_label_set_text(sg_home.fc_cond[i], wx->fc_cond[i]);
        snprintf(buf, sizeof(buf), "%d°", wx->fc_low[i]);
        lv_label_set_text(sg_home.fc_low[i], buf);
        snprintf(buf, sizeof(buf), "%d°", wx->fc_high[i]);
        lv_label_set_text(sg_home.fc_high[i], buf);
        lv_obj_clear_flag(sg_home.fc_bar[i], LV_OBJ_FLAG_HIDDEN);
        int x0 = (wx->fc_low[i]  - gmin) * 84 / (gmax - gmin);
        int x1 = (wx->fc_high[i] - gmin) * 84 / (gmax - gmin);
        if (x0 < 0)  x0 = 0;
        if (x1 > 84) x1 = 84;
        if (x1 <= x0) x1 = x0 + 6;
        if (x1 > 84) x1 = 84;
        lv_obj_set_x(sg_home.fc_bar[i], 162 + x0);
        lv_obj_set_width(sg_home.fc_bar[i], x1 - x0);
        int mid = (wx->fc_low[i] + wx->fc_high[i]) / 2;
        uint32_t c = mid < 5  ? 0x5DADE2 :
                     mid < 15 ? 0x82E0AA :
                     mid < 25 ? 0xF7DC6F : 0xF5B041;
        lv_obj_set_style_bg_color(sg_home.fc_bar[i], lv_color_hex(c), 0);
    }
}

/* ---- About page: row selection, cloud upgrade check, factory reset ---- */

/** Same light-green selected style as the main 2x3 grid, so the whole UI
 *  keeps one colour language instead of a dark foreign panel. */
static void __about_highlight(void)
{
    for (int i = 0; i < KB_ABOUT_ROWS; i++) {
        if (!sg_home.about_row[i]) {
            continue;
        }
        bool active = (i == sg_home.about_sel);
        lv_obj_set_style_bg_color(sg_home.about_row[i],
            lv_color_hex(active ? 0xB8E6C8 : 0xE8EFF8), 0);
        lv_obj_set_style_border_color(sg_home.about_row[i],
            lv_color_hex(active ? 0x3AA76D : 0xD6E2F0), 0);
    }
}

static void __about_set_upgrade_text(const char *txt)
{
    if (sg_home.about_val[KB_ABOUT_ROW_UPGRADE]) {
        lv_label_set_text(sg_home.about_val[KB_ABOUT_ROW_UPGRADE], txt);
    }
}

/** Real flash footprint of this build, read from the linker-script symbols.
 *  Replaces the SDK-info row: "84%  2996/3584 KB" style. */
static void __about_flash_usage(char *buf, size_t len)
{
    uint32_t used  = (uint32_t)((uintptr_t)s_rom_end - (uintptr_t)_stext);
    uint32_t total = KB_ABOUT_FLASH_TOTAL_KB * 1024UL;
    uint32_t pct   = (uint32_t)((uint64_t)used * 100 / total);
    if (pct > 100) {
        pct = 100;
    }
    snprintf(buf, len, "%u%%  %u/%d KB", (unsigned)pct,
             (unsigned)(used / 1024), KB_ABOUT_FLASH_TOTAL_KB);
}

/** Six key/value rows with real build and device data. */
static void __update_about_page(void)
{
    if (!sg_home.about_val[0]) {
        return;
    }
    char buf[48];
    lv_label_set_text(sg_home.about_val[0], PROJECT_VERSION);
    if (!sg_home.upgrade_busy) {
        __about_set_upgrade_text(T("检查更新 >", "Check update >"));
    }
    __about_flash_usage(buf, sizeof(buf));
    lv_label_set_text(sg_home.about_val[KB_ABOUT_ROW_FLASH], buf);
    const char *devid = get_gw_dev_id();
    lv_label_set_text(sg_home.about_val[3],
                      (devid && devid[0]) ? devid : "--");
    /* Show the UUID actually used for activation: tuya_iot_init() copies
     * the license pointer into client->config.uuid. After a serial `auth`
     * and reboot this is the burned UUID, not the compile-time fallback. */
    tuya_iot_client_t *client = tuya_iot_client_get();
    const char *uuid = client ? client->config.uuid : NULL;
    lv_label_set_text(sg_home.about_val[4],
                      (uuid && uuid[0]) ? uuid : TUYA_OPENSDK_UUID);
    lv_label_set_text(sg_home.about_val[KB_ABOUT_ROW_RESET],
        T("重置设备 >", "Reset >"));
}

/** MATOP callback for tuya.device.upgrade.silent.get. Runs outside the LVGL
 *  thread, so the label update is guarded by the display lock. */
static void __about_upgrade_cb(atop_base_response_t *rsp, void *user_data)
{
    (void)user_data;
    char buf[40];
    const char *txt;

    if (!rsp || !rsp->success) {
        txt = T("检查失败", "Check failed");
    } else {
        cJSON *ver = rsp->result
                   ? cJSON_GetObjectItem(rsp->result, "version") : NULL;
        if (ver && ver->valuestring && ver->valuestring[0] &&
            0 != strcmp(ver->valuestring, PROJECT_VERSION)) {
            snprintf(buf, sizeof(buf), T("新版 %s", "New %s"),
                     ver->valuestring);
            txt = buf;
        } else {
            txt = T("已是最新版本", "Up to date");
        }
    }
    lv_vendor_disp_lock();
    __about_set_upgrade_text(txt);
    sg_home.upgrade_busy = FALSE;
    sg_home.upgrade_wait = 0;
    lv_vendor_disp_unlock();
}

/** Called once a second from the status timer (already holding the lock). */
static void __about_check_timeout(void)
{
    if (!sg_home.upgrade_busy) {
        return;
    }
    if (sg_home.upgrade_wait > 0 && --sg_home.upgrade_wait > 0) {
        return;
    }
    __about_set_upgrade_text(T("检查超时", "Timeout"));
    sg_home.upgrade_busy = FALSE;
    sg_home.upgrade_wait = 0;
}

/** K1 on 系统升级: ask the cloud whether a newer firmware exists. */
static void __about_check_upgrade(void)
{
    if (sg_home.upgrade_busy) {
        return;
    }
    tuya_iot_client_t *client = tuya_iot_client_get();
    lv_vendor_disp_lock();
    if (!client) {
        __about_set_upgrade_text(T("设备离线", "Offline"));
        lv_vendor_disp_unlock();
        return;
    }
    __about_set_upgrade_text(T("检查中...", "Checking..."));
    lv_vendor_disp_unlock();

    sg_home.upgrade_busy = TRUE;
    sg_home.upgrade_wait = 12;
    if (OPRT_OK != matop_service_auto_upgrade_info_get(
                       &client->matop, __about_upgrade_cb, client)) {
        lv_vendor_disp_lock();
        __about_set_upgrade_text(T("检查失败", "Check failed"));
        lv_vendor_disp_unlock();
        sg_home.upgrade_busy = FALSE;
        sg_home.upgrade_wait = 0;
    }
}

/** K1 twice on 重置: drop the binding and re-enter BLE/AP provisioning. */
static void __about_do_reset(void)
{
    PR_NOTICE("About page: reset network config, entering provisioning");
    lv_vendor_disp_lock();
    lv_label_set_text(sg_home.about_val[KB_ABOUT_ROW_RESET],
        T("正在重置...", "Resetting..."));
    lv_vendor_disp_unlock();
    kb_ui_set_state("RESET");
    kb_leds_set_mode(KB_LED_MODE_NETCFG);
    tuya_iot_reset(tuya_iot_client_get());
}

static void __about_move(int delta)
{
    sg_home.about_sel = (sg_home.about_sel + delta + KB_ABOUT_ROWS)
                        % KB_ABOUT_ROWS;
    sg_home.about_reset_armed = FALSE;
    lv_vendor_disp_lock();
    __update_about_page();   /* clear any "press K1 again" confirmation */
    __about_highlight();
    lv_vendor_disp_unlock();
}

static void __about_activate(void)
{
    int row = sg_home.about_sel;
    if (KB_ABOUT_ROW_UPGRADE == row) {
        __about_check_upgrade();
        return;
    }
    if (KB_ABOUT_ROW_RESET == row) {
        if (!sg_home.about_reset_armed) {
            sg_home.about_reset_armed = TRUE;
            lv_vendor_disp_lock();
            lv_label_set_text(sg_home.about_val[row],
                T("再按 K1 确认", "Press K1 again"));
            lv_vendor_disp_unlock();
            return;
        }
        sg_home.about_reset_armed = FALSE;
        __about_do_reset();
        return;
    }
    /* read-only rows: leave the values as they are */
}

/** Paint ONLY the status-bar battery glyph from the live kb_battery state.
 *  Factored out so the battery monitor can push an update the instant the
 *  charger state flips, instead of waiting for the 1s status timer (whose
 *  visible==false gate used to freeze the icon while on a sub-page). */
static void __update_battery_glyph(void)
{
    if (!sg_home.bat_fill) {
        return;
    }
    uint8_t pct = kb_battery_get_percent();
    BOOL_T charging = kb_battery_is_charging();
    /* Round UP (ceil(pct*16/100)): floor() draws 15px at 95%, leaving a gap
     * that reads as "the bar never fills up". */
    int w = (pct * 16 + 99) / 100;
    if (w < 1) w = 1;
    if (w > 16) w = 16;
    lv_obj_set_width(sg_home.bat_fill, w);

    uint32_t c = charging ? 0x2ECC71
               : (pct < 20 ? 0xE74C3C : (pct < 40 ? 0xF39C12 : 0x4CAF50));
    lv_obj_set_style_bg_color(sg_home.bat_fill, lv_color_hex(c), 0);
    if (sg_home.bat_shell) {
        lv_obj_set_style_border_color(sg_home.bat_shell,
            lv_color_hex(charging ? 0x2ECC71 : 0x333333), 0);
    }
    if (sg_home.bat_bolt) {
        if (charging) {
            lv_obj_clear_flag(sg_home.bat_bolt, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(sg_home.bat_bolt, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void kb_home_battery_updated(void)
{
    if (!sg_home.bat_fill) {
        return;               /* home page not built yet: nothing to paint */
    }
    lv_vendor_disp_lock();
    __update_battery_glyph();
    lv_vendor_disp_unlock();
}

static void __update_status(void)
{
    char buf[24];
    POSIX_TM_S now_tm;
    BOOL_T time_ok;

    if (!sg_home.time_label) {
        return;
    }
    time_ok = (OPRT_OK == tal_time_get_local_time_custom(0, &now_tm) &&
               now_tm.tm_year >= 120);
    if (time_ok) {
        snprintf(buf, sizeof(buf), "%02d:%02d", now_tm.tm_hour, now_tm.tm_min);
    } else {
        snprintf(buf, sizeof(buf), "--:--");
    }
    lv_label_set_text(sg_home.time_label, buf);

    /* centre of the status strip: date, in the active language. */
    if (sg_home.date_label) {
        static const char *week_zh[] = { "日", "一", "二", "三", "四", "五", "六" };
        static const char *week_en[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
        static const char *mon_en[]  = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        int wday = time_ok ? now_tm.tm_wday : 0;
        if (wday < 0 || wday > 6) wday = 0;
        if (ai_ui_locale_is_english()) {
            if (time_ok) {
                int mon = now_tm.tm_mon;
                if (mon < 0 || mon > 11) mon = 0;
                snprintf(buf, sizeof(buf), "%s %d  %s",
                         mon_en[mon], now_tm.tm_mday, week_en[wday]);
            } else {
                snprintf(buf, sizeof(buf), "--- --");
            }
        } else {
            if (time_ok) {
                snprintf(buf, sizeof(buf), "%d月%d日 周%s",
                         now_tm.tm_mon + 1, now_tm.tm_mday, week_zh[wday]);
            } else {
                snprintf(buf, sizeof(buf), "--月--日");
            }
        }
        lv_label_set_text(sg_home.date_label, buf);
    }

    /* weather is shown on the greeting card only */
    lv_label_set_text(sg_home.greet_label, __greet());
    if (sg_home.greet_sub) {
        const KB_WEATHER_T *wx = kb_weather_get();
        if (wx && wx->valid) {
            char wbuf[64];
            /* English mode: skip the Chinese-only place name from the cloud. */
            if (ai_ui_locale_is_english()) {
                snprintf(wbuf, sizeof(wbuf), "%s %d°  %d°/%d°",
                         wx->condition, wx->temp, wx->high, wx->low);
            } else if (wx->location[0]) {
                snprintf(wbuf, sizeof(wbuf), "%s %s %d°  %d°/%d°",
                         wx->location, wx->condition, wx->temp, wx->high, wx->low);
            } else {
                snprintf(wbuf, sizeof(wbuf), "%s %d°  %d°/%d°",
                         wx->condition, wx->temp, wx->high, wx->low);
            }
            lv_label_set_text(sg_home.greet_sub, wbuf);
        } else {
            lv_label_set_text(sg_home.greet_sub,
                              T("今天 · 聊聊天吧", "Today · let's chat"));
        }
    }

    /* battery shell + fill + charging bolt, identical to the chat page */
    __update_battery_glyph();

    /* WiFi glyph only while the cloud link is up: not during provisioning
     * and not after a disconnect (requirement: it must disappear offline). */
    if (sg_home.wifi_label) {
        if (KB_UI_NET_CONNECTED == kb_ui_get_net_status()) {
            lv_obj_clear_flag(sg_home.wifi_label, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(sg_home.wifi_label, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void __status_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!sg_home.visible) {
        return;
    }
    lv_vendor_disp_lock();
    __update_status();
    __about_check_timeout();
    lv_vendor_disp_unlock();
}

static void __redraw(void)
{
    /* The greeting card used to stay visible on every sub-page (its handle
     * was a local variable), so "下午好呀~ / 西湖区 阴 20°" was drawn on top
     * of the weather and system-info pages. Hide it everywhere but home. */
    if (sg_home.greet_card) {
        if (HOME_PAGE_MAIN == sg_home.page) {
            lv_obj_clear_flag(sg_home.greet_card, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(sg_home.greet_card, LV_OBJ_FLAG_HIDDEN);
        }
    }
    /* Key hints are only shown on the home screen: sub-pages use the SAME
     * keys (K2/K5 select, K1 OK, K3 back), so repeating the hints on
     * every page just wastes a 40px strip that the content can use.
     * The games module keeps its own hint UI untouched. */
    if (sg_home.hint_bar) {
        if (HOME_PAGE_MAIN == sg_home.page) {
            lv_obj_clear_flag(sg_home.hint_bar, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(sg_home.hint_bar, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (sg_home.vol_bar) {
        lv_obj_add_flag(sg_home.vol_bar, LV_OBJ_FLAG_HIDDEN);
    }
    if (sg_home.wx_box) {
        lv_obj_add_flag(sg_home.wx_box, LV_OBJ_FLAG_HIDDEN);
    }
    if (sg_home.about_box) {
        lv_obj_add_flag(sg_home.about_box, LV_OBJ_FLAG_HIDDEN);
    }
    if (HOME_PAGE_LANG == sg_home.page) {
        /* language page: stack the two choices VERTICALLY and stretch them
         * to full width — side-by-side 144px tiles clipped "Chinese
         * (Simplified)" / "English (英语)" on the 320px screen. */
        lv_label_set_text(sg_home.tile_labels[0], T("中文 (简体)", "Chinese (Simplified)"));
        lv_label_set_text(sg_home.tile_labels[1], T("English (英语)", "English"));
        for (int i = 2; i < HOME_ITEM_MAX; i++) {
            lv_obj_add_flag(sg_home.tiles[i], LV_OBJ_FLAG_HIDDEN);
        }
        for (int i = 0; i < 2; i++) {
            lv_obj_clear_flag(sg_home.tiles[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_size(sg_home.tiles[i], LV_HOR_RES - 16, 38);
            lv_obj_align(sg_home.tiles[i], LV_ALIGN_TOP_LEFT, 8, 92 + i * 44);
            lv_obj_align(sg_home.tile_icons[i], LV_ALIGN_LEFT_MID, 12, 0);
            lv_obj_align(sg_home.tile_labels[i], LV_ALIGN_LEFT_MID, 44, 0);
        }
    } else if (HOME_PAGE_VOL == sg_home.page) {
        for (int i = 0; i < HOME_ITEM_MAX; i++) {
            lv_obj_add_flag(sg_home.tiles[i], LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_clear_flag(sg_home.vol_bar, LV_OBJ_FLAG_HIDDEN);
        __update_volume();
    } else if (HOME_PAGE_WEATHER == sg_home.page) {
        for (int i = 0; i < HOME_ITEM_MAX; i++) {
            lv_obj_add_flag(sg_home.tiles[i], LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_clear_flag(sg_home.wx_box, LV_OBJ_FLAG_HIDDEN);
        __wx_scroll_reset();
        __update_weather_page();
    } else if (HOME_PAGE_ABOUT == sg_home.page) {
        for (int i = 0; i < HOME_ITEM_MAX; i++) {
            lv_obj_add_flag(sg_home.tiles[i], LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_clear_flag(sg_home.about_box, LV_OBJ_FLAG_HIDDEN);
        sg_home.about_sel = KB_ABOUT_ROW_UPGRADE;
        sg_home.about_reset_armed = FALSE;
        __update_about_page();
        __about_highlight();
    } else {
        lv_obj_add_flag(sg_home.vol_bar, LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < HOME_ITEM_MAX; i++) {
            int col = i % 2, row = i / 2;
            lv_obj_clear_flag(sg_home.tiles[i], LV_OBJ_FLAG_HIDDEN);
            /* restore the 2x3 geometry (the language page stretches tiles 0/1) */
            lv_obj_set_size(sg_home.tiles[i], 144, 30);
            lv_obj_align(sg_home.tiles[i], LV_ALIGN_TOP_LEFT, 8 + col * 152, 92 + row * 34);
            lv_obj_align(sg_home.tile_icons[i], LV_ALIGN_LEFT_MID, 8, 0);
            lv_obj_align(sg_home.tile_labels[i], LV_ALIGN_LEFT_MID, 36, 0);
            lv_label_set_text(sg_home.tile_labels[i], __tile_name(i));
            __tile_set_icon(i);
        }
        /* Direction keys move in the 2x3 grid just like the games:
         * K2 up / K5 down / K4 left / K6 right. K3 is the GLOBAL back key
         * on every sub-page, so advertise it here too.
         * The English text must stay SHORT: 20px English was wider than the
         * ~272px strip, so centre-align clipped BOTH ends (lost "K2/K5 ..."
         * on the left and "select" on the right). Abbreviate to fit. */
        lv_obj_set_style_text_font(sg_home.hint, ai_ui_get_text_font(), 0);
        if (ai_ui_locale_is_english()) {
            lv_label_set_text(sg_home.hint,
                "K2/K5 up  K4/K6 lr\nK1 OK  K3 back  knob");
        } else {
            lv_label_set_text(sg_home.hint,
                "K2/K5 上下   K4/K6 左右\nK1 确定   K3 返回   旋钮选择");
        }
    }

    for (int i = 0; i < HOME_ITEM_MAX; i++) {
        bool active = (HOME_PAGE_MAIN == sg_home.page && i == sg_home.sel) ||
                      (HOME_PAGE_LANG == sg_home.page && i < 2 && i == sg_home.sel);
        if (HOME_PAGE_VOL == sg_home.page) {
            break;                      /* tiles are hidden on the volume page */
        }
        lv_obj_set_style_bg_color(sg_home.tiles[i],
            lv_color_hex(active ? 0xB8E6C8 : 0xE8EFF8), 0);
        lv_obj_set_style_border_color(sg_home.tiles[i],
            lv_color_hex(active ? 0x3AA76D : 0xD6E2F0), 0);
        lv_obj_set_style_text_color(sg_home.tile_labels[i],
            lv_color_hex(active ? 0x1F5A50 : 0x46586A), 0);
    }
    __update_status();
}

/** Status-bar icon cluster, an exact copy of the chat page: a 70x12
 *  container hugging the right edge with LVGL-drawn signal bars, the WiFi
 *  glyph, then the battery shell with fill + charging bolt. */
static void __build_status_icons(lv_obj_t *status)
{
    lv_obj_t *cluster = lv_obj_create(status);
    lv_obj_remove_style_all(cluster);
    lv_obj_set_size(cluster, 70, 12);
    lv_obj_align(cluster, LV_ALIGN_TOP_RIGHT, 0, 6);
    lv_obj_clear_flag(cluster, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    static const int bar_h[4] = {4, 7, 10, 12};
    for (int i = 0; i < 4; i++) {
        lv_obj_t *bar = lv_obj_create(cluster);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, 3, bar_h[i]);
        lv_obj_align(bar, LV_ALIGN_BOTTOM_LEFT, i * 5, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(0x333333), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(bar, 0, 0);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    }

    sg_home.bat_shell = lv_obj_create(cluster);
    lv_obj_remove_style_all(sg_home.bat_shell);
    lv_obj_set_size(sg_home.bat_shell, 20, 12);
    lv_obj_align(sg_home.bat_shell, LV_ALIGN_LEFT_MID, 48, 0);
    lv_obj_set_style_border_width(sg_home.bat_shell, 2, 0);
    lv_obj_set_style_border_color(sg_home.bat_shell, lv_color_hex(0x333333), 0);
    lv_obj_set_style_radius(sg_home.bat_shell, 2, 0);
    lv_obj_set_style_bg_opa(sg_home.bat_shell, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(sg_home.bat_shell, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    sg_home.bat_fill = lv_obj_create(sg_home.bat_shell);
    lv_obj_remove_style_all(sg_home.bat_fill);
    /* 16x8 == the shell's content area (20x12 minus the 2px border on every
     * side). The alignment offset MUST stay 0: LV_ALIGN_* is relative to the
     * content area, which is already inset by the border, so an extra +2
     * pushed the bar 2px right and a full battery got clipped to 14px. */
    lv_obj_set_size(sg_home.bat_fill, 1, 8);
    lv_obj_align(sg_home.bat_fill, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_opa(sg_home.bat_fill, LV_OPA_COVER, 0);
    lv_obj_clear_flag(sg_home.bat_fill, LV_OBJ_FLAG_SCROLLABLE);

    /* charging lightning: three little bars forming a Z inside the shell */
    sg_home.bat_bolt = lv_obj_create(sg_home.bat_shell);
    lv_obj_remove_style_all(sg_home.bat_bolt);
    lv_obj_set_size(sg_home.bat_bolt, 8, 9);
    lv_obj_align(sg_home.bat_bolt, LV_ALIGN_CENTER, 0, 0);
    lv_obj_clear_flag(sg_home.bat_bolt, LV_OBJ_FLAG_SCROLLABLE);
    static const int bolt_x[3] = {4, 2, 0}, bolt_y[3] = {0, 3, 6}, bolt_w[3] = {3, 5, 3};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *seg = lv_obj_create(sg_home.bat_bolt);
        lv_obj_remove_style_all(seg);
        lv_obj_set_size(seg, bolt_w[i], 3);
        lv_obj_set_pos(seg, bolt_x[i], bolt_y[i]);
        lv_obj_set_style_bg_color(seg, lv_color_hex(0xFFD54F), 0);
        lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
        lv_obj_clear_flag(seg, LV_OBJ_FLAG_SCROLLABLE);
    }
    lv_obj_add_flag(sg_home.bat_bolt, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *bat_cap = lv_obj_create(cluster);
    lv_obj_remove_style_all(bat_cap);
    lv_obj_set_size(bat_cap, 3, 6);
    lv_obj_align(bat_cap, LV_ALIGN_LEFT_MID, 67, 0);
    lv_obj_set_style_bg_color(bat_cap, lv_color_hex(0x333333), 0);
    lv_obj_set_style_bg_opa(bat_cap, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(bat_cap, 1, 0);
    lv_obj_clear_flag(bat_cap, LV_OBJ_FLAG_SCROLLABLE);

    /* WiFi glyph sits between the bars and the battery, same offsets as
     * the chat page (TOP_RIGHT, -27, 4). Hidden by default: it may only
     * appear once the cloud link is actually up (see __update_status). */
    sg_home.wifi_label = lv_label_create(status);
    lv_obj_set_style_text_font(sg_home.wifi_label, ai_ui_get_icon_font(), 0);
    lv_obj_set_style_text_color(sg_home.wifi_label, lv_color_hex(0x333333), 0);
    lv_label_set_text(sg_home.wifi_label, FONT_AWESOME_WIFI);
    lv_obj_align(sg_home.wifi_label, LV_ALIGN_TOP_RIGHT, -27, 4);
    lv_obj_add_flag(sg_home.wifi_label, LV_OBJ_FLAG_HIDDEN);
}

static void __build(void)
{
    const lv_font_t *font = ai_ui_get_text_font();

    lv_obj_t *root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_HOR_RES, LV_VER_RES);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    /* blue app background, like the reference chat screen */
    lv_obj_t *bg = lv_obj_create(root);
    lv_obj_remove_style_all(bg);
    lv_obj_set_size(bg, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_color(bg, lv_color_hex(0xC9DFF6), 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_COVER, 0);
    lv_obj_clear_flag(bg, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    /* translucent white status strip */
    lv_obj_t *status = lv_obj_create(root);
    lv_obj_remove_style_all(status);
    lv_obj_set_size(status, LV_HOR_RES, 24);
    lv_obj_set_style_bg_color(status, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(status, LV_OPA_20, 0);
    lv_obj_clear_flag(status, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    sg_home.time_label = lv_label_create(status);
    lv_obj_set_style_text_font(sg_home.time_label, font, 0);
    lv_obj_set_style_text_color(sg_home.time_label, lv_color_hex(0x1F2D3A), 0);
    lv_obj_align(sg_home.time_label, LV_ALIGN_LEFT_MID, 10, -2);

    sg_home.date_label = lv_label_create(status);
    lv_obj_set_style_text_font(sg_home.date_label, font, 0);
    lv_obj_set_style_text_color(sg_home.date_label, lv_color_hex(0x1F2D3A), 0);
    lv_obj_align(sg_home.date_label, LV_ALIGN_TOP_MID, 0, 1);
    lv_label_set_text(sg_home.date_label, "--月--日");

    /* weather lives on the greeting card: status strip is clock + date +
     * signal/WiFi/battery icons, with no empty gap in the middle. */
    __build_status_icons(status);

    /* greeting card with the little yellow duck avatar (no title row: the
     * old "小元宝" row ate 28px and pushed the last tile row off screen) */
    lv_obj_t *card = lv_obj_create(root);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_HOR_RES - 20, 50);
    lv_obj_align(card, LV_ALIGN_TOP_MID, 0, 26);
    lv_obj_set_style_bg_color(card, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_40, 0);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *avatar = lv_img_create(card);
    lv_img_set_src(avatar, &icon_ai_icon);   /* the yellow duck, same as chat */
    lv_obj_align(avatar, LV_ALIGN_LEFT_MID, 8, 0);
    sg_home.greet_label = lv_label_create(card);
    lv_obj_set_style_text_font(sg_home.greet_label, font, 0);
    lv_obj_set_style_text_color(sg_home.greet_label, lv_color_hex(0x1F2D3A), 0);
    lv_obj_align(sg_home.greet_label, LV_ALIGN_TOP_LEFT, 54, 5);
    sg_home.greet_sub = lv_label_create(card);
    lv_obj_set_style_text_font(sg_home.greet_sub, font, 0);
    lv_obj_set_style_text_color(sg_home.greet_sub, lv_color_hex(0x516A80), 0);
    lv_obj_align(sg_home.greet_sub, LV_ALIGN_TOP_LEFT, 54, 27);
    lv_label_set_text(sg_home.greet_sub, T("今天 · 聊聊天吧", "Today · let's chat"));
    sg_home.greet_card = card;   /* so __redraw() can hide it on sub-pages */

    /* 2 x 3 icon tiles */
    for (int i = 0; i < HOME_ITEM_MAX; i++) {
        int col = i % 2, row = i / 2;
        lv_obj_t *tile = lv_obj_create(root);
        lv_obj_remove_style_all(tile);
        lv_obj_set_size(tile, 144, 30);
        lv_obj_align(tile, LV_ALIGN_TOP_LEFT, 8 + col * 152, 92 + row * 34);
        lv_obj_set_style_radius(tile, 10, 0);
        lv_obj_set_style_border_width(tile, 2, 0);
        lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
        lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *icon = lv_obj_create(tile);
        lv_obj_remove_style_all(icon);
        lv_obj_set_size(icon, 20, 20);
        lv_obj_align(icon, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_clear_flag(icon, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *lb = lv_label_create(tile);
        lv_obj_set_style_text_font(lb, font, 0);
        lv_obj_align(lb, LV_ALIGN_LEFT_MID, 36, 0);

        sg_home.tiles[i] = tile;
        sg_home.tile_icons[i] = icon;
        sg_home.tile_labels[i] = lb;
    }

    /* volume sub-page: large bar + numeric readout, hidden by default */
    sg_home.vol_bar = lv_obj_create(root);
    lv_obj_remove_style_all(sg_home.vol_bar);
    lv_obj_set_size(sg_home.vol_bar, LV_HOR_RES - 20, 110);
    lv_obj_align(sg_home.vol_bar, LV_ALIGN_TOP_MID, 0, 92);
    lv_obj_set_style_bg_color(sg_home.vol_bar, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(sg_home.vol_bar, LV_OPA_40, 0);
    lv_obj_set_style_radius(sg_home.vol_bar, 12, 0);
    lv_obj_clear_flag(sg_home.vol_bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *vol_bg = lv_obj_create(sg_home.vol_bar);
    lv_obj_remove_style_all(vol_bg);
    lv_obj_set_size(vol_bg, 200, 14);
    lv_obj_align(vol_bg, LV_ALIGN_TOP_MID, 0, 44);
    lv_obj_set_style_bg_color(vol_bg, lv_color_hex(0xD8E8E0), 0);
    lv_obj_set_style_bg_opa(vol_bg, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(vol_bg, 7, 0);
    lv_obj_clear_flag(vol_bg, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    sg_home.vol_fill = lv_obj_create(vol_bg);
    lv_obj_remove_style_all(sg_home.vol_fill);
    lv_obj_set_size(sg_home.vol_fill, 90, 14);
    lv_obj_align(sg_home.vol_fill, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(sg_home.vol_fill, lv_color_hex(0x2E9E86), 0);
    lv_obj_set_style_bg_opa(sg_home.vol_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(sg_home.vol_fill, 7, 0);
    lv_obj_clear_flag(sg_home.vol_fill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    sg_home.vol_text = lv_label_create(sg_home.vol_bar);
    lv_obj_set_style_text_font(sg_home.vol_text, font, 0);
    lv_obj_set_style_text_color(sg_home.vol_text, lv_color_hex(0x1F2D3A), 0);
    lv_obj_align(sg_home.vol_text, LV_ALIGN_TOP_MID, 0, 12);
    lv_obj_add_flag(sg_home.vol_bar, LV_OBJ_FLAG_HIDDEN);

    /* ---- weather detail page: scrollable iOS-weather-app style cards.
     * No per-page hint strip: 210px viewport (y=24..234) instead of 170. ---- */
    sg_home.wx_box = lv_obj_create(root);
    lv_obj_remove_style_all(sg_home.wx_box);
    lv_obj_set_size(sg_home.wx_box, LV_HOR_RES - 16, LV_VER_RES - 30);
    lv_obj_align(sg_home.wx_box, LV_ALIGN_TOP_MID, 0, 24);
    lv_obj_set_style_bg_opa(sg_home.wx_box, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(sg_home.wx_box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(sg_home.wx_box, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(sg_home.wx_box, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_clear_flag(sg_home.wx_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    /* inner container: all cards are children of this one, moved by hand */
    sg_home.wx_scroll = lv_obj_create(sg_home.wx_box);
    lv_obj_remove_style_all(sg_home.wx_scroll);
    lv_obj_set_size(sg_home.wx_scroll, LV_HOR_RES - 16, KB_WX_CONTENT_H);
    lv_obj_set_pos(sg_home.wx_scroll, 0, 0);
    lv_obj_set_style_bg_opa(sg_home.wx_scroll, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(sg_home.wx_scroll,
                      LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE |
                      LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    sg_home.wx_scroll_y = 0;

    /* card 1: two-column layout — location on the left, 2x temperature on
     * the right. Vertical centering used to overlap after transform scaling,
     * so every label now has an explicit position. */
    lv_obj_t *c1 = __wx_card(sg_home.wx_scroll, 0, 108, 0x3B4D8F, LV_OPA_80);
    sg_home.wx_title     = __wx_lb(c1, T("我的位置", "My Location"),
                                   12, 6, 0xD8E8F8, FALSE);
    sg_home.wx_location  = __wx_lb(c1, T("正在获取位置...", "Locating..."),
                                   12, 30, 0xFFFFFF, FALSE);
    sg_home.wx_temp      = __wx_lb(c1, "--°", 176, 16, 0xFFFFFF, FALSE);
    lv_obj_set_style_transform_scale_x(sg_home.wx_temp, 512, 0);
    lv_obj_set_style_transform_scale_y(sg_home.wx_temp, 512, 0);
    sg_home.wx_range     = __wx_lb(c1, T("最高 --° 最低 --°", "High --° Low --°"),
                                   12, 76, 0xE8F0FF, FALSE);
    /* Place the condition under the temperature (right column) and give it
     * room: the old 44px slot at x=250 clipped English names to "Ov...". */
    sg_home.wx_condition = __wx_lb(c1, "--", 176, 76, 0xFFFFFF, FALSE);
    lv_obj_set_width(sg_home.wx_title, 150);
    lv_obj_set_width(sg_home.wx_location, 150);
    lv_obj_set_width(sg_home.wx_range, 150);
    lv_obj_set_width(sg_home.wx_condition, 110);
    lv_label_set_long_mode(sg_home.wx_title,     LV_LABEL_LONG_CLIP);
    lv_label_set_long_mode(sg_home.wx_location,  LV_LABEL_LONG_CLIP);
    lv_label_set_long_mode(sg_home.wx_range,     LV_LABEL_LONG_CLIP);
    lv_label_set_long_mode(sg_home.wx_condition, LV_LABEL_LONG_CLIP);

    /* card 2: AQI value + 6-colour gradient bar with a marker dot */
    lv_obj_t *c2 = __wx_card(sg_home.wx_scroll, 114, 58, 0x6C7FB8, LV_OPA_70);
    sg_home.wx_aqi_text = __wx_lb(c2, T("空气质量 --", "Air quality --"),
                                  8, 2, 0xFFFFFF, FALSE);
    sg_home.wx_aqi_desc = __wx_lb(c2, T("等待空气质量数据...", "Waiting for AQI..."),
                                  8, 36, 0xE8F0FF, FALSE);
    sg_home.wx_aqi_bar  = __wx_rect(c2, 8, 24, 96, 6, 0x8899BB, 3, LV_OPA_COVER);
    static const uint32_t aqi_col[6] = {
        0x2ECC71, 0xF1C40F, 0xE67E22, 0xE74C3C, 0x8E44AD, 0x795548
    };
    for (int i = 0; i < 6; i++) {
        __wx_rect(sg_home.wx_aqi_bar, i * 16, 0, 16, 6, aqi_col[i], 0, LV_OPA_COVER);
    }
    sg_home.wx_aqi_dot = __wx_rect(sg_home.wx_aqi_bar, 0, -2, 6, 10,
                                   0xFFFFFF, 3, LV_OPA_COVER);
    lv_obj_add_flag(sg_home.wx_aqi_dot, LV_OBJ_FLAG_HIDDEN);

    /* card 3: conditions strip (the Tuya cloud has no hourly forecast) */
    lv_obj_t *c3 = __wx_card(sg_home.wx_scroll, 178, 40, 0x6C7FB8, LV_OPA_70);
    sg_home.wx_cond_title = __wx_lb(c3, T("天气状况", "Conditions"), 8, 1, 0xFFFFFF, FALSE);
    sg_home.wx_stat_text = __wx_lb(c3, "--", 8, 20, 0xE8F0FF, FALSE);

    /* card 4: 5-day rows — each column has a fixed width + CLIP so a long
     * condition name can never bleed into the next column. */
    lv_obj_t *c4 = __wx_card(sg_home.wx_scroll, 224,
                             22 + KB_WX_FORECAST_DAYS * 28 + 4,
                             0x6C7FB8, LV_OPA_70);
    sg_home.wx_fc_title = __wx_lb(c4, T("未来 5 天", "5-day forecast"), 8, 1, 0xFFFFFF, FALSE);
    for (int i = 0; i < KB_WX_FORECAST_DAYS; i++) {
        int y = 22 + i * 28;
        /* Wider condition column: English names (e.g. "Overcast") were
         * clipped to "Overc" and ran into the low-temp column. */
        __wx_rect(c4, 162, y + 9, 84, 6, 0x8899BB, 3, LV_OPA_40);
        sg_home.fc_day[i]  = __wx_lb(c4, "--",   6, y, 0xFFFFFF, FALSE);
        sg_home.fc_cond[i] = __wx_lb(c4, "--",  52, y, 0xFFFFFF, FALSE);
        sg_home.fc_low[i]  = __wx_lb(c4, "--°",126, y, 0xE8F0FF, FALSE);
        sg_home.fc_bar[i]  = __wx_rect(c4, 162, y + 9, 8, 6, 0x82E0AA, 3, LV_OPA_COVER);
        sg_home.fc_high[i] = __wx_lb(c4, "--°",252, y, 0xFFFFFF, FALSE);
        /* per-day humidity is dropped from the row (current humidity is in
         * card 3); keep the object hidden so the update code stays simple */
        sg_home.fc_humi[i] = __wx_lb(c4, "", 0, y, 0xBFE0FF, FALSE);
        lv_obj_add_flag(sg_home.fc_humi[i], LV_OBJ_FLAG_HIDDEN);

        lv_obj_set_width(sg_home.fc_day[i], 44);
        lv_obj_set_width(sg_home.fc_cond[i], 72);
        lv_obj_set_width(sg_home.fc_low[i], 32);
        lv_obj_set_width(sg_home.fc_high[i], 40);
        lv_label_set_long_mode(sg_home.fc_day[i],  LV_LABEL_LONG_CLIP);
        lv_label_set_long_mode(sg_home.fc_cond[i], LV_LABEL_LONG_CLIP);
        lv_label_set_long_mode(sg_home.fc_low[i],  LV_LABEL_LONG_CLIP);
        lv_label_set_long_mode(sg_home.fc_high[i], LV_LABEL_LONG_CLIP);
    }
    lv_obj_add_flag(sg_home.wx_box, LV_OBJ_FLAG_HIDDEN);

    /* ---- about page: "关于" list in the SAME light-blue card style as the
     * main grid (bg 0xC9DFF6 / cards 0xE8EFF8 / selected 0xB8E6C8).
     * No per-page hint strip, so 304x216 fills y=24..240. ---- */
    sg_home.about_box = lv_obj_create(root);
    lv_obj_remove_style_all(sg_home.about_box);
    lv_obj_set_size(sg_home.about_box, LV_HOR_RES - 16, LV_VER_RES - 24);
    lv_obj_align(sg_home.about_box, LV_ALIGN_TOP_MID, 0, 24);
    lv_obj_set_style_bg_color(sg_home.about_box, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(sg_home.about_box, LV_OPA_40, 0);
    lv_obj_set_style_radius(sg_home.about_box, 12, 0);
    lv_obj_clear_flag(sg_home.about_box,
                      LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE |
                      LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    lv_obj_t *back = lv_label_create(sg_home.about_box);
    lv_obj_set_style_text_font(back, font, 0);
    lv_obj_set_style_text_color(back, lv_color_hex(0x1F2D3A), 0);
    lv_label_set_text(back, "<");
    lv_obj_set_pos(back, 12, 0);

    sg_home.about_title = lv_label_create(sg_home.about_box);
    lv_obj_set_style_text_font(sg_home.about_title, font, 0);
    lv_obj_set_style_text_color(sg_home.about_title, lv_color_hex(0x1F2D3A), 0);
    lv_label_set_text(sg_home.about_title, T("关于", "About"));
    lv_obj_align(sg_home.about_title, LV_ALIGN_TOP_MID, 0, 0);

    int y = 24;
    for (int i = 0; i < KB_ABOUT_ROWS; i++) {
        lv_obj_t *row = __wx_rect(sg_home.about_box, 4, y, 296, 30,
                                  0xE8EFF8, 8, LV_OPA_COVER);
        lv_obj_set_style_border_width(row, 2, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(0xD6E2F0), 0);
        sg_home.about_row[i] = row;

        /* devId / UUID rows use a short key so the value gets 244px:
         * 20px font needs ~200px for a 20-char id, and the old 200px
         * column clipped its last characters on the real panel. */
        bool wide_value = (3 == i || 4 == i);
        sg_home.about_key[i] = __wx_lb(row, T(s_about_zh[i], s_about_en[i]),
                              6, 5, 0x46586A, FALSE);
        lv_obj_set_width(sg_home.about_key[i], wide_value ? 40 : 86);
        lv_label_set_long_mode(sg_home.about_key[i], LV_LABEL_LONG_CLIP);

        lv_obj_t *v = __wx_lb(row, "--", wide_value ? 48 : 92, 5,
                              0x2E6FA8, FALSE);
        lv_obj_set_style_text_font(v, font, 0);
        lv_obj_set_width(v, wide_value ? 244 : 200);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_long_mode(v, LV_LABEL_LONG_CLIP);
        sg_home.about_val[i] = v;
        y += 32;
    }
    lv_obj_add_flag(sg_home.about_box, LV_OBJ_FLAG_HIDDEN);

    /* bottom hint strip + green robot bubble (home screen only) */
    lv_obj_t *hint_bar = lv_obj_create(root);
    sg_home.hint_bar = hint_bar;
    lv_obj_remove_style_all(hint_bar);
    lv_obj_set_size(hint_bar, LV_HOR_RES, 40);
    lv_obj_align(hint_bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    /* opaque: this strip is drawn last, so it also masks any weather card
     * content that would otherwise bleed down into the hint area */
    lv_obj_set_style_bg_color(hint_bar, lv_color_hex(0xDCE9F7), 0);
    lv_obj_set_style_bg_opa(hint_bar, LV_OPA_COVER, 0);
    lv_obj_clear_flag(hint_bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *bot = lv_label_create(hint_bar);
    lv_obj_set_style_text_font(bot, ai_ui_get_icon_font(), 0);
    lv_obj_set_style_text_color(bot, lv_color_hex(0x3AA76D), 0);
    lv_label_set_text(bot, FONT_AWESOME_USER_ROBOT);
    lv_obj_align(bot, LV_ALIGN_LEFT_MID, 8, 0);
    sg_home.hint = lv_label_create(hint_bar);
    lv_obj_set_style_text_font(sg_home.hint, font, 0);
    lv_obj_set_style_text_color(sg_home.hint, lv_color_hex(0x1F2D3A), 0);
    lv_obj_set_width(sg_home.hint, LV_HOR_RES - 48);
    lv_obj_set_style_text_align(sg_home.hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(sg_home.hint, LV_ALIGN_CENTER, 12, 0);

    lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);
    sg_home.root = root;
    sg_home.tmr = lv_timer_create(__status_timer_cb, 1000, NULL);
    __update_status();
}

void kb_home_init(void)
{
    if (NULL != sg_home.root) {
        return;
    }
    ai_ui_locale_load();
    __build();
    __redraw();
}

void kb_home_show(void)
{
    if (NULL == sg_home.root) {
        kb_home_init();
    }
    if (NULL == sg_home.root) {
        return;
    }
    lv_vendor_disp_lock();
    sg_home.page = HOME_PAGE_MAIN;
    sg_home.sel  = HOME_ITEM_CHAT;
    __redraw();
    lv_obj_clear_flag(sg_home.root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(sg_home.root);
    sg_home.visible = TRUE;
    lv_vendor_disp_unlock();
}

void kb_home_hide(void)
{
    if (NULL == sg_home.root) {
        return;
    }
    lv_vendor_disp_lock();
    lv_obj_add_flag(sg_home.root, LV_OBJ_FLAG_HIDDEN);
    sg_home.visible = FALSE;
    lv_vendor_disp_unlock();
}

BOOL_T kb_home_is_visible(void)
{
    return sg_home.visible;
}

void kb_home_refresh_locale(void)
{
    if (NULL == sg_home.root) {
        return;
    }
    lv_vendor_disp_lock();

    /* Static card titles / row keys are created once in __build() and were
     * never retexted, so they stayed Chinese after a runtime switch even
     * though the value labels (built by __update_weather_page /
     * __update_about_page) were already English. Re-set them here. */
    if (sg_home.wx_cond_title) {
        lv_label_set_text(sg_home.wx_cond_title, T("天气状况", "Conditions"));
    }
    if (sg_home.wx_fc_title) {
        lv_label_set_text(sg_home.wx_fc_title, T("未来 5 天", "5-day forecast"));
    }
    if (sg_home.about_title) {
        lv_label_set_text(sg_home.about_title, T("关于", "About"));
    }
    for (int i = 0; i < KB_ABOUT_ROWS; i++) {
        if (sg_home.about_key[i]) {
            lv_label_set_text(sg_home.about_key[i],
                              T(s_about_zh[i], s_about_en[i]));
        }
    }

    __redraw();   /* rebuilds tiles / values / hint with the new locale */
    lv_vendor_disp_unlock();
}

void kb_home_weather_updated(void)
{
    if (NULL == sg_home.root || !sg_home.visible) {
        return;
    }
    lv_vendor_disp_lock();
    __update_status();
    if (HOME_PAGE_WEATHER == sg_home.page) {
        __update_weather_page();
    }
    lv_vendor_disp_unlock();
}

void kb_home_encoder_rotate(int steps)
{
    if (!sg_home.visible || 0 == steps) {
        return;
    }
    if (HOME_PAGE_VOL == sg_home.page) {
        /* On the volume page the knob changes volume directly.
         * EC11: a falling edge on A with B=HIGH is a CLOCKWISE detent and the
         * driver reports it as steps<0 -> that must INCREASE the volume. */
        int vol = kb_ai_get_volume() + (steps > 0 ? -5 : 5);
        if (vol < 0) vol = 0;
        if (vol > 100) vol = 100;
        kb_ai_set_volume(vol);
        lv_vendor_disp_lock();
        __update_volume();
        lv_vendor_disp_unlock();
        return;
    }
    if (HOME_PAGE_WEATHER == sg_home.page) {
        lv_vendor_disp_lock();
        __wx_scroll_by(steps * 22);
        lv_vendor_disp_unlock();
        return;
    }
    if (HOME_PAGE_ABOUT == sg_home.page) {
        __about_move(steps > 0 ? 1 : -1);
        return;
    }
    int n = (HOME_PAGE_LANG == sg_home.page) ? 2 : HOME_ITEM_MAX;
    sg_home.sel = (sg_home.sel + (steps > 0 ? 1 : -1) + n) % n;
    lv_vendor_disp_lock();
    __redraw();
    lv_vendor_disp_unlock();
}

/** Move in the 2x3 grid: dd=row delta, dc=column delta. */
static void __grid_move(int dr, int dc)
{
    int row = sg_home.sel / 2 + dr;
    int col = sg_home.sel % 2 + dc;
    if (row < 0) row = 0;
    if (row > 2) row = 2;
    if (col < 0) col = 0;
    if (col > 1) col = 1;
    int next = row * 2 + col;
    if (next != sg_home.sel) {
        sg_home.sel = next;
        lv_vendor_disp_lock();
        __redraw();
        lv_vendor_disp_unlock();
    }
}

static void __confirm(void)
{
    if (HOME_PAGE_LANG == sg_home.page) {
        ai_ui_locale_set_english(1 == sg_home.sel);
        /* Weather strings are cached as text from the cloud (Chinese); rebuild
         * condition / quality / forecast from the stored codes so the page
         * does not stay half-Chinese after the switch. */
        kb_weather_refresh_locale(ai_ui_locale_is_english());
        ai_chat_ui_refresh_locale();
        ai_ui_wechat_chat_refresh_locale();
        kb_home_refresh_locale();
        kb_games_refresh_locale();
        return;
    }

    switch (sg_home.sel) {
    case HOME_ITEM_CHAT:
        kb_home_hide();
        break;
    case HOME_ITEM_GAMES:
        kb_home_hide();
        kb_games_open_menu();
        break;
    case HOME_ITEM_WEATHER:
        sg_home.page = HOME_PAGE_WEATHER;
        lv_vendor_disp_lock();
        __redraw();
        lv_vendor_disp_unlock();
        kb_weather_on_mqtt_connected();   /* refresh on entry */
        break;
    case HOME_ITEM_LANG:
        sg_home.page = HOME_PAGE_LANG;
        sg_home.sel  = ai_ui_locale_is_english() ? 1 : 0;
        lv_vendor_disp_lock();
        __redraw();
        lv_vendor_disp_unlock();
        break;
    case HOME_ITEM_VOLUME:
        sg_home.page = HOME_PAGE_VOL;
        lv_vendor_disp_lock();
        __redraw();
        lv_vendor_disp_unlock();
        break;
    case HOME_ITEM_SETTINGS:
        sg_home.page = HOME_PAGE_ABOUT;
        lv_vendor_disp_lock();
        __redraw();
        lv_vendor_disp_unlock();
        break;
    default:
        break;
    }
}

void kb_home_key(int key_idx)
{
    if (!sg_home.visible) {
        return;
    }
    if (HOME_PAGE_VOL == sg_home.page) {
        switch (key_idx) {
        case 1: case 4: {           /* K2 + / K5 - */
            int vol = kb_ai_get_volume() + (1 == key_idx ? 5 : -5);
            if (vol < 0) vol = 0;
            if (vol > 100) vol = 100;
            kb_ai_set_volume(vol);
            lv_vendor_disp_lock();
            __update_volume();
            lv_vendor_disp_unlock();
        } break;
        case 2:                     /* K3: back (global back key) */
            sg_home.page = HOME_PAGE_MAIN;
            sg_home.sel  = HOME_ITEM_VOLUME;
            lv_vendor_disp_lock();
            __redraw();
            lv_vendor_disp_unlock();
            break;
        default: break;
        }
        return;
    }

    if (HOME_PAGE_LANG == sg_home.page) {
        if (0 == key_idx) {
            __confirm();
        } else if (2 == key_idx) {          /* K3 back */
            sg_home.page = HOME_PAGE_MAIN;
            sg_home.sel  = HOME_ITEM_LANG;
            lv_vendor_disp_lock();
            __redraw();
            lv_vendor_disp_unlock();
        } else if (1 == key_idx || 3 == key_idx || 4 == key_idx || 5 == key_idx) {
            /* Choices are stacked vertically: K2/K4 = up, K5/K6 = down. */
            kb_home_encoder_rotate((1 == key_idx || 3 == key_idx) ? -1 : 1);
        }
        return;
    }

    if (HOME_PAGE_WEATHER == sg_home.page) {
        if (2 == key_idx) {          /* K3 back only */
            sg_home.page = HOME_PAGE_MAIN;
            sg_home.sel  = HOME_ITEM_WEATHER;
            lv_vendor_disp_lock();
            __redraw();
            lv_vendor_disp_unlock();
        } else if (1 == key_idx || 4 == key_idx) {
            /* K2 up / K5 down: scroll the weather cards by hand */
            lv_vendor_disp_lock();
            __wx_scroll_by(1 == key_idx ? -44 : 44);
            lv_vendor_disp_unlock();
        }
        return;
    }

    if (HOME_PAGE_ABOUT == sg_home.page) {
        if (2 == key_idx) {          /* K3 back only */
            if (sg_home.about_reset_armed) {
                /* cancel the pending reset confirmation and STAY on the
                 * About page instead of dropping back to home */
                sg_home.about_reset_armed = FALSE;
                lv_vendor_disp_lock();
                __update_about_page();
                __about_highlight();
                lv_vendor_disp_unlock();
                return;
            }
            sg_home.page = HOME_PAGE_MAIN;
            sg_home.sel  = HOME_ITEM_SETTINGS;
            lv_vendor_disp_lock();
            __redraw();
            lv_vendor_disp_unlock();
        } else if (1 == key_idx || 4 == key_idx) {   /* K2 up / K5 down */
            __about_move((1 == key_idx) ? -1 : 1);
        } else if (0 == key_idx) {                   /* K1 activate */
            __about_activate();
        }
        return;
    }

    /* main page: K2 up / K5 down / K4 left / K6 right, just like the games */
    switch (key_idx) {
    case 0:                         /* K1 / encoder press: confirm */
        __confirm();
        break;
    case 1:                         /* K2: up one row */
        __grid_move(-1, 0);
        break;
    case 4:                         /* K5: down one row */
        __grid_move(1, 0);
        break;
    case 3:                         /* K4: left one column */
        __grid_move(0, -1);
        break;
    case 5:                         /* K6: right one column */
        __grid_move(0, 1);
        break;
    case 2:                         /* K3: global back key; home is top level */
        /* No parent page here, so K3 does nothing on home. The volume page
         * is still reachable from its grid tile with K1. */
        break;
    default:
        break;
    }
}
