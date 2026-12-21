/**
 * @file kb_ui.c
 * @brief Ki-board UI: ST7789 SPI panel registration + LVGL volume popup.
 *
 * The SDK ai_ui creates a fullscreen wechat-style chat screen on lv_scr_act()
 * after this module initialises, which covers the app's own dark-panel UI.
 * Therefore only the volume popup (on lv_layer_top()) is built here; the text
 * and state APIs are kept as no-ops for compatibility with the app's hooks.
 */
#include "tal_api.h"

#include "kb_board_io.h"
#include "kb_ui.h"

#if defined(ENABLE_KB_LCD) && (ENABLE_KB_LCD == 1)
#include "tdd_disp_st7789.h"
#include "tdl_display_manage.h"
#include "lv_vendor.h"
#include "lvgl.h"
#include "ai_ui_icon_font.h"
#include "font_awesome_symbols.h"

#define KB_UI_VOL_HIDE_MS 2000 /* volume popup auto-hide */

typedef struct {
    lv_obj_t *vol_popup;
    lv_obj_t *vol_icon;
    lv_obj_t *vol_bar;
    lv_obj_t *vol_value;
    TIMER_ID  vol_hide_timer;
    KB_UI_NET_STATUS_E net_status;   /* latest cloud/net state, drives icons */
} KB_UI_T;

/* ST7789 init sequence: like the SDK default but MADCTL 0xA0 (landscape for the
 * ki-board panel) and INVON (panel requires inverted pixels). */
static const uint8_t cKB_ST7789_INIT_SEQ[] = {
    1,   100, 0x01,                                    /* SWRESET */
    1,   50,  0x11,                                    /* SLPOUT */
    2,   10,  0x3A,   0x55,                            /* COLMOD 16bit */
    2,   0,   0xC7,   0x1a,                            /* VCOM offset */
    6,   0,   0xB2,   0x0c, 0x0c, 0x00, 0x33, 0x33,    /* Porch */
    1,   0,   0x21,                                    /* INVON */
    2,   0,   0xB7,   0x56,                            /* GCTRL */
    2,   0,   0xBB,   0x18,                            /* VCOMS */
    2,   0,   0xC0,   0x2c,                            /* LCMCTRL */
    2,   0,   0xC2,   0x01,                            /* VDVVRHEN */
    2,   0,   0xC3,   0x1f,                            /* VRHS */
    2,   0,   0xC4,   0x20,                            /* VDVSET */
    2,   0,   0xC6,   0x0f,                            /* FRCTR2 */
    3,   0,   0xD0,   0xa6, 0xa1,                      /* PWCTRL1 */
    2,   0,   0x36,   0xA0,                            /* MADCTL: landscape */
    1,   10,  0x29,                                    /* DISPON */
    0                                                  /* terminate */
};

static KB_UI_T sg_kb_ui = {0};

static void __kb_ui_show_volume(int vol)
{
    if (vol < 0) {
        vol = 0;
    }
    if (vol > 100) {
        vol = 100;
    }
    /* speaker icon: mute / level */
    lv_label_set_text(sg_kb_ui.vol_icon, vol == 0 ? FONT_AWESOME_VOLUME_MUTE : FONT_AWESOME_VOLUME_HIGH);
    lv_bar_set_value(sg_kb_ui.vol_bar, vol, LV_ANIM_OFF);
    static char val_buf[8];
    snprintf(val_buf, sizeof(val_buf), "%d", vol);
    lv_label_set_text(sg_kb_ui.vol_value, val_buf);
    lv_obj_clear_flag(sg_kb_ui.vol_popup, LV_OBJ_FLAG_HIDDEN);
    if (sg_kb_ui.vol_hide_timer) {
        tal_sw_timer_start(sg_kb_ui.vol_hide_timer, KB_UI_VOL_HIDE_MS, TAL_TIMER_ONCE);
    }
}

static void __kb_ui_vol_hide_cb(TIMER_ID timer_id, void *arg)
{
    (void)timer_id;
    (void)arg;

    if (NULL == sg_kb_ui.vol_popup) {
        return;
    }

    lv_vendor_disp_lock();
    lv_obj_add_flag(sg_kb_ui.vol_popup, LV_OBJ_FLAG_HIDDEN);
    lv_vendor_disp_unlock();
}

static void __kb_ui_build(void)
{
    /* Volume popup on the top layer: the SDK ai_ui chat screen covers the
     * active screen, but lv_layer_top() is above all screens. */
    lv_obj_t *vol_popup = lv_obj_create(lv_layer_top());
    lv_obj_set_size(vol_popup, 190, 44);
    lv_obj_align(vol_popup, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_set_style_bg_color(vol_popup, lv_color_hex(0x2a3644), 0);
    lv_obj_set_style_bg_opa(vol_popup, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(vol_popup, lv_color_hex(0x4a5a6a), 0);
    lv_obj_set_style_radius(vol_popup, 12, 0);
    lv_obj_clear_flag(vol_popup, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(vol_popup, LV_OBJ_FLAG_HIDDEN);
    sg_kb_ui.vol_popup = vol_popup;

    sg_kb_ui.vol_icon = lv_label_create(vol_popup);
    lv_obj_align(sg_kb_ui.vol_icon, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_set_style_text_color(sg_kb_ui.vol_icon, lv_color_hex(0x7fd0ff), 0);
    lv_obj_set_style_text_font(sg_kb_ui.vol_icon, ai_ui_get_icon_font(), 0);
    lv_label_set_text(sg_kb_ui.vol_icon, FONT_AWESOME_VOLUME_HIGH);

    sg_kb_ui.vol_bar = lv_bar_create(vol_popup);
    lv_obj_set_size(sg_kb_ui.vol_bar, 90, 10);
    lv_obj_align(sg_kb_ui.vol_bar, LV_ALIGN_LEFT_MID, 36, 0);
    lv_bar_set_range(sg_kb_ui.vol_bar, 0, 100);
    lv_bar_set_value(sg_kb_ui.vol_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(sg_kb_ui.vol_bar, lv_color_hex(0x182028), 0);
    lv_obj_set_style_bg_color(sg_kb_ui.vol_bar, lv_color_hex(0x59c8ff), LV_PART_INDICATOR);

    sg_kb_ui.vol_value = lv_label_create(vol_popup);
    lv_obj_align(sg_kb_ui.vol_value, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_set_style_text_color(sg_kb_ui.vol_value, lv_color_hex(0xd8e6f0), 0);
    lv_label_set_text(sg_kb_ui.vol_value, "0");
}

OPERATE_RET kb_ui_init(void)
{
    OPERATE_RET rt = OPRT_OK;

    /* register the ki-board ST7789 panel before LVGL starts */
    DISP_SPI_DEVICE_CFG_T disp_cfg = {
        .width      = KB_LCD_WIDTH,
        .height     = KB_LCD_HEIGHT,
        .x_offset   = 0,
        .y_offset   = 0,
        .pixel_fmt  = TUYA_PIXEL_FMT_RGB565,
        .rotation   = TUYA_DISPLAY_ROTATION_0,
        .cs_pin     = KB_LCD_CS_PIN,
        .dc_pin     = KB_LCD_DC_PIN,
        .rst_pin    = KB_LCD_RST_PIN,
        .port       = KB_LCD_SPI_PORT,
        .spi_clk    = KB_LCD_SPI_CLK_HZ,
        .bl         = {.type = TUYA_DISP_BL_TP_GPIO,
                       .gpio = {.pin = KB_LCD_BL_PIN, .active_level = TUYA_GPIO_LEVEL_HIGH}},
        .power      = {.pin = TUYA_GPIO_NUM_MAX},
    };

    TUYA_CALL_ERR_RETURN(tdd_disp_spi_st7789_set_init_seq(cKB_ST7789_INIT_SEQ));
    TUYA_CALL_ERR_RETURN(tdd_disp_spi_st7789_register(DISPLAY_NAME, &disp_cfg));

    lv_vendor_init(DISPLAY_NAME);
    /* game ticks (tank / plane / monster sprites + LVGL ops) run on this
     * stack. 8KB crashed on device: a level-up inside the shooter tick
     * overflowed it and the CPU executed on the 0xDC stack-fill area
     * (BusFault @ lvgl thread, black-screen reboot). 32KB leaves plenty
     * of headroom; boot still shows ~186KB free SRAM. */
    lv_vendor_start(5, 1024 * 32);

    lv_vendor_disp_lock();
    __kb_ui_build();
    lv_vendor_disp_unlock();

    TUYA_CALL_ERR_RETURN(tal_sw_timer_create(__kb_ui_vol_hide_cb, NULL, &sg_kb_ui.vol_hide_timer));

    PR_DEBUG("kb ui init success");

    return rt;
}

/* The text panels are covered by the SDK ai_ui fullscreen chat screen, but the
 * network state is still recorded: the home status bar uses it to decide
 * whether the WiFi glyph is visible at all. */
OPERATE_RET kb_ui_set_net_status(KB_UI_NET_STATUS_E status)
{
    sg_kb_ui.net_status = status;
    return OPRT_OK;
}

KB_UI_NET_STATUS_E kb_ui_get_net_status(void)
{
    return sg_kb_ui.net_status;
}
OPERATE_RET kb_ui_set_state(const char *state) { (void)state; return OPRT_OK; }
OPERATE_RET kb_ui_set_mode(const char *mode) { (void)mode; return OPRT_OK; }
OPERATE_RET kb_ui_set_user_text(const char *text) { (void)text; return OPRT_OK; }
OPERATE_RET kb_ui_set_assistant_text(const char *text) { (void)text; return OPRT_OK; }
OPERATE_RET kb_ui_append_assistant_text(const char *text) { (void)text; return OPRT_OK; }

OPERATE_RET kb_ui_set_volume(int volume)
{
    /* Direct update under the display lock: volume keys are pressed quickly
     * and repeatedly, a UI queue would add latency (and can be blocked by
     * streaming text messages). */
    if (NULL == sg_kb_ui.vol_popup) {
        return OPRT_COM_ERROR;
    }

    lv_vendor_disp_lock();
    __kb_ui_show_volume(volume);
    lv_vendor_disp_unlock();

    return OPRT_OK;
}

#else /* !ENABLE_KB_LCD: stubs so the app links without a display */

OPERATE_RET kb_ui_init(void) { return OPRT_OK; }
OPERATE_RET kb_ui_set_net_status(KB_UI_NET_STATUS_E status) { (void)status; return OPRT_OK; }
KB_UI_NET_STATUS_E kb_ui_get_net_status(void) { return KB_UI_NET_DISCONNECTED; }
OPERATE_RET kb_ui_set_state(const char *state) { (void)state; return OPRT_OK; }
OPERATE_RET kb_ui_set_mode(const char *mode) { (void)mode; return OPRT_OK; }
OPERATE_RET kb_ui_set_user_text(const char *text) { (void)text; return OPRT_OK; }
OPERATE_RET kb_ui_set_assistant_text(const char *text) { (void)text; return OPRT_OK; }
OPERATE_RET kb_ui_append_assistant_text(const char *text) { (void)text; return OPRT_OK; }
OPERATE_RET kb_ui_set_volume(int volume) { (void)volume; return OPRT_OK; }

#endif /* ENABLE_KB_LCD */
