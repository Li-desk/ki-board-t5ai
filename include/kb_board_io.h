/**
 * @file kb_board_io.h
 * @brief Ki-board (T5AI-Core expansion board v0.3) pin map.
 *
 * Pin assignments follow the ki-board-on-tuya project hardware/pinmap v0.3:
 *  - 6 mechanical keys K1..K6 (active low, internal pull-up)
 *  - EC11 rotary encoder A/B/SW
 *  - 7x WS2812 on SPI1_MOSI (level shifted), LED chain power-enable pin
 *  - ST7789P3 240x320 LCD on SPI0 (landscape 320x240), no touch
 * Audio (mic/speaker/codec) and USB-serial are on the T5AI-Core board itself.
 */
#ifndef __KB_BOARD_IO_H__
#define __KB_BOARD_IO_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Keys K1..K6, active low with pull-up.
 * Actual board wiring (verified on hardware, differs from ki-board pinmap):
 *   key1=P24, key2=P26, key3=P23, key4=P32, key5=P27, key6=P25 */
#define KB_KEY1_PIN         TUYA_GPIO_NUM_24
#define KB_KEY2_PIN         TUYA_GPIO_NUM_26
#define KB_KEY3_PIN         TUYA_GPIO_NUM_23
#define KB_KEY4_PIN         TUYA_GPIO_NUM_32
#define KB_KEY5_PIN         TUYA_GPIO_NUM_27 /* hold-to-talk (PTT) */
#define KB_KEY6_PIN         TUYA_GPIO_NUM_25

/* EC11 rotary encoder (A/B wired with external pull-ups + RC filter) */
#define KB_ENC_A_PIN        TUYA_GPIO_NUM_20
#define KB_ENC_B_PIN        TUYA_GPIO_NUM_21
#define KB_ENC_SW_PIN       TUYA_GPIO_NUM_22

/* 7x WS2812 chain: data on SPI1_MOSI, SPI1 SCK/CS/MISO reserved by TKL.
 * SPI1_MOSI = GPIO_4 (board label P4) on T5AI/BK7258. */
#define KB_WS2812_SPI_PORT  TUYA_SPI_NUM_1
#define KB_WS2812_NUM       7     /* on-board LEDs: K1..K6 + encoder ring */
#define KB_PIN_LED_PWR_EN   TUYA_GPIO_NUM_18 /* v0.3.2 LED chain power switch */

/**
 * EXTERNAL WS2812 strip daisy-chained AFTER the 7 on-board LEDs on the same
 * SPI1/P4 data line (that is the wiring the original led-tile-matching demo
 * uses: LED_SPI_PORT = TUYA_SPI_NUM_1, SPI1 MOSI = GPIO_4).
 *
 * WS2812 is a cascade protocol: a frame travels down the whole chain and every
 * pixel consumes its own 24 bits. The firmware previously opened the device
 * with pixel_num = 7, so the 8th pixel onward never received a frame and stayed
 * dark - that is why an external strip did not light up at all.
 *
 * Set this to the real LED count of your strip. Sending MORE pixels than the
 * strip has is harmless (the last LED discards the surplus), so a generous
 * value is safe; sending fewer leaves the tail dark. Set to 0 to disable.
 */
#ifndef KB_STRIP_NUM
#define KB_STRIP_NUM        150
#endif

/* Whole chain length: board LEDs first, then the external strip. */
#define KB_WS2812_TOTAL     (KB_WS2812_NUM + KB_STRIP_NUM)

/* ST7789 LCD on SPI0 */
#define KB_LCD_SPI_PORT     TUYA_SPI_NUM_0
#define KB_LCD_SPI_CLK_HZ   KB_LCD_SPI_CLOCK_HZ
#define KB_LCD_CS_PIN       TUYA_GPIO_NUM_15
#define KB_LCD_SCK_PIN      TUYA_GPIO_NUM_14
#define KB_LCD_MOSI_PIN     TUYA_GPIO_NUM_16
#define KB_LCD_DC_PIN       TUYA_GPIO_NUM_17 /* SPI0_MISO reused as D/C */
#define KB_LCD_RST_PIN      TUYA_GPIO_NUM_6
#define KB_LCD_BL_PIN       TUYA_GPIO_NUM_8  /* backlight, active high */
#define KB_LCD_TE_PIN       TUYA_GPIO_NUM_7  /* must stay high-impedance input */

/* Logical resolution used in landscape orientation (MADCTL 0xA0) */
#define KB_LCD_WIDTH        320
#define KB_LCD_HEIGHT       240

#ifdef __cplusplus
}
#endif

#endif /* __KB_BOARD_IO_H__ */
