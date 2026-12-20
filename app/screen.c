/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv dedicated firmware (M1.5): display and the control-task entry
 * points the instrument library calls (groove_screen_init once at start,
 * groove_screen_control on every control pass).
 *
 * The stock Open UI is removed. Kept from it, for the M2 UI:
 *   - the 5x7 font (font, punctuation), also used by SeqAdv's row renderer;
 *   - the two-pass dirty-band renderer: paint_fill, text, paint_changed,
 *     paint_flush (see the comment above paint_changed). Nothing calls it
 *     yet, so the compiler drops it from the firmware; it costs no Flash.
 * On the koala-pad branch the UI is KoalaPad (app/koala_ui.inc, a MIDI
 * controller for Koala Sampler), included at the end in place of SeqAdv's
 * seqadv_ui.inc. */
#include "instrument.h"
#include "smk37_controls.h"
#include <string.h>
enum {
    BACK = 0x0000,
    PANEL = 0x18e3,
    TEXT = 0xef5d,
    ACCENT = 0x07ff,
    DIM = 0x738e,
    GREEN = 0x07e0,
    AMBER = 0xfd20
};
/* Five columns per glyph, bit 0 at the top. Digits followed by uppercase. */
static const uint8_t font[36][5] = {
    {0x3e, 0x51, 0x49, 0x45, 0x3e}, {0, 0x42, 0x7f, 0x40, 0},       {0x42, 0x61, 0x51, 0x49, 0x46},
    {0x21, 0x41, 0x45, 0x4b, 0x31}, {0x18, 0x14, 0x12, 0x7f, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39},
    {0x3c, 0x4a, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03}, {0x36, 0x49, 0x49, 0x49, 0x36},
    {0x06, 0x49, 0x49, 0x29, 0x1e}, {0x7e, 0x11, 0x11, 0x11, 0x7e}, {0x7f, 0x49, 0x49, 0x49, 0x36},
    {0x3e, 0x41, 0x41, 0x41, 0x22}, {0x7f, 0x41, 0x41, 0x22, 0x1c}, {0x7f, 0x49, 0x49, 0x49, 0x41},
    {0x7f, 0x09, 0x09, 0x09, 0x01}, {0x3e, 0x41, 0x49, 0x49, 0x7a}, {0x7f, 0x08, 0x08, 0x08, 0x7f},
    {0, 0x41, 0x7f, 0x41, 0},       {0x20, 0x40, 0x41, 0x3f, 0x01}, {0x7f, 0x08, 0x14, 0x22, 0x41},
    {0x7f, 0x40, 0x40, 0x40, 0x40}, {0x7f, 0x02, 0x0c, 0x02, 0x7f}, {0x7f, 0x04, 0x08, 0x10, 0x7f},
    {0x3e, 0x41, 0x41, 0x41, 0x3e}, {0x7f, 0x09, 0x09, 0x09, 0x06}, {0x3e, 0x41, 0x51, 0x21, 0x5e},
    {0x7f, 0x09, 0x19, 0x29, 0x46}, {0x46, 0x49, 0x49, 0x49, 0x31}, {0x01, 0x01, 0x7f, 0x01, 0x01},
    {0x3f, 0x40, 0x40, 0x40, 0x3f}, {0x1f, 0x20, 0x40, 0x20, 0x1f}, {0x3f, 0x40, 0x38, 0x40, 0x3f},
    {0x63, 0x14, 0x08, 0x14, 0x63}, {0x07, 0x08, 0x70, 0x08, 0x07}, {0x61, 0x51, 0x49, 0x45, 0x43}};
/* ASCII punctuation in its four contiguous ranges. Direct indexing avoids
 * searching up to 32 glyphs and stores no redundant character-code column. */
static const uint8_t punctuation[32][5] = {
    {0,0,0x5f,0,0}, {0,7,0,7,0}, {0x14,0x7f,0x14,0x7f,0x14},
    {0x24,0x2a,0x7f,0x2a,0x12}, {0x63,0x13,8,0x64,0x63},
    {0x36,0x49,0x55,0x22,0x50}, {0,5,3,0,0}, {0,0x1c,0x22,0x41,0},
    {0,0x41,0x22,0x1c,0}, {0x14,8,0x3e,8,0x14}, {8,8,0x3e,8,8},
    {0,0x50,0x30,0,0}, {8,8,8,8,8}, {0,0x60,0x60,0,0}, {0x60,0x18,6,1,0},
    {0,0x36,0x36,0,0}, {0,0x56,0x36,0,0}, {8,0x14,0x22,0x41,0},
    {0x14,0x14,0x14,0x14,0x14}, {0x41,0x22,0x14,8,0}, {2,1,0x51,9,6},
    {0x32,0x49,0x79,0x41,0x3e}, {0,0x7f,0x41,0x41,0},
    {1,6,0x18,0x60,0}, {0,0x41,0x41,0x7f,0}, {4,2,1,2,4},
    {0x40,0x40,0x40,0x40,0x40}, {0,1,2,4,0}, {0,8,0x36,0x41,0},
    {0,0,0x7f,0,0}, {0,0x41,0x36,8,0}, {8,4,8,0x10,8}
};

/* Two-pass dirty-band renderer (from the stock UI).
 * The screen is 15 bands of 16 rows. A frame is drawn by one function
 * that calls paint_fill and text for every widget:
 *   pass 1, draw() with paint_rendering == 0: nothing is drawn; each call
 *     only marks the bands and columns it covers (paint_mark). A widget
 *     calls its drawing only when paint_changed() says its content
 *     signature (signature() over the values it shows) has changed;
 *   pass 2, paint_flush(draw): for each marked band, draw() runs again with
 *     paint_rendering == 1 and every widget draws (paint_changed returns 1),
 *     clipped into paint_pixels for that band; the band goes out with
 *     fm1_screen_submit (asynchronous; one band per free DMA).
 * Unchanged bands and unchanged columns are never transferred. The band
 * buffer (16 rows, 7,680 bytes) is also SeqAdv's row buffer (sq_line). */
enum { PAINT_ROWS = 16, PAINT_BANDS = FM1_SCREEN_HEIGHT / PAINT_ROWS };
_Static_assert(FM1_SCREEN_WIDTH * PAINT_ROWS <= FM1_SCREEN_DMA_PIXELS, "LCD band capacity");
static uint16_t paint_pixels[FM1_SCREEN_WIDTH * PAINT_ROWS];
static uint8_t paint_left[PAINT_BANDS], paint_right[PAINT_BANDS];
static unsigned paint_rendering, paint_top, paint_next, paint_x, paint_end;
static uint32_t paint_priority;
static void paint_mark(unsigned x, unsigned y, unsigned w, unsigned h)
{
    for (unsigned b = y / PAINT_ROWS; b <= (y + h - 1) / PAINT_ROWS; ++b) {
        paint_priority |= 1U << b;
        if (paint_left[b] >= paint_right[b]) {     /* band clean: start a new span */
            paint_left[b] = (uint8_t)x; paint_right[b] = (uint8_t)(x + w);
        }
        if (x < paint_left[b]) paint_left[b] = (uint8_t)x;
        if (x + w > paint_right[b]) paint_right[b] = (uint8_t)(x + w);
    }
}
/* Many LCD pages share this bounded fill; keep a single native copy. */
static __attribute__((noinline)) void paint_fill(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t color)
{
    if (!w || !h || x >= FM1_SCREEN_WIDTH || y >= FM1_SCREEN_HEIGHT) return;
    if (w > FM1_SCREEN_WIDTH - x) w = FM1_SCREEN_WIDTH - x;
    if (h > FM1_SCREEN_HEIGHT - y) h = FM1_SCREEN_HEIGHT - y;
    if (!paint_rendering) { paint_mark(x, y, w, h); return; }
    if (x >= paint_end || x + w <= paint_x) return;
    unsigned right = x + w < paint_end ? x + w : paint_end;
    if (x < paint_x) x = paint_x;
    unsigned first = y < paint_top ? paint_top : y;
    unsigned end = y + h < paint_top + PAINT_ROWS ? y + h : paint_top + PAINT_ROWS;
    for (unsigned row = first; row < end; ++row)
        for (unsigned col = x; col < right; ++col)
            paint_pixels[(row - paint_top) * (paint_end - paint_x) + col - paint_x] = color;
}
static void text(unsigned x, unsigned y, const char *s, unsigned scale, uint16_t color,
                 uint16_t background)
{
    if (!s || !scale || scale > 4 || x >= FM1_SCREEN_WIDTH ||
        y >= FM1_SCREEN_HEIGHT || 7U * scale > FM1_SCREEN_HEIGHT - y) return;
    unsigned w = 6U * scale, h = 7U * scale;
    if (paint_rendering && (y >= paint_top + PAINT_ROWS || y + h <= paint_top)) return;
    if (!paint_rendering) {
        unsigned n = (unsigned)strlen(s), available = (FM1_SCREEN_WIDTH - x) / w;
        if (n > available) n = available;
        if (n) paint_mark(x, y, n * w, h);
        return;
    }
    for (; *s && x + w <= FM1_SCREEN_WIDTH; ++s, x += w) {
        if (x >= paint_end) break;
        if (x + w <= paint_x) continue;
        char letter = *s >= 'a' && *s <= 'z' ? (char)(*s - 'a' + 'A') : *s;
        static const uint8_t blank[5] = {0};
        const uint8_t *shape = blank;
        if (*s >= '0' && *s <= '9')
            shape = font[*s - '0'];
        else if (letter >= 'A' && letter <= 'Z')
            shape = font[10 + letter - 'A'];
        else if ((unsigned char)*s >= '!' && (unsigned char)*s <= '~') {
            unsigned c = (unsigned char)*s;
            shape = punctuation[c - (c < ':' ? 33U : c < '[' ? 43U : c < '{' ? 69U : 95U)];
        }
        unsigned first_row = y < paint_top ? paint_top : y;
        unsigned end_row = y + h < paint_top + PAINT_ROWS ? y + h : paint_top + PAINT_ROWS;
        unsigned first_col = x < paint_x ? paint_x : x;
        unsigned end_col = x + w < paint_end ? x + w : paint_end;
        unsigned stride = paint_end - paint_x;
        for (unsigned row = first_row; row < end_row; ++row) {
            unsigned mask = 1U << ((row - y) / scale);
            uint16_t *pixel = paint_pixels + (row - paint_top) * stride + first_col - paint_x;
            for (unsigned col = first_col; col < end_col; ++col) {
                unsigned column = (col - x) / scale;
                *pixel++ = column < 5U && (shape[column] & mask) ? color : background;
            }
        }
    }
}
static uint32_t signature(uint32_t seed, const void *bytes, unsigned n)
{
    const uint8_t *p = bytes;
    for (unsigned i = 0; i < n; ++i)
        seed = seed * 33U + p[i];
    return seed;
}
/* Pass 1: 1 when the widget's signature differs from the one stored in
 * *slot (and stores it). Pass 2: always 1, the band is redrawn in full.
 * Set *slot to a value no signature takes (e.g. ~0U) to force a redraw. */
static int paint_changed(uint32_t *slot, uint32_t sig)
{
    if (paint_rendering) return 1;
    if (*slot == sig) return 0;
    *slot = sig;
    return 1;
}
/* Pass 2. Sends the marked bands (those marked since they were last sent
 * go first, in rotation) until the LCD is busy or budget_ms has passed.
 * Returns 1 when nothing is left to send; call again on the next pass. */
static int paint_flush(void (*draw)(void), unsigned budget_ms)
{
    uint32_t started = fm1_millis();
    int done = 1;
    paint_rendering = 1;
    for (unsigned visited = 0; visited < PAINT_BANDS; ++visited) {
        if (fm1_screen_pending()) { done = 0; break; }
        unsigned band = paint_next;
        if (paint_priority)
            for (unsigned i = 0; i < PAINT_BANDS; ++i) {
                unsigned candidate = (paint_next + i) % PAINT_BANDS;
                if (paint_priority & (1U << candidate)) { band = candidate; break; }
            }
        paint_next = (band + 1U) % PAINT_BANDS;
        if (paint_left[band] >= paint_right[band]) continue;
        paint_top = band * PAINT_ROWS;
        paint_x = paint_left[band];
        paint_end = paint_right[band];
        draw();
        if (fm1_screen_submit(paint_x, paint_top, paint_end - paint_x, PAINT_ROWS,
                              paint_pixels, (paint_end - paint_x) * PAINT_ROWS)) { done = 0; break; }
        paint_left[band] = FM1_SCREEN_WIDTH;
        paint_right[band] = 0;
        paint_priority &= ~(1U << band);
        /* The DMA borrows paint_pixels until fm1_screen_pending() is 0. */
        if (fm1_millis() - started >= budget_ms) { done = 0; break; }
    }
    paint_rendering = 0;
    for (unsigned b = 0; done && b < PAINT_BANDS; ++b) done = paint_left[b] >= paint_right[b];
    return done;
}

/* SeqAdv (seqadv_ui.inc, below). */
static void sq_boot(void);
static void sq_frame(void);
static void sq_service(void);
static uint32_t sq_phase(unsigned phase, uint32_t started);

#ifndef FM1_OPEN_WEB
/* sdk/Build.ps1 (hash-pinned) checks after linking that these library
 * functions are in the image (BLE MIDI host/discovery, tuning, project
 * apply, a DSP helper only reachable through groove_audio_stats). Only the
 * stock UI called them; without a reference --gc-sections would drop them
 * and the build would fail. SeqAdv does not call them; M2 may. */
static const void *const volatile build_required[] = {
    (const void *)fm1_ble_scan, (const void *)fm1_ble_connect, (const void *)fm1_ble_disconnect,
    (const void *)fm1_ble_get_status, (const void *)fm1_ble_get_device,
    (const void *)fm1_bluetooth_get_status, (const void *)groove_tuning_apply,
    (const void *)groove_project_apply_edit, (const void *)groove_audio_stats };
#endif

/* Library: once, before the control loop starts. Boots into SeqAdv. */
void groove_screen_init(void)
{
#ifndef FM1_OPEN_WEB
    (void)build_required[0];        /* volatile read: the table, and so its targets, stay linked */
#endif
    smk37_controls_reset();
    fm1_controls_init();
    for (unsigned key = 0; key < 41; ++key) fm1_led_set(key, 0);
    fm1_screen_init();
    sq_boot();
}
/* Library: every control pass, and on each fm1_control_request (the scan
 * interrupt asks for one when a SeqAdv tick is due). Due MIDI goes out
 * first, again between screen rows (sq_frame), as proven in M0/M1. */
void groove_screen_control(void)
{
    struct fm1_controls controls;
    sq_service();
    uint32_t started = sq_phase(1, 0);
    fm1_controls_read(&controls);   /* scans the panel: events reach seqadv_event */
    started = sq_phase(2, started);
    sq_frame();
    sq_phase(0, started);
}

#include "koala_ui.inc"   /* koala-pad branch: KoalaPad controller instead of SeqAdv */
