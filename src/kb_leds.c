/**
 * @file kb_leds.c
 * @brief Ki-board 7x WS2812 LED effects (SPI1 pixel driver).
 *
 * LED1..LED6 map to keys K1..K6, LED7 is the encoder ring (volume level).
 * Physical chain positions of LED4 and LED5 are swapped on this board
 * (see __leds_logical_to_phys()).
 * Effects driven by a 50ms software timer:
 *  - OFF     : all dark
 *  - NETCFG  : yellow fast blink (provisioning)
 *  - LISTEN  : K5 slot blue breathing (push-to-talk)
 *  - THINK   : cyan slow blink
 *  - SPEAK   : green breathing
 */
#include "tal_api.h"
#include "tkl_gpio.h"

#include "kb_board_io.h"
#include "kb_leds.h"
#include "kb_ai.h"

#if defined(ENABLE_KB_WS2812) && (ENABLE_KB_WS2812 == 1)
#include "tdl_pixel_driver.h"
#include "tdl_pixel_dev_manage.h"
#include "tdl_pixel_color_manage.h"
#include "tdd_pixel_ws2812.h"

#define KB_LEDS_TIMER_MS   50
#define KB_LEDS_MAX_LEVEL  40 /* keep total current reasonable */

typedef enum {
    KB_LED_ST_OFF = 0,
    KB_LED_ST_NETCFG,
    KB_LED_ST_LISTEN,
    KB_LED_ST_THINK,
    KB_LED_ST_SPEAK,
    KB_LED_ST_GAME,
} KB_LED_STATE_E;

typedef struct {
    PIXEL_HANDLE_T  pixel;
    TIMER_ID        timer;
    KB_LED_STATE_E  state;
    uint32_t        tick;
} KB_LEDS_T;

static KB_LEDS_T sg_leds = {0};

/* Game frames. The game tick (LVGL timer) and the LED effect timer (50 ms
 * software timer) run in different contexts, so the frame is double buffered:
 * the writer fills the inactive slot and then stores the index. A single byte
 * store is atomic, so the renderer always sees a complete frame. */
static uint8_t        s_game_buf[2][KB_LEDS_GAME_NUM][3];
static volatile uint8_t s_game_idx;
#if (KB_STRIP_NUM > 0)
static uint8_t        s_strip_buf[2][KB_STRIP_NUM][3];
static volatile uint16_t s_strip_len;
#endif

/* One complete chain frame, built every render and flushed with a single
 * tdl_pixel_set_multi_color() call so the 50 ms timer only locks once. */
static PIXEL_COLOR_T  s_chain[KB_WS2812_TOTAL];

/* The external strip is driven far harder than 7 LEDs could sustain, so cap it
 * separately: 7 * MAX_LEVEL stays the board budget, the strip gets its own. */
#ifndef KB_STRIP_MAX_LEVEL
#define KB_STRIP_MAX_LEVEL  40
#endif

static void __chain_clear(void)
{
    memset(s_chain, 0, sizeof(s_chain));
}

static void __chain_set(uint16_t phys, uint8_t r, uint8_t g, uint8_t b)
{
    if (phys >= KB_WS2812_TOTAL) {
        return;
    }
    s_chain[phys].red   = r;
    s_chain[phys].green = g;
    s_chain[phys].blue  = b;
}

static void __chain_flush(void)
{
    tdl_pixel_set_multi_color(sg_leds.pixel, 0, KB_WS2812_TOTAL, s_chain);
    tdl_pixel_dev_refresh(sg_leds.pixel);
}

/* Logical LED index (0-based, LED1..LED7 = K1..K6 + encoder) -> physical
 * chain position. This board has LED4/LED5 physically swapped. */
static const uint8_t cKB_LED_MAP[KB_WS2812_NUM] = {0, 1, 2, 4, 3, 5, 6};

static uint8_t __leds_logical_to_phys(uint8_t logical_idx)
{
    if (logical_idx >= KB_WS2812_NUM) {
        return logical_idx;
    }
    return cKB_LED_MAP[logical_idx];
}

static void __leds_render(uint32_t tick)
{
    uint8_t breath;

    if (NULL == sg_leds.pixel) {
        return;
    }

    /* Everything is composed into s_chain first, so exactly one multi-colour
     * write + one refresh reaches the wire per tick. The external strip is
     * part of the same chain and is cleared here unless the state fills it. */
    __chain_clear();

    switch (sg_leds.state) {
    case KB_LED_ST_NETCFG:
        /* yellow fast blink on the 7 on-board LEDs (strip stays dark) */
        if ((tick / 2) % 2 == 0) {
            for (int i = 0; i < KB_WS2812_NUM; i++) {
                __chain_set(__leds_logical_to_phys(i),
                            KB_LEDS_MAX_LEVEL, KB_LEDS_MAX_LEVEL, 0);
            }
        }
        break;

    case KB_LED_ST_LISTEN:
        /* blue breathing everywhere, PTT slot solid blue */
        breath = (tick % 20) < 10 ? (uint8_t)(tick % 10) : (uint8_t)(20 - tick % 10);
        for (int i = 0; i < KB_WS2812_NUM; i++) {
            __chain_set(__leds_logical_to_phys(i),
                        0, 0, (uint8_t)(KB_LEDS_MAX_LEVEL * breath / 10));
        }
        __chain_set(__leds_logical_to_phys(4), 0, 0, KB_LEDS_MAX_LEVEL);
        break;

    case KB_LED_ST_THINK:
        /* cyan slow blink */
        if ((tick / 6) % 2 == 0) {
            for (int i = 0; i < KB_WS2812_NUM; i++) {
                __chain_set(__leds_logical_to_phys(i),
                            0, KB_LEDS_MAX_LEVEL / 2, KB_LEDS_MAX_LEVEL / 2);
            }
        }
        break;

    case KB_LED_ST_SPEAK:
        /* green breathing */
        breath = (tick % 20) < 10 ? (uint8_t)(tick % 10) : (uint8_t)(20 - tick % 10);
        for (int i = 0; i < KB_WS2812_NUM; i++) {
            __chain_set(__leds_logical_to_phys(i),
                        0, (uint8_t)(KB_LEDS_MAX_LEVEL * breath / 10), 0);
        }
        break;

    case KB_LED_ST_GAME: {
        /* On-board LEDs mirror the 7-slot frame; the external strip mirrors
         * the full game board. Strip values arrive already scaled by the
         * caller and are only clamped to KB_STRIP_MAX_LEVEL here. */
        const uint8_t (*f)[3] = s_game_buf[s_game_idx];
        for (int i = 0; i < KB_LEDS_GAME_NUM; i++) {
            __chain_set(__leds_logical_to_phys(i),
                        (uint8_t)(f[i][0] * KB_LEDS_MAX_LEVEL / 255),
                        (uint8_t)(f[i][1] * KB_LEDS_MAX_LEVEL / 255),
                        (uint8_t)(f[i][2] * KB_LEDS_MAX_LEVEL / 255));
        }
#if (KB_STRIP_NUM > 0)
        uint16_t n = s_strip_len;
        if (n > KB_STRIP_NUM) {
            n = KB_STRIP_NUM;
        }
        const uint8_t (*sp)[3] = s_strip_buf[s_game_idx];
        for (uint16_t i = 0; i < n; i++) {
            uint8_t r = sp[i][0], g = sp[i][1], b = sp[i][2];
            if (r > KB_STRIP_MAX_LEVEL) r = KB_STRIP_MAX_LEVEL;
            if (g > KB_STRIP_MAX_LEVEL) g = KB_STRIP_MAX_LEVEL;
            if (b > KB_STRIP_MAX_LEVEL) b = KB_STRIP_MAX_LEVEL;
            __chain_set((uint16_t)(KB_WS2812_NUM + i), r, g, b);
        }
#endif
    } break;

    case KB_LED_ST_OFF:
    default:
        /* dark, but keep the encoder ring as a volume level bar (LED7) */
        {
            int vol = kb_ai_get_volume();
            uint8_t level = (uint8_t)(vol * KB_LEDS_MAX_LEVEL / 100);
            __chain_set(__leds_logical_to_phys(6), level, level, level);
        }
        break;
    }

    __chain_flush();
}

static void __leds_timer_cb(TIMER_ID timer_id, void *arg)
{
    sg_leds.tick++;
    __leds_render(sg_leds.tick);
}

OPERATE_RET kb_leds_init(void)
{
    OPERATE_RET rt = OPRT_OK;

    PIXEL_DRIVER_CONFIG_T drv_cfg = {
        .port     = KB_WS2812_SPI_PORT,
        .line_seq = GRB_ORDER,
    };
    TUYA_CALL_ERR_RETURN(tdd_ws2812_driver_register("kb_ws2812", &drv_cfg));

    TUYA_CALL_ERR_RETURN(tdl_pixel_dev_find("kb_ws2812", &sg_leds.pixel));

    /* Open the WHOLE chain: 7 board LEDs followed by the external strip.
     * Opening with only 7 was the bug behind "the external strip never
     * lights up" - the cascade never received a frame past pixel 7. */
    PIXEL_DEV_CONFIG_T dev_cfg = {
        .pixel_num        = KB_WS2812_TOTAL,
        .pixel_resolution = 255,
    };
    TUYA_CALL_ERR_RETURN(tdl_pixel_dev_open(sg_leds.pixel, &dev_cfg));

    PR_NOTICE("kb leds: %d board + %d strip pixels on SPI1/P4",
              KB_WS2812_NUM, KB_STRIP_NUM);

    /* LED chain power-enable (v0.3.2 board; harmless when floating on older ones) */
    tkl_gpio_init(KB_PIN_LED_PWR_EN, &(TUYA_GPIO_BASE_CFG_T){
        .mode   = TUYA_GPIO_PUSH_PULL,
        .direct = TUYA_GPIO_OUTPUT,
        .level  = TUYA_GPIO_LEVEL_HIGH,
    });

    TUYA_CALL_ERR_RETURN(tal_sw_timer_create(__leds_timer_cb, NULL, &sg_leds.timer));
    TUYA_CALL_ERR_RETURN(tal_sw_timer_start(sg_leds.timer, KB_LEDS_TIMER_MS, TAL_TIMER_CYCLE));

    sg_leds.state = KB_LED_ST_OFF;

    PR_DEBUG("kb leds init success");

    return rt;
}

OPERATE_RET kb_leds_set_mode(KB_LED_MODE_E mode)
{
    switch (mode) {
    case KB_LED_MODE_NETCFG:
        sg_leds.state = KB_LED_ST_NETCFG;
        break;
    case KB_LED_MODE_LISTEN:
        sg_leds.state = KB_LED_ST_LISTEN;
        break;
    case KB_LED_MODE_THINK:
        sg_leds.state = KB_LED_ST_THINK;
        break;
    case KB_LED_MODE_SPEAK:
        sg_leds.state = KB_LED_ST_SPEAK;
        break;
    case KB_LED_MODE_OFF:
    default:
        sg_leds.state = KB_LED_ST_OFF;
        break;
    }

    return OPRT_OK;
}

OPERATE_RET kb_leds_game_paint(const uint8_t (*rgb)[3],
                               const uint8_t (*strip)[3], uint16_t strip_num)
{
    if (NULL == rgb) {
        /* Leaving game mode: drop the strip back to dark and let the normal
         * AI/volume indication take over on the next tick. */
        if (KB_LED_ST_GAME == sg_leds.state) {
            sg_leds.state = KB_LED_ST_OFF;
        }
        return OPRT_OK;
    }

    uint8_t next = (uint8_t)(s_game_idx ^ 1u);
    memcpy(s_game_buf[next], rgb, sizeof(s_game_buf[0]));

#if (KB_STRIP_NUM > 0)
    {
        uint16_t n = strip_num;
        if (NULL == strip || n > KB_STRIP_NUM) {
            n = (NULL == strip) ? 0 : KB_STRIP_NUM;
        }
        memset(s_strip_buf[next], 0, sizeof(s_strip_buf[0]));
        if (n) {
            memcpy(s_strip_buf[next], strip, (size_t)n * 3u);
        }
        s_strip_len = n;
    }
#else
    (void)strip;
    (void)strip_num;
#endif

    s_game_idx = next;                 /* atomic single-byte publish */
    sg_leds.state = KB_LED_ST_GAME;

    return OPRT_OK;
}

#else /* !ENABLE_KB_WS2812: stubs */

OPERATE_RET kb_leds_init(void) { return OPRT_OK; }
OPERATE_RET kb_leds_set_mode(KB_LED_MODE_E mode) { return OPRT_OK; }
OPERATE_RET kb_leds_game_paint(const uint8_t (*rgb)[3],
                               const uint8_t (*strip)[3], uint16_t strip_num) { return OPRT_OK; }

#endif /* ENABLE_KB_WS2812 */
