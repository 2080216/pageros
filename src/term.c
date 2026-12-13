/* PagerOS terminal: a small xterm-compatible emulator drawn with LVGL.
 *
 * Used for the built-in Terminal tile and for every Terminal=true app. Apps
 * write to a pty; apps.c feeds the output here. Supports what ncurses and
 * shells use with TERM=xterm-256color: cursor movement, erase, insert/delete
 * lines and characters, scroll regions, SGR with 16/256/true colour, the
 * alternate screen (saved and restored), DEC line-drawing charset, cursor
 * save/restore, application cursor keys, cursor position reports.
 *
 * Screen: a header bar (title, scroll position, clock, battery) over a grid of
 * 6x11 cells in font_term (53x14 on the 320x170 panel), a blinking accent
 * coloured block cursor, and 500 lines of scrollback. */
#include "term.h"
#include "sys.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

LV_FONT_DECLARE(font_term)
LV_FONT_DECLARE(font_term_large)

/* Cell size follows the chosen text size (term_set_large). */
static int FW = 8, FH = 14;
static const lv_font_t *TFONT = &font_term_large;
#define HDR 16
#define SB_N 500
#define DEF 0x100   /* default colour */

enum { A_BOLD = 1, A_UNDER = 2, A_REV = 4, A_DIM = 8 };

typedef struct { uint16_t ch, fg, bg; uint8_t attr; } cell_t;

static struct {
    lv_obj_t *obj, *hdr_title, *hdr_right, *hdr_prompt;
    lv_timer_t *blink, *clock;
    int cols, rows;
    cell_t *main_buf, *alt_buf, *cells;   /* cells = the active one */
    bool alt;
    cell_t *sb;                           /* scrollback ring, SB_N rows */
    int sb_head, sb_count, view;          /* view = lines scrolled back */
    int cx, cy, scx, scy, alt_cx, alt_cy;
    bool wrap_next, cursor_on, blink_on, app_cursor, gfx[2];
    int gl;                               /* 0 = G0 active, 1 = G1 (SO) */
    int top, bot;
    uint16_t fg, bg, sfg, sbg;
    uint8_t attr, sattr;
    uint16_t last_ch;
    int st, par[16], np;
    bool priv, inter;
    char osc[80]; int oscn;
    int gsel;                             /* charset being designated: 0 or 1 */
    uint32_t u8acc; int u8left;
    int dirty_lo, dirty_hi;
    uint32_t accent;
    term_write_cb_t reply;
} T;

/* ---- colours ------------------------------------------------------------ */
static const uint32_t PAL[16] = {
    0x1C2128, 0xF47067, 0x8DDB8C, 0xE0C35B, 0x6CB6FF, 0xDCBDFB, 0x56D4DD, 0xC9D1D9,
    0x636E7B, 0xFF938A, 0xB4F1B4, 0xF5D77F, 0x96D0FF, 0xEECCFF, 0x96E8EF, 0xFFFFFF,
};
#define DEF_FG 0xC9D1D9
#define DEF_BG 0x0B0E14

static uint32_t rgb_of(uint16_t idx, bool fg, bool bold)
{
    if (idx == DEF) return fg ? (bold ? 0xFFFFFF : DEF_FG) : DEF_BG;
    if (idx < 16) return PAL[(fg && bold && idx < 8) ? idx + 8 : idx];
    if (idx < 232) {
        static const uint8_t lv[6] = {0, 95, 135, 175, 215, 255};
        int i = idx - 16;
        return (uint32_t)lv[i / 36] << 16 | (uint32_t)lv[(i / 6) % 6] << 8 | lv[i % 6];
    }
    uint32_t g = 8 + 10 * (idx - 232);
    return g << 16 | g << 8 | g;
}

static uint16_t cube_of(int r, int g, int b)
{
    #define Q(v) ((v) < 48 ? 0 : (v) < 115 ? 1 : ((v) - 35) / 40)
    return (uint16_t)(16 + 36 * Q(r) + 6 * Q(g) + Q(b));
    #undef Q
}

/* ---- cells -------------------------------------------------------------- */
static cell_t *C(int x, int y) { return &T.cells[y * T.cols + x]; }
static cell_t blank(void) { return (cell_t){ ' ', T.fg, T.bg, 0 }; }
static void dirty(int lo, int hi)
{
    if (lo < T.dirty_lo) T.dirty_lo = lo;
    if (hi > T.dirty_hi) T.dirty_hi = hi;
}

static void clear_cells(int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0;
    if (x1 >= T.cols) x1 = T.cols - 1;
    cell_t b = blank();
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) *C(x, y) = b;
    dirty(y0, y1);
}

static void push_scrollback(int y)
{
    memcpy(&T.sb[T.sb_head * T.cols], C(0, y), sizeof(cell_t) * (size_t)T.cols);
    T.sb_head = (T.sb_head + 1) % SB_N;
    if (T.sb_count < SB_N) T.sb_count++;
    if (T.view) T.view = T.view < T.sb_count ? T.view + 1 : T.sb_count;   /* keep the view still */
}

static void scroll_up(int top, int bot, int n)
{
    if (n > bot - top + 1) n = bot - top + 1;
    if (!T.alt && top == 0)
        for (int i = 0; i < n; i++) push_scrollback(i);
    memmove(C(0, top), C(0, top + n), sizeof(cell_t) * (size_t)(T.cols * (bot - top + 1 - n)));
    clear_cells(0, bot - n + 1, T.cols - 1, bot);
    dirty(top, bot);
}

static void scroll_down(int top, int bot, int n)
{
    if (n > bot - top + 1) n = bot - top + 1;
    memmove(C(0, top + n), C(0, top), sizeof(cell_t) * (size_t)(T.cols * (bot - top + 1 - n)));
    clear_cells(0, top, T.cols - 1, top + n - 1);
    dirty(top, bot);
}

static void clamp_cursor(void)
{
    if (T.cx < 0) T.cx = 0;
    if (T.cx >= T.cols) T.cx = T.cols - 1;
    if (T.cy < 0) T.cy = 0;
    if (T.cy >= T.rows) T.cy = T.rows - 1;
    T.wrap_next = false;
}

static void line_feed(void)
{
    if (T.cy == T.bot) scroll_up(T.top, T.bot, 1);
    else if (T.cy < T.rows - 1) T.cy++;
}

static void set_alt(bool on)
{
    if (on == T.alt) return;
    if (on) { T.alt_cx = T.cx; T.alt_cy = T.cy; }
    T.alt = on;
    T.cells = on ? T.alt_buf : T.main_buf;
    if (on) { T.fg = T.bg = DEF; T.attr = 0; clear_cells(0, 0, T.cols - 1, T.rows - 1); }
    else { T.cx = T.alt_cx; T.cy = T.alt_cy; clamp_cursor(); }
    T.top = 0; T.bot = T.rows - 1;
    dirty(0, T.rows - 1);
}

static void reset(void)
{
    T.alt = false; T.cells = T.main_buf;
    T.fg = T.bg = DEF; T.attr = 0;
    T.top = 0; T.bot = T.rows - 1;
    T.cx = T.cy = 0; T.wrap_next = false; T.cursor_on = true; T.app_cursor = false;
    T.gfx[0] = T.gfx[1] = false; T.gl = 0;
    T.st = 0; T.u8left = 0;
    clear_cells(0, 0, T.cols - 1, T.rows - 1);
}

/* DEC special graphics (ESC ( 0): letters become line-drawing characters. */
static uint32_t dec_gfx(uint32_t ch)
{
    static const uint16_t m[] = {   /* 0x5F .. 0x7E */
        ' ', 0x25C6, 0x2592, '\t', '\f', '\r', '\n', 0xB0, 0xB1, '\n', 0x0B, 0x2518, 0x2510, 0x250C,
        0x2514, 0x253C, 0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C,
        0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0xA3, 0xB7,
    };
    if (ch >= 0x5F && ch <= 0x7E) return m[ch - 0x5F];
    return ch;
}

/* Characters the font has, else a stand-in (keeps the grid aligned). */
static uint16_t to_font(uint32_t ch)
{
    if (ch == 0x23BA || ch == 0x23BB) return '-';
    if (ch == 0x23BC || ch == 0x23BD) return '_';
    if (ch > 0xFFFF) return '?';
    lv_font_glyph_dsc_t g;
    if (lv_font_get_glyph_dsc(TFONT, &g, ch, 0) && g.adv_w) return (uint16_t)ch;
    if (ch == 0x2264) return '<';
    if (ch == 0x2265) return '>';
    if (ch >= 0x2500 && ch <= 0x257F) return '+';
    return '?';
}

static void put_char(uint32_t ch)
{
    if (T.gfx[T.gl] && ch < 0x80) ch = dec_gfx(ch);
    if (T.wrap_next) { T.cx = 0; line_feed(); T.wrap_next = false; }
    T.last_ch = to_font(ch);
    *C(T.cx, T.cy) = (cell_t){ T.last_ch, T.fg, T.bg, T.attr };
    dirty(T.cy, T.cy);
    if (T.cx == T.cols - 1) T.wrap_next = true;
    else T.cx++;
}

/* ---- escape sequences ----------------------------------------------------- */
static int P(int i, int def) { return (i < T.np && T.par[i] > 0) ? T.par[i] : def; }
static void reply(const char *s) { if (T.reply) T.reply(s, strlen(s)); }

static void sgr(void)
{
    if (T.np == 0) { T.fg = T.bg = DEF; T.attr = 0; return; }
    for (int i = 0; i < T.np; i++) {
        int p = T.par[i];
        if (p == 0) { T.fg = T.bg = DEF; T.attr = 0; }
        else if (p == 1) T.attr |= A_BOLD;
        else if (p == 2) T.attr |= A_DIM;
        else if (p == 4) T.attr |= A_UNDER;
        else if (p == 7) T.attr |= A_REV;
        else if (p == 22) T.attr &= (uint8_t)~(A_BOLD | A_DIM);
        else if (p == 24) T.attr &= (uint8_t)~A_UNDER;
        else if (p == 27) T.attr &= (uint8_t)~A_REV;
        else if (p >= 30 && p <= 37) T.fg = (uint16_t)(p - 30);
        else if (p == 39) T.fg = DEF;
        else if (p >= 40 && p <= 47) T.bg = (uint16_t)(p - 40);
        else if (p == 49) T.bg = DEF;
        else if (p >= 90 && p <= 97) T.fg = (uint16_t)(p - 90 + 8);
        else if (p >= 100 && p <= 107) T.bg = (uint16_t)(p - 100 + 8);
        else if ((p == 38 || p == 48) && i + 1 < T.np) {
            uint16_t v = DEF;
            if (T.par[i + 1] == 5 && i + 2 < T.np) { v = (uint16_t)(T.par[i + 2] & 0xFF); i += 2; }
            else if (T.par[i + 1] == 2 && i + 4 < T.np) { v = cube_of(T.par[i + 2], T.par[i + 3], T.par[i + 4]); i += 4; }
            if (p == 38) T.fg = v; else T.bg = v;
        }
    }
}

static void modes(bool on)
{
    for (int i = 0; i < T.np; i++) {
        int m = T.par[i];
        if (!T.priv) continue;
        if (m == 1) T.app_cursor = on;
        else if (m == 25) { T.cursor_on = on; dirty(T.cy, T.cy); }
        else if (m == 1049 || m == 1047 || m == 47) {
            if (m == 1049 && on) { T.scx = T.cx; T.scy = T.cy; }
            set_alt(on);
            if (m == 1049 && !on) { T.cx = T.scx; T.cy = T.scy; clamp_cursor(); }
        }
    }
}

static void csi(char f)
{
    int n;
    switch (f) {
    case 'A': T.cy -= P(0, 1); if (T.cy < T.top && T.cy + P(0, 1) >= T.top) T.cy = T.top; clamp_cursor(); break;
    case 'B': case 'e': T.cy += P(0, 1); if (T.cy > T.bot && T.cy - P(0, 1) <= T.bot) T.cy = T.bot; clamp_cursor(); break;
    case 'C': case 'a': T.cx += P(0, 1); clamp_cursor(); break;
    case 'D': T.cx -= P(0, 1); clamp_cursor(); break;
    case 'E': T.cy += P(0, 1); T.cx = 0; clamp_cursor(); break;
    case 'F': T.cy -= P(0, 1); T.cx = 0; clamp_cursor(); break;
    case 'G': case '`': T.cx = P(0, 1) - 1; clamp_cursor(); break;
    case 'd': T.cy = P(0, 1) - 1; clamp_cursor(); break;
    case 'H': case 'f': T.cy = P(0, 1) - 1; T.cx = P(1, 1) - 1; clamp_cursor(); break;
    case 'J':
        n = T.np ? T.par[0] : 0;
        if (n == 0) { clear_cells(T.cx, T.cy, T.cols - 1, T.cy); if (T.cy + 1 < T.rows) clear_cells(0, T.cy + 1, T.cols - 1, T.rows - 1); }
        else if (n == 1) { if (T.cy > 0) clear_cells(0, 0, T.cols - 1, T.cy - 1); clear_cells(0, T.cy, T.cx, T.cy); }
        else if (n == 2) clear_cells(0, 0, T.cols - 1, T.rows - 1);
        else if (n == 3) { T.sb_count = 0; T.view = 0; }
        break;
    case 'K':
        n = T.np ? T.par[0] : 0;
        if (n == 0) clear_cells(T.cx, T.cy, T.cols - 1, T.cy);
        else if (n == 1) clear_cells(0, T.cy, T.cx, T.cy);
        else clear_cells(0, T.cy, T.cols - 1, T.cy);
        break;
    case 'X': clear_cells(T.cx, T.cy, T.cx + P(0, 1) - 1, T.cy); break;
    case 'L': if (T.cy >= T.top && T.cy <= T.bot) scroll_down(T.cy, T.bot, P(0, 1)); break;
    case 'M': if (T.cy >= T.top && T.cy <= T.bot) scroll_up(T.cy, T.bot, P(0, 1)); break;
    case 'S': scroll_up(T.top, T.bot, P(0, 1)); break;
    case 'T': scroll_down(T.top, T.bot, P(0, 1)); break;
    case 'P':
        n = P(0, 1); if (n > T.cols - T.cx) n = T.cols - T.cx;
        memmove(C(T.cx, T.cy), C(T.cx + n, T.cy), sizeof(cell_t) * (size_t)(T.cols - T.cx - n));
        clear_cells(T.cols - n, T.cy, T.cols - 1, T.cy);
        break;
    case '@':
        n = P(0, 1); if (n > T.cols - T.cx) n = T.cols - T.cx;
        memmove(C(T.cx + n, T.cy), C(T.cx, T.cy), sizeof(cell_t) * (size_t)(T.cols - T.cx - n));
        clear_cells(T.cx, T.cy, T.cx + n - 1, T.cy);
        break;
    case 'b': for (n = P(0, 1); n > 0 && n < 1000; n--) put_char(T.last_ch); break;
    case 'm': if (!T.priv) sgr(); break;
    case 'r':
        if (T.priv) break;
        T.top = P(0, 1) - 1; T.bot = P(1, T.rows) - 1;
        if (T.top < 0) T.top = 0;
        if (T.bot >= T.rows) T.bot = T.rows - 1;
        if (T.top >= T.bot) { T.top = 0; T.bot = T.rows - 1; }
        T.cx = T.cy = 0; T.wrap_next = false;
        break;
    case 's': T.scx = T.cx; T.scy = T.cy; break;
    case 'u': T.cx = T.scx; T.cy = T.scy; clamp_cursor(); break;
    case 'h': modes(true); break;
    case 'l': modes(false); break;
    case 'n':
        if (P(0, 0) == 6) {
            char b[32];
            lv_snprintf(b, sizeof b, "\x1b[%d;%dR", T.cy + 1, T.cx + 1);
            reply(b);
        } else if (P(0, 0) == 5) reply("\x1b[0n");
        break;
    case 'c': if (!T.priv) reply("\x1b[?62;22c"); break;
    case 't':   /* window size report, used by some apps */
        if (P(0, 0) == 18) {
            char b[32];
            lv_snprintf(b, sizeof b, "\x1b[8;%d;%dt", T.rows, T.cols);
            reply(b);
        }
        break;
    default: break;
    }
}

/* OSC 7700;screen: the app is about to draw on the panel itself (/dev/fb0). */
static bool g_screen_req;
bool term_take_screen_request(void) { bool r = g_screen_req; g_screen_req = false; return r; }

static void osc_done(void)
{
    T.osc[T.oscn] = 0;
    if (!strcmp(T.osc, "7700;screen")) { g_screen_req = true; return; }
    if ((T.osc[0] == '0' || T.osc[0] == '2') && T.osc[1] == ';' && T.hdr_title)
        lv_label_set_text(T.hdr_title, T.osc + 2);
}

static void feed_byte(uint8_t b)
{
    switch (T.st) {
    case 1:   /* after ESC */
        T.st = 0;
        switch (b) {
        case '[': T.st = 2; T.np = 0; T.priv = T.inter = false; memset(T.par, 0, sizeof T.par); return;
        case ']': T.st = 3; T.oscn = 0; return;
        case '(': T.st = 4; T.gsel = 0; return;
        case ')': T.st = 4; T.gsel = 1; return;
        case '*': case '+': case '#': case '%': case ' ': T.st = 6; return;
        case '7': T.scx = T.cx; T.scy = T.cy; T.sfg = T.fg; T.sbg = T.bg; T.sattr = T.attr; return;
        case '8': T.cx = T.scx; T.cy = T.scy; T.fg = T.sfg; T.bg = T.sbg; T.attr = T.sattr; clamp_cursor(); return;
        case 'D': line_feed(); return;
        case 'E': T.cx = 0; line_feed(); return;
        case 'M': if (T.cy == T.top) scroll_down(T.top, T.bot, 1); else if (T.cy > 0) T.cy--; return;
        case 'c': reset(); return;
        case '=': case '>': return;   /* keypad modes */
        default: return;
        }
    case 2:   /* CSI */
        if (b >= '0' && b <= '9') {
            if (T.np == 0) T.np = 1;
            if (T.par[T.np - 1] < 10000) T.par[T.np - 1] = T.par[T.np - 1] * 10 + (b - '0');
            return;
        }
        if (b == ';' || b == ':') { if (T.np == 0) T.np = 1; if (T.np < 16) T.np++; return; }
        if (b == '?' || b == '>' || b == '=' || b == '<') { T.priv = true; return; }
        if (b >= 0x20 && b < 0x30) { T.inter = true; return; }   /* intermediates: e.g. "CSI 2 q" */
        T.st = 0;
        if (b >= 0x40 && b <= 0x7E && !T.inter) csi((char)b);
        return;
    case 3:   /* OSC: until BEL or ST */
        if (b == 7) { T.st = 0; osc_done(); }
        else if (b == 0x1b) T.st = 5;
        else if (T.oscn < (int)sizeof T.osc - 1) T.osc[T.oscn++] = (char)b;
        return;
    case 5: if (b == '\\') { T.st = 0; osc_done(); } else T.st = 3; return;
    case 4: T.gfx[T.gsel] = (b == '0'); T.st = 0; return;
    case 6: T.st = 0; return;
    default: break;
    }

    if (T.u8left) {
        if ((b & 0xC0) == 0x80) {
            T.u8acc = (T.u8acc << 6) | (b & 0x3F);
            if (--T.u8left == 0) put_char(T.u8acc);
            return;
        }
        T.u8left = 0;
    }
    if (b >= 0xC0 && b < 0xF8) {
        if (b < 0xE0) { T.u8acc = b & 0x1F; T.u8left = 1; }
        else if (b < 0xF0) { T.u8acc = b & 0x0F; T.u8left = 2; }
        else { T.u8acc = b & 0x07; T.u8left = 3; }
        return;
    }
    switch (b) {
    case 0x1b: T.st = 1; return;
    case '\r': T.cx = 0; T.wrap_next = false; return;
    case '\n': case 0x0b: case 0x0c: line_feed(); T.wrap_next = false; return;
    case '\b': if (T.cx > 0) T.cx--; T.wrap_next = false; return;
    case '\t': T.cx = (T.cx / 8 + 1) * 8; if (T.cx >= T.cols) T.cx = T.cols - 1; return;
    case 0x0e: T.gl = 1; return;   /* SO */
    case 0x0f: T.gl = 0; return;   /* SI */
    default: break;
    }
    if (b < 0x20 || b == 0x7F) return;
    put_char(b < 0x80 ? b : 0xFFFD);
}

/* ---- drawing ------------------------------------------------------------- */
static const cell_t *row_at(int r)   /* screen row r, taking the scroll view into account */
{
    if (T.view == 0) return C(0, r);
    if (r < T.view) {
        int idx = (T.sb_head - T.view + r + SB_N * 2) % SB_N;
        return &T.sb[idx * T.cols];
    }
    return C(0, r - T.view);
}

static void draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t oa;
    lv_obj_get_coords(T.obj, &oa);
    const lv_area_t *clip = &layer->_clip_area;
    int32_t gx = oa.x1 + (lv_area_get_width(&oa) - T.cols * FW) / 2, gy = oa.y1 + HDR;
    lv_draw_rect_dsc_t rd;
    lv_draw_label_dsc_t ld;
    char buf[T_MAX_COLS * 4 + 1];
    bool show_cursor = T.cursor_on && T.blink_on && T.view == 0;

    for (int y = 0; y < T.rows; y++) {
        int32_t py = gy + y * FH;
        if (py > clip->y2 || py + FH - 1 < clip->y1) continue;
        const cell_t *row = row_at(y);
        int x = 0;
        while (x < T.cols) {
            const cell_t *c0 = &row[x];
            bool cur0 = show_cursor && y == T.cy && x == T.cx;
            int x1 = x + 1;
            if (!cur0)
                while (x1 < T.cols) {
                    const cell_t *c = &row[x1];
                    if (c->fg != c0->fg || c->bg != c0->bg || c->attr != c0->attr) break;
                    if (show_cursor && y == T.cy && x1 == T.cx) break;
                    x1++;
                }
            bool bold = (c0->attr & A_BOLD) != 0;
            uint32_t fg = rgb_of(c0->fg, true, bold), bg = rgb_of(c0->bg, false, false);
            if (c0->attr & A_REV) { uint32_t t = fg; fg = bg; bg = t; }
            if (cur0) { bg = T.accent; fg = DEF_BG; }
            lv_area_t a = { gx + x * FW, py, gx + x1 * FW - 1, py + FH - 1 };
            if (bg != DEF_BG) {
                lv_draw_rect_dsc_init(&rd);
                rd.bg_color = lv_color_hex(bg);
                rd.bg_opa = LV_OPA_COVER;
                lv_draw_rect(layer, &rd, &a);
            }
            int n = 0;
            bool any = false;
            for (int i = x; i < x1; i++) {
                uint32_t ch = row[i].ch;
                if (ch != ' ') any = true;
                if (ch < 0x80) buf[n++] = (char)ch;
                else if (ch < 0x800) { buf[n++] = (char)(0xC0 | ch >> 6); buf[n++] = (char)(0x80 | (ch & 0x3F)); }
                else { buf[n++] = (char)(0xE0 | ch >> 12); buf[n++] = (char)(0x80 | ((ch >> 6) & 0x3F)); buf[n++] = (char)(0x80 | (ch & 0x3F)); }
            }
            buf[n] = 0;
            if (any) {
                lv_draw_label_dsc_init(&ld);
                ld.font = TFONT;
                ld.color = lv_color_hex(fg);
                ld.opa = (c0->attr & A_DIM) ? LV_OPA_60 : LV_OPA_COVER;
                ld.text = buf;
                ld.text_local = 1;
                ld.flag = LV_TEXT_FLAG_EXPAND;
                lv_area_t ta = a;
                ta.x2 = ta.x1 + (x1 - x + 1) * FW;
                lv_draw_label(layer, &ld, &ta);
            }
            if (c0->attr & A_UNDER) {
                lv_draw_rect_dsc_init(&rd);
                rd.bg_color = lv_color_hex(fg);
                rd.bg_opa = LV_OPA_COVER;
                lv_area_t ua = { a.x1, a.y2 - 1, a.x2, a.y2 - 1 };
                lv_draw_rect(layer, &rd, &ua);
            }
            x = x1;
        }
    }
}

static void invalidate_rows(int lo, int hi)
{
    if (!T.obj || hi < lo) return;
    lv_area_t a;
    lv_obj_get_coords(T.obj, &a);
    int32_t y0 = a.y1 + HDR;
    a.y1 = y0 + lo * FH;
    a.y2 = y0 + (hi + 1) * FH - 1;
    lv_obj_invalidate_area(T.obj, &a);
}

static void update_header(void)
{
    char right[64], sc[24] = "";
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    sys_status_t st;
    sys_poll(&st);
    if (T.view) lv_snprintf(sc, sizeof sc, LV_SYMBOL_UP " %d   ", T.view);
    if (st.battery >= 0)
        lv_snprintf(right, sizeof right, "%s%02d:%02d  %s%d%%", sc, tm.tm_hour, tm.tm_min,
                    st.charging ? LV_SYMBOL_CHARGE " " : "", st.battery);
    else
        lv_snprintf(right, sizeof right, "%s%02d:%02d", sc, tm.tm_hour, tm.tm_min);
    if (strcmp(lv_label_get_text(T.hdr_right), right)) lv_label_set_text(T.hdr_right, right);
}

static void clock_cb(lv_timer_t *t) { (void)t; update_header(); }

static void blink_cb(lv_timer_t *t)
{
    (void)t;
    T.blink_on = !T.blink_on;
    if (T.cursor_on && T.view == 0) invalidate_rows(T.cy, T.cy);
}

static void blink_restart(void)
{
    if (!T.blink) return;
    if (!T.blink_on) { T.blink_on = true; invalidate_rows(T.cy, T.cy); }
    lv_timer_reset(T.blink);
}

/* ---- public ---------------------------------------------------------------- */
void term_set_large(bool large)
{
    if (T.obj) return;   /* takes effect at the next open */
    TFONT = large ? &font_term_large : &font_term;
    FW = large ? 8 : 6;
    FH = large ? 14 : 11;
}

void term_grid_size(int *cols, int *rows)
{
    lv_display_t *d = lv_display_get_default();
    int c = lv_display_get_horizontal_resolution(d) / FW;
    *cols = c > T_MAX_COLS ? T_MAX_COLS : c;
    *rows = (lv_display_get_vertical_resolution(d) - HDR) / FH;
}

void term_open(const char *title, uint32_t accent, term_write_cb_t reply_cb)
{
    if (T.obj) term_close();
    term_grid_size(&T.cols, &T.rows);
    size_t n = (size_t)(T.cols * T.rows);
    T.main_buf = calloc(n, sizeof(cell_t));
    T.alt_buf = calloc(n, sizeof(cell_t));
    T.sb = calloc((size_t)(SB_N * T.cols), sizeof(cell_t));
    T.sb_head = T.sb_count = T.view = 0;
    T.reply = reply_cb;
    T.accent = accent;

    T.obj = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(T.obj);
    lv_obj_set_size(T.obj, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(T.obj, lv_color_hex(DEF_BG), 0);
    lv_obj_set_style_bg_opa(T.obj, LV_OPA_COVER, 0);
    lv_obj_remove_flag(T.obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(T.obj, draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    /* header: accent ">_", title, then scroll position / clock / battery */
    lv_obj_t *hdr = lv_obj_create(T.obj);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_size(hdr, LV_PCT(100), HDR - 2);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(0x151A23), 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(hdr, 1, 0);
    lv_obj_set_style_border_color(hdr, lv_color_hex(accent), 0);
    lv_obj_set_style_border_opa(hdr, LV_OPA_70, 0);
    lv_obj_remove_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);

    T.hdr_prompt = lv_label_create(hdr);
    lv_label_set_text(T.hdr_prompt, ">_");
    lv_obj_set_style_text_font(T.hdr_prompt, &font_term, 0);
    lv_obj_set_style_text_color(T.hdr_prompt, lv_color_hex(accent), 0);
    lv_obj_align(T.hdr_prompt, LV_ALIGN_LEFT_MID, 4, 0);

    T.hdr_title = lv_label_create(hdr);
    lv_label_set_text(T.hdr_title, title ? title : "Terminal");
    lv_label_set_long_mode(T.hdr_title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(T.hdr_title, 170);
    lv_obj_set_style_text_font(T.hdr_title, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(T.hdr_title, lv_color_hex(0xE6EDF3), 0);
    lv_obj_align(T.hdr_title, LV_ALIGN_LEFT_MID, 22, 0);

    T.hdr_right = lv_label_create(hdr);
    lv_label_set_text(T.hdr_right, "");
    lv_obj_set_style_text_font(T.hdr_right, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(T.hdr_right, lv_color_hex(0x9AA7B4), 0);
    lv_obj_align(T.hdr_right, LV_ALIGN_RIGHT_MID, -4, 0);

    T.dirty_lo = 0; T.dirty_hi = T.rows - 1;
    reset();
    update_header();
    T.blink_on = true;
    T.blink = lv_timer_create(blink_cb, 530, NULL);
    T.clock = lv_timer_create(clock_cb, 5000, NULL);

    /* slide up into view */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, T.obj);
    lv_anim_set_values(&a, 40, 0);
    lv_anim_set_duration(&a, 180);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_obj_set_y);
    lv_anim_start(&a);
}

void term_feed(const char *buf, size_t n)
{
    if (!T.obj) return;
    T.dirty_lo = T.rows; T.dirty_hi = -1;
    int oy = T.cy, oview = T.view;
    for (size_t i = 0; i < n; i++) feed_byte((uint8_t)buf[i]);
    dirty(oy < T.cy ? oy : T.cy, oy > T.cy ? oy : T.cy);
    if (T.view != oview) { T.dirty_lo = 0; T.dirty_hi = T.rows - 1; }
    if (T.view) {   /* scrolled back: rows on screen shifted; redraw all */
        T.dirty_lo = 0; T.dirty_hi = T.rows - 1;
    }
    blink_restart();
    invalidate_rows(T.dirty_lo, T.dirty_hi);
}

void term_scroll(int lines)
{
    if (!T.obj || T.alt) return;
    int v = T.view + lines;
    if (v < 0) v = 0;
    if (v > T.sb_count) v = T.sb_count;
    if (v == T.view) return;
    T.view = v;
    invalidate_rows(0, T.rows - 1);
    update_header();
}

void term_scroll_reset(void) { if (T.view) term_scroll(-T.view); }
int term_page(void) { return T.rows > 2 ? T.rows / 2 : 1; }
bool term_app_cursor(void) { return T.app_cursor; }
void term_key_activity(void) { blink_restart(); }

void term_close(void)
{
    if (T.blink) { lv_timer_delete(T.blink); T.blink = NULL; }
    if (T.clock) { lv_timer_delete(T.clock); T.clock = NULL; }
    if (T.obj) { lv_anim_delete(T.obj, NULL); lv_obj_delete(T.obj); T.obj = NULL; }
    free(T.main_buf); free(T.alt_buf); free(T.sb);
    T.main_buf = T.alt_buf = T.sb = T.cells = NULL;
}

bool term_is_open(void) { return T.obj != NULL; }
