// Copyright (c) Meta Platforms, Inc. and affiliates.

/*
 * The CGotchi's face: one painted head in flash with two rectangles swapped
 * over it, brows-and-eyes and mouth (tools/gen_sheldon_face.py). Frames are
 * never built in RAM: muse_pixel_scale() copies the rows LVGL asks for.
 */

#include <math.h>
#include <string.h>

#include "muse_face.h"
#include "muse_pixel.h"
#include "sheldon_face_data.h"

#define CANVAS_W (SHELDON_HEAD_W + 2 * SHELDON_MARGIN_X)
#define CANVAS_H (SHELDON_HEAD_H + 2 * SHELDON_MARGIN_Y)

#define FADE_SECS 0.12f       /* one expression into the next */
#define FADE_STEPS 4
#define PROUD_SECS 2.0f       /* after a reply has been said */
#define BORED_SECS 55.0f
#define DOZE_SECS 75.0f       /* before the screen's own sleep, 120 s by default */
#define FIDGET_EVERY 7.0f     /* idle: a passing expression this often ... */
#define FIDGET_SECS 1.6f      /* ... for this long */

#define U(n) SHELDON_UPPER_##n
#define M(n) SHELDON_MOUTH_##n

static const struct {
    uint8_t upper, mouth;
} LOOKS[MUSE_FACE_COUNT] = {
    [MUSE_FACE_NEUTRAL] = { U(OPEN), M(SMILE) },
    [MUSE_FACE_HAPPY] = { U(HAPPY), M(OPEN_L) },
    [MUSE_FACE_PROUD] = { U(RAISED_HALF), M(SMIRK) },
    [MUSE_FACE_LISTENING] = { U(RAISED), M(OPEN_S) },
    [MUSE_FACE_THINKING] = { U(SIDE), M(PURSED) },
    [MUSE_FACE_PONDERING] = { U(RIGHT), M(PURSED) },
    [MUSE_FACE_SPEAKING] = { U(OPEN), M(SMILE) },     /* the mouth follows the voice */
    [MUSE_FACE_CONFUSED] = { U(FURROW), M(WRY) },
    [MUSE_FACE_ANNOYED] = { U(FURROW_HALF), M(FROWN) },
    [MUSE_FACE_SLEEPING] = { U(CLOSED), M(SMILE) },
    [MUSE_FACE_CELEBRATING] = { U(RAISED_HAPPY), M(OPEN_XL) },
    [MUSE_FACE_WINK] = { U(WINK), M(SMIRK) },
    [MUSE_FACE_SMUG] = { U(HALF), M(SMIRK) },
    [MUSE_FACE_SKEPTICAL] = { U(SKEPTIC), M(PURSED) },
    [MUSE_FACE_BORED] = { U(HALF), M(PURSED) },
    [MUSE_FACE_LOVE] = { U(HEART), M(OPEN_M) },
    [MUSE_FACE_DIZZY] = { U(DIZZY), M(O) },
    [MUSE_FACE_LAUGHING] = { U(HAPPY), M(OPEN_XL) },
    [MUSE_FACE_SAD] = { U(SAD), M(FROWN) },
};

/* One patch as drawn: `to`, or `step` quarters of the way there from `from`. */
typedef struct {
    uint8_t from, to, step;
} patch_t;

typedef struct {
    int8_t dx;
    int16_t dy;
    patch_t upper, mouth;
} frame_t;

static frame_t s_frame, s_reported;
static bool s_reported_valid;

static muse_face_t s_face = MUSE_FACE_SLEEPING;
static uint8_t s_from_upper, s_from_mouth;
static float s_changed_t = -10;
static float s_next_blink = 1.5f, s_blink_t = -10;
static float s_replied_t = -10;
static float s_emphasis_t = -10;
static muse_mode_t s_mode = MUSE_MODE_BOOT;
static bool s_petted;
static unsigned s_pets;
static uint32_t s_rng = 0x9e3779b9u;

static float frand(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (float)(s_rng & 0xffffff) / (float)0x1000000;
}

static int wave(float x, float amplitude)
{
    return (int)lroundf(sinf(x) * amplitude);
}

uint32_t muse_pixel_accent(muse_mode_t mode)
{
    static const uint32_t ACCENT[MUSE_MODE_COUNT] = {
        [MUSE_MODE_BOOT] = 0xa9c0ff,     [MUSE_MODE_IDLE] = 0xa77dff,
        [MUSE_MODE_LISTENING] = 0x5cb8ff, [MUSE_MODE_THINKING] = 0xe07bff,
        [MUSE_MODE_SPEAKING] = 0x6ff0bf,  [MUSE_MODE_ERROR] = 0xff5c5c,
        [MUSE_MODE_OFF] = 0x7c72d0,
    };
    return ACCENT[mode < MUSE_MODE_COUNT ? mode : MUSE_MODE_IDLE];
}

static muse_face_t idle_face(const muse_pose_t *p)
{
    if (p->t - s_replied_t < PROUD_SECS) {
        return MUSE_FACE_PROUD;
    }
    /* A long reply leaves the last press far behind: count from idle too. */
    float quiet = fminf(p->idle_secs, p->mode_t);
    if (quiet > DOZE_SECS) {
        return MUSE_FACE_SLEEPING;
    }
    if (quiet > BORED_SECS) {
        return MUSE_FACE_BORED;
    }
    static const uint8_t FIDGETS[] = {
        MUSE_FACE_WINK,      MUSE_FACE_PONDERING, MUSE_FACE_SMUG,  MUSE_FACE_HAPPY,
        MUSE_FACE_SKEPTICAL, MUSE_FACE_PROUD,
    };
    int n = (int)(p->mode_t / FIDGET_EVERY);
    if (n > 0 && p->mode_t - n * FIDGET_EVERY < FIDGET_SECS) {
        return FIDGETS[(n - 1) % (sizeof(FIDGETS) / sizeof(FIDGETS[0]))];
    }
    return MUSE_FACE_NEUTRAL;
}

static muse_face_t pick_face(const muse_pose_t *p)
{
    /* Each pet gets the next reaction. */
    static const uint8_t REACTIONS[] = {
        MUSE_FACE_HAPPY, MUSE_FACE_CELEBRATING, MUSE_FACE_LOVE,
        MUSE_FACE_LAUGHING, MUSE_FACE_WINK, MUSE_FACE_DIZZY,
    };
    /* Idle only: releasing a touch-and-hold to talk also counts as a pet. */
    if (s_petted && p->mode == MUSE_MODE_IDLE) {
        return REACTIONS[(s_pets - 1) % sizeof(REACTIONS)];
    }
    switch (p->mode) {
    case MUSE_MODE_BOOT:
        return p->mode_t < 0.9f ? MUSE_FACE_SLEEPING : MUSE_FACE_NEUTRAL;
    case MUSE_MODE_LISTENING:
        return MUSE_FACE_LISTENING;
    case MUSE_MODE_THINKING:
        return fmodf(p->mode_t, 5.0f) < 3.2f ? MUSE_FACE_THINKING : MUSE_FACE_PONDERING;
    case MUSE_MODE_SPEAKING:
        return MUSE_FACE_SPEAKING;
    case MUSE_MODE_ERROR:
        return p->mode_t < 1.8f ? MUSE_FACE_CONFUSED : MUSE_FACE_ANNOYED;
    case MUSE_MODE_OFF:
        return p->mode_t < 0.5f ? MUSE_FACE_SAD : p->mode_t < 1.0f ? MUSE_FACE_WINK : MUSE_FACE_SLEEPING;
    default:
        return idle_face(p);
    }
}

/* Swaps in the half or closed lids that go with these brows while blinking. */
static uint8_t blink(uint8_t upper, float since)
{
    if (since < 0 || since >= 0.17f) {
        return upper;
    }
    bool shut = since >= 0.05f && since < 0.12f;
    switch (upper) {
    case U(OPEN):
    case U(HALF):
    case U(LEFT):
    case U(RIGHT):
        return shut ? U(CLOSED) : U(HALF);
    case U(RAISED):
    case U(RAISED_HALF):
        return shut ? U(RAISED_CLOSED) : U(RAISED_HALF);
    case U(FURROW):
    case U(FURROW_HALF):
    case U(SIDE):
    case U(SKEPTIC):
        return shut ? U(FURROW_CLOSED) : U(FURROW_HALF);
    default:
        return upper;   /* shut, winking or not eyes at all */
    }
}

static uint8_t talking_mouth(const muse_pose_t *p)
{
    if (p->level < 0.04f) {
        return M(SMILE);
    }
    float open = p->level * 1.3f + 0.12f * sinf(p->t * 22.0f);
    return open < 0.12f ? M(SMILE) : open < 0.3f ? M(OPEN_S) : open < 0.5f ? M(OPEN_M)
         : open < 0.75f ? M(OPEN_L) : M(OPEN_XL);
}

static void head_motion(const muse_pose_t *p, muse_face_t face, int *dx, int *dy)
{
    float t = p->t;
    *dx = 0;
    *dy = wave(t * 1.6f, 1);   /* breathing */
    switch (p->mode) {
    case MUSE_MODE_BOOT:
        if (p->mode_t < 0.6f) {
            *dy = (int)((1.0f - p->mode_t / 0.6f) * 90);   /* rises into view */
        }
        return;
    case MUSE_MODE_LISTENING:
        *dy = 1 + (int)lroundf(p->level * 2);
        return;
    case MUSE_MODE_THINKING:
        *dx = wave(t * 1.3f, 3);
        return;
    case MUSE_MODE_SPEAKING:
        *dx = wave(t * 2.1f, 1);
        *dy = -(int)lroundf(p->level * 3);
        return;
    case MUSE_MODE_ERROR:
        *dx = p->mode_t < 0.6f ? wave(p->mode_t * 31.0f, 4) : 0;   /* a head shake */
        *dy = 1;
        return;
    default:
        break;
    }
    switch (face) {
    case MUSE_FACE_HAPPY:
    case MUSE_FACE_CELEBRATING:
    case MUSE_FACE_LOVE:
        *dy = -(int)lroundf(fabsf(sinf(t * 9.0f)) * 3);
        break;
    case MUSE_FACE_LAUGHING:
        *dy = wave(t * 16.0f, 2);
        break;
    case MUSE_FACE_DIZZY:
        *dx = wave(t * 6.0f, 4);
        *dy = wave(t * 6.0f + 1.57f, 2);
        break;
    case MUSE_FACE_SLEEPING:
        *dx = 2;
        *dy = 1 + wave(t * 1.1f, 2);
        break;
    default:
        break;
    }
}

void muse_pixel_render(const muse_pose_t *p)
{
    if (s_mode == MUSE_MODE_SPEAKING && p->mode == MUSE_MODE_IDLE) {
        s_replied_t = p->t;
    }
    s_mode = p->mode;

    bool petted = p->happy > 0.2f;
    if (petted && !s_petted) {
        s_pets++;
    }
    s_petted = petted;

    muse_face_t face = pick_face(p);
    if (face != s_face) {
        s_from_upper = s_frame.upper.to;
        s_from_mouth = s_frame.mouth.to;
        s_changed_t = p->t;
        s_face = face;
    }

    if (p->t >= s_next_blink) {
        s_blink_t = p->t;
        /* Now and then twice in a row. */
        s_next_blink = p->t + (frand() < 0.2f ? 0.3f : 2.5f + frand() * 2.5f);
    }

    uint8_t upper = LOOKS[face].upper, mouth = LOOKS[face].mouth;
    if (p->mode == MUSE_MODE_SPEAKING) {
        mouth = talking_mouth(p);
        if (p->level > 0.55f) {
            s_emphasis_t = p->t;
        }
        upper = petted ? U(HAPPY) : p->t - s_emphasis_t < 0.5f ? U(RAISED) : U(OPEN);
    } else if (face == MUSE_FACE_LISTENING && p->level > 0.45f) {
        mouth = M(OPEN_M);   /* "mm" */
    }
    upper = blink(upper, p->t - s_blink_t);

    int step = (int)((p->t - s_changed_t) / FADE_SECS * FADE_STEPS) + 1;
    step = step < 1 || step > FADE_STEPS ? FADE_STEPS : step;
    bool blinking = p->t - s_blink_t < 0.17f;
    bool fade_upper = step < FADE_STEPS && !blinking && s_from_upper != upper;
    bool fade_mouth = step < FADE_STEPS && p->mode != MUSE_MODE_SPEAKING && s_from_mouth != mouth;

    int dx, dy;
    head_motion(p, face, &dx, &dy);
    s_frame = (frame_t){
        .dx = (int8_t)dx,
        .dy = (int16_t)dy,
        .upper = { fade_upper ? s_from_upper : upper, upper, fade_upper ? (uint8_t)step : FADE_STEPS },
        .mouth = { fade_mouth ? s_from_mouth : mouth, mouth, fade_mouth ? (uint8_t)step : FADE_STEPS },
    };
}

muse_face_t muse_face_expression(void)
{
    return s_face;
}

void muse_face_size(int *w, int *h)
{
    *w = CANVAS_W;
    *h = CANVAS_H;
}

uint32_t muse_face_background(void)
{
    return SHELDON_BG_RGB;
}

static bool same_patch(patch_t a, patch_t b)
{
    return a.from == b.from && a.to == b.to && a.step == b.step;
}

/* A patch's rectangle on the canvas, clipped to it. */
static muse_face_rect_t patch_rect(int x, int y, int w, int h)
{
    int x0 = x + SHELDON_MARGIN_X + s_frame.dx, y0 = y + SHELDON_MARGIN_Y + s_frame.dy;
    int x1 = x0 + w, y1 = y0 + h;
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > CANVAS_W ? CANVAS_W : x1;
    y1 = y1 > CANVAS_H ? CANVAS_H : y1;
    return (muse_face_rect_t){ x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0 };
}

int muse_face_dirty(muse_face_rect_t out[MUSE_FACE_RECTS_MAX])
{
    int n = 0;
    if (!s_reported_valid || s_frame.dx != s_reported.dx || s_frame.dy != s_reported.dy) {
        out[n++] = (muse_face_rect_t){ 0, 0, CANVAS_W, CANVAS_H };
    } else {
        if (!same_patch(s_frame.upper, s_reported.upper)) {
            out[n++] = patch_rect(SHELDON_UPPER_X, SHELDON_UPPER_Y, SHELDON_UPPER_W, SHELDON_UPPER_H);
        }
        if (!same_patch(s_frame.mouth, s_reported.mouth)) {
            out[n++] = patch_rect(SHELDON_MOUTH_X, SHELDON_MOUTH_Y, SHELDON_MOUTH_W, SHELDON_MOUTH_H);
        }
    }
    s_reported = s_frame;
    s_reported_valid = true;
    return n;
}

void muse_pixel_set_size(int px)
{
    (void)px;   /* one size: the art is drawn for the panel */
}

/* `step` quarters of the way from a to b, both RGB565. */
static inline uint16_t mix565(uint16_t a, uint16_t b, uint32_t step)
{
    uint32_t x = (a | (uint32_t)a << 16) & 0x07e0f81f;
    uint32_t y = (b | (uint32_t)b << 16) & 0x07e0f81f;
    uint32_t m = ((x * (FADE_STEPS - step) + y * step) / FADE_STEPS) & 0x07e0f81f;
    return (uint16_t)(m | m >> 16);
}

/* Draws the part of a patch's row that falls within canvas columns x0..x1. */
static void draw_patch(uint16_t *dst, int x0, int x1, int hy, const uint16_t *art, int px, int py,
                       int w, int h, patch_t patch)
{
    int row = hy - py;
    if (row < 0 || row >= h) {
        return;
    }
    int left = px + SHELDON_MARGIN_X + s_frame.dx;
    int a = x0 > left ? x0 : left;
    int b = x1 < left + w - 1 ? x1 : left + w - 1;
    if (a > b) {
        return;
    }
    const uint16_t *to = art + (size_t)(patch.to * h + row) * w + (a - left);
    if (patch.step >= FADE_STEPS) {
        memcpy(dst + (a - x0), to, (size_t)(b - a + 1) * sizeof(uint16_t));
        return;
    }
    const uint16_t *from = art + (size_t)(patch.from * h + row) * w + (a - left);
    for (int i = 0; i <= b - a; i++) {
        dst[a - x0 + i] = mix565(from[i], to[i], patch.step);
    }
}

void muse_pixel_scale(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    int left = SHELDON_MARGIN_X + s_frame.dx;
    for (int y = y0; y <= y1; y++, dst += stride_px) {
        for (int i = 0; i <= x1 - x0; i++) {
            dst[i] = SHELDON_BG565;
        }
        int hy = y - SHELDON_MARGIN_Y - s_frame.dy;
        if (hy < 0 || hy >= SHELDON_HEAD_H) {
            continue;
        }
        int a = x0 > left ? x0 : left;
        int b = x1 < left + SHELDON_HEAD_W - 1 ? x1 : left + SHELDON_HEAD_W - 1;
        if (a <= b) {
            memcpy(dst + (a - x0), &sheldon_base[hy * SHELDON_HEAD_W + (a - left)],
                   (size_t)(b - a + 1) * sizeof(uint16_t));
        }
        draw_patch(dst, x0, x1, hy, &sheldon_upper[0][0], SHELDON_UPPER_X, SHELDON_UPPER_Y,
                   SHELDON_UPPER_W, SHELDON_UPPER_H, s_frame.upper);
        draw_patch(dst, x0, x1, hy, &sheldon_mouth[0][0], SHELDON_MOUTH_X, SHELDON_MOUTH_Y,
                   SHELDON_MOUTH_W, SHELDON_MOUTH_H, s_frame.mouth);
    }
}
