/**
 * @file kb_battery.c
 * @brief Ki-board battery gauge -- ported from the board's own reference
 *        firmware (ki-board-on-tuya/firmware/app/common/src/ak_battery.c and
 *        ak_bat_gauge.c).  Hardware facts are in ki-board-hardware.md §2.2.
 *
 * Hardware:
 *  - P28 = ADC_BAT: BAT -> R9 3M -> tap -> R11 1M -> GND, so the ADC pin sees
 *    roughly VBAT/4.  P28 maps to ADC0 channel 4 on T5AI.
 *    IMPORTANT: the tap is high-impedance and the SARADC input resistance
 *    (~4 MOhm) loads it, so the real ratio is ~1/4.76, not 1/4.  A measured
 *    4.16 V cell produced 875 mV at the tap => cal = 4160/(875*4) = 1.19.
 *    Skipping this calibration makes a full pack read ~3.6 V / ~10 %.
 *  - P38 = CHG_DET_N: ETA6003 pulls it LOW while charging, R8 100K pulls it
 *    HIGH when the charger is off.  Active LOW.
 *
 * Measurement pipeline (per ak_bat_gauge.c):
 *   1. 8 ADC reads, keep the plausible ones (600..1200 mV), sort, drop the
 *      lowest 2 and highest 2, average the middle 4  (trimmed mean).
 *   2. tap mV -> cell mV: x4 divider x 1.19 calibration.
 *   3. reject cell outside 2400..4400 mV (retry once; the first conversion
 *      after boot can settle high).
 *   4. EMA of the cell voltage (shift 3), 3.0..4.2 V linear curve -> percent,
 *      then display hysteresis: percent only falls while discharging, except
 *      a >=15-point upward jump (battery swapped / load step).
 *   5. a charging-state change reseeds the filter (cell voltage steps on
 *      plug/unplug).
 *
 * The status bars (chat + home) are pushed on every accepted sample and on
 * every charger edge, so neither can stay frozen on a stale value.
 */
#include "tal_api.h"

#include "tkl_adc.h"
#include "tkl_gpio.h"

#include "kb_battery.h"

/* SDK wechat status bar (declared here to avoid pulling SDK lvgl headers) */
extern void ai_ui_chat_wechat_set_battery(uint8_t pct, BOOL_T charging);
/* Home page status bar: push updates here too, so the home battery glyph
 * cannot stay frozen on an old value while a sub-page hid its own timer. */
extern void kb_home_battery_updated(void);

/* ---- gauge constants (mirrors ak_bat_gauge.h) ---- */
#define KB_BAT_DIVIDER      4
#define KB_BAT_SAMPLES      8
#define KB_BAT_TRIM         2
#define KB_BAT_CAL_PERMILLE 1190   /* measured: 4.16 V cell -> 875 mV tap */
#define KB_BAT_NODE_MIN_MV  600
#define KB_BAT_NODE_MAX_MV  1200
#define KB_BAT_CELL_MIN_MV  2400
#define KB_BAT_CELL_MAX_MV  4400
#define KB_BAT_EMA_SHIFT    3
#define KB_BAT_RISE_HYST    15

#define KB_BAT_ADC_CH       TUYA_ADC_NUM_0
#define KB_BAT_ADC_CHANNEL  4          /* P28 -> ADC_4 */
#define KB_BAT_CHG_PIN      TUYA_GPIO_NUM_38
#define KB_BAT_POLL_MS      1000       /* charger poll / UI refresh period */
#define KB_BAT_SAMPLE_MS    5000       /* ADC measurement period */
#define KB_BAT_KV_NAME      "kb_bat_pct"

/* Cell mV at 0,10,..,100 %: 3.0 V empty .. 4.2 V full, 120 mV per 10 %. */
static const int32_t s_curve[11] = {
    3000, 3120, 3240, 3360, 3480, 3600, 3720, 3840, 3960, 4080, 4200
};

typedef struct {
    TIMER_ID timer;
    uint32_t ticks;        /* timer callback count, for the 5s ADC cadence */
    BOOL_T seeded;
    BOOL_T charging;
    int32_t ema_mv;        /* smoothed cell voltage */
    int32_t cell_mv;       /* last accepted cell voltage */
    int32_t node_mv;       /* last raw tap voltage */
    uint8_t pct;
    uint8_t chg_pin_raw;   /* raw P38 level, for the edge log */
    uint8_t chg_valid;     /* boot detection already done */
} KB_BATTERY_T;

static KB_BATTERY_T sg_bat = {0};

static TUYA_ADC_BASE_CFG_T sg_adc_cfg = {
    .ch_list.data = 1u << KB_BAT_ADC_CHANNEL,
    .ch_nums      = 1,
    .width        = 12,
    .mode         = TUYA_ADC_CONTINUOUS, /* SINGLE returned 0 mV on T5 */
    .type         = TUYA_ADC_INNER_SAMPLE_VOL,
    .conv_cnt     = 1,
};

/** Trimmed mean of plausible tap samples, or -1 if too few are plausible. */
static int32_t __trimmed_mean(const int32_t *samples, int n)
{
    int32_t v[KB_BAT_SAMPLES];
    int k = 0;

    if (samples == NULL || n <= 0 || n > KB_BAT_SAMPLES) {
        return -1;
    }
    for (int i = 0; i < n; i++) {
        if (samples[i] >= KB_BAT_NODE_MIN_MV && samples[i] <= KB_BAT_NODE_MAX_MV) {
            v[k++] = samples[i];
        }
    }
    if (k < 2 * KB_BAT_TRIM + 1) {
        return -1;
    }
    for (int i = 1; i < k; i++) {          /* insertion sort, k <= 8 */
        int32_t x = v[i];
        int j = i - 1;
        while (j >= 0 && v[j] > x) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = x;
    }
    int32_t sum = 0;
    int cnt = k - 2 * KB_BAT_TRIM;
    for (int i = KB_BAT_TRIM; i < k - KB_BAT_TRIM; i++) {
        sum += v[i];
    }
    return (sum + cnt / 2) / cnt;
}

/** Tap mV -> cell mV: x4 divider x calibration permille (rounded). */
static int32_t __node_to_cell_mv(int32_t node_mv)
{
    return (node_mv * KB_BAT_DIVIDER * KB_BAT_CAL_PERMILLE + 500) / 1000;
}

/** Cell mV -> 0..100 % on the 3.0..4.2 V curve, linear between points. */
static uint8_t __curve_percent(int32_t cell_mv)
{
    if (cell_mv <= s_curve[0]) {
        return 0;
    }
    if (cell_mv >= s_curve[10]) {
        return 100;
    }
    for (int i = 1; i < 11; i++) {
        if (cell_mv < s_curve[i]) {
            int32_t lo = s_curve[i - 1];
            int32_t hi = s_curve[i];
            int32_t base = (i - 1) * 10;
            int32_t frac = ((cell_mv - lo) * 10 + (hi - lo) / 2) / (hi - lo);
            return (uint8_t)(base + frac);
        }
    }
    return 100;
}

/** Feed one cell-voltage sample; reseed on charging-state change. */
static uint8_t __gauge_update(int32_t cell_mv, BOOL_T charging)
{
    if (!sg_bat.seeded || charging != sg_bat.charging) {
        sg_bat.seeded   = TRUE;
        sg_bat.charging = charging;
        sg_bat.ema_mv   = cell_mv;
        sg_bat.pct      = __curve_percent(cell_mv);
        return sg_bat.pct;
    }

    /* A reading far ABOVE the shown level is not load noise (a load only
     * pulls the cell down): battery swapped, or the seed was taken under
     * load. Restart from it instead of creeping up behind the EMA. */
    uint8_t now_p = __curve_percent(cell_mv);
    if (!charging && now_p >= sg_bat.pct + KB_BAT_RISE_HYST) {
        sg_bat.ema_mv = cell_mv;
        sg_bat.pct    = now_p;
        return sg_bat.pct;
    }

    int32_t step = (cell_mv - sg_bat.ema_mv) / (1 << KB_BAT_EMA_SHIFT);
    if (step == 0) {                       /* close in instead of stalling */
        step = (cell_mv > sg_bat.ema_mv) - (cell_mv < sg_bat.ema_mv);
    }
    sg_bat.ema_mv += step;
    uint8_t p = __curve_percent(sg_bat.ema_mv);

    /* Charging: voltage genuinely rises -> follow it both ways.
     * Discharging: prevent the bar from bouncing back up on load relaxation. */
    if (charging || p < sg_bat.pct) {
        sg_bat.pct = p;
    }
    return sg_bat.pct;
}

static int32_t __measure_node_mv(void)
{
    int32_t samples[KB_BAT_SAMPLES];

    for (int i = 0; i < KB_BAT_SAMPLES; i++) {
        int32_t mv = -1;
        if (OPRT_OK != tkl_adc_read_voltage(KB_BAT_ADC_CH, &mv, 1)) {
            mv = -1;
        }
        samples[i] = mv;
    }
    return __trimmed_mean(samples, KB_BAT_SAMPLES);
}

/** Full measurement: sample -> calibrate -> validate -> gauge -> push UI. */
static BOOL_T __read_battery(void)
{
    int32_t node_mv = __measure_node_mv();
    int32_t cell_mv = (node_mv < 0) ? -1 : __node_to_cell_mv(node_mv);

    if (node_mv >= 0 &&
        (cell_mv < KB_BAT_CELL_MIN_MV || cell_mv > KB_BAT_CELL_MAX_MV)) {
        /* First conversion after boot can settle high (1090 mV -> 5.2 V).
         * One retry is enough; a still-impossible value is dropped. */
        node_mv = __measure_node_mv();
        cell_mv = (node_mv < 0) ? -1 : __node_to_cell_mv(node_mv);
    }
    if (node_mv < 0 ||
        cell_mv < KB_BAT_CELL_MIN_MV || cell_mv > KB_BAT_CELL_MAX_MV) {
        PR_WARN("battery: bad sample adc=%ldmV cell=%ldmV, keep %u%%",
                (long)node_mv, (long)cell_mv, (unsigned)sg_bat.pct);
        return FALSE;
    }

    sg_bat.node_mv = node_mv;
    sg_bat.cell_mv = cell_mv;
    __gauge_update(cell_mv, sg_bat.charging);
    tal_kv_set(KB_BAT_KV_NAME, &sg_bat.pct, 1);   /* survive reboot */

    PR_NOTICE("battery: adc=%ldmV cell=%ldmV ema=%ldmV pct=%u%% chg=%d",
              (long)node_mv, (long)cell_mv, (long)sg_bat.ema_mv,
              (unsigned)sg_bat.pct, sg_bat.charging ? 1 : 0);

    ai_ui_chat_wechat_set_battery(sg_bat.pct, sg_bat.charging ? TRUE : FALSE);
    kb_home_battery_updated();
    return TRUE;
}

static BOOL_T __read_charger_pin(void)
{
    TUYA_GPIO_LEVEL_E lv = TUYA_GPIO_LEVEL_HIGH;
    if (OPRT_OK != tkl_gpio_read(KB_BAT_CHG_PIN, &lv)) {
        return FALSE;
    }
    return (lv == TUYA_GPIO_LEVEL_LOW) ? TRUE : FALSE;  /* active low */
}

/** Poll the (cheap) charger pin; on an edge, refresh and reseed the gauge. */
static void __poll_charger(void)
{
    BOOL_T charging = __read_charger_pin();

    if (!sg_bat.chg_valid) {
        sg_bat.chg_valid = 1;
        sg_bat.charging  = charging;
        sg_bat.chg_pin_raw = charging ? 0 : 1;
        PR_NOTICE("battery: charger %s (boot)", charging ? "connected" : "removed");
        return;
    }

    uint8_t raw = charging ? 0 : 1;
    if (raw == sg_bat.chg_pin_raw) {
        return;
    }
    PR_NOTICE("battery: CHG pin edge %d -> %d", sg_bat.chg_pin_raw, raw);
    sg_bat.chg_pin_raw = raw;
    sg_bat.charging    = charging;      /* __gauge_update() reseeds on change */

    /* Refresh immediately: the cell voltage steps when the charger is
     * plugged/unplugged, so take a new sample and push both status bars. */
    __read_battery();
}

static void __timer_cb(TIMER_ID timer_id, void *arg)
{
    (void)timer_id;
    (void)arg;

    __poll_charger();                   /* every 1 s: fast plug/unplug response */
    if (0 == (sg_bat.ticks++ % (KB_BAT_SAMPLE_MS / KB_BAT_POLL_MS))) {
        __read_battery();               /* ADC every 5 s */
    }
}

void kb_battery_init(void)
{
    TUYA_GPIO_BASE_CFG_T chg_cfg = {
        .mode   = TUYA_GPIO_PULLUP,
        .direct = TUYA_GPIO_INPUT,
        .level  = TUYA_GPIO_LEVEL_HIGH,
    };

    /* Restore the last level before the first sample: a fresh flash clears
     * RAM, so without this the bar starts at 0 % and looks empty. */
    uint8_t *buf = NULL;
    size_t len = 0;
    if (OPRT_OK == tal_kv_get(KB_BAT_KV_NAME, &buf, &len) &&
        NULL != buf && len >= 1 && buf[0] <= 100) {
        sg_bat.pct = buf[0];
        PR_NOTICE("battery: restored %u%% from KV", (unsigned)sg_bat.pct);
    }
    if (NULL != buf) {
        tal_kv_free(buf);
    }

    if (OPRT_OK != tkl_gpio_init(KB_BAT_CHG_PIN, &chg_cfg)) {
        PR_ERR("battery: CHG pin init failed");
    }
    if (OPRT_OK != tkl_adc_init(KB_BAT_ADC_CH, &sg_adc_cfg)) {
        PR_ERR("battery: ADC init failed");
    }

    /* Detect the charger synchronously, then take a first sample. */
    __poll_charger();
    for (int i = 0; i < 3; i++) {
        if (__read_battery()) {
            break;
        }
    }

    if (OPRT_OK != tal_sw_timer_create(__timer_cb, NULL, &sg_bat.timer)) {
        return;
    }
    tal_sw_timer_start(sg_bat.timer, KB_BAT_POLL_MS, TAL_TIMER_CYCLE);
}

uint8_t kb_battery_get_percent(void)
{
    return sg_bat.pct;
}

BOOL_T kb_battery_is_charging(void)
{
    return sg_bat.charging ? TRUE : FALSE;
}
