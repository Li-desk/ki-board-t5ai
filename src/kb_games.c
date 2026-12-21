/**
 * @file kb_games.c
 * @brief Ki-board ink-wash game console: 5 mini games (Snake / Breakout /
 *        Tetris / 2048 / Spirit Shot), one shared jade UI.
 *
 * One fullscreen opaque container on lv_layer_top() covers the SDK chat
 * screen (chat UI stays untouched). Encoder press = menu entry, K6 = exit.
 * Key/encoder callbacks hold lv_vendor_disp_lock(); the lv_timer tick runs
 * on the LVGL thread and must not lock.
 */
#include "tal_api.h"

#include "lv_vendor.h"
#include "lvgl.h"
#include "ai_ui_icon_font.h"
#include "ai_audio_player.h"

#include "kb_games.h"
#include "kb_home.h"
#include "kb_game_sfx.h"
#include "kb_leds.h"
#include "kb_board_io.h"    /* KB_STRIP_NUM: external WS2812 strip length */

extern const char *ai_ui_locale_tr(const char *zh, const char *en);

#define GAME_W          240
#define GAME_H          180
#define SNAKE_MAX       64
/* Derive the grid from the framebuffer so collision bounds ALWAYS match what
 * is drawn. The old hardcoded SNAKE_CY=16 left the bottom 20 px of the 180 px
 * canvas visible but lethal -> "there is still space below, why did I die?" */
#define SNAKE_CX        (GAME_W / 10)   /* 24 cells across */
#define SNAKE_CY        (GAME_H / 10)   /* 18 cells down */
#define SNAKE_TICK_MS   165   /* level 1: 165ms/step (slower again per feedback) */
#define SNAKE_FAST_MS   65    /* long-press turbo floor */
#define GOLD_PEARL_MS   7000u /* timed pearl lives longer now the snake is slower */
#define BRICK_ROWS      7     /* 7 rows fill ~60% of the 180px stage */
#define BRICK_COLS      6
#define BRICK_W         36
#define BRICK_H         13
#define BRICK_TOP       14
#define BRICK_PAD_W     44
#define BRICK_PAD_H     6
#define BRICK_TICK_MS   30
#define BRICK_HOLD_STEP 13    /* paddle px per 30ms tick while held (433px/s) */
/* Ball speed in px per 30 ms tick, kept in ONE place so the serve and the
 * paddle bounce stay in sync (~213 px/s vertical at level 1). The swept
 * paddle test below guarantees a fast ball can never tunnel through it.
 * Harder tune: the multi-ball/fire/laser powers made boards too easy. */
#define BRICK_BALL_VY       6.4f
#define BRICK_BALL_VY_LV    0.50f   /* extra per level */
#define BRICK_BALL_VX       4.2f
#define BRICK_BALL_VX_LV    0.50f
#define BRICK_BALL_ENGLISH  4.8f   /* paddle bounce side-spin */
/* Arkanoid-style power-ups, researched from the classic set:
 * multi-ball (M) / wide paddle (W) / fire ball (F) / twin laser (L). */
#define BRICK_BALLS     3     /* multi-ball capsule: up to 3 balls at once */
#define BRICK_PW_M      0     /* capsule kind: split into 3 balls */
#define BRICK_PW_WIDE   1     /* capsule kind: wide paddle 10 s */
#define BRICK_PW_FIRE   2     /* capsule kind: piercing fire ball 8 s */
#define BRICK_PW_LASER  3     /* capsule kind: twin laser cannon 8 s */
#define BRICK_BOMB      4     /* br_bricks value: bomb brick, chains 3x3 */
#define BRICK_FIRE_MS   8000u /* fire-ball duration */
#define BRICK_LASER_MS  8000u /* laser cannon duration */
#define BRICK_LASER_EVERY 8   /* hold K1: one laser volley every 8 ticks */
/* ONE shared speed for EVERY dropped / drifting pickup in all games,
 * 3 px per 30 ms tick (~100 px/s). Integer so the flappy bubble (int x)
 * moves at exactly the same rate as the two falling capsules. */
#define PW_FALL_STEP    3.0f
#define SH_TICK_MS      30
#define SH_HOLD_STEP    9     /* plane x px per 30ms tick while held (300px/s) */
#define SH_HOLD_STEP_Y  7     /* plane y px per 30ms tick while held */
#define SH_BULLETS      80    /* 7-way x ~10 waves in flight -> no empty slots */
#define SH_FIRE_TICKS   3     /* long-press auto-fire: every 3 ticks (90ms) */
#define SH_BULLET_VY    6.0f  /* faster bolts clear the pool sooner */
#define SH_SPAWN_BASE   30    /* ticks between enemies at level 1 (0.9 s) */
#define SH_SPAWN_LV     3     /* -3 ticks per level */
#define SH_SPAWN_MIN    12
#define SH_SPREAD_MAX   3     /* pickup levels: 3 -> 5 -> 7 way fire */
#define SH_ENEMIES      7     /* room for the faster spawn cadence */
/* LED tile matching (1D Zuma): a vertical "light strip" of LD_CELLS slots.
 * Falling blocks march down toward slot 0; the player fires red/green/blue
 * bullets upward from slot 0. Same-colour contact clears both (combo),
 * wrong colour costs a life. 3 combo = +1 life, 9 combo = purple laser. */
#define LD_CELLS        72    /* virtual LED positions: 0 bottom, 71 top */
#define LD_MAX_FALL     8     /* max falling blocks in flight */
#define LD_MAX_SHOT     8     /* max player bullets in flight */
#define LD_FALL_BASE    3     /* ticks per cell at level 1 (3*30ms=90ms) */
#define LD_SPAWN_BASE   10
#define LD_LIVES_INIT   3
#define LD_LIVES_MAX    8     /* reaching 8 lives = victory */
#define LD_SEQ_LEN      16
#define LD_TICK_MS      30
#define LD_LASER_C3     3     /* 3 combo -> +1 life */
#define LD_LASER_C9     9     /* 9 combo -> purple laser sweep */
#define MENU_ITEMS      4
#define FX_MAX          8     /* short-lived on-screen feedback particles */
#define FX_STAR         0     /* snake: pearl eaten */
#define FX_CHIP         1     /* brick: brick shattered */
#define FX_BUBBLE       2     /* legacy particle slot, unused */
#define FX_BOOM         3     /* shooter: enemy destroyed */
#define FX_RING         4     /* golden ring: pickup / cleared bonus */
#define GAME_MAX_LEVEL  8     /* shared level cap: easy -> hard */
#define BRICK_WIN_LEVEL 5     /* clear this many boards to win */

/* game direction keys (kb_input key index: K1..K6 = 0..5) */
#define GK_UP           1   /* K2 */
#define GK_DOWN         4   /* K5 */
#define GK_LEFT         3   /* K4 */
#define GK_RIGHT        5   /* K6 */
#define GK_ACTION       0   /* K1: start / serve / fire / flap */
#define GK_PAUSE        2   /* K3: universal pause / resume (chat: volume -) */

#define C565(r, g, b)   ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))

typedef enum {
    GAMES_STATE_CHAT = 0,
    GAMES_STATE_MENU,
    GAMES_STATE_SNAKE,
    GAMES_STATE_BRICK,
    /* slot 4/5 (Tank=Sokoban, Flappy=Connect Four) were removed; keep the
     * SHOOTER value at 6 so its "kb_best%d" KV key stays compatible. */
    GAMES_STATE_SHOOTER = 6,
    GAMES_STATE_LED = 7,      /* LED tile matching (1D Zuma) */
} GAMES_STATE_E;

typedef struct {
    lv_obj_t   *root, *menu_box, *menu_item[MENU_ITEMS], *menu_dot[MENU_ITEMS];
    lv_obj_t   *menu_caption, *menu_sub, *menu_hint;  /* retexted on locale change */
    lv_obj_t   *game_box, *title, *score, *canvas, *overlay;
    lv_obj_t   *overlay_title, *overlay_score, *overlay_btn[2];
    lv_obj_t   *level_banner;     /* "第 N 关" pill container */
    lv_obj_t   *level_banner_label; /* the actual lv_label inside the pill */
    lv_obj_t   *pause_banner;     /* "已暂停" pill container */
    lv_obj_t   *pause_banner_label; /* the actual lv_label inside the pill */
    lv_timer_t *tick;
    uint8_t    *cbuf;
    GAMES_STATE_E state;
    int         menu_sel;
    uint8_t     level, level_flash;   /* shared level 1..8, banner countdown */
    /* snake */
    uint8_t snk_x[SNAKE_MAX], snk_y[SNAKE_MAX], snk_len, snk_dir;
    uint8_t snk_move_dir;        /* direction of the LAST actual grid move */
    uint8_t snk_food_x, snk_food_y, snk_over, snk_paused;
    int     snk_score;
    uint8_t snk_pearls;          /* pearls eaten (level ups, combo-safe) */
    uint8_t snk_head_pop;        /* frames of squash & stretch after eating */
    /* breakout */
    float   br_x[BRICK_BALLS], br_y[BRICK_BALLS];
    float   br_vx[BRICK_BALLS], br_vy[BRICK_BALLS];
    uint8_t br_bo[BRICK_BALLS];       /* ball in play */
    int     br_pad_x;
    uint8_t br_bricks[BRICK_ROWS][BRICK_COLS];  /* 0 = gone, else hit points left */
    uint8_t br_over;    /* 0 playing, 1 lost, 2 won */
    uint8_t br_paused;
    int     br_score;
    /* spirit shot (shooter) */
    int      sh_x, sh_y, sh_score, sh_life, sh_spawn;
    float    sh_bx[SH_BULLETS], sh_by[SH_BULLETS];
    float    sh_ex[SH_ENEMIES], sh_ey[SH_ENEMIES];
    uint8_t  sh_bo[SH_BULLETS], sh_eo[SH_ENEMIES];
    uint8_t  sh_etype[SH_ENEMIES], sh_ehp[SH_ENEMIES];  /* monster kind / hp */
    uint8_t  sh_over, sh_paused, sh_kills;
    uint16_t sh_phase;
    uint8_t  key_held[6];         /* live hold state for auto-repeat */
    uint16_t anim_phase;          /* shared backdrop animation counter */
    uint32_t rnd;

    /* ---- shared combo + sound effects (ms timestamps from lv_tick_get) ----
     * Volume is NOT set here: ai_chat_init() already set the single global
     * hardware gain (default 70, KV persisted). ai_audio_play_data() uses
     * exactly that gain, so game SFX match the chat volume automatically. */
    uint32_t combo_last_ms;
    uint32_t sfx_last_ms;
    uint8_t  combo;               /* 1..3, score multiplier */
    /* snake: timed golden pearl (risk / reward, Arkanoid-style greed) */
    uint8_t  snk_gold_x, snk_gold_y, snk_gold_on;
    uint32_t snk_gold_ms;
    uint32_t snk_gold_next_ms;
    /* breakout: falling capsules -> multi-ball / wide / fire / laser */
    float    br_pw_x, br_pw_y;
    uint8_t  br_pw_on, br_pw_kind;
    uint32_t br_wide_ms, br_fire_ms, br_laser_ms;
    int      br_ly[2];                /* twin laser beam y */
    uint8_t  br_laser_on[2];
    /* shooter: kill-dropped capsule (spread-shot OR shield) */
    float    sh_pw_x, sh_pw_y;
    uint8_t  sh_pw_on, sh_pw_kind;  /* 0 = spread shot, 1 = shield */
    uint8_t  sh_shield;              /* absorbs one leaked enemy */
    uint16_t sh_spread;           /* ticks of enhanced fire remaining */
    uint8_t  sh_spread_lv;        /* 0 none, 1=3way, 2=5way, 3=7way (stacks) */
    /* LED tile matching (1D Zuma) */
    uint8_t  ld_fall_on[LD_MAX_FALL], ld_fall_color[LD_MAX_FALL];
    uint8_t  ld_fall_speed[LD_MAX_FALL], ld_fall_tc[LD_MAX_FALL];
    int      ld_fall_pos[LD_MAX_FALL], ld_fall_prev[LD_MAX_FALL];
    uint8_t  ld_shot_on[LD_MAX_SHOT], ld_shot_color[LD_MAX_SHOT];
    uint8_t  ld_shot_tc[LD_MAX_SHOT];
    int      ld_shot_pos[LD_MAX_SHOT], ld_shot_prev[LD_MAX_SHOT];
    uint8_t  ld_sel_color;        /* currently selected colour to fire (1..3) */
    int      ld_combo, ld_lives, ld_seq, ld_score;
    uint8_t  ld_laser, ld_laser_spawn_ctr, ld_laser_fired;  /* laser sequence */
    uint8_t  ld_over, ld_paused;  /* 0 playing, 1 over, 2 won */

    /* ---- short-lived, game-specific screen feedback ("game juice").
     * Each game spawns its own kind: star / brick chip / bubble / boom /
     * ring, so the effect matches what just happened on screen. ---- */
    struct { uint8_t on, kind, life; int x, y; } fx[FX_MAX];
} KB_GAMES_T;

static KB_GAMES_T sg_g;

#define GAME_TR(zh, en) ai_ui_locale_tr((zh), (en))
static const char *__game_name(int i)
{
    switch (i) {
    case 0: return GAME_TR("贪吃蛇", "Snake");
    case 1: return GAME_TR("打砖块", "Breakout");
    case 2: return GAME_TR("飞机射击", "Spirit Shot");
    default: return GAME_TR("灯带消消乐", "LED Match");  /* menu slot 3 */
    }
}

/** Map a running game state back to its menu index (0..MENU_ITEMS-1).
 *  Cannot use state-2 any more: SHOOTER stays at enum value 6 for the
 *  best-score KV key, but is menu slot 2. */
static int __state_to_menu(GAMES_STATE_E st)
{
    switch (st) {
    case GAMES_STATE_SNAKE:   return 0;
    case GAMES_STATE_BRICK:   return 1;
    case GAMES_STATE_SHOOTER: return 2;
    case GAMES_STATE_LED:     return 3;
    default:                  return 0;
    }
}

/** 4-way die (0..3), kept for the few places that want a 4-way choice. */
static uint8_t __rnd(void)
{
    sg_g.rnd = sg_g.rnd * 1664525u + 1013904223u;
    return (uint8_t)((sg_g.rnd >> 16) & 0x3);
}

/** Full 8-bit draw (0..255). __rnd() only returns 0..3, so using it for a
 *  percentage or a coordinate is badly biased: __rnd() % 40 is a 25% chance
 *  (not 2.5%) and __rnd() % 24 can never exceed 3. Anything that needs a
 *  real range MUST use this helper. */
static uint8_t __rnd8(void)
{
    sg_g.rnd = sg_g.rnd * 1664525u + 1013904223u;
    return (uint8_t)((sg_g.rnd >> 16) & 0xFF);
}

/* ---------------- canvas helpers (direct RGB565 buffer) ---------------- */

static inline void __px(uint16_t *fb, int x, int y, uint16_t c)
{
    if (x >= 0 && x < GAME_W && y >= 0 && y < GAME_H) {
        fb[y * GAME_W + x] = c;
    }
}

static void __rect(uint16_t *fb, int x, int y, int w, int h, uint16_t c)
{
    for (int j = y; j < y + h; j++) {
        for (int i = x; i < x + w; i++) {
            __px(fb, i, j, c);
        }
    }
}

/** Filled rectangle with 2px cut corners (lightweight pixel rounding). */
static void __rrect(uint16_t *fb, int x, int y, int w, int h, uint16_t c)
{
    for (int j = 0; j < h; j++) {
        int inset = (j == 0 || j == h - 1) ? 2 : ((j == 1 || j == h - 2) ? 1 : 0);
        __rect(fb, x + inset, y + j, w - 2 * inset, 1, c);
    }
}

/** Filled circle. */
static void __disc(uint16_t *fb, int cx, int cy, int r, uint16_t c)
{
    for (int j = -r; j <= r; j++) {
        for (int i = -r; i <= r; i++) {
            if (i * i + j * j <= r * r) {
                __px(fb, cx + i, cy + j, c);
            }
        }
    }
}

/** Lighten an RGB colour toward white by pct%. */
static uint16_t __lighten(uint8_t r, uint8_t g, uint8_t b, int pct)
{
    return C565(r + (255 - r) * pct / 100,
                g + (255 - g) * pct / 100,
                b + (255 - b) * pct / 100);
}

/** Darken an RGB colour to pct% of its brightness. */
static uint16_t __shade(uint8_t r, uint8_t g, uint8_t b, int pct)
{
    return C565(r * pct / 100, g * pct / 100, b * pct / 100);
}

/**
 * Ink-wash jade backdrop for the land games: pale celadon gradient sky,
 * sun halo, two layers of distant peaks, drifting mist, cloud sea and
 * slowly falling petals. water=1 uses the dedicated underwater scene.
 */
static void __ink_bg(uint16_t *fb, int water, uint16_t phase)
{
    (void)water;   /* tank battle shares this ink-wash stage backdrop */
    for (int y = 0; y < GAME_H; y++) {
        int t = y * 100 / GAME_H;
        uint16_t c = C565(230 - t * 55 / 100, 246 - t * 40 / 100,
                          232 - t * 48 / 100);
        for (int x = 0; x < GAME_W; x++) {
            fb[y * GAME_W + x] = c;
        }
    }

    /* sun / moon halo */
    __disc(fb, 198, 30, 20, C565(255, 244, 206));
    __disc(fb, 198, 30, 13, C565(255, 250, 228));
    __disc(fb, 198, 30, 7,  C565(255, 253, 240));

    /* two layers of distant mountains (soft triangular silhouettes) */
    for (int x = 0; x < GAME_W; x++) {
        int h1 = 40 + (((x / 24) & 1) ? (x % 24) : (24 - x % 24)) * 22 / 24;
        for (int y = 116 - h1; y < 116; y++) {
            __px(fb, x, y, C565(180, 216, 204));
        }
        int h2 = 24 + (((x / 18 + 1) & 1) ? (x % 18) : (18 - x % 18)) * 16 / 18;
        for (int y = 142 - h2; y < 142; y++) {
            __px(fb, x, y, C565(148, 200, 188));
        }
    }

    /* drifting mist bands */
    for (int i = 0; i < 3; i++) {
        int my = 96 + i * 34;
        for (int x = 0; x < GAME_W; x++) {
            if (((x + i * 17) / 28) & 1) {
                __px(fb, x, my, C565(242, 251, 245));
                __px(fb, x, my + 1, C565(226, 242, 232));
            }
        }
    }

    /* cloud sea at the bottom */
    for (int y = GAME_H - 26; y < GAME_H; y++) {
        for (int x = 0; x < GAME_W; x++) {
            __px(fb, x, y, C565(206, 232, 220));
        }
    }

    /* falling petals */
    for (int i = 0; i < 8; i++) {
        int px = (i * 47 + 13) % GAME_W;
        int py = (i * 29 + phase / 2) % GAME_H;
        __px(fb, px, py, C565(246, 186, 196));
        __px(fb, px + 1, py, C565(250, 210, 216));
    }

    /* thin gold / jade frame */
    __rect(fb, 0, 0, GAME_W, 1, C565(198, 166, 96));
    __rect(fb, 0, GAME_H - 1, GAME_W, 1, C565(96, 158, 142));
}

/* ---------------- shared widgets ---------------- */

/* ---- Game sound effects -------------------------------------------------
 * Volume: the board has ONE global hardware gain, set by ai_chat_init()
 * from KV (default 70). ai_audio_play_data() goes through that same gain,
 * so every game SFX matches the chat / TTS volume automatically; no
 * separate control.
 *
 * Arcade feedback research: reward cues should be bright / high frequency,
 * collisions low and damped, and each ACTION needs its own timbre instead
 * of one shared "beep". ALL cues are synthesised here as 16 kHz / 16-bit /
 * mono WAV (the WAV decoder is compiled in) and handed to
 * ai_audio_play_data(AI_AUDIO_CODEC_WAV, ...). None of them borrow the
 * SDK alert voice pack: its clips are spoken system prompts ("network
 * failed, retry" / "I'm here"), which made no sense as game feedback.
 * Clips stay <= 125 ms and are throttled so they never starve the LVGL
 * frame or cut a TTS reply.
 */
#define SFX_SCORE   0   /* bright ding (pipe passed / menu) */
#define SFX_FAIL    1   /* low falling buzz (game over / lost) */
#define SFX_ACTION  2   /* short blip (serve / menu) */
#define SFX_LEVEL   3   /* rising sweep (win / level up) */
#define SFX_EAT     4   /* gulp: snake pearl */
#define SFX_SHOOT   5   /* laser zap */
#define SFX_HIT     6   /* crack / explosion (brick, monster) */
#define SFX_FLAP    7   /* wing whoosh */
#define SFX_PICKUP  8   /* rising reward sweep */
#define SFX_KINDS   9

#define SFX_HZ      16000
#define SFX_SAMPLES 2000                     /* 125 ms max */
#define SFX_WAV_SZ  (44 + SFX_SAMPLES * 2)
/* one buffer per cue: the audio thread reads it while the next cue may be
 * triggered, so sharing a single scratch buffer would corrupt playback */
static uint8_t  s_sfx_wav[SFX_KINDS][SFX_WAV_SZ];
static uint16_t s_sfx_len[SFX_KINDS];        /* 0 = not generated yet */

static void __wav16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void __wav32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/** Build one tiny PCM clip. f0->f1 Hz sweep; wave 0 triangle/1 square/2 noise. */
static void __sfx_build(int kind, uint16_t f0, uint16_t f1,
                        uint16_t ms, uint8_t wave, uint8_t vol)
{
    uint32_t n = (uint32_t)SFX_HZ * ms / 1000u;
    if (n > SFX_SAMPLES) {
        n = SFX_SAMPLES;
    }
    if (n < 64) {
        return;
    }
    uint32_t dlen = n * 2u;
    uint8_t *w = s_sfx_wav[kind];
    memcpy(w,      "RIFF", 4);
    __wav32(w + 4, 36u + dlen);
    memcpy(w + 8,  "WAVEfmt ", 8);
    __wav32(w + 16, 16u);
    __wav16(w + 20, 1u);                    /* PCM */
    __wav16(w + 22, 1u);                    /* mono */
    __wav32(w + 24, SFX_HZ);
    __wav32(w + 28, SFX_HZ * 2u);
    __wav16(w + 32, 2u);
    __wav16(w + 34, 16u);
    memcpy(w + 36, "data", 4);
    __wav32(w + 40, dlen);

    uint32_t phase = 0;
    uint32_t atk = n / 12u + 1u;
    uint32_t dec = n / 3u + 1u;
    for (uint32_t i = 0; i < n; i++) {
        int32_t f = (int32_t)f0 +
                    ((int32_t)f1 - (int32_t)f0) * (int32_t)i / (int32_t)n;
        if (f < 40) {
            f = 40;
        }
        phase += (uint32_t)f * 4096u / 1000u;   /* 65536 / 16000 = 4.096 */
        uint16_t p = (uint16_t)((phase & 0xFFFFu) >> 8);
        int32_t s;
        if (2u == wave) {
            uint32_t h = phase ^ ((uint32_t)i * 2654435761u);
            h ^= h >> 13;
            h *= 1274126177u;
            h ^= h >> 16;
            s = (int32_t)(h % 16000u) - 8000;
        } else if (1u == wave) {
            s = (p < 128u) ? 8000 : -8000;
        } else {
            s = (p < 128u) ? (int32_t)p * 125 - 8000
                           : (int32_t)(255u - p) * 125 - 8000;
        }
        uint32_t env = 100u;
        if (i < atk) {
            env = i * 100u / atk;
        } else if (i > n - dec) {
            env = (n - i) * 100u / dec;
        }
        int32_t v = s * (int32_t)vol / 100 * (int32_t)env / 100;
        if (v > 32000)  v = 32000;
        if (v < -32000) v = -32000;
        __wav16(w + 44u + i * 2u, (uint16_t)(int16_t)v);
    }
    s_sfx_len[kind] = (uint16_t)(44u + dlen);
}

static void __sfx(int kind)
{
    if (kind < 0 || kind >= SFX_KINDS) {
        return;
    }
    uint32_t now = lv_tick_get();
    uint32_t gap = (SFX_SHOOT == kind) ? 85u
                 : (SFX_FLAP == kind) ? 110u
                 : (SFX_FAIL == kind || SFX_LEVEL == kind) ? 140u
                 : 150u;
    if ((uint32_t)(now - sg_g.sfx_last_ms) < gap) {
        return;
    }
    sg_g.sfx_last_ms = now;

    if (0 == s_sfx_len[kind]) {
        switch (kind) {
        case SFX_SCORE:  __sfx_build(kind, 1180, 1560, 70, 0, 62); break;
        case SFX_FAIL:   __sfx_build(kind,  880,  150, 125, 1, 55); break;
        case SFX_ACTION: __sfx_build(kind,  880,  880, 45, 0, 45); break;
        case SFX_LEVEL:  __sfx_build(kind,  520, 1560, 125, 0, 62); break;
        case SFX_EAT:    __sfx_build(kind,  420,  860, 70, 0, 60); break;
        case SFX_SHOOT:  __sfx_build(kind, 1250,  520, 55, 1, 42); break;
        case SFX_HIT:    __sfx_build(kind,  210,   90, 70, 2, 55); break;
        case SFX_FLAP:   __sfx_build(kind,  300,  680, 55, 0, 38); break;
        case SFX_PICKUP: __sfx_build(kind,  760, 1620, 75, 0, 66); break;
        default: break;
        }
    }
    if (s_sfx_len[kind]) {
        ai_audio_play_data(AI_AUDIO_CODEC_WAV, s_sfx_wav[kind], s_sfx_len[kind]);
    }
}

/* ---- per-game screen feedback ("game juice") ----------------------------
 * Short-lived particles whose SHAPE matches the action: a golden sparkle
 * for a snake pearl, chips for a shattered brick, rising bubbles for a
 * a cannon hit, an expanding burst for a destroyed monster, and a ring
 * for a cleared pipe. Instant, game-specific feedback instead of one
 * generic flash for all games.
 */
static void __fx_spawn(int x, int y, int kind)
{
    for (int i = 0; i < FX_MAX; i++) {
        if (!sg_g.fx[i].on) {
            sg_g.fx[i].on   = 1;
            sg_g.fx[i].kind = (uint8_t)kind;
            sg_g.fx[i].life = 14;
            sg_g.fx[i].x    = x;
            sg_g.fx[i].y    = y;
            return;
        }
    }
}

static void __fx_tick(void)
{
    for (int i = 0; i < FX_MAX; i++) {
        if (sg_g.fx[i].on && --sg_g.fx[i].life == 0) {
            sg_g.fx[i].on = 0;
        }
    }
}

static void __fx_draw(uint16_t *fb)
{
    for (int i = 0; i < FX_MAX; i++) {
        if (!sg_g.fx[i].on) {
            continue;
        }
        int x = sg_g.fx[i].x, y = sg_g.fx[i].y;
        int r = 2 + (14 - (int)sg_g.fx[i].life) / 3;
        switch (sg_g.fx[i].kind) {
        case FX_STAR:      /* 4-point golden sparkle */
            __px(fb, x, y, C565(255, 246, 190));
            __px(fb, x - r, y, C565(255, 226, 130));
            __px(fb, x + r, y, C565(255, 226, 130));
            __px(fb, x, y - r, C565(255, 226, 130));
            __px(fb, x, y + r, C565(255, 226, 130));
            break;
        case FX_CHIP:      /* brick shards */
            __rect(fb, x - r, y - r / 2, 3, 2, C565(240, 200, 150));
            __rect(fb, x + r - 1, y + 1, 2, 2, C565(190, 130, 100));
            __rect(fb, x - 1, y + r, 3, 2, C565(250, 226, 180));
            break;
        case FX_BUBBLE:    /* rising bubbles */
            __disc(fb, x - r / 2, y - r, 2, C565(200, 240, 250));
            __disc(fb, x + r / 2, y - r / 2, 2, C565(230, 250, 255));
            __px(fb, x - r / 2 - 1, y - r - 1, C565(255, 255, 255));
            break;
        case FX_BOOM:      /* expanding burst */
            __disc(fb, x, y, r, C565(250, 170, 70));
            if (r > 1) {
                __disc(fb, x, y, r - 1, C565(255, 226, 140));
            }
            break;
        case FX_RING:      /* golden ring for a cleared pipe */
            for (int k = -r; k <= r; k += 2) {
                __px(fb, x + k, y - r, C565(255, 226, 130));
                __px(fb, x + k, y + r, C565(255, 226, 130));
                __px(fb, x - r, y + k, C565(255, 226, 130));
                __px(fb, x + r, y + k, C565(255, 226, 130));
            }
            break;
        default:
            break;
        }
    }
}

/* ---- universal pause (K3) ------------------------------------------------ */
static void __score_set(const char *txt);
static void __hud(int score, const char *extra);

static void __pause_banner(int show)
{
    if (!sg_g.pause_banner) {
        return;
    }
    if (show) {
        lv_obj_clear_flag(sg_g.pause_banner, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(sg_g.pause_banner);
    } else {
        lv_obj_add_flag(sg_g.pause_banner, LV_OBJ_FLAG_HIDDEN);
    }
}

static void __games_toggle_pause(void)
{
    uint8_t *p = NULL;
    int score = 0;
    const char *extra = NULL;
    char ex[24];

    switch (sg_g.state) {
    case GAMES_STATE_SNAKE:
        p = &sg_g.snk_paused;  score = sg_g.snk_score;
        break;
    case GAMES_STATE_BRICK:
        p = &sg_g.br_paused;   score = sg_g.br_score;
        extra = (sg_g.br_bo[0] || sg_g.br_bo[1] || sg_g.br_bo[2])
                ? NULL : "发球";
        break;
    case GAMES_STATE_SHOOTER:
        p = &sg_g.sh_paused;   score = sg_g.sh_score;
        if (sg_g.sh_spread_lv) {
            snprintf(ex, sizeof(ex), "%d命 散弹x%d%s", sg_g.sh_life,
                     2 * (int)sg_g.sh_spread_lv + 1,
                     sg_g.sh_shield ? " 盾" : "");
        } else {
            snprintf(ex, sizeof(ex), "%d命%s", sg_g.sh_life,
                     sg_g.sh_shield ? " 盾" : "");
        }
        extra = ex;
        break;
    case GAMES_STATE_LED:
        p = &sg_g.ld_paused;   score = sg_g.ld_score;
        snprintf(ex, sizeof(ex), "%d命 %d连", sg_g.ld_lives, sg_g.ld_combo);
        extra = ex;
        break;
    default:
        return;
    }
    *p = (uint8_t)!(*p);
    memset(sg_g.key_held, 0, sizeof(sg_g.key_held));
    if (*p) {
        __score_set("已暂停 · K3继续");
        __pause_banner(1);
    } else {
        __pause_banner(0);
        __hud(score, extra);
    }
    __sfx(SFX_ACTION);
}

static void __overlay_hide(void)
{
    if (sg_g.overlay) {
        lv_obj_add_flag(sg_g.overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * @brief Show the result panel with two key-bound buttons:
 *        K1 = continue (restart), K6 = back to menu.
 */
/** Per-game best score, kept in KV so "one more run" has a target that
 *  survives reboot/flash. Research: an achievement must leave a visible
 *  echo, otherwise the player has no reason to replay. */
static uint32_t __best_score_get(void)
{
    char key[16];
    uint8_t *buf = NULL;
    size_t len = 0;
    uint32_t best = 0;
    snprintf(key, sizeof(key), "kb_best%d", (int)sg_g.state);
    if (OPRT_OK == tal_kv_get(key, &buf, &len) && NULL != buf && len >= 4) {
        memcpy(&best, buf, 4);
    }
    if (NULL != buf) {
        tal_kv_free(buf);
    }
    return best;
}

static void __best_score_set(uint32_t best)
{
    char key[16];
    snprintf(key, sizeof(key), "kb_best%d", (int)sg_g.state);
    tal_kv_set(key, (const uint8_t *)&best, 4);
}

static void __overlay_result(const char *title, int score)
{
    char buf[48];
    uint32_t best = __best_score_get();
    uint8_t record = (score > 0 && (uint32_t)score > best);
    if (record) {
        best = (uint32_t)score;
        __best_score_set(best);
    }

    if (NULL == sg_g.overlay) {
        return;
    }
    PR_NOTICE("games: result \"%s\" score=%d level=%d", title, score, sg_g.level);
    /* "WIN" only exists in the English label; the Chinese labels use 赢/通关,
     * so match both, otherwise a Chinese win would play the failure cue. */
    uint8_t won = (strstr(title, "WIN") || strstr(title, "赢") ||
                   strstr(title, "通关")) ? 1 : 0;
    __sfx(won ? SFX_LEVEL : SFX_FAIL);
    /* retire the level-up / pause banners before showing the result card */
    sg_g.level_flash = 0;
    __pause_banner(0);
    if (sg_g.level_banner) {
        lv_obj_add_flag(sg_g.level_banner, LV_OBJ_FLAG_HIDDEN);
    }
    if (sg_g.overlay_title) {
        lv_label_set_text(sg_g.overlay_title, title);
        uint32_t c = 0xC0563E;
        if (won) {
            c = 0x2E9E86;
        }
        lv_obj_set_style_text_color(sg_g.overlay_title, lv_color_hex(c), 0);
    }
    if (sg_g.overlay_score) {
        snprintf(buf, sizeof(buf), "得分 %d  第%d关\n%s%u",
                 score, sg_g.level, record ? "★新纪录 最佳 " : "最佳 ", best);
        lv_label_set_text(sg_g.overlay_score, buf);
    }
    lv_obj_clear_flag(sg_g.overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(sg_g.overlay);
}

static void __score_set(const char *txt)
{
    if (sg_g.score) {
        lv_label_set_text(sg_g.score, txt);
    }
}

/* ---------------- shared level system ---------------- */

/** Reset the level when a game (re)starts. */
static void __level_reset(void)
{
    sg_g.level = 1;
    sg_g.level_flash = 0;
    sg_g.combo = 1;
    sg_g.combo_last_ms = 0;
    if (sg_g.level_banner) {
        lv_obj_add_flag(sg_g.level_banner, LV_OBJ_FLAG_HIDDEN);
    }
}

/** HUD: level + score + optional short suffix ("3命" / "发球" ...). */
static void __hud(int score, const char *extra)
{
    char buf[64];
    char cb[8] = "";
    if (sg_g.combo > 1) {
        /* "连x3" instead of a bare "x3": the shooter also shows "散弹x3",
         * and two bare x3 side by side read as duplicated text. */
        snprintf(cb, sizeof(cb), " 连x%d", sg_g.combo);
    }
    if (extra && extra[0]) {
        snprintf(buf, sizeof(buf), "第%d关 %d分 %s%s", sg_g.level, score, extra, cb);
    } else {
        snprintf(buf, sizeof(buf), "第%d关 %d分%s", sg_g.level, score, cb);
    }
    __score_set(buf);
}

/**
 * Register a scoring hit. Hits chained within 2.2 s build a x1..x3 combo,
 * turning a sequence of quick, skilful actions into a real reward instead
 * of a flat score. Used by all games.
 */
static void __score_hit(int *score, int base, const char *extra)
{
    uint32_t now = lv_tick_get();
    if ((uint32_t)(now - sg_g.combo_last_ms) < 2200u) {
        if (sg_g.combo < 3) {
            sg_g.combo++;
        }
    } else {
        sg_g.combo = 1;
    }
    sg_g.combo_last_ms = now;
    *score += base * sg_g.combo;
    __hud(*score, extra);
    /* each game gets the cue that fits its own action */
    switch (sg_g.state) {
    case GAMES_STATE_SNAKE:   __sfx(SFX_EAT);   break;   /* gulp */
    case GAMES_STATE_BRICK:   __sfx(SFX_HIT);   break;   /* brick crack */
    case GAMES_STATE_SHOOTER: __sfx(SFX_HIT);   break;   /* hit burst */
    default:                  __sfx(SFX_SCORE); break;
    }
}

/** Advance one level and flash the banner. Called from the LVGL tick thread. */
static void __level_up(void)
{
    if (sg_g.level < GAME_MAX_LEVEL) {
        sg_g.level++;
    }
    PR_NOTICE("games: level up -> %d", sg_g.level);
    __sfx(SFX_LEVEL);
    /* snake ticks at 165 ms, the others at 30 ms -> keep the banner ~1-2 s */
    sg_g.level_flash = (GAMES_STATE_SNAKE == sg_g.state) ? 12 : 36;
    if (sg_g.level_banner && sg_g.level_banner_label) {
        char buf[16];
        snprintf(buf, sizeof(buf), "第 %d 关", sg_g.level);
        /* NOTE: the label is a child of the pill container. Passing the
         * container itself to lv_label_set_text() makes LVGL read a bogus
         * "text" pointer out of the obj memory and vPortFree() it ->
         * BusFault in heap_4.c with BFAR=0xdcdcdcc0 on the first level-up. */
        lv_label_set_text(sg_g.level_banner_label, buf);
        lv_obj_clear_flag(sg_g.level_banner, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(sg_g.level_banner);
    }
}

/** Called at the top of every game tick to retire the banner. */
static void __level_tick(void)
{
    if (sg_g.level_flash > 0 && --sg_g.level_flash == 0 && sg_g.level_banner) {
        lv_obj_add_flag(sg_g.level_banner, LV_OBJ_FLAG_HIDDEN);
    }
    /* let a combo expire when the player stops chaining hits */
    if (sg_g.combo > 1 &&
        (uint32_t)(lv_tick_get() - sg_g.combo_last_ms) >= 2200u) {
        sg_g.combo = 1;
    }
}

static void __tick_stop(void)
{
    if (sg_g.tick) {
        lv_timer_del(sg_g.tick);
        sg_g.tick = NULL;
    }
}

static void __tick_start(int ms, lv_timer_cb_t cb)
{
    __tick_stop();
    sg_g.tick = lv_timer_create(cb, ms, NULL);
}

/* ---------------- Snake ---------------- */

/* level 1: 165 ms/step, level 8: 95 ms/step; long-press halves the period.
 * Slowed twice per real-screen feedback so the grid stays controllable. */
static inline int __snake_period(void)
{
    int p = SNAKE_TICK_MS - (sg_g.level - 1) * 10;
    return p < 80 ? 80 : p;
}

static inline int __snake_fast_period(void)
{
    int p = __snake_period() / 2;
    return p < SNAKE_FAST_MS ? SNAKE_FAST_MS : p;
}

static const int8_t s_dir_dx[4] = { 0, 1, 0, -1 };
static const int8_t s_dir_dy[4] = { -1, 0, 1, 0 };

static void __snake_spawn_food(void)
{
    for (;;) {
        uint8_t fx = (uint8_t)(__rnd8() % SNAKE_CX);
        uint8_t fy = (uint8_t)(__rnd8() % SNAKE_CY);
        /* avoid spawning on the snake body */
        BOOL_T on_body = FALSE;
        for (int i = 0; i < sg_g.snk_len; i++) {
            if (sg_g.snk_x[i] == fx && sg_g.snk_y[i] == fy) {
                on_body = TRUE;
                break;
            }
        }
        if (!on_body) {
            sg_g.snk_food_x = fx;
            sg_g.snk_food_y = fy;
            return;
        }
    }
}

static void __snake_start(void)
{
    sg_g.snk_len  = 3;
    sg_g.snk_dir  = 1;
    sg_g.snk_move_dir = 1;        /* head starts out heading right */
    sg_g.snk_over = 0;
    sg_g.snk_paused = 0;
    sg_g.snk_score = 0;
    sg_g.snk_pearls = 0;
    sg_g.snk_head_pop = 0;
    sg_g.snk_gold_on = 0;
    sg_g.snk_gold_next_ms = lv_tick_get() + 9000u;
    for (int i = 0; i < sg_g.snk_len; i++) {
        sg_g.snk_x[i] = (uint8_t)(8 - i);
        sg_g.snk_y[i] = 8;
    }
    __snake_spawn_food();
    __overlay_hide();
    __level_reset();
    __hud(0, NULL);
}

static void __snake_draw(void)
{
    uint16_t *fb = (uint16_t *)sg_g.cbuf;
    __ink_bg(fb, 0, sg_g.anim_phase);

    /* cinnabar spirit pearl */
    int fx = sg_g.snk_food_x * 10 + 5, fy = sg_g.snk_food_y * 10 + 5;
    __disc(fb, fx, fy, 4, C565(206, 74, 66));
    __disc(fb, fx, fy, 2, C565(244, 182, 96));

    /* timed golden pearl: worth far more, but disappears after 5 s */
    if (sg_g.snk_gold_on) {
        int gx = sg_g.snk_gold_x * 10 + 5, gy = sg_g.snk_gold_y * 10 + 5;
        uint16_t halo = ((sg_g.anim_phase >> 1) & 1) ? C565(255, 238, 158)
                                                     : C565(228, 190, 90);
        __disc(fb, gx, gy, 5, halo);
        __disc(fb, gx, gy, 3, C565(255, 248, 206));
        __px(fb, gx - 1, gy - 1, C565(255, 255, 255));
    }

    /* jade snake with a golden head; squash & stretch on the eating frame */
    for (int i = sg_g.snk_len - 1; i >= 0; i--) {
        int x = sg_g.snk_x[i] * 10, y = sg_g.snk_y[i] * 10;
        uint16_t c = (0 == i) ? C565(214, 168, 72) : C565(38, 112, 100);
        if (0 == i && sg_g.snk_head_pop) {
            __rrect(fb, x, y, 10, 10, C565(250, 226, 150));  /* pop glow */
        }
        __rrect(fb, x + 1, y + 1, 8, 8, c);
        if (0 == i) {
            __px(fb, x + 3, y + 3, C565(40, 48, 44));
            __px(fb, x + 6, y + 3, C565(40, 48, 44));
        }
    }
    __fx_draw(fb);
    lv_obj_invalidate(sg_g.canvas);
}

static void __snake_tick(lv_timer_t *t)
{
    (void)t;
    if (sg_g.snk_paused || sg_g.snk_over) {
        return;
    }
    sg_g.anim_phase++;
    __level_tick();
    __fx_tick();
    if (sg_g.snk_head_pop) {
        sg_g.snk_head_pop--;
    }

    /* Golden pearl spawns ~9 s after the previous one and lasts 5 s.
     * Chasing it means leaving the safe route -> classic risk/reward. */
    uint32_t now = lv_tick_get();
    if (sg_g.snk_gold_on) {
        if ((uint32_t)(now - sg_g.snk_gold_ms) > GOLD_PEARL_MS) {
            sg_g.snk_gold_on = 0;
            sg_g.snk_gold_next_ms = now + 9000u;
        }
    } else if (sg_g.snk_score > 0 &&
               (uint32_t)(now - sg_g.snk_gold_next_ms) < 0x80000000u) {
        for (int k = 0; k < 12; k++) {
            uint8_t gx = (uint8_t)(__rnd8() % SNAKE_CX);
            uint8_t gy = (uint8_t)(__rnd8() % SNAKE_CY);
            BOOL_T busy = (gx == sg_g.snk_food_x && gy == sg_g.snk_food_y);
            for (int i = 0; i < sg_g.snk_len; i++) {
                if (sg_g.snk_x[i] == gx && sg_g.snk_y[i] == gy) {
                    busy = TRUE;
                    break;
                }
            }
            if (!busy) {
                sg_g.snk_gold_x = gx;
                sg_g.snk_gold_y = gy;
                sg_g.snk_gold_on = 1;
                sg_g.snk_gold_ms = now;
                break;
            }
        }
        sg_g.snk_gold_next_ms = now + 9000u;
    }

    /* long-press any direction key -> turbo; higher level = faster base */
    BOOL_T turbo = sg_g.key_held[GK_UP] || sg_g.key_held[GK_DOWN] ||
                   sg_g.key_held[GK_LEFT] || sg_g.key_held[GK_RIGHT];
    int want = turbo ? __snake_fast_period() : __snake_period();
    if ((int)t->period != want) {
        lv_timer_set_period(t, (uint32_t)want);
    }

    int nx = (int)sg_g.snk_x[0] + s_dir_dx[sg_g.snk_dir];
    int ny = (int)sg_g.snk_y[0] + s_dir_dy[sg_g.snk_dir];

    if (nx < 0 || nx >= SNAKE_CX || ny < 0 || ny >= SNAKE_CY) {
        sg_g.snk_over = 1;
        __overlay_result("GAME OVER", sg_g.snk_score);
        return;
    }
    /* self collision (tail cell will move away unless we grow this step) */
    BOOL_T grow = (nx == sg_g.snk_food_x && ny == sg_g.snk_food_y);
    BOOL_T gold = (sg_g.snk_gold_on &&
                   nx == sg_g.snk_gold_x && ny == sg_g.snk_gold_y);
    int body_end = (grow || gold) ? sg_g.snk_len : sg_g.snk_len - 1;
    for (int i = 0; i < body_end; i++) {
        if (sg_g.snk_x[i] == nx && sg_g.snk_y[i] == ny) {
            sg_g.snk_over = 1;
            __overlay_result("GAME OVER", sg_g.snk_score);
            return;
        }
    }

    if (gold) {
        sg_g.snk_gold_on = 0;
        sg_g.snk_gold_next_ms = now + 9000u;
        if (sg_g.snk_len < SNAKE_MAX) {
            sg_g.snk_len++;
        }
        __fx_spawn(sg_g.snk_gold_x * 10 + 5, sg_g.snk_gold_y * 10 + 5, FX_STAR);
        __sfx(SFX_PICKUP);               /* big-reward rising sweep */
        __score_hit(&sg_g.snk_score, 20, NULL);
    }
    if (grow) {
        if (sg_g.snk_len < SNAKE_MAX) {
            sg_g.snk_len++;
        }
        sg_g.snk_pearls++;
        sg_g.snk_head_pop = 3;
        __fx_spawn(sg_g.snk_food_x * 10 + 5, sg_g.snk_food_y * 10 + 5, FX_STAR);
        __score_hit(&sg_g.snk_score, 10, NULL);
        if (0 == sg_g.snk_pearls % 5) {     /* 5 pearls -> next level */
            __level_up();
        }
        __snake_spawn_food();
    }
    for (int i = sg_g.snk_len - 1; i > 0; i--) {
        sg_g.snk_x[i] = sg_g.snk_x[i - 1];
        sg_g.snk_y[i] = sg_g.snk_y[i - 1];
    }
    sg_g.snk_x[0] = (uint8_t)nx;
    sg_g.snk_y[0] = (uint8_t)ny;
    sg_g.snk_move_dir = sg_g.snk_dir;   /* this direction is now committed */

    __snake_draw();
}

/* ---------------- Breakout ---------------- */

/* Harder boards: upper rows gain hit points as the level climbs. */
static void __brick_fill_board(void)
{
    /* EXACTLY ONE bomb per board, in the bottom rows (which are never
     * armoured). The old "__rnd() % 40" test looked like 2.5% but __rnd()
     * only yields 0..3 -> a 25% hit rate, i.e. a screen full of bombs. A
     * hard cap keeps the 3x3 chain-explosion a rare, read-able treat. */
    int bomb_r = BRICK_ROWS - 1 - (int)(__rnd8() % 3);
    int bomb_c = (int)(__rnd8() % BRICK_COLS);
    for (int r = 0; r < BRICK_ROWS; r++) {
        for (int c = 0; c < BRICK_COLS; c++) {
            int hp = 1;
            /* Harder boards: armour creeps down to the 4th row as levels
             * climb (multi-ball / fire / laser made the boards too easy). */
            if (sg_g.level >= 2 && r == 0) hp = 2;
            if (sg_g.level >= 3 && r <= 1) hp = 2;
            if (sg_g.level >= 4 && r < 3)  hp = 3;
            if (sg_g.level >= 5 && r <= 3) hp = 2;
            if (r == bomb_r && c == bomb_c) {
                hp = BRICK_BOMB;
            }
            sg_g.br_bricks[r][c] = (uint8_t)hp;
        }
    }
}

/** Clear a board -> next level (re-serve), until BRICK_WIN_LEVEL. */
static void __brick_next_level(void)
{
    PR_NOTICE("brick: board cleared at level %d -> next board", sg_g.level);
    __level_up();
    __brick_fill_board();
    memset(sg_g.br_bo, 0, sizeof(sg_g.br_bo));
    sg_g.br_pw_on = 0;
    sg_g.br_laser_on[0] = sg_g.br_laser_on[1] = 0;
    sg_g.br_fire_ms = sg_g.br_laser_ms = 0;
    sg_g.br_pad_x = (GAME_W - BRICK_PAD_W) / 2;
    __hud(sg_g.br_score, "发球");
}

/** Wide paddle for 10 s after catching a capsule (Arkanoid power-up). */
static inline int __brick_pad_w(void)
{
    if (sg_g.br_wide_ms &&
        (uint32_t)(lv_tick_get() - sg_g.br_wide_ms) < 10000u) {
        return BRICK_PAD_W + 22;
    }
    return BRICK_PAD_W;
}

/** Endgame pace: speed the ball up when only a few bricks are left, so the
 *  last stragglers don't turn into a long slow chase (classic Arkanoid
 *  difficulty curve: a short, tense finale instead of a flat grind). */
static inline float __brick_pace(void)
{
    int left = 0;
    for (int r = 0; r < BRICK_ROWS; r++) {
        for (int c = 0; c < BRICK_COLS; c++) {
            left += sg_g.br_bricks[r][c];
        }
    }
    if (left <= 4) {
        return 1.30f;
    }
    if (left <= 10) {
        return 1.15f;
    }
    return 1.0f;
}

static inline int __brick_fire_armed(void)
{
    return sg_g.br_fire_ms &&
           (uint32_t)(lv_tick_get() - sg_g.br_fire_ms) < BRICK_FIRE_MS;
}

static inline int __brick_laser_armed(void)
{
    return sg_g.br_laser_ms &&
           (uint32_t)(lv_tick_get() - sg_g.br_laser_ms) < BRICK_LASER_MS;
}

static void __brick_explode(int r, int c);

/** Kill the brick at (r,c): particles, score, capsule roll, bomb chain. */
static void __brick_smash(int r, int c, uint8_t fx)
{
    int bx = 6 + c * (BRICK_W + 2);
    int by = BRICK_TOP + r * (BRICK_H + 2);
    uint8_t bomb = (BRICK_BOMB == sg_g.br_bricks[r][c]);

    sg_g.br_bricks[r][c] = 0;
    __fx_spawn(bx + BRICK_W / 2, by + BRICK_H / 2, bomb ? FX_BOOM : fx);
    __score_hit(&sg_g.br_score, 10, NULL);
    /* ~20% of destroyed bricks drop a capsule (true 20% now: __rnd() was
     * 0..3, so "% 5" used to fire 25% of the time). */
    if (!sg_g.br_pw_on && 0 == (__rnd8() % 5)) {
        sg_g.br_pw_on   = 1;
        sg_g.br_pw_x    = (float)(bx + BRICK_W / 2);
        sg_g.br_pw_y    = (float)(by + BRICK_H / 2);
        /* Rotate through the 4 kinds with a random step of 1..3: never the
         * same capsule twice in a row, so multi-ball / wide / fire / laser
         * ALL actually show up in one run. The old "(__rnd() >> 12) & 3"
         * was always 0 -> only multi-ball ever dropped. */
        sg_g.br_pw_kind = (uint8_t)((sg_g.br_pw_kind + 1 +
                                     (__rnd8() % 3)) & 3);
    }
    if (bomb) {
        __brick_explode(r, c);           /* chain into nested bombs */
    }
}

/** Bomb brick: shatter the 3x3 neighbourhood; nested bombs keep chaining. */
static void __brick_explode(int r, int c)
{
    for (int dr = -1; dr <= 1; dr++) {
        for (int dc = -1; dc <= 1; dc++) {
            if (0 == dr && 0 == dc) {
                continue;
            }
            int nr = r + dr, nc = c + dc;
            if (nr < 0 || nr >= BRICK_ROWS || nc < 0 || nc >= BRICK_COLS) {
                continue;
            }
            if (0 == sg_g.br_bricks[nr][nc]) {
                continue;
            }
            __brick_smash(nr, nc, FX_CHIP);
        }
    }
}

/* Twin beams from the paddle ends (Arkanoid "L"); one volley in flight. */
static void __brick_fire_laser(void)
{
    if (sg_g.br_laser_on[0] || sg_g.br_laser_on[1]) {
        return;
    }
    sg_g.br_laser_on[0] = sg_g.br_laser_on[1] = 1;
    sg_g.br_ly[0] = sg_g.br_ly[1] = GAME_H - 14;
    __sfx(SFX_SHOOT);
}

static void __brick_start(void)
{
    sg_g.br_pad_x = (GAME_W - BRICK_PAD_W) / 2;
    sg_g.br_over  = 0;
    sg_g.br_paused = 0;
    sg_g.br_score = 0;
    memset(sg_g.br_bo, 0, sizeof(sg_g.br_bo));
    sg_g.br_x[0] = (float)(GAME_W / 2);
    sg_g.br_y[0] = (float)(GAME_H - 20);
    sg_g.br_vx[0] = 0.0f;
    sg_g.br_vy[0] = 0.0f;
    sg_g.br_pw_on = 0;
    sg_g.br_pw_kind = (uint8_t)(__rnd8() & 3);   /* random start of the rotation */
    sg_g.br_wide_ms = 0;
    sg_g.br_fire_ms = 0;
    sg_g.br_laser_ms = 0;
    sg_g.br_laser_on[0] = sg_g.br_laser_on[1] = 0;
    __overlay_hide();
    __level_reset();
    __brick_fill_board();
    __hud(0, "发球");
}

/** Jade ink-wash backdrop for the brick stage. */
static void __brick_background(uint16_t *fb)
{
    __ink_bg(fb, 0, sg_g.anim_phase);
    /* Slow rising motes fill the open band between the brick wall and the
     * paddle, so the stage no longer reads as one big empty blue rectangle.
     * 10 motes, confined to the band BELOW the (now taller) brick wall. */
    for (int i = 0; i < 10; i++) {
        int mx = 10 + (i * 37 + 7) % (GAME_W - 20);
        int my = GAME_H - 22 - (int)((sg_g.anim_phase / 3 + i * 17) % 38);
        __disc(fb, mx, my, 1, C565(226, 214, 168));
        __px(fb, mx, my - 2, C565(240, 232, 198));
    }
}

static void __brick_draw(void)
{
    static const uint8_t row_rgb[BRICK_ROWS][3] = {
        {56, 132, 126},   /* dark jade */
        {206, 162, 74},   /* gold */
        {76, 150, 112},   /* bamboo */
        {96, 110, 168},   /* indigo */
        {176, 104, 96},   /* cinnabar */
        {92, 146, 168},   /* mist blue */
        {148, 116, 168},  /* wisteria */
    };
    uint16_t *fb = (uint16_t *)sg_g.cbuf;

    __brick_background(fb);

    for (int r = 0; r < BRICK_ROWS; r++) {
        for (int c = 0; c < BRICK_COLS; c++) {
            int bx = 6 + c * (BRICK_W + 2);
            int by = BRICK_TOP + r * (BRICK_H + 2);
            if (sg_g.br_bricks[r][c]) {
                uint8_t hp = sg_g.br_bricks[r][c];
                uint8_t cr = row_rgb[r][0], cg = row_rgb[r][1], cb = row_rgb[r][2];
                /* shadow -> body -> top gloss -> bottom shade */
                __rrect(fb, bx, by + 2, BRICK_W, BRICK_H, C565(48, 80, 72));
                if (BRICK_BOMB == hp) {
                    /* bomb brick: charcoal body + pulsing fuse core */
                    __rrect(fb, bx, by, BRICK_W, BRICK_H, C565(96, 58, 52));
                    __rrect(fb, bx + 2, by + 1, BRICK_W - 4, 2, C565(150, 96, 88));
                    __disc(fb, bx + BRICK_W / 2, by + BRICK_H / 2 + 1, 3,
                           (sg_g.anim_phase & 4) ? C565(255, 202, 92)
                                                 : C565(214, 120, 60));
                    __px(fb, bx + BRICK_W / 2 + 3, by + 2, C565(255, 240, 180));
                } else {
                    __rrect(fb, bx, by, BRICK_W, BRICK_H,
                            hp > 1 ? C565(cr + (255 - cr) / 4, cg + (255 - cg) / 4,
                                           cb + (255 - cb) / 4)
                                   : C565(cr, cg, cb));
                    __rrect(fb, bx + 2, by + 1, BRICK_W - 4, 2,
                            __lighten(cr, cg, cb, 45));
                    __rect(fb, bx + 3, by + BRICK_H - 2, BRICK_W - 6, 1,
                           __shade(cr, cg, cb, 55));
                    if (hp > 1) {      /* golden pips = remaining hits */
                        for (int k = 0; k < hp && k < 3; k++) {
                            __rect(fb, bx + 6 + k * 5, by + 6, 3, 3,
                                   C565(255, 238, 190));
                        }
                    }
                }
            }
            /* No "socket" left behind: a destroyed brick simply reveals the
             * backdrop. Pale placeholder squares read as empty/broken cells
             * on the real screen, which is what the user reported. */
        }
    }

    /* paddle: jade body with golden gloss (grows after a capsule catch) */
    int py = GAME_H - 10;
    int pw = __brick_pad_w();
    __rrect(fb, sg_g.br_pad_x, py + 2, pw, BRICK_PAD_H, C565(48, 80, 72));
    __rrect(fb, sg_g.br_pad_x, py, pw, BRICK_PAD_H,
            (pw > BRICK_PAD_W) ? C565(214, 168, 72) : C565(36, 110, 100));
    __rrect(fb, sg_g.br_pad_x + 3, py + 1, pw - 6, 2, C565(226, 246, 230));
    __rect(fb, sg_g.br_pad_x + 6, GAME_H - 2, pw - 12, 1, C565(96, 160, 140));

    /* falling power-up capsule: pulsing halo + upward trail keep it readable
     * while it drops fast; the inner mark shows WHICH power it carries. */
    if (sg_g.br_pw_on) {
        int cx = (int)sg_g.br_pw_x, cy = (int)sg_g.br_pw_y;
        uint16_t halo = (sg_g.anim_phase & 4) ? C565(255, 240, 176)
                                             : C565(214, 182, 100);
        __disc(fb, cx, cy - 7, 1, halo);
        __disc(fb, cx, cy - 12, 1, C565(226, 202, 132));
        __disc(fb, cx, cy, 8, halo);
        __rrect(fb, cx - 6, cy - 4, 12, 8, C565(150, 96, 40));
        __rrect(fb, cx - 5, cy - 3, 10, 6, C565(250, 232, 168));
        switch (sg_g.br_pw_kind) {
        case BRICK_PW_M:        /* three pearls: multi-ball */
            __disc(fb, cx, cy - 1, 1, C565(214, 180, 96));
            __disc(fb, cx - 3, cy + 1, 1, C565(214, 180, 96));
            __disc(fb, cx + 3, cy + 1, 1, C565(214, 180, 96));
            break;
        case BRICK_PW_FIRE:     /* flame tongue */
            __disc(fb, cx, cy, 2, C565(226, 96, 44));
            __disc(fb, cx, cy + 1, 1, C565(255, 176, 80));
            break;
        case BRICK_PW_LASER:    /* twin beams */
            __rect(fb, cx - 3, cy - 2, 2, 4, C565(90, 190, 240));
            __rect(fb, cx + 1, cy - 2, 2, 4, C565(90, 190, 240));
            break;
        default:                /* BRICK_PW_WIDE: "+" mark */
            __rect(fb, cx - 1, cy - 2, 2, 4, C565(150, 96, 40));
            __rect(fb, cx - 3, cy, 6, 2, C565(150, 96, 40));
            break;
        }
    }

    /* spirit orb(s): fading trail -> glow -> core -> specular dot.
     * With the fire-ball power active the orbs burn orange instead. */
    int serve = !(sg_g.br_bo[0] || sg_g.br_bo[1] || sg_g.br_bo[2]);
    for (int i = 0; i < BRICK_BALLS; i++) {
        if (!sg_g.br_bo[i] && !(serve && 0 == i)) {
            continue;              /* ball 0 also draws while parked on serve */
        }
        int ix = (int)sg_g.br_x[i], iy = (int)sg_g.br_y[i];
        if (sg_g.br_vy[i] != 0.0f) {
            __disc(fb, ix - (int)(sg_g.br_vx[i] * 2), iy - (int)(sg_g.br_vy[i] * 2),
                   1, C565(226, 196, 120));
            __disc(fb, ix - (int)(sg_g.br_vx[i] * 4), iy - (int)(sg_g.br_vy[i] * 4),
                   1, C565(200, 170, 110));
        }
        if (__brick_fire_armed()) {
            __disc(fb, ix, iy, 4, C565(226, 96, 44));
            __disc(fb, ix, iy, 2, C565(255, 190, 90));
        } else {
            __disc(fb, ix, iy, 4, C565(214, 180, 96));
            __disc(fb, ix, iy, 2, C565(255, 246, 214));
        }
        __px(fb, ix - 1, iy - 1, C565(255, 255, 255));
    }

    /* twin laser beams from the paddle ends */
    for (int i = 0; i < 2; i++) {
        if (!sg_g.br_laser_on[i]) {
            continue;
        }
        int lx = sg_g.br_pad_x + (i ? __brick_pad_w() - 3 : 3);
        int ly = sg_g.br_ly[i];
        __rect(fb, lx - 1, ly - 6, 2, 12, C565(120, 210, 250));
        __rect(fb, lx - 1, ly - 6, 1, 12, C565(210, 245, 255));
    }

    __fx_draw(fb);
    lv_obj_invalidate(sg_g.canvas);
}

static void __brick_tick(lv_timer_t *t)
{
    (void)t;
    if (sg_g.br_over || sg_g.br_paused) {
        return;
    }
    sg_g.anim_phase++;
    __level_tick();
    __fx_tick();

    /* long-press K4/K6 -> paddle slides continuously (fast) */
    if (sg_g.key_held[GK_LEFT]) {
        sg_g.br_pad_x -= BRICK_HOLD_STEP;
    }
    if (sg_g.key_held[GK_RIGHT]) {
        sg_g.br_pad_x += BRICK_HOLD_STEP;
    }
    if (sg_g.br_pad_x < 0) {
        sg_g.br_pad_x = 0;
    }
    int pad_w = __brick_pad_w();
    if (sg_g.br_pad_x > GAME_W - pad_w) {
        sg_g.br_pad_x = GAME_W - pad_w;
    }

    /* hold K1 -> auto laser volleys while the cannon is armed */
    if (sg_g.key_held[GK_ACTION] && 0 == (sg_g.anim_phase % BRICK_LASER_EVERY) &&
        __brick_laser_armed()) {
        __brick_fire_laser();
    }

    int serve = !(sg_g.br_bo[0] || sg_g.br_bo[1] || sg_g.br_bo[2]);
    if (serve) {
        /* ball parked on the paddle before serve */
        sg_g.br_x[0] = (float)(sg_g.br_pad_x + BRICK_PAD_W / 2);
        sg_g.br_y[0] = (float)(GAME_H - 14);
        __brick_draw();
        return;
    }

    int fire = __brick_fire_armed();
    for (int i = 0; i < BRICK_BALLS; i++) {
        if (!sg_g.br_bo[i]) {
            continue;
        }
        sg_g.br_x[i] += sg_g.br_vx[i];
        sg_g.br_y[i] += sg_g.br_vy[i];

        if (sg_g.br_x[i] < 2) {
            sg_g.br_x[i] = 2;          sg_g.br_vx[i] = -sg_g.br_vx[i];
        }
        if (sg_g.br_x[i] > GAME_W - 3) {
            sg_g.br_x[i] = GAME_W - 3; sg_g.br_vx[i] = -sg_g.br_vx[i];
        }
        if (sg_g.br_y[i] < 2) {
            sg_g.br_y[i] = 2;          sg_g.br_vy[i] = -sg_g.br_vy[i];
        }

        /* Swept paddle bounce: test whether the ball CROSSED the paddle plane
         * during this tick instead of hoping it landed inside a thin band. */
        int pad_y = GAME_H - 10;
        float prev_y = sg_g.br_y[i] - sg_g.br_vy[i];
        if (sg_g.br_vy[i] > 0.0f && prev_y <= pad_y && sg_g.br_y[i] >= pad_y - 3 &&
            sg_g.br_x[i] > sg_g.br_pad_x - 3 &&
            sg_g.br_x[i] < sg_g.br_pad_x + pad_w + 3) {
            float off = (sg_g.br_x[i] - (sg_g.br_pad_x + pad_w / 2)) / (pad_w / 2.0f);
            float pace = __brick_pace();
            sg_g.br_vx[i] = BRICK_BALL_ENGLISH * off * pace;
            sg_g.br_vy[i] = -(BRICK_BALL_VY + (sg_g.level - 1) * BRICK_BALL_VY_LV) * pace;
            /* Keep a minimum sideways component so the ball never bounces
             * up and down inside ONE column for a long time. */
            if (sg_g.br_vx[i] >= 0.0f && sg_g.br_vx[i] < 1.2f) {
                sg_g.br_vx[i] = 1.2f;
            } else if (sg_g.br_vx[i] < 0.0f && sg_g.br_vx[i] > -1.2f) {
                sg_g.br_vx[i] = -1.2f;
            }
            sg_g.br_y[i] = (float)(pad_y - 2);   /* snap just above the paddle */
        }

        /* brick collisions (AABB). Fire ball PIERCES: it keeps going and
         * chews through armour instead of bouncing off every hit. */
        for (int r = 0; r < BRICK_ROWS; r++) {
            int done = 0;
            for (int c = 0; c < BRICK_COLS; c++) {
                uint8_t v = sg_g.br_bricks[r][c];
                if (!v) {
                    continue;
                }
                int bx = 6 + c * (BRICK_W + 2);
                int by = BRICK_TOP + r * (BRICK_H + 2);
                if (sg_g.br_x[i] > bx - 2 && sg_g.br_x[i] < bx + BRICK_W + 2 &&
                    sg_g.br_y[i] > by - 2 && sg_g.br_y[i] < by + BRICK_H + 2) {
                    if (BRICK_BOMB == v || 0 == --sg_g.br_bricks[r][c]) {
                        __brick_smash(r, c, FX_CHIP);   /* bomb chains here */
                    } else {
                        __sfx(SFX_HIT);                 /* armour ping */
                    }
                    if (!fire) {
                        sg_g.br_vy[i] = -sg_g.br_vy[i];
                    }
                    done = 1;
                    break;
                }
            }
            if (done) {
                break;
            }
        }

        if (sg_g.br_y[i] > GAME_H) {
            sg_g.br_bo[i] = 0;               /* this ball is gone */
        }
    }

    /* twin laser beams fly up and shatter the first brick they touch */
    for (int i = 0; i < 2; i++) {
        if (!sg_g.br_laser_on[i]) {
            continue;
        }
        sg_g.br_ly[i] -= 9;
        if (sg_g.br_ly[i] <= BRICK_TOP - 4) {
            sg_g.br_laser_on[i] = 0;
            continue;
        }
        int lx = sg_g.br_pad_x + (i ? pad_w - 3 : 3);
        for (int r = 0; r < BRICK_ROWS; r++) {
            int hit = 0;
            for (int c = 0; c < BRICK_COLS; c++) {
                if (!sg_g.br_bricks[r][c]) {
                    continue;
                }
                int bx = 6 + c * (BRICK_W + 2);
                int by = BRICK_TOP + r * (BRICK_H + 2);
                if (lx > bx - 2 && lx < bx + BRICK_W + 2 &&
                    sg_g.br_ly[i] > by - 4 && sg_g.br_ly[i] < by + BRICK_H + 2) {
                    sg_g.br_laser_on[i] = 0;
                    if (BRICK_BOMB == sg_g.br_bricks[r][c] ||
                        0 == --sg_g.br_bricks[r][c]) {
                        __brick_smash(r, c, FX_CHIP);
                    } else {
                        __sfx(SFX_HIT);
                    }
                    hit = 1;
                    break;
                }
            }
            if (hit) {
                break;
            }
        }
    }

    /* game over only when EVERY ball has fallen (multi-ball insurance) */
    if (!(sg_g.br_bo[0] || sg_g.br_bo[1] || sg_g.br_bo[2])) {
        sg_g.br_over = 1;
        __overlay_result("GAME OVER", sg_g.br_score);
        return;
    }

    /* capsule falls; catching it triggers ONE of the four Arkanoid powers */
    if (sg_g.br_pw_on) {
        sg_g.br_pw_y += PW_FALL_STEP;
        int cy = (int)sg_g.br_pw_y;
        int cx = (int)sg_g.br_pw_x;
        /* wider catch band so a fast capsule cannot skip past the paddle */
        if (cy > GAME_H - 18 && cy < GAME_H - 2 &&
            cx > sg_g.br_pad_x - 4 && cx < sg_g.br_pad_x + pad_w + 4) {
            sg_g.br_pw_on = 0;
            __fx_spawn(cx, GAME_H - 12, FX_STAR);
            __sfx(SFX_PICKUP);
            switch (sg_g.br_pw_kind) {
            case BRICK_PW_WIDE:
                sg_g.br_wide_ms = lv_tick_get();
                __score_hit(&sg_g.br_score, 20, "扩板");
                break;
            case BRICK_PW_FIRE:
                sg_g.br_fire_ms = lv_tick_get();
                __score_hit(&sg_g.br_score, 20, "火球");
                break;
            case BRICK_PW_LASER:
                sg_g.br_laser_ms = lv_tick_get();
                __score_hit(&sg_g.br_score, 20, "激光");
                break;
            default: {                    /* BRICK_PW_M: split into 3 balls */
                int src = -1;
                for (int i = 0; i < BRICK_BALLS; i++) {
                    if (sg_g.br_bo[i]) {
                        src = i;
                        break;
                    }
                }
                if (src >= 0) {
                    int spin = 0;
                    for (int i = 0; i < BRICK_BALLS; i++) {
                        if (sg_g.br_bo[i]) {
                            continue;
                        }
                        sg_g.br_bo[i] = 1;
                        sg_g.br_x[i] = sg_g.br_x[src];
                        sg_g.br_y[i] = sg_g.br_y[src];
                        /* fan out +/-26 deg; coefficients keep |v| unchanged */
                        float cs = 0.9f, sn = (0 == spin) ? 0.44f : -0.44f;
                        spin++;
                        sg_g.br_vx[i] = sg_g.br_vx[src] * cs - sg_g.br_vy[src] * sn;
                        sg_g.br_vy[i] = sg_g.br_vx[src] * sn + sg_g.br_vy[src] * cs;
                    }
                }
                __score_hit(&sg_g.br_score, 20, "多球");
                break;
            }
            }
        } else if (cy > GAME_H + 6) {
            sg_g.br_pw_on = 0;
        }
    }

    /* win: every brick (incl. bombs) cleared */
    uint8_t left = 0;
    for (int r = 0; r < BRICK_ROWS; r++) {
        for (int c = 0; c < BRICK_COLS; c++) {
            left += sg_g.br_bricks[r][c];
        }
    }
    if (0 == left) {
        if (sg_g.level < BRICK_WIN_LEVEL) {
            __brick_next_level();     /* next, harder board; keep the score */
            __brick_draw();
            return;
        }
        sg_g.br_over = 2;
        PR_NOTICE("brick: YOU WIN, score %d", sg_g.br_score);
        __overlay_result("YOU WIN!", sg_g.br_score);
        return;
    }

    __brick_draw();
}
/* ---------------- Shooter (飞机射击) ---------------- */

static void __shooter_start(void)
{
    sg_g.sh_x      = GAME_W / 2;
    sg_g.sh_y      = 156;
    sg_g.sh_score  = 0;
    sg_g.sh_life   = 3;
    sg_g.sh_spawn  = 0;
    sg_g.sh_over   = 0;
    sg_g.sh_paused = 0;
    sg_g.sh_phase  = 0;
    sg_g.sh_kills  = 0;
    sg_g.sh_pw_on  = 0;
    sg_g.sh_pw_kind = 0;
    sg_g.sh_shield = 0;
    sg_g.sh_spread = 0;
    sg_g.sh_spread_lv = 0;
    memset(sg_g.sh_bo, 0, sizeof(sg_g.sh_bo));
    memset(sg_g.sh_eo, 0, sizeof(sg_g.sh_eo));
    memset(sg_g.sh_etype, 0, sizeof(sg_g.sh_etype));
    memset(sg_g.sh_ehp, 0, sizeof(sg_g.sh_ehp));
    __overlay_hide();
    __level_reset();
    __hud(0, "3命");
}

static void __shooter_fire(void)
{
    /* Stacked pickups KEEP upgrading the volley: 1 -> 3 -> 5 -> 7 way.
     * Each pickup also renews the timer (see __shooter_tick). */
    int lv = (int)sg_g.sh_spread_lv;
    int shots = lv ? (2 * lv + 1) : 1;
    int spread = (shots > 1) ? 6 : 0;
    for (int s = 0; s < shots; s++) {
        int slot = -1;
        for (int i = 0; i < SH_BULLETS; i++) {
            if (!sg_g.sh_bo[i]) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            /* Pool full (only under extreme continuous fire): recycle the
             * bullet closest to leaving the screen instead of silently
             * dropping this shot -> a volley is NEVER left with empty slots. */
            slot = 0;
            for (int i = 1; i < SH_BULLETS; i++) {
                if (sg_g.sh_by[i] < sg_g.sh_by[slot]) {
                    slot = i;
                }
            }
        }
        sg_g.sh_bo[slot] = 1;
        sg_g.sh_bx[slot] = (float)(sg_g.sh_x +
                                   (s - (shots - 1) / 2) * spread);
        sg_g.sh_by[slot] = (float)(sg_g.sh_y - 10);
    }
}

static void __shooter_score(void)
{
    char ex[24];
    if (sg_g.sh_spread_lv) {
        snprintf(ex, sizeof(ex), "%d命 散弹x%d%s", sg_g.sh_life,
                 2 * (int)sg_g.sh_spread_lv + 1,
                 sg_g.sh_shield ? " 盾" : "");
    } else {
        snprintf(ex, sizeof(ex), "%d命%s", sg_g.sh_life,
                 sg_g.sh_shield ? " 盾" : "");
    }
    __hud(sg_g.sh_score, ex);
}

/* ---------------- shooter sprites (reference sprite sheet) ---------------- */

/** Pale blue sci-fi sky: soft clouds, sparkles, horizon energy bands. */
static void __space_bg(uint16_t *fb, uint16_t phase)
{
    for (int y = 0; y < GAME_H; y++) {
        int t = y * 100 / GAME_H;
        __rect(fb, 0, y, GAME_W, 1,
               C565(232 - t * 45 / 100, 240 - t * 35 / 100, 250 - t * 15 / 100));
    }
    for (int i = 0; i < 4; i++) {
        int cx = ((int)(phase / 3) + i * 71) % (GAME_W + 80) - 40;
        int cy = 26 + i * 40;
        uint16_t cl = C565(248, 252, 255);
        __disc(fb, cx, cy, 13, cl);
        __disc(fb, cx + 12, cy + 3, 10, cl);
        __disc(fb, cx - 11, cy + 4, 9, cl);
        __rect(fb, cx - 18, cy + 3, 36, 8, cl);
    }
    for (int i = 0; i < 16; i++) {
        int sx = (i * 37 + 13) % GAME_W;
        int sy = (i * 29 + (int)(phase / 4)) % GAME_H;
        __px(fb, sx, sy, C565(255, 255, 255));
        if ((i & 3) == 0) {
            __px(fb, sx + 1, sy, C565(190, 220, 245));
        }
    }
    for (int k = 0; k < 3; k++) {
        __rect(fb, 0, GAME_H - 16 - k * 12, GAME_W, 1, C565(150, 200, 225));
    }
    __rect(fb, 0, 0, GAME_W, 2, C565(198, 166, 96));
    __rect(fb, 0, GAME_H - 2, GAME_W, 2, C565(96, 158, 142));
}

/** Player aircraft: red biplane -> blue jet -> grey gunship as levels rise. */
static void __draw_plane(uint16_t *fb, int x, int y, uint8_t level, uint16_t phase)
{
    int scheme = (level - 1) / 3;
    if (scheme > 2) {
        scheme = 2;
    }
    uint8_t mr = 226, mg = 70, mb = 60;
    if (1 == scheme) { mr = 60;  mg = 120; mb = 220; }
    if (2 == scheme) { mr = 96;  mg = 112; mb = 140; }
    uint16_t main = C565(mr, mg, mb);
    uint16_t lite = C565(248, 250, 252);
    uint16_t dark = C565(48, 62, 82);

    /* engine flame: a flickering jet pointing DOWN from the tail, so the
     * nose direction is unmistakable. The old round green glow sat right
     * under the tail and read as a "nose light" -> plane looked reversed. */
    int flame = 3 + ((phase >> 1) & 1) * 2;
    __rect(fb, x - 2, y + 11, 5, 3, C565(90, 240, 170));
    __rect(fb, x - 1, y + 14, 3, flame, C565(90, 240, 170));
    __rect(fb, x, y + 14, 1, flame + 2, C565(235, 255, 245));

    /* swept wings: taper DOWNWARD (narrow on top, wide at the bottom) so
     * the wings sweep back towards the TAIL. The old top-wide shape swept
     * the wings towards the nose, which also made the plane look inverted. */
    for (int k = 0; k < 7; k++) {
        int w = 9 + k * 2;
        __rect(fb, x - w, y - 3 + k, w - 3, 1,
               (0 == scheme && 2 == k) ? lite : main);
        __rect(fb, x + 3, y - 3 + k, w - 3, 1,
               (0 == scheme && 2 == k) ? lite : main);
        __px(fb, x - w, y - 3 + k, lite);
        __px(fb, x + w - 3, y - 3 + k, lite);
    }
    if (0 == scheme) {                 /* biplane upper wing + struts */
        __rect(fb, x - 15, y - 8, 30, 1, lite);
        __rect(fb, x - 10, y - 9, 2, 6, lite);
        __rect(fb, x + 8,  y - 9, 2, 6, lite);
        /* spinning propeller at the nose: blades alternate with phase */
        int pw = ((phase >> 1) & 1) ? 9 : 4;
        __rect(fb, x - pw, y - 16, pw * 2 + 1, 2, C565(150, 160, 175));
        __disc(fb, x, y - 15, 2, C565(88, 98, 112));
    }

    /* pointed fuselage with silver stripes */
    for (int j = -13; j <= 10; j++) {
        int w = (j < -7) ? (j + 13) / 2 : (j > 3 ? (10 - j) / 2 : 4);
        if (w < 1) {
            w = 1;
        }
        __rect(fb, x - w, y + j, 2 * w + 1, 1, ((j % 5) == 0) ? lite : main);
    }
    __rect(fb, x - 7, y + 8, 14, 2, main);      /* tailplane */
    __rect(fb, x - 1, y + 5, 2, 6, dark);       /* tail fin */
    __disc(fb, x, y - 5, 3, C565(60, 205, 220));  /* cockpit */
    __disc(fb, x, y - 5, 1, C565(225, 255, 255));
    __px(fb, x, y - 13, dark);
    __rect(fb, x - 1, y - 12, 3, 2, lite);        /* bright nose cone */
}

/** Monsters: 0 purple bat, 1 octopus, 2 wraith, 3 boss energy orb. */
static void __draw_enemy(uint16_t *fb, int x, int y, uint8_t type,
                         uint8_t hp, uint16_t phase)
{
    uint16_t dk = C565(48, 52, 74);
    switch (type) {
    case 0: {                       /* purple bat with red eyes */
        uint16_t c = C565(126, 76, 178);
        __disc(fb, x, y, 6, c);
        for (int k = 0; k < 9; k++) {
            int w = 9 - k / 2;
            __rect(fb, x - 6 - k, y - 2 + k / 2, w, 2, c);
            __rect(fb, x + 6 - w + k, y - 2 + k / 2, w, 2, c);
        }
        __px(fb, x - 2, y - 2, C565(240, 80, 80));
        __px(fb, x + 2, y - 2, C565(240, 80, 80));
        break;
    }
    case 1: {                       /* green octopus, waving tentacles */
        uint16_t c = C565(104, 196, 140);
        __disc(fb, x, y - 3, 8, c);
        __disc(fb, x, y - 5, 5, C565(150, 226, 172));
        for (int k = 0; k < 4; k++) {
            int tx = x - 6 + k * 4;
            int sway = ((phase >> 2) + k) & 3;
            __rect(fb, tx + sway - 1, y + 4, 2, 6, c);
            __rect(fb, tx + sway - 2, y + 9, 2, 3, c);
        }
        __disc(fb, x - 3, y - 4, 2, C565(250, 220, 90));
        __disc(fb, x + 3, y - 4, 2, C565(250, 220, 90));
        __px(fb, x - 3, y - 4, dk);
        __px(fb, x + 3, y - 4, dk);
        break;
    }
    case 2: {                       /* blue wraith with trailing wisps */
        uint16_t c = C565(116, 150, 232);
        __disc(fb, x, y - 3, 7, c);
        __rect(fb, x - 7, y - 3, 14, 6, c);
        for (int k = 0; k < 3; k++) {
            int tx = x - 6 + k * 6;
            __rect(fb, tx, y + 3 + (((phase >> 2) + k) & 3), 3, 5, c);
        }
        __disc(fb, x - 3, y - 4, 1, C565(120, 250, 255));
        __disc(fb, x + 3, y - 4, 1, C565(120, 250, 255));
        break;
    }
    default: {                      /* boss: blazing orange energy orb */
        __disc(fb, x, y, 13, C565(255, 214, 120));
        __disc(fb, x, y, 10, C565(250, 168, 56));
        __disc(fb, x, y, 5, C565(255, 244, 190));
        for (int k = 0; k < 6; k++) {
            int ex = x + ((k < 3) ? 14 : -14);
            int ey = y + ((k & 1) ? -10 : 10) + ((phase >> 2) & 3);
            __px(fb, ex, ey, C565(255, 236, 140));
        }
        __px(fb, x - 3, y - 1, C565(220, 70, 60));
        __px(fb, x + 3, y - 1, C565(220, 70, 60));
        break;
    }
    }
    if (hp > 1) {                   /* hp bar above the monster */
        __rect(fb, x - 9, y - 17, 18, 2, C565(70, 70, 80));
        __rect(fb, x - 9, y - 17, (hp > 6 ? 6 : hp) * 3, 2, C565(240, 90, 80));
    }
}

/** Cyan energy bolt with a bright core and a short trail. */
static void __draw_bolt(uint16_t *fb, int x, int y)
{
    __rect(fb, x - 1, y + 2, 2, 8, C565(120, 200, 255));
    __disc(fb, x, y, 4, C565(80, 190, 250));
    __disc(fb, x, y, 2, C565(235, 255, 255));
}

static void __shooter_draw(void)
{
    uint16_t *fb = (uint16_t *)sg_g.cbuf;
    __space_bg(fb, sg_g.anim_phase);

    for (int i = 0; i < SH_ENEMIES; i++) {
        if (sg_g.sh_eo[i]) {
            __draw_enemy(fb, (int)sg_g.sh_ex[i], (int)sg_g.sh_ey[i],
                         sg_g.sh_etype[i], sg_g.sh_ehp[i],
                         sg_g.sh_phase + i);
        }
    }
    for (int i = 0; i < SH_BULLETS; i++) {
        if (sg_g.sh_bo[i]) {
            __draw_bolt(fb, (int)sg_g.sh_bx[i], (int)sg_g.sh_by[i]);
        }
    }
    /* kill-dropped capsule: pulsing halo + upward trail. Blue "+" = spread
     * shot, green shield ring = absorbs one leaked enemy. */
    if (sg_g.sh_pw_on) {
        int cx = (int)sg_g.sh_pw_x, cy = (int)sg_g.sh_pw_y;
        uint16_t halo = sg_g.sh_pw_kind
                        ? ((sg_g.anim_phase & 4) ? C565(160, 240, 176)
                                                 : C565(72, 152, 104))
                        : ((sg_g.anim_phase & 4) ? C565(120, 220, 255)
                                                 : C565(56, 116, 176));
        __disc(fb, cx, cy - 7, 1, halo);
        __disc(fb, cx, cy - 12, 1, C565(96, 176, 230));
        __disc(fb, cx, cy, 9, halo);
        __disc(fb, cx, cy, 7, sg_g.sh_pw_kind ? C565(48, 128, 80)
                                              : C565(48, 96, 160));
        __disc(fb, cx, cy, 5, sg_g.sh_pw_kind ? C565(160, 230, 176)
                                              : C565(120, 210, 250));
        if (sg_g.sh_pw_kind) {
            __rect(fb, cx - 3, cy - 4, 7, 1, C565(245, 255, 245));
            __rect(fb, cx - 4, cy - 3, 1, 5, C565(245, 255, 245));
            __rect(fb, cx + 3, cy - 3, 1, 5, C565(245, 255, 245));
            __rect(fb, cx - 2, cy + 2, 5, 1, C565(245, 255, 245));
        } else {
            __rect(fb, cx - 1, cy - 3, 2, 6, C565(255, 255, 255));
            __rect(fb, cx - 3, cy - 1, 6, 2, C565(255, 255, 255));
        }
    }
    __draw_plane(fb, sg_g.sh_x, sg_g.sh_y, sg_g.level, sg_g.sh_phase);
    if (sg_g.sh_shield) {
        /* orbit ring shows the stored shield at a glance */
        int rr = 15 + ((sg_g.sh_phase >> 2) & 1);
        __disc(fb, sg_g.sh_x - rr, sg_g.sh_y, 1, C565(150, 240, 180));
        __disc(fb, sg_g.sh_x + rr, sg_g.sh_y, 1, C565(150, 240, 180));
        __disc(fb, sg_g.sh_x, sg_g.sh_y - rr / 2, 1, C565(150, 240, 180));
        __disc(fb, sg_g.sh_x, sg_g.sh_y + rr / 2, 1, C565(150, 240, 180));
    }
    __fx_draw(fb);
    lv_obj_invalidate(sg_g.canvas);
}

static void __shooter_tick(lv_timer_t *t)
{
    (void)t;
    if (sg_g.sh_over || sg_g.sh_paused) {
        return;
    }
    sg_g.anim_phase++;
    sg_g.sh_phase++;
    __level_tick();
    __fx_tick();
    if (sg_g.sh_spread) {
        sg_g.sh_spread--;
        if (0 == sg_g.sh_spread) {
            sg_g.sh_spread_lv = 0;      /* power-up expired -> back to 1 shot */
            __shooter_score();
        }
    }

    /* long-press movement + auto fire */
    if (sg_g.key_held[GK_LEFT])  sg_g.sh_x -= SH_HOLD_STEP;
    if (sg_g.key_held[GK_RIGHT]) sg_g.sh_x += SH_HOLD_STEP;
    if (sg_g.key_held[GK_UP])    sg_g.sh_y -= SH_HOLD_STEP_Y;
    if (sg_g.key_held[GK_DOWN])  sg_g.sh_y += SH_HOLD_STEP_Y;
    if (sg_g.sh_x < 16)   sg_g.sh_x = 16;
    if (sg_g.sh_x > GAME_W - 16) sg_g.sh_x = GAME_W - 16;
    if (sg_g.sh_y < 100)  sg_g.sh_y = 100;
    if (sg_g.sh_y > 166)  sg_g.sh_y = 166;
    if (sg_g.key_held[GK_ACTION] && 0 == (sg_g.sh_phase % SH_FIRE_TICKS)) {
        __shooter_fire();
        __sfx(SFX_SHOOT);
    }

    for (int i = 0; i < SH_BULLETS; i++) {
        if (sg_g.sh_bo[i]) {
            sg_g.sh_by[i] -= SH_BULLET_VY;
            if (sg_g.sh_by[i] < -8) {
                sg_g.sh_bo[i] = 0;
            }
        }
    }

    /* dropped capsule falls towards the player; catch it for 3-way fire */
    if (sg_g.sh_pw_on) {
        sg_g.sh_pw_y += PW_FALL_STEP;
        int dx = (int)sg_g.sh_pw_x - sg_g.sh_x;
        int dy = (int)sg_g.sh_pw_y - sg_g.sh_y;
        if (dx < 0) dx = -dx;
        if (dy < 0) dy = -dy;
        if (dx < 16 && dy < 14) {
            sg_g.sh_pw_on = 0;
            if (sg_g.sh_pw_kind) {
                /* shield: absorbs ONE leaked enemy. Max one stored so it
                 * stays a meaningful rescue, not a permanent safety net. */
                sg_g.sh_shield = 1;
                __hud(sg_g.sh_score, "护盾");
            } else {
                /* consecutive pickups KEEP stacking: 3-way -> 5-way -> 7-way,
                 * and each one renews the timer (classic weapon-upgrade loop) */
                if (sg_g.sh_spread_lv < SH_SPREAD_MAX) {
                    sg_g.sh_spread_lv++;
                } else {
                    sg_g.sh_score += 25;   /* already maxed: still worth catching */
                }
                sg_g.sh_spread = 250;      /* ~7.5 s at 30 ms/tick */
            }
            __fx_spawn(sg_g.sh_x, sg_g.sh_y - 12,
                       sg_g.sh_pw_kind ? FX_RING : FX_BOOM);
            __sfx(SFX_PICKUP);
            __shooter_score();
        } else if (sg_g.sh_pw_y > GAME_H + 8) {
            sg_g.sh_pw_on = 0;
        }
    }

    /* higher levels: faster spawns, tougher and more varied monsters.
     * Level 1 now spawns every 0.9 s (was 1.26 s); SH_ENEMIES was raised
     * too, otherwise the faster cadence gets clipped by the on-screen cap. */
    int gap = SH_SPAWN_BASE - (sg_g.level - 1) * SH_SPAWN_LV;
    /* Adaptive difficulty (arcade research): a hot x3 combo makes waves
     * rush in 33% faster. Aggressive play is rewarded with more targets,
     * but the pressure rises with it instead of letting the player coast. */
    if (sg_g.combo >= 3) {
        gap = (gap * 2) / 3;
    }
    if (gap < SH_SPAWN_MIN) {
        gap = SH_SPAWN_MIN;
    }
    if (++sg_g.sh_spawn >= gap) {
        sg_g.sh_spawn = 0;
        __rnd();   /* advance the PRNG for a wide spawn range */
        for (int i = 0; i < SH_ENEMIES; i++) {
            if (!sg_g.sh_eo[i]) {
                uint8_t kinds = 1 + sg_g.level / 2;      /* 1..4 unlocked kinds */
                if (kinds > 4) {
                    kinds = 4;
                }
                uint8_t type = (uint8_t)((sg_g.rnd >> 20) % kinds);
                if (sg_g.level >= 4 && 0 == (sg_g.sh_kills % 12) && sg_g.sh_kills > 0) {
                    int boss_alive = 0;                 /* at most one boss */
                    for (int k = 0; k < SH_ENEMIES; k++) {
                        if (sg_g.sh_eo[k] && 3 == sg_g.sh_etype[k]) {
                            boss_alive = 1;
                        }
                    }
                    if (!boss_alive) {
                        type = 3;                        /* periodic boss */
                    }
                }
                sg_g.sh_eo[i]    = 1;
                sg_g.sh_ex[i]    = (float)(24 + (int)((sg_g.rnd >> 8) % 190));
                sg_g.sh_ey[i]    = -14.0f;
                sg_g.sh_etype[i] = type;
                sg_g.sh_ehp[i]   = (3 == type) ? (uint8_t)(4 + sg_g.level / 2)
                                               : (uint8_t)(1 + (sg_g.level - 1) / 3);
                break;
            }
        }
    }

    /* Faster monsters per feedback: level 1 is 1.6 px/tick (~53 px/s,
     * was 33), ramp +0.30/level and cap 4.4 (was 3.4). A run crosses the
     * stage in ~3.6 s instead of ~5.8 s, so the wave cadence has bite. */
    float v = 1.6f + (sg_g.level - 1) * 0.30f + sg_g.sh_score / 75.0f;
    if (v > 4.4f) {
        v = 4.4f;
    }
    for (int i = 0; i < SH_ENEMIES; i++) {
        if (!sg_g.sh_eo[i]) {
            continue;
        }
        sg_g.sh_ey[i] += v;
        for (int b = 0; b < SH_BULLETS; b++) {
            if (!sg_g.sh_bo[b]) {
                continue;
            }
            int dx = (int)sg_g.sh_bx[b] - (int)sg_g.sh_ex[i];
            int dy = (int)sg_g.sh_by[b] - (int)sg_g.sh_ey[i];
            if (dx < 0) dx = -dx;
            if (dy < 0) dy = -dy;
            int hit = (3 == sg_g.sh_etype[i]) ? 16 : 12;
            if (dx < hit && dy < hit) {
                sg_g.sh_bo[b] = 0;
                if (sg_g.sh_ehp[i] > 1) {
                    sg_g.sh_ehp[i]--;            /* armoured: needs more hits */
                    __sfx(SFX_HIT);
                    __shooter_score();
                } else {
                    sg_g.sh_eo[i] = 0;
                    sg_g.sh_kills++;
                    int base = (3 == sg_g.sh_etype[i]) ? 50 : 10;
                    __fx_spawn((int)sg_g.sh_ex[i], (int)sg_g.sh_ey[i], FX_BOOM);
                    /* every 5th kill drops a capsule: alternating spread
                     * shots and shields gives both offense and defence */
                    if (!sg_g.sh_pw_on && 0 == (sg_g.sh_kills % 5)) {
                        sg_g.sh_pw_on = 1;
                        sg_g.sh_pw_kind = (uint8_t)(__rnd8() & 1);
                        sg_g.sh_pw_x = sg_g.sh_ex[i];
                        sg_g.sh_pw_y = sg_g.sh_ey[i];
                    }
                    if (0 == sg_g.sh_kills % 8) {   /* 8 kills -> next level */
                        __level_up();
                        if (sg_g.sh_life < 5) {
                            sg_g.sh_life++;      /* level reward: +1 life */
                        }
                    }
                    char ex[24];
                    if (sg_g.sh_spread_lv) {
                        snprintf(ex, sizeof(ex), "%d命 散弹x%d%s", sg_g.sh_life,
                                 2 * (int)sg_g.sh_spread_lv + 1,
                                 sg_g.sh_shield ? " 盾" : "");
                    } else {
                        snprintf(ex, sizeof(ex), "%d命%s", sg_g.sh_life,
                                 sg_g.sh_shield ? " 盾" : "");
                    }
                    __score_hit(&sg_g.sh_score, base, ex);
                }
                break;
            }
        }
        if (!sg_g.sh_eo[i]) {
            continue;
        }
        if (sg_g.sh_ey[i] > GAME_H - 8) {
            sg_g.sh_eo[i] = 0;
            if (sg_g.sh_shield) {
                sg_g.sh_shield = 0;        /* shield absorbs the leak */
                __fx_spawn(sg_g.sh_x, sg_g.sh_y, FX_RING);
                __sfx(SFX_PICKUP);
                __hud(sg_g.sh_score, "护盾抵消");
            } else {
                sg_g.sh_life--;
                __shooter_score();
            }
            if (sg_g.sh_life <= 0) {
                sg_g.sh_over = 1;
                __overlay_result("GAME OVER", sg_g.sh_score);
                return;
            }
        }
    }
    __shooter_draw();
}

/* ---------------- LED tile matching (1D Zuma) ----------------
 * Ported from the Gitee "led-tile-matching" game: a 1D strip of LD_CELLS
 * slots. Falling blocks use a FIXED colour sequence (learnable); the player
 * fires same-colour bullets to clear them. Same colour = combo +1, wrong
 * colour = -1 life. 3 combo grants a life, 9 combo fires a purple laser that
 * sweeps the strip and levels up. 8 lives = win, 0 = lose. */

#define LD_COLOR_NONE   0
#define LD_COLOR_RED    1
#define LD_COLOR_GREEN  2
#define LD_COLOR_BLUE   3
#define LD_COLOR_PURPLE 4

static const uint8_t s_ld_fall_seq[LD_SEQ_LEN] = {
    LD_COLOR_RED, LD_COLOR_GREEN, LD_COLOR_RED, LD_COLOR_RED,
    LD_COLOR_BLUE, LD_COLOR_GREEN, LD_COLOR_BLUE, LD_COLOR_RED,
    LD_COLOR_GREEN, LD_COLOR_GREEN, LD_COLOR_RED, LD_COLOR_BLUE,
    LD_COLOR_RED, LD_COLOR_BLUE, LD_COLOR_GREEN, LD_COLOR_RED
};

/* ---- LED game audio: the ORIGINAL clip pack (MP3, see kb_game_sfx.c) ----
 * These are real recorded effects, not the tiny synthesised blips used by the
 * other games. Same global hardware gain as everything else, so board volume
 * applies. Clips are short, so we do not throttle to a strict gap; we only
 * avoid restarting the SAME clip within 60 ms, which would stutter. */
typedef enum {
    LD_SFX_FIRE = 0,      /* laser.mp3        - fired a bullet */
    LD_SFX_CLEAR,         /* xiaochu.mp3      - same-colour clear */
    LD_SFX_MISS,          /* cuowuwengweng    - wrong colour, -1 life */
    LD_SFX_START,         /* readygo.mp3      - round begins */
    LD_SFX_WIN,           /* kaishi.mp3       - 8 lives, victory */
    LD_SFX_LASER,         /* jingbao.mp3      - 9-combo laser alarm */
    LD_SFX_COMBO3,        /* bibibi.mp3       - 3-combo +1 life */
    LD_SFX_LEVEL,         /* dududu.mp3       - level up */
    LD_SFX_OVER,          /* cuowu.mp3        - out of lives */
} LD_SFX_E;

static void __ld_sfx(int kind)
{
    static uint32_t s_last_ms[9];
    static const uint8_t *const tbl_data[9] = {
        sfx_laser, sfx_xiaochu, sfx_cuowuwengweng, sfx_readygo, sfx_kaishi,
        sfx_jingbao, sfx_bibibi, sfx_dududu, sfx_cuowu
    };
    static const uint32_t tbl_len[9] = {
        sizeof(sfx_laser), sizeof(sfx_xiaochu), sizeof(sfx_cuowuwengweng),
        sizeof(sfx_readygo), sizeof(sfx_kaishi), sizeof(sfx_jingbao),
        sizeof(sfx_bibibi), sizeof(sfx_dududu), sizeof(sfx_cuowu)
    };
    if (kind < 0 || kind >= 9) {
        return;
    }
    uint32_t now = lv_tick_get();
    /* Every cue restarts the shared MP3 decoder, so keep the rate sensible:
     * the original game throttled its fire sound to 200 ms, clears/misses to
     * ~90 ms, and the special cues to ~120 ms. START/WIN/OVER are one-shots
     * (0 = no guard); everything else must not machine-gun the decoder. */
    uint32_t guard = 0u;
    switch (kind) {
    case LD_SFX_START:
    case LD_SFX_WIN:
    case LD_SFX_OVER:
        guard = 0u;
        break;
    case LD_SFX_FIRE:
        guard = 200u;
        break;
    case LD_SFX_CLEAR:
    case LD_SFX_MISS:
        guard = 90u;
        break;
    default:                 /* COMBO3 / LASER / LEVEL */
        guard = 120u;
        break;
    }
    if (guard && (uint32_t)(now - s_last_ms[kind]) < guard) {
        return;
    }
    s_last_ms[kind] = now;
    ai_audio_play_data(AI_AUDIO_CODEC_MP3, (uint8_t *)tbl_data[kind],
                       tbl_len[kind]);
}

static uint16_t __ld_color(uint8_t c)
{
    switch (c) {
    case LD_COLOR_RED:    return C565(238, 78, 66);
    case LD_COLOR_GREEN:  return C565(74, 200, 108);
    case LD_COLOR_BLUE:   return C565(72, 148, 238);
    case LD_COLOR_PURPLE: return C565(190, 90, 226);
    default:              return C565(38, 54, 62);
    }
}

/* ---- physical LED strip (7x WS2812) ------------------------------------
 * The board has 7 real LEDs: LED1..LED6 sit under keys K1..K6, LED7 is the
 * encoder ring. They are the "灯带" from the original game, so the screen
 * version mirrors the 72-cell strip onto them:
 *   LED1..LED6 = six 12-cell windows, bottom of the strip first. Each LED
 *                shows the LOWEST block in its window (the one closest to the
 *                player), dark-cyan when the window is empty so the whole
 *                strip always looks powered.
 *   LED7       = the colour currently loaded in the cannon (encoder ring).
 * Without this the LEDs just stayed in KB_LED_ST_OFF, which is why the strip
 * looked dead even though the screen was drawing fine. */
static const uint8_t s_ld_rgb[5][3] = {
    {  0,   0,   0},   /* LD_COLOR_NONE   */
    {238,  78,  66},   /* LD_COLOR_RED    */
    { 74, 200, 108},   /* LD_COLOR_GREEN  */
    { 72, 148, 238},   /* LD_COLOR_BLUE   */
    {198, 106, 232},   /* LD_COLOR_PURPLE */
};

#define LD_LED_SEGS   (KB_LEDS_GAME_NUM - 1)          /* 6 key LEDs */
#define LD_LED_CELLS  (LD_CELLS / LD_LED_SEGS)        /* 12 cells each */

/* Brightness budget for the EXTERNAL strip. kb_leds clamps every channel to
 * KB_STRIP_MAX_LEVEL, so values here must be given in 0..40 already. A 150-LED
 * strip at full scale would draw amps; these values keep it in the low
 * hundreds of mA while still reading clearly in a dim room. */
#define LD_STRIP_CELL_IDLE {  1,  4,  5 }   /* unlit cell: faint cyan */

#if (KB_STRIP_NUM > 0)
/* One colour per 1D cell, rebuilt every frame: 0 = empty, else a strip-scale
 * RGB. The external strip resamples this table to its own LED count, so any
 * strip length (30 / 72 / 150 ...) lines up with the 72-cell board. */
static uint8_t s_ld_cell_rgb[LD_CELLS][3];
static uint8_t s_ld_strip_rgb[KB_STRIP_NUM][3];

/* Map a game colour to the strip's brightness scale (0..40). */
static void __ld_strip_color(uint8_t color, uint8_t out[3])
{
    out[0] = (uint8_t)(s_ld_rgb[color][0] * 40 / 255);
    out[1] = (uint8_t)(s_ld_rgb[color][1] * 40 / 255);
    out[2] = (uint8_t)(s_ld_rgb[color][2] * 40 / 255);
    /* keep at least one count so a "red" never renders as black */
    if (out[0] + out[1] + out[2] == 0) {
        out[0] = 1;
    }
}
#endif

static void __ld_leds(void)
{
    uint8_t rgb[KB_LEDS_GAME_NUM][3];

    for (int s = 0; s < LD_LED_SEGS; s++) {
        int lo = s * LD_LED_CELLS;
        int hi = lo + LD_LED_CELLS - 1;
        int best = -1;
        for (int f = 0; f < LD_MAX_FALL; f++) {
            if (!sg_g.ld_fall_on[f]) {
                continue;
            }
            if (sg_g.ld_fall_pos[f] < lo || sg_g.ld_fall_pos[f] > hi) {
                continue;
            }
            if (best < 0 || sg_g.ld_fall_pos[f] < sg_g.ld_fall_pos[best]) {
                best = f;
            }
        }
        if (best >= 0) {
            rgb[s][0] = s_ld_rgb[sg_g.ld_fall_color[best]][0];
            rgb[s][1] = s_ld_rgb[sg_g.ld_fall_color[best]][1];
            rgb[s][2] = s_ld_rgb[sg_g.ld_fall_color[best]][2];
        } else {
            /* empty window: clearly lit cyan so the bar reads as "powered on".
             * These are full-scale values; kb_leds halves them to fit the LED
             * current budget, so a dim-looking constant here would be black. */
            rgb[s][0] = 100;
            rgb[s][1] = 210;
            rgb[s][2] = 230;
        }
    }
    /* encoder ring = loaded colour */
    rgb[LD_LED_SEGS][0] = s_ld_rgb[sg_g.ld_sel_color][0];
    rgb[LD_LED_SEGS][1] = s_ld_rgb[sg_g.ld_sel_color][1];
    rgb[LD_LED_SEGS][2] = s_ld_rgb[sg_g.ld_sel_color][2];

#if (KB_STRIP_NUM > 0)
    /* 1. per-cell colours for the 72-cell board */
    const uint8_t idle[3] = LD_STRIP_CELL_IDLE;
    for (int c = 0; c < LD_CELLS; c++) {
        memcpy(s_ld_cell_rgb[c], idle, 3);
    }
    for (int f = 0; f < LD_MAX_FALL; f++) {
        if (!sg_g.ld_fall_on[f]) {
            continue;
        }
        int p = sg_g.ld_fall_pos[f];
        if (p < 0 || p >= LD_CELLS) {
            continue;
        }
        __ld_strip_color(sg_g.ld_fall_color[f], s_ld_cell_rgb[p]);
    }
    /* player bullets and the loaded colour also show up on the strip */
    for (int p = 0; p < LD_MAX_SHOT; p++) {
        if (!sg_g.ld_shot_on[p]) {
            continue;
        }
        int c = sg_g.ld_shot_pos[p];
        if (c < 0 || c >= LD_CELLS) {
            continue;
        }
        __ld_strip_color(sg_g.ld_shot_color[p], s_ld_cell_rgb[c]);
    }

    /* 2. resample 72 cells onto however many LEDs the strip really has.
     *    strip LED 0 = bottom of the board (the player end); flip the index
     *    if your strip is mounted the other way round. */
    for (int i = 0; i < KB_STRIP_NUM; i++) {
        int c = i * LD_CELLS / KB_STRIP_NUM;
        if (c >= LD_CELLS) {
            c = LD_CELLS - 1;
        }
        s_ld_strip_rgb[i][0] = s_ld_cell_rgb[c][0];
        s_ld_strip_rgb[i][1] = s_ld_cell_rgb[c][1];
        s_ld_strip_rgb[i][2] = s_ld_cell_rgb[c][2];
    }

    kb_leds_game_paint((const uint8_t (*)[3])rgb,
                       (const uint8_t (*)[3])s_ld_strip_rgb, KB_STRIP_NUM);
#else
    kb_leds_game_paint((const uint8_t (*)[3])rgb, NULL, 0);
#endif
}

static void __ld_score(void)
{
    char ex[24];
    snprintf(ex, sizeof(ex), "%d命 %d连", sg_g.ld_lives, sg_g.ld_combo);
    __hud(sg_g.ld_score, ex);
}

static void __ld_start(void)
{
    memset(sg_g.ld_fall_on, 0, sizeof(sg_g.ld_fall_on));
    memset(sg_g.ld_fall_color, 0, sizeof(sg_g.ld_fall_color));
    memset(sg_g.ld_fall_speed, 0, sizeof(sg_g.ld_fall_speed));
    memset(sg_g.ld_fall_tc, 0, sizeof(sg_g.ld_fall_tc));
    memset(sg_g.ld_fall_pos, 0, sizeof(sg_g.ld_fall_pos));
    memset(sg_g.ld_fall_prev, 0, sizeof(sg_g.ld_fall_prev));
    memset(sg_g.ld_shot_on, 0, sizeof(sg_g.ld_shot_on));
    memset(sg_g.ld_shot_color, 0, sizeof(sg_g.ld_shot_color));
    memset(sg_g.ld_shot_tc, 0, sizeof(sg_g.ld_shot_tc));
    memset(sg_g.ld_shot_pos, 0, sizeof(sg_g.ld_shot_pos));
    memset(sg_g.ld_shot_prev, 0, sizeof(sg_g.ld_shot_prev));
    sg_g.ld_sel_color = LD_COLOR_RED;
    sg_g.ld_combo   = 0;
    sg_g.ld_lives   = LD_LIVES_INIT;
    sg_g.ld_seq     = 0;
    sg_g.ld_score   = 0;
    sg_g.ld_laser   = 0;
    sg_g.ld_laser_spawn_ctr = 0;
    sg_g.ld_laser_fired = 0;
    sg_g.ld_over    = 0;
    sg_g.ld_paused  = 0;
    __overlay_hide();
    __level_reset();
    __ld_score();
    __ld_sfx(LD_SFX_START);       /* "ready...go" from the original pack */
}

/** Fire a bullet of the chosen colour from slot 0 (or player slot). */
static void __ld_fire(uint8_t color)
{
    if (sg_g.ld_over || sg_g.ld_paused || sg_g.ld_laser) {
        return;
    }
    for (int i = 0; i < LD_MAX_SHOT; i++) {
        if (!sg_g.ld_shot_on[i]) {
            sg_g.ld_shot_on[i] = 1;
            sg_g.ld_shot_pos[i] = 0;
            sg_g.ld_shot_prev[i] = 0;
            sg_g.ld_shot_color[i] = color;
            sg_g.ld_shot_tc[i] = 0;
            __ld_sfx(LD_SFX_FIRE);
            return;
        }
    }
}

/** Spawn one falling block from the top (LD_CELLS-1) using the fixed seq. */
static void __ld_spawn_one(void)
{
    for (int i = 0; i < LD_MAX_FALL; i++) {
        if (!sg_g.ld_fall_on[i]) {
            int sp = LD_FALL_BASE - (int)sg_g.level / 2;
            sg_g.ld_fall_on[i] = 1;
            sg_g.ld_fall_pos[i] = LD_CELLS - 1;
            sg_g.ld_fall_prev[i] = LD_CELLS - 1;
            sg_g.ld_fall_color[i] = s_ld_fall_seq[sg_g.ld_seq % LD_SEQ_LEN];
            sg_g.ld_seq++;
            sg_g.ld_fall_speed[i] = (uint8_t)(sp < 1 ? 1 : sp);
            sg_g.ld_fall_tc[i] = 0;
            return;
        }
    }
}

/** Laser: fire 4 purple bullets upward at intervals; they clear every
 *  falling block in their swept range. When all are consumed, level up. */
static void __ld_laser_tick(void)
{
    if (!sg_g.ld_laser) {
        return;
    }
    if (++sg_g.ld_laser_spawn_ctr >= 3 && sg_g.ld_laser_fired < 4) {
        for (int i = 0; i < LD_MAX_SHOT; i++) {
            if (!sg_g.ld_shot_on[i]) {
                sg_g.ld_shot_on[i] = 1;
                sg_g.ld_shot_pos[i] = 0;
                sg_g.ld_shot_prev[i] = 0;
                sg_g.ld_shot_color[i] = LD_COLOR_PURPLE;
                sg_g.ld_shot_tc[i] = 0;
                sg_g.ld_laser_fired++;
                sg_g.ld_laser_spawn_ctr = 0;
                break;
            }
        }
    }
    if (sg_g.ld_laser_fired >= 4) {
        bool all_done = true;
        for (int p = 0; p < LD_MAX_SHOT; p++) {
            if (sg_g.ld_shot_on[p] && LD_COLOR_PURPLE == sg_g.ld_shot_color[p]) {
                all_done = false;
                break;
            }
        }
        if (all_done) {
            memset(sg_g.ld_fall_on, 0, sizeof(sg_g.ld_fall_on));
            sg_g.ld_laser = 0;
            __level_up();
            __ld_sfx(LD_SFX_LEVEL);   /* "dududu" level-up clip */
        }
    }
}

static void __ld_draw(void)
{
    uint16_t *fb = (uint16_t *)sg_g.cbuf;

    /* deep night-sky gradient backdrop */
    for (int y = 0; y < GAME_H; y++) {
        int t = y * 100 / GAME_H;
        __rect(fb, 0, y, GAME_W, 1, C565(18 + t / 8, 34 + t / 5, 52 + t / 4));
    }
    /* subtle stars */
    for (int i = 0; i < 22; i++) {
        int sx = (i * 47 + 11) % GAME_W;
        int sy = (i * 31 + (int)(sg_g.anim_phase / 6)) % GAME_H;
        __px(fb, sx, sy, C565(150, 178, 200));
    }

    /* the 1D strip: vertical track down the centre, slot 0 = bottom.
     * The strip is DRAWN AS A LIT LED COLUMN - the old colours (28,46,58 on a
     * 30,54,77 sky) were darker than the backdrop, so the strip was invisible
     * and the board looked "unlit". Layered glow: dark halo -> hot rim ->
     * bright track, so it reads as a glowing bar even with no blocks on it. */
    int cx = GAME_W / 2;
    int top = 14, bottom = GAME_H - 26;      /* usable strip pixel span */
    int span = bottom - top;
    /* outer halo (three nested shells, cooler + darker the further out) */
    __rrect(fb, cx - 19, top - 8, 39, span + 18, C565(26, 54, 66));
    __rrect(fb, cx - 17, top - 6, 35, span + 14, C565(34, 84, 98));
    __rrect(fb, cx - 15, top - 4, 31, span + 10, C565(46, 124, 140));
    /* the lit track itself */
    __rrect(fb, cx - 13, top - 2, 27, span + 6, C565(58, 108, 122));
    /* hot rim on both long edges = the LED "tube" glowing */
    __rect(fb, cx - 13, top - 2, 2, span + 6, C565(126, 236, 246));
    __rect(fb, cx + 12, top - 2, 2, span + 6, C565(126, 236, 246));
    /* dim LED bead lattice inside the tube, every 3rd slot */
    for (int i = 0; i < LD_CELLS; i += 3) {
        int by = bottom - (i * span / LD_CELLS);
        __rect(fb, cx - 3, by, 7, 1, C565(96, 172, 186));
    }
    /* brighter slot ticks every 6 cells */
    for (int i = 0; i <= LD_CELLS; i += 6) {
        int y = bottom - (i * span / LD_CELLS);
        __rect(fb, cx - 13, y, 27, 1, C565(150, 214, 224));
    }
    /* slot -> pixel y */
#define LD_Y(pos) (bottom - (pos) * span / LD_CELLS)

    /* falling blocks (higher priority, drawn last among pieces) */
    for (int i = 0; i < LD_MAX_FALL; i++) {
        if (!sg_g.ld_fall_on[i]) {
            continue;
        }
        int y = LD_Y(sg_g.ld_fall_pos[i]);
        uint16_t c = __ld_color(sg_g.ld_fall_color[i]);
        __rrect(fb, cx - 11, y - 3, 23, 6, c);
        __rect(fb, cx - 9, y - 2, 4, 2, __lighten(120, 150, 170, 40));
    }
    /* player bullets */
    for (int i = 0; i < LD_MAX_SHOT; i++) {
        if (!sg_g.ld_shot_on[i]) {
            continue;
        }
        int y = LD_Y(sg_g.ld_shot_pos[i]);
        uint16_t c = __ld_color(sg_g.ld_shot_color[i]);
        if (LD_COLOR_PURPLE == sg_g.ld_shot_color[i]) {
            __disc(fb, cx, y, 6, c);
            __rect(fb, cx - 2, y + 3, 5, span / LD_CELLS * 2 + 2, C565(120, 60, 150));
        } else {
            __rrect(fb, cx - 9, y - 2, 19, 5, c);
            __rect(fb, cx - 7, y - 1, 3, 2, C565(235, 245, 250));
        }
    }
#undef LD_Y

    /* player cannon at the bottom: shows the selected colour */
    uint16_t sel = __ld_color(sg_g.ld_sel_color);
    __rect(fb, cx - 16, bottom + 3, 33, 8, C565(60, 82, 96));
    __disc(fb, cx, bottom + 7, 5, sel);
    __disc(fb, cx, bottom + 7, 2, C565(245, 252, 255));

    /* life dots along the very bottom */
    for (int i = 0; i < LD_LIVES_MAX; i++) {
        int lx = 16 + i * 8;
        __disc(fb, lx, GAME_H - 6, 3,
               i < sg_g.ld_lives ? C565(90, 230, 140) : C565(46, 62, 70));
    }
    /* laser charge indicator: combo progress toward 9 */
    for (int i = 0; i < LD_LASER_C9; i++) {
        int px = GAME_W - 16 - (LD_LASER_C9 - 1 - i) * 8;
        __disc(fb, px, GAME_H - 6, 3,
               i < sg_g.ld_combo ? C565(198, 106, 232) : C565(46, 62, 70));
    }

    __fx_draw(fb);
    lv_obj_invalidate(sg_g.canvas);

    /* keep the physical 7-LED strip in sync with what is on screen */
    __ld_leds();
}

static void __ld_tick(lv_timer_t *t)
{
    (void)t;
    if (sg_g.ld_over || sg_g.ld_paused) {
        return;
    }
    sg_g.anim_phase++;
    __level_tick();
    __fx_tick();

    /* victory: lives reached the max */
    if (sg_g.ld_lives >= LD_LIVES_MAX) {
        sg_g.ld_over = 2;
        __overlay_result(GAME_TR("通关胜利", "YOU WIN"), sg_g.ld_score);
        __ld_sfx(LD_SFX_WIN);     /* real victory jingle replaces the beep */
        return;
    }

    /* snapshot positions for swept collision */
    for (int i = 0; i < LD_MAX_FALL; i++) {
        sg_g.ld_fall_prev[i] = sg_g.ld_fall_pos[i];
    }
    for (int p = 0; p < LD_MAX_SHOT; p++) {
        sg_g.ld_shot_prev[p] = sg_g.ld_shot_pos[p];
    }

    /* spawn: keep a rolling gap between the newest block and the top */
    {
        int max_pos = -1;
        for (int i = 0; i < LD_MAX_FALL; i++) {
            if (sg_g.ld_fall_on[i] && sg_g.ld_fall_pos[i] > max_pos) {
                max_pos = sg_g.ld_fall_pos[i];
            }
        }
        int gap = 3 + (sg_g.ld_seq % 4);
        if (max_pos < 0 || max_pos <= LD_CELLS - 1 - gap) {
            __ld_spawn_one();
        }
    }

    /* move falling blocks downward (toward slot 0) */
    for (int i = 0; i < LD_MAX_FALL; i++) {
        if (!sg_g.ld_fall_on[i]) {
            continue;
        }
        if (++sg_g.ld_fall_tc[i] >= sg_g.ld_fall_speed[i]) {
            sg_g.ld_fall_tc[i] = 0;
            sg_g.ld_fall_pos[i]--;
            if (sg_g.ld_fall_pos[i] < 0) {
                sg_g.ld_fall_on[i] = 0;   /* leaked: no life loss in 1D zuma */
            }
        }
    }

    /* move player bullets upward; purple laser accelerates 2->8 cells/tick */
    for (int p = 0; p < LD_MAX_SHOT; p++) {
        if (!sg_g.ld_shot_on[p]) {
            continue;
        }
        int steps = 1;
        if (LD_COLOR_PURPLE == sg_g.ld_shot_color[p]) {
            sg_g.ld_shot_tc[p]++;
            steps = 2 + sg_g.ld_shot_tc[p] / 3;
            if (steps > 8) {
                steps = 8;
            }
        }
        sg_g.ld_shot_pos[p] += steps;
        if (sg_g.ld_shot_pos[p] >= LD_CELLS) {
            sg_g.ld_shot_on[p] = 0;
        }
    }

    __ld_laser_tick();

    /* Phase A: purple lasers clear every falling block in the swept range */
    for (int p = 0; p < LD_MAX_SHOT; p++) {
        if (!sg_g.ld_shot_on[p] || LD_COLOR_PURPLE != sg_g.ld_shot_color[p]) {
            continue;
        }
        int lo = sg_g.ld_shot_prev[p], hi = sg_g.ld_shot_pos[p];
        for (int f = 0; f < LD_MAX_FALL; f++) {
            if (sg_g.ld_fall_on[f] && sg_g.ld_fall_pos[f] >= lo &&
                sg_g.ld_fall_pos[f] <= hi) {
                sg_g.ld_fall_on[f] = 0;
                __fx_spawn(GAME_W / 2, GAME_H - 26 - sg_g.ld_fall_pos[f] * 2,
                           FX_BOOM);
            }
        }
    }

    /* Phase B: normal bullets vs falling blocks (swept + same-cell) */
    for (int p = 0; p < LD_MAX_SHOT; p++) {
        if (!sg_g.ld_shot_on[p] || LD_COLOR_PURPLE == sg_g.ld_shot_color[p]) {
            continue;
        }
        int same_f = -1, diff_f = -1;
        for (int f = 0; f < LD_MAX_FALL; f++) {
            if (!sg_g.ld_fall_on[f]) {
                continue;
            }
            bool pos_match = (sg_g.ld_fall_pos[f] == sg_g.ld_shot_pos[p]);
            bool crossed = (sg_g.ld_shot_prev[p] < sg_g.ld_fall_prev[f] &&
                            sg_g.ld_shot_pos[p] >= sg_g.ld_fall_pos[f]);
            if (!pos_match && !crossed) {
                continue;
            }
            if (sg_g.ld_fall_color[f] == sg_g.ld_shot_color[p]) {
                same_f = f;
                break;
            }
            if (diff_f < 0) {
                diff_f = f;
            }
        }
        int chosen = (same_f >= 0) ? same_f : diff_f;
        if (chosen < 0) {
            continue;
        }
        int pos_y = GAME_H - 26 - sg_g.ld_fall_pos[chosen] * 2;
        if (sg_g.ld_fall_color[chosen] == sg_g.ld_shot_color[p]) {
            /* HIT: clear both, grow combo */
            sg_g.ld_fall_on[chosen] = 0;
            sg_g.ld_shot_on[p] = 0;
            sg_g.ld_combo++;
            sg_g.ld_score += 10 * (1 + sg_g.ld_combo / 3);
            __fx_spawn(GAME_W / 2, pos_y, FX_STAR);
            __ld_sfx(LD_SFX_CLEAR);
            if (0 == sg_g.ld_combo % LD_LASER_C3 &&
                sg_g.ld_lives < LD_LIVES_MAX) {
                sg_g.ld_lives++;                 /* 3 combo -> +1 life */
                __ld_sfx(LD_SFX_COMBO3);
            }
            if (sg_g.ld_combo >= LD_LASER_C9 && !sg_g.ld_laser) {
                /* 9 combo -> purple laser sweep + reset combo */
                sg_g.ld_laser = 1;
                sg_g.ld_laser_spawn_ctr = 0;
                sg_g.ld_laser_fired = 0;
                sg_g.ld_combo = 0;
                __ld_sfx(LD_SFX_LASER);      /* 9-combo alarm */
            }
            __ld_score();
        } else {
            /* MISS: bullet gone, combo reset, life lost */
            sg_g.ld_shot_on[p] = 0;
            sg_g.ld_combo = 0;
            sg_g.ld_lives--;
            __fx_spawn(GAME_W / 2, pos_y, FX_BOOM);
            __ld_sfx(LD_SFX_MISS);
            __ld_score();
            if (sg_g.ld_lives <= 0) {
                sg_g.ld_over = 1;
                __overlay_result(GAME_TR("游戏结束", "GAME OVER"), sg_g.ld_score);
                /* __overlay_result already played a synthesised failure beep;
                 * the real "cuowu" clip replaces it, so play AFTER it. */
                __ld_sfx(LD_SFX_OVER);
                return;
            }
        }
    }

    __ld_draw();
}

/* ---------------- menu / screens ---------------- */

static void __menu_update(void)
{
    for (int i = 0; i < MENU_ITEMS; i++) {
        BOOL_T sel = (i == sg_g.menu_sel);
        lv_obj_set_style_bg_color(sg_g.menu_item[i],
            lv_color_hex(sel ? 0x2E9E86 : 0xFFFFFF), 0);
        lv_obj_set_style_bg_grad_color(sg_g.menu_item[i],
            lv_color_hex(sel ? 0x57C6A2 : 0xFFFFFF), 0);
        lv_obj_set_style_bg_grad_dir(sg_g.menu_item[i], LV_GRAD_DIR_HOR, 0);
        lv_obj_set_style_bg_opa(sg_g.menu_item[i], sel ? LV_OPA_COVER : LV_OPA_70, 0);
        lv_obj_set_style_border_color(sg_g.menu_item[i],
            lv_color_hex(sel ? 0xE6C77A : 0xB9DCCB), 0);
        lv_obj_set_style_shadow_width(sg_g.menu_item[i], sel ? 10 : 4, 0);
        lv_obj_set_style_shadow_opa(sg_g.menu_item[i], LV_OPA_40, 0);
        lv_obj_set_style_shadow_color(sg_g.menu_item[i],
            lv_color_hex(sel ? 0x57C6A2 : 0xA9CFC0), 0);
        lv_obj_set_style_text_color(sg_g.menu_item[i],
            lv_color_hex(sel ? 0xFFFFFF : 0x2C5A50), 0);
        if (sg_g.menu_dot[i]) {
            lv_obj_set_style_bg_color(sg_g.menu_dot[i],
                lv_color_hex(sel ? 0xFFE3A0 : 0x8FC4B2), 0);
        }
    }
}

static void __ui_ensure(void)
{
    const lv_font_t *font = ai_ui_get_text_font();

    if (sg_g.root) {
        return;
    }

    /* fullscreen jade gradient on the top layer: chat screen is untouched */
    sg_g.root = lv_obj_create(lv_layer_top());
    lv_obj_set_size(sg_g.root, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_color(sg_g.root, lv_color_hex(0xEAF8EE), 0);
    lv_obj_set_style_bg_grad_color(sg_g.root, lv_color_hex(0xA9DCC8), 0);
    lv_obj_set_style_bg_grad_dir(sg_g.root, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(sg_g.root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sg_g.root, 0, 0);
    lv_obj_set_style_radius(sg_g.root, 0, 0);
    lv_obj_set_style_pad_all(sg_g.root, 0, 0);
    lv_obj_clear_flag(sg_g.root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sg_g.root, LV_OBJ_FLAG_HIDDEN);

    /* ---- menu ---- */
    sg_g.menu_box = lv_obj_create(sg_g.root);
    lv_obj_remove_style_all(sg_g.menu_box);
    lv_obj_set_size(sg_g.menu_box, LV_HOR_RES, LV_VER_RES);
    lv_obj_clear_flag(sg_g.menu_box, LV_OBJ_FLAG_SCROLLABLE);

    /* faint cloud rings */
    for (int i = 0; i < 2; i++) {
        lv_obj_t *glow = lv_obj_create(sg_g.menu_box);
        lv_obj_remove_style_all(glow);
        lv_obj_set_size(glow, 160, 160);
        lv_obj_set_style_radius(glow, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(glow, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_opa(glow, LV_OPA_20, 0);
        lv_obj_align(glow, i ? LV_ALIGN_BOTTOM_RIGHT : LV_ALIGN_TOP_LEFT,
                     i ? -50 : -54, i ? 46 : -44);
        lv_obj_clear_flag(glow, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    }

    lv_obj_t *caption = lv_label_create(sg_g.menu_box);
    lv_obj_set_style_text_font(caption, font, 0);
    lv_obj_set_style_text_color(caption, lv_color_hex(0x1F5A50), 0);
    lv_label_set_text(caption, GAME_TR("游 戏 菜 单", "G A M E S"));
    lv_obj_align(caption, LV_ALIGN_TOP_MID, 0, 6);
    sg_g.menu_caption = caption;

    lv_obj_t *sub = lv_label_create(sg_g.menu_box);
    lv_obj_set_style_text_font(sub, font, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(0x4C8578), 0);
    lv_label_set_text(sub, GAME_TR("选择游戏", "Pick a game"));
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 28);
    sg_g.menu_sub = sub;

    lv_obj_t *divider = lv_obj_create(sg_g.menu_box);
    lv_obj_remove_style_all(divider);
    lv_obj_set_size(divider, 110, 2);
    lv_obj_set_style_bg_color(divider, lv_color_hex(0xE6C77A), 0);
    lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    lv_obj_align(divider, LV_ALIGN_TOP_MID, 0, 50);
    lv_obj_clear_flag(divider, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < MENU_ITEMS; i++) {
        lv_obj_t *it = lv_obj_create(sg_g.menu_box);
        lv_obj_set_size(it, 180, 28);
        lv_obj_align(it, LV_ALIGN_TOP_MID, 0, 56 + i * 30);
        lv_obj_set_style_radius(it, 12, 0);
        lv_obj_set_style_border_width(it, 2, 0);
        lv_obj_set_style_pad_all(it, 0, 0);
        lv_obj_clear_flag(it, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *lb = lv_label_create(it);
        lv_obj_set_style_text_font(lb, font, 0);
        lv_label_set_text(lb, __game_name(i));
        lv_obj_center(lb);

        lv_obj_t *dot = lv_obj_create(it);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 8, 8);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(0x8FC4B2), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_align(dot, LV_ALIGN_LEFT_MID, 10, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
        sg_g.menu_item[i] = it;
        sg_g.menu_dot[i] = dot;
    }

    lv_obj_t *hint = lv_label_create(sg_g.menu_box);
    lv_obj_set_style_text_font(hint, font, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x366B5E), 0);
    lv_label_set_text(hint, GAME_TR("K2/K5 选择  K1 开始  K3 暂停  K6 返回",
                                    "K2/K5 select  K1 start  K3 pause  K6 back"));
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -8);
    sg_g.menu_hint = hint;

    /* ---- game frame ---- */
    sg_g.game_box = lv_obj_create(sg_g.root);
    lv_obj_remove_style_all(sg_g.game_box);
    lv_obj_set_size(sg_g.game_box, LV_HOR_RES, LV_VER_RES);
    lv_obj_clear_flag(sg_g.game_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sg_g.game_box, LV_OBJ_FLAG_HIDDEN);

    /* translucent jade header strip */
    lv_obj_t *header = lv_obj_create(sg_g.game_box);
    lv_obj_remove_style_all(header);
    /* Two-line status header: a long state string (e.g. "第2关 180分 4命
     * 散弹x3 连x3") used to grow leftwards from the right edge and overlap
     * the game title on the same row. Title and stats now own separate
     * rows, and the canvas shifts down to keep them clear. */
    lv_obj_set_size(header, LV_HOR_RES, 46);
    lv_obj_align(header, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(header, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(header, LV_OPA_60, 0);
    lv_obj_set_style_border_width(header, 1, 0);
    lv_obj_set_style_border_color(header, lv_color_hex(0xB9DCCB), 0);
    lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_clear_flag(header, LV_OBJ_FLAG_SCROLLABLE);

    sg_g.title = lv_label_create(sg_g.game_box);
    lv_obj_set_style_text_font(sg_g.title, font, 0);
    lv_obj_set_style_text_color(sg_g.title, lv_color_hex(0x1F5A50), 0);
    lv_label_set_text(sg_g.title, "");
    lv_obj_align(sg_g.title, LV_ALIGN_TOP_LEFT, 8, 4);

    sg_g.score = lv_label_create(sg_g.game_box);
    lv_obj_set_style_text_font(sg_g.score, font, 0);
    lv_obj_set_style_text_color(sg_g.score, lv_color_hex(0xB07A26), 0);
    lv_label_set_text(sg_g.score, "");
    lv_obj_align(sg_g.score, LV_ALIGN_TOP_LEFT, 8, 24);

    /* 86KB canvas buffer lives in PSRAM to save internal SRAM */
    sg_g.cbuf = (uint8_t *)tal_psram_malloc(GAME_W * GAME_H * 2);
    if (sg_g.cbuf) {
        memset(sg_g.cbuf, 0, GAME_W * GAME_H * 2);
        sg_g.canvas = lv_canvas_create(sg_g.game_box);
        lv_canvas_set_buffer(sg_g.canvas, sg_g.cbuf, GAME_W, GAME_H, LV_COLOR_FORMAT_RGB565);
        lv_obj_align(sg_g.canvas, LV_ALIGN_TOP_MID, 0, 46);
        /* golden scroll frame around the 240x180 stage (screen is 320x240) */
        lv_obj_set_style_border_width(sg_g.canvas, 2, 0);
        lv_obj_set_style_border_color(sg_g.canvas, lv_color_hex(0xE6C77A), 0);
        lv_obj_set_style_shadow_width(sg_g.canvas, 12, 0);
        lv_obj_set_style_shadow_opa(sg_g.canvas, LV_OPA_30, 0);
        lv_obj_set_style_shadow_color(sg_g.canvas, lv_color_hex(0x4C8578), 0);
    }

    /* level-up banner: jade pill with golden border, hidden by default */
    sg_g.level_banner = lv_obj_create(sg_g.game_box);
    lv_obj_remove_style_all(sg_g.level_banner);
    lv_obj_set_size(sg_g.level_banner, 112, 36);
    lv_obj_align(sg_g.level_banner, LV_ALIGN_TOP_MID, 0, 100);
    lv_obj_set_style_bg_color(sg_g.level_banner, lv_color_hex(0x2E9E86), 0);
    lv_obj_set_style_bg_opa(sg_g.level_banner, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(sg_g.level_banner, 18, 0);
    lv_obj_set_style_border_width(sg_g.level_banner, 2, 0);
    lv_obj_set_style_border_color(sg_g.level_banner, lv_color_hex(0xE6C77A), 0);
    lv_obj_set_style_shadow_width(sg_g.level_banner, 10, 0);
    lv_obj_set_style_shadow_opa(sg_g.level_banner, LV_OPA_30, 0);
    lv_obj_set_style_shadow_color(sg_g.level_banner, lv_color_hex(0x2E6E60), 0);
    lv_obj_clear_flag(sg_g.level_banner,
                      LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    sg_g.level_banner_label = lv_label_create(sg_g.level_banner);
    lv_obj_set_style_text_font(sg_g.level_banner_label, font, 0);
    lv_obj_set_style_text_color(sg_g.level_banner_label, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(sg_g.level_banner_label, "第 2 关");
    lv_obj_center(sg_g.level_banner_label);
    lv_obj_add_flag(sg_g.level_banner, LV_OBJ_FLAG_HIDDEN);

    /* pause pill. Store the REAL lv_label, never the container: passing a
     * plain lv_obj to lv_label_set_text() reads a garbage text pointer and
     * crashes in vPortFree (the earlier black-screen reboot root cause). */
    sg_g.pause_banner = lv_obj_create(sg_g.game_box);
    lv_obj_remove_style_all(sg_g.pause_banner);
    lv_obj_set_size(sg_g.pause_banner, 152, 42);
    lv_obj_align(sg_g.pause_banner, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(sg_g.pause_banner, lv_color_hex(0x1F5A50), 0);
    lv_obj_set_style_bg_opa(sg_g.pause_banner, LV_OPA_90, 0);
    lv_obj_set_style_radius(sg_g.pause_banner, 20, 0);
    lv_obj_set_style_border_width(sg_g.pause_banner, 2, 0);
    lv_obj_set_style_border_color(sg_g.pause_banner, lv_color_hex(0xE6C77A), 0);
    lv_obj_clear_flag(sg_g.pause_banner,
                      LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    sg_g.pause_banner_label = lv_label_create(sg_g.pause_banner);
    lv_obj_set_style_text_font(sg_g.pause_banner_label, font, 0);
    lv_obj_set_style_text_color(sg_g.pause_banner_label, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(sg_g.pause_banner_label, "已暂停  K3继续");
    lv_obj_center(sg_g.pause_banner_label);
    lv_obj_add_flag(sg_g.pause_banner, LV_OBJ_FLAG_HIDDEN);

    /* result panel: pale jade card with two key-bound buttons */
    sg_g.overlay = lv_obj_create(sg_g.game_box);
    lv_obj_set_size(sg_g.overlay, 212, 132);
    lv_obj_align(sg_g.overlay, LV_ALIGN_TOP_MID, 0, 44);
    lv_obj_set_style_bg_color(sg_g.overlay, lv_color_hex(0xF2FBF6), 0);
    lv_obj_set_style_bg_opa(sg_g.overlay, LV_OPA_90, 0);
    lv_obj_set_style_border_width(sg_g.overlay, 2, 0);
    lv_obj_set_style_border_color(sg_g.overlay, lv_color_hex(0x4FB8A8), 0);
    lv_obj_set_style_shadow_width(sg_g.overlay, 12, 0);
    lv_obj_set_style_shadow_opa(sg_g.overlay, LV_OPA_30, 0);
    lv_obj_set_style_shadow_color(sg_g.overlay, lv_color_hex(0x4C8578), 0);
    lv_obj_set_style_radius(sg_g.overlay, 16, 0);
    lv_obj_set_style_pad_all(sg_g.overlay, 0, 0);
    lv_obj_clear_flag(sg_g.overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sg_g.overlay, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *accent = lv_obj_create(sg_g.overlay);
    lv_obj_remove_style_all(accent);
    lv_obj_set_size(accent, 56, 3);
    lv_obj_set_style_bg_color(accent, lv_color_hex(0xE6B45A), 0);
    lv_obj_set_style_bg_opa(accent, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(accent, 2, 0);
    lv_obj_align(accent, LV_ALIGN_TOP_MID, 0, 5);

    sg_g.overlay_title = lv_label_create(sg_g.overlay);
    lv_obj_set_style_text_font(sg_g.overlay_title, font, 0);
    lv_obj_set_style_text_color(sg_g.overlay_title, lv_color_hex(0xC0563E), 0);
    lv_label_set_text(sg_g.overlay_title, "GAME OVER");
    lv_obj_align(sg_g.overlay_title, LV_ALIGN_TOP_MID, 0, 10);

    sg_g.overlay_score = lv_label_create(sg_g.overlay);
    lv_obj_set_style_text_font(sg_g.overlay_score, font, 0);
    lv_obj_set_style_text_color(sg_g.overlay_score, lv_color_hex(0x456B62), 0);
    lv_label_set_text(sg_g.overlay_score, "得分  0");
    lv_obj_align(sg_g.overlay_score, LV_ALIGN_TOP_MID, 0, 32);

    static const char *s_btn_txt[2] = { "K1 继续", "K6 菜单" };
    for (int i = 0; i < 2; i++) {
        lv_obj_t *btn = lv_obj_create(sg_g.overlay);
        lv_obj_set_size(btn, 92, 36);
        lv_obj_set_style_radius(btn, 10, 0);
        lv_obj_set_style_border_width(btn, 2, 0);
        lv_obj_set_style_border_color(btn,
            lv_color_hex(i == 0 ? 0x2E9E86 : 0x4FB8A8), 0);
        lv_obj_set_style_bg_color(btn,
            lv_color_hex(i == 0 ? 0x2E9E86 : 0xEAF7F1), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_align(btn, i == 0 ? LV_ALIGN_BOTTOM_LEFT : LV_ALIGN_BOTTOM_RIGHT,
                     i == 0 ? 10 : -10, -12);

        lv_obj_t *lb = lv_label_create(btn);
        lv_obj_set_style_text_font(lb, font, 0);
        lv_obj_set_style_text_color(lb, lv_color_hex(i == 0 ? 0xFFFFFF : 0x2C5A50), 0);
        lv_label_set_text(lb, s_btn_txt[i]);
        lv_obj_center(lb);
        sg_g.overlay_btn[i] = btn;
    }
}

static void __show_menu(void)
{
    __tick_stop();
    __pause_banner(0);
    memset(sg_g.fx, 0, sizeof(sg_g.fx));
    /* leaving the LED game hands the strip back to the AI/volume indication;
     * a no-op for every other mode (including an active AI SPEAK). */
    kb_leds_game_paint(NULL, NULL, 0);
    __menu_update();
    lv_obj_clear_flag(sg_g.root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(sg_g.menu_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(sg_g.game_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(sg_g.root);
    sg_g.state = GAMES_STATE_MENU;
}

static void __games_enter(int idx)
{
    PR_NOTICE("games: enter game %d", idx);
    __sfx(SFX_ACTION);
    __ui_ensure();
    memset(sg_g.key_held, 0, sizeof(sg_g.key_held));
    lv_obj_add_flag(sg_g.menu_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(sg_g.game_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(sg_g.root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(sg_g.root);
    lv_label_set_text(sg_g.title, __game_name(idx));
    __overlay_hide();
    __pause_banner(0);
    memset(sg_g.fx, 0, sizeof(sg_g.fx));

    if (0 == idx) {
        __snake_start();
        __snake_draw();
        __tick_start(SNAKE_TICK_MS, __snake_tick);
        sg_g.state = GAMES_STATE_SNAKE;
    } else if (1 == idx) {
        __brick_start();
        __brick_draw();
        __tick_start(BRICK_TICK_MS, __brick_tick);
        sg_g.state = GAMES_STATE_BRICK;
    } else if (2 == idx) {
        __shooter_start();
        __shooter_draw();
        __tick_start(SH_TICK_MS, __shooter_tick);
        sg_g.state = GAMES_STATE_SHOOTER;
    } else {
        __ld_start();
        __ld_draw();
        __tick_start(LD_TICK_MS, __ld_tick);
        sg_g.state = GAMES_STATE_LED;
    }
}

static void __games_exit(void)
{
    __tick_stop();
    __pause_banner(0);
    memset(sg_g.key_held, 0, sizeof(sg_g.key_held));
    kb_leds_game_paint(NULL, NULL, 0);   /* release the strip back to AI modes */
    if (sg_g.root) {
        lv_obj_add_flag(sg_g.root, LV_OBJ_FLAG_HIDDEN);
    }
    sg_g.state = GAMES_STATE_CHAT;
    kb_home_show();                  /* K6 from games returns to the home page */
}

/* ---------------- public API ---------------- */

BOOL_T kb_games_active(void)
{
    return (GAMES_STATE_CHAT != sg_g.state);
}

void kb_games_key_hold(int key_idx, BOOL_T held)
{
    if (key_idx < 0 || key_idx >= 6) {
        return;
    }
    sg_g.key_held[key_idx] = held ? 1 : 0;
}

void kb_games_encoder_press(void)
{
    lv_vendor_disp_lock();
    __ui_ensure();
    if (GAMES_STATE_CHAT == sg_g.state) {
        __show_menu();
    } else if (GAMES_STATE_MENU == sg_g.state) {
        __games_enter(sg_g.menu_sel);
    } else {
        __show_menu();
    }
    lv_vendor_disp_unlock();
}

void kb_games_open_menu(void)
{
    lv_vendor_disp_lock();
    __ui_ensure();
    __show_menu();
    lv_vendor_disp_unlock();
}

void kb_games_refresh_locale(void)
{
    if (NULL == sg_g.root) {
        return;
    }
    lv_vendor_disp_lock();
    if (sg_g.menu_caption) {
        lv_label_set_text(sg_g.menu_caption, GAME_TR("游 戏 菜 单", "G A M E S"));
    }
    if (sg_g.menu_sub) {
        lv_label_set_text(sg_g.menu_sub, GAME_TR("选择游戏", "Pick a game"));
    }
    if (sg_g.menu_hint) {
        lv_label_set_text(sg_g.menu_hint,
            GAME_TR("K2/K5 选择  K1 开始  K3 暂停  K6 返回",
                    "K2/K5 select  K1 start  K3 pause  K6 back"));
    }
    for (int i = 0; i < MENU_ITEMS; i++) {
        lv_obj_t *lb = lv_obj_get_child(sg_g.menu_item[i], 0);
        if (lb) {
            lv_label_set_text(lb, __game_name(i));
        }
    }
    if (sg_g.state > GAMES_STATE_MENU) {
        lv_label_set_text(sg_g.title, __game_name(__state_to_menu(sg_g.state)));
    }
    lv_vendor_disp_unlock();
}

void kb_games_encoder_rotate(int steps)
{
    if (0 == steps) {
        return;
    }
    lv_vendor_disp_lock();
    switch (sg_g.state) {
    case GAMES_STATE_MENU: {
        sg_g.menu_sel = (sg_g.menu_sel + steps) % MENU_ITEMS;
        if (sg_g.menu_sel < 0) {
            sg_g.menu_sel += MENU_ITEMS;
        }
        __menu_update();
    } break;
    case GAMES_STATE_SNAKE: {
        /* relative turn: clockwise -> right turn, ccw -> left turn; apply the
         * same reversal guard as the keys so rapid encoder steps cannot
         * chain into a 180-degree self-bite within a single tick */
        uint8_t nd = (uint8_t)((sg_g.snk_dir + (steps > 0 ? 1 : 3)) & 0x3);
        if ((nd + 2) % 4 != (int)sg_g.snk_move_dir) {
            sg_g.snk_dir = nd;
        }
    } break;
    case GAMES_STATE_BRICK: {
        sg_g.br_pad_x += steps * 8;
        if (sg_g.br_pad_x < 0) {
            sg_g.br_pad_x = 0;
        }
        if (sg_g.br_pad_x > GAME_W - BRICK_PAD_W) {
            sg_g.br_pad_x = GAME_W - BRICK_PAD_W;
        }
    } break;
    case GAMES_STATE_SHOOTER:
        sg_g.sh_x += steps * 8;
        if (sg_g.sh_x < 16) sg_g.sh_x = 16;
        if (sg_g.sh_x > GAME_W - 16) sg_g.sh_x = GAME_W - 16;
        break;
    case GAMES_STATE_LED: {
        /* rotary dial selects the colour to fire (red -> green -> blue) */
        int c = (int)sg_g.ld_sel_color + (steps > 0 ? 1 : -1);
        while (c > LD_COLOR_BLUE) c = LD_COLOR_RED;
        while (c < LD_COLOR_RED) c = LD_COLOR_BLUE;
        sg_g.ld_sel_color = (uint8_t)c;
    } break;
    default:
        break;
    }
    lv_vendor_disp_unlock();
}

BOOL_T kb_games_key(int key_idx)
{
    lv_vendor_disp_lock();

    /* result panel (game over / win): two keys only —
     * K1 = continue (restart this game), K6 = back to menu.
     * These take priority over the normal in-game keymap. */
    if (sg_g.overlay != NULL &&
        !lv_obj_has_flag(sg_g.overlay, LV_OBJ_FLAG_HIDDEN) &&
        (GAMES_STATE_SNAKE == sg_g.state || GAMES_STATE_BRICK == sg_g.state ||
         GAMES_STATE_SHOOTER == sg_g.state || GAMES_STATE_LED == sg_g.state)) {
        if (GK_ACTION == key_idx) {
            PR_NOTICE("games: overlay K1 (continue) state=%d", (int)sg_g.state);
            __overlay_hide();
            __pause_banner(0);
            memset(sg_g.fx, 0, sizeof(sg_g.fx));
            switch (sg_g.state) {
            case GAMES_STATE_SNAKE:
                __snake_start();
                __snake_draw();
                break;
            case GAMES_STATE_BRICK:
                __brick_start();
                __brick_draw();
                break;
            case GAMES_STATE_SHOOTER:
                __shooter_start();
                __shooter_draw();
                break;
            case GAMES_STATE_LED:
                __ld_start();
                __ld_draw();
                break;
            default:
                break;
            }
        } else if (GK_RIGHT == key_idx) {
            PR_NOTICE("games: overlay K6 -> menu");
            __show_menu();
        }
        lv_vendor_disp_unlock();
        return TRUE;
    }

    /* K3: universal pause / resume for all games. In the chat UI K3 is
     * "volume down", but kb_input forwards EVERY key press to the game while
     * kb_games_active(), so this index is free inside a game. */
    if (GK_PAUSE == key_idx &&
        (GAMES_STATE_SNAKE == sg_g.state || GAMES_STATE_BRICK == sg_g.state ||
         GAMES_STATE_SHOOTER == sg_g.state || GAMES_STATE_LED == sg_g.state)) {
        __games_toggle_pause();
        lv_vendor_disp_unlock();
        return TRUE;
    }

    /* K6 while paused: back to the game menu (all games). K3 is the
     * resume key, so K6 exits instead of doing nothing. __show_menu()
     * already clears the pause banner, so nothing is left on screen. */
    if (GK_RIGHT == key_idx) {
        uint8_t paused = 0;
        switch (sg_g.state) {
        case GAMES_STATE_SNAKE:   paused = sg_g.snk_paused;   break;
        case GAMES_STATE_BRICK:   paused = sg_g.br_paused;    break;
        case GAMES_STATE_SHOOTER: paused = sg_g.sh_paused;    break;
        case GAMES_STATE_LED:     paused = sg_g.ld_paused;    break;
        default: break;
        }
        if (paused) {
            __show_menu();
            lv_vendor_disp_unlock();
            return TRUE;
        }
    }

    switch (sg_g.state) {
    case GAMES_STATE_MENU:
        /* selection screen: K2/K5 move selection, K1 (or encoder) starts,
         * K6 STILL exits to the chat UI as requested */
        if (GK_UP == key_idx) {
            sg_g.menu_sel = (sg_g.menu_sel + MENU_ITEMS - 1) % MENU_ITEMS;
            __menu_update();
        } else if (GK_DOWN == key_idx) {
            sg_g.menu_sel = (sg_g.menu_sel + 1) % MENU_ITEMS;
            __menu_update();
        } else if (GK_ACTION == key_idx) {
            __games_enter(sg_g.menu_sel);
        } else if (GK_RIGHT == key_idx) {
            __games_exit();
        }
        break;

    case GAMES_STATE_SNAKE: {
        /* in-game: K2/K5/K4/K6 = up/down/left/right (absolute direction) */
        int dir = -1;
        if (GK_UP == key_idx)         dir = 0;
        else if (GK_RIGHT == key_idx) dir = 1;
        else if (GK_DOWN == key_idx)  dir = 2;
        else if (GK_LEFT == key_idx)  dir = 3;

        if (dir >= 0) {
            /* Compare against the direction of the LAST ACTUAL MOVE, not the
             * pending snk_dir. Otherwise two quick presses inside one tick
             * can chain right -> up -> left, bypassing the reversal guard
             * and making the head bite its own neck (instant game over at
             * score 0, "there was still space, why did I die?"). */
            if ((dir + 2) % 4 != (int)sg_g.snk_move_dir) {
                sg_g.snk_dir = (uint8_t)dir;
            }
        } else if (GK_ACTION == key_idx) {     /* K1: pause / restart */
            if (sg_g.snk_over) {
                __snake_start();
            } else {
                __games_toggle_pause();      /* same path as K3: banner + HUD */
            }
        }
    } break;

    case GAMES_STATE_BRICK:
        if (GK_LEFT == key_idx) {              /* K4: paddle left */
            sg_g.br_pad_x -= 14;
            if (sg_g.br_pad_x < 0) {
                sg_g.br_pad_x = 0;
            }
        } else if (GK_RIGHT == key_idx) {     /* K6: paddle right */
            sg_g.br_pad_x += 14;
            if (sg_g.br_pad_x > GAME_W - BRICK_PAD_W) {
                sg_g.br_pad_x = GAME_W - BRICK_PAD_W;
            }
        } else if (GK_ACTION == key_idx) {    /* K1: serve / laser / restart */
            if (sg_g.br_over) {
                __brick_start();
            } else if (!(sg_g.br_bo[0] || sg_g.br_bo[1] || sg_g.br_bo[2])) {
                float sp = BRICK_BALL_VX + (sg_g.level - 1) * BRICK_BALL_VX_LV;
                sg_g.br_bo[0] = 1;
                sg_g.br_vx[0] = (float)((__rnd8() & 1) ? sp : -sp) * __brick_pace();
                sg_g.br_vy[0] = -(BRICK_BALL_VY + (sg_g.level - 1) * BRICK_BALL_VY_LV) *
                                __brick_pace();
                __hud(sg_g.br_score, NULL);
                __sfx(SFX_ACTION);
            } else if (__brick_laser_armed()) {
                __brick_fire_laser();          /* cannon already in play */
            }
        }
        break;

    case GAMES_STATE_SHOOTER:
        if (GK_ACTION == key_idx) {            /* K1: fire, hold = auto-fire */
            __shooter_fire();
            __sfx(SFX_SHOOT);
        } else if (GK_LEFT == key_idx) {
            sg_g.sh_x -= 12;
        } else if (GK_RIGHT == key_idx) {
            sg_g.sh_x += 12;
        } else if (GK_UP == key_idx) {
            sg_g.sh_y -= 10;
        } else if (GK_DOWN == key_idx) {
            sg_g.sh_y += 10;
        }
        if (sg_g.sh_x < 16) sg_g.sh_x = 16;
        if (sg_g.sh_x > GAME_W - 16) sg_g.sh_x = GAME_W - 16;
        if (sg_g.sh_y < 100) sg_g.sh_y = 100;
        if (sg_g.sh_y > 166) sg_g.sh_y = 166;
        break;

    case GAMES_STATE_LED:
        /* K1/K2/K5 = fire red/green/blue; K4/K6 also pick+fire for
         * players who prefer the lower row. Rotary dial selects colour
         * and K1 fires the currently selected one. */
        if (GK_ACTION == key_idx) {
            __ld_fire(sg_g.ld_sel_color);
        } else if (GK_UP == key_idx) {
            sg_g.ld_sel_color = LD_COLOR_GREEN;
            __ld_fire(LD_COLOR_GREEN);
        } else if (GK_DOWN == key_idx) {
            sg_g.ld_sel_color = LD_COLOR_BLUE;
            __ld_fire(LD_COLOR_BLUE);
        } else if (GK_LEFT == key_idx) {
            sg_g.ld_sel_color = LD_COLOR_RED;
            __ld_fire(LD_COLOR_RED);
        } else if (GK_RIGHT == key_idx) {
            __ld_fire(sg_g.ld_sel_color);
        }
        __ld_draw();
        break;

    default:
        lv_vendor_disp_unlock();
        return FALSE;
    }

    lv_vendor_disp_unlock();
    return TRUE;
}
