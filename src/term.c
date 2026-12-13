/* Lumen terminal screen: a small VT/Linux-console emulator drawn with LVGL.
 *
 * Terminal apps (Terminal=true, e.g. curses programs like wardrive) write to a
 * pty; Lumen feeds that output here and draws it on a full-screen object on the
 * system layer. Handles the subset ncurses uses with TERM=linux: cursor moves,
 * erase, insert/delete lines and chars, scroll regions, SGR colours/attributes,
 * save/restore cursor, alternate screen (treated as clear). Text is 8x8 UNSCII,
 * so 320x170 gives 40 columns x 21 rows. */
#include "term.h"

#include <stdlib.h>
#include <string.h>

#define FW 8
#define FH 8
#define DEF 0xFF   /* default colour index */

enum { A_BOLD = 1, A_UNDER = 2, A_REV = 4 };

typedef struct { uint32_t ch; uint8_t fg, bg, attr; } cell_t;

static struct {
    lv_obj_t *obj;
    int cols, rows;
    cell_t *cells;
    int cx, cy, scx, scy;          /* cursor, saved cursor */
    bool wrap_next, cursor_on;
    int top, bot;                  /* scroll region, inclusive */
    uint8_t fg, bg, attr, sfg, sbg, sattr;
    /* parser */
    int st;                        /* 0 text, 1 ESC, 2 CSI, 3 OSC, 4 skip one, 5 OSC-ESC */
    int par[16], np;
    bool priv, have_par;
    uint32_t u8acc; int u8left;
    int dirty_lo, dirty_hi;        /* rows to redraw */
    term_write_cb_t reply;
} T;

static const uint32_t PAL[16] = {
    0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC, 0x11A8CD, 0xE5E5E5,
    0x666666, 0xF14C4C, 0x23D18B, 0xF5F543, 0x3B8EEA, 0xD670D6, 0x29B8DB, 0xFFFFFF,
};
#define DEF_FG 0xD8D8D8
#define DEF_BG 0x0A0C10

static cell_t *C(int x, int y) { return &T.cells[y * T.cols + x]; }
static void dirty(int lo, int hi)
{
    if (lo < T.dirty_lo) T.dirty_lo = lo;
    if (hi > T.dirty_hi) T.dirty_hi = hi;
}
static cell_t blank(void) { return (cell_t){ ' ', T.fg, T.bg, 0 }; }

static void clear_cells(int x0, int y0, int x1, int y1)   /* inclusive rect */
{
    cell_t b = blank();
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) *C(x, y) = b;
    dirty(y0, y1);
}

static void scroll_up(int top, int bot, int n)
{
    if (n > bot - top + 1) n = bot - top + 1;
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

static void reset(void)
{
    T.fg = T.bg = DEF; T.attr = 0;
    T.top = 0; T.bot = T.rows - 1;
    T.cx = T.cy = 0; T.wrap_next = false; T.cursor_on = true;
    T.st = 0; T.u8left = 0;
    clear_cells(0, 0, T.cols - 1, T.rows - 1);
}

/* Map characters the 8x8 font lacks (box drawing etc.) to ASCII. */
static uint32_t to_font(uint32_t ch)
{
    if (ch >= 0x20 && ch < 0x7F) return ch;
    if (ch >= 0x2500 && ch <= 0x257F) {
        if (ch == 0x2500 || ch == 0x2501 || ch == 0x2550) return '-';
        if (ch == 0x2502 || ch == 0x2503 || ch == 0x2551) return '|';
        return '+';
    }
    if (ch >= 0x2580 && ch <= 0x259F) return '#';   /* blocks */
    if (ch == 0xB7 || ch == 0x2022) return '*';
    if (ch == 0xB0) return 'o';
    return '?';
}

static void put_char(uint32_t ch)
{
    if (T.wrap_next) {
        T.cx = 0;
        line_feed();
        T.wrap_next = false;
    }
    *C(T.cx, T.cy) = (cell_t){ to_font(ch), T.fg, T.bg, T.attr };
    dirty(T.cy, T.cy);
    if (T.cx == T.cols - 1) T.wrap_next = true;
    else T.cx++;
}

static int P(int i, int def) { return (i < T.np && T.par[i] > 0) ? T.par[i] : def; }

static void sgr(void)
{
    if (T.np == 0) { T.fg = T.bg = DEF; T.attr = 0; return; }
    for (int i = 0; i < T.np; i++) {
        int p = T.par[i];
        if (p == 0) { T.fg = T.bg = DEF; T.attr = 0; }
        else if (p == 1) T.attr |= A_BOLD;
        else if (p == 4) T.attr |= A_UNDER;
        else if (p == 7) T.attr |= A_REV;
        else if (p == 21 || p == 22) T.attr &= (uint8_t)~A_BOLD;
        else if (p == 24) T.attr &= (uint8_t)~A_UNDER;
        else if (p == 27) T.attr &= (uint8_t)~A_REV;
        else if (p >= 30 && p <= 37) T.fg = (uint8_t)(p - 30);
        else if (p == 39) T.fg = DEF;
        else if (p >= 40 && p <= 47) T.bg = (uint8_t)(p - 40);
        else if (p == 49) T.bg = DEF;
        else if (p >= 90 && p <= 97) T.fg = (uint8_t)(p - 90 + 8);
        else if (p >= 100 && p <= 107) T.bg = (uint8_t)(p - 100 + 8);
        else if ((p == 38 || p == 48) && i + 1 < T.np) {
            /* 38;5;n (256 colours, use n<16 as is) or 38;2;r;g;b (approximate to white) */
            uint8_t v = 7;
            if (T.par[i + 1] == 5 && i + 2 < T.np) { v = T.par[i + 2] < 16 ? (uint8_t)T.par[i + 2] : 7; i += 2; }
            else if (T.par[i + 1] == 2) i += 4;
            if (p == 38) T.fg = v; else T.bg = v;
        }
    }
}

static void reply(const char *s) { if (T.reply) T.reply(s, strlen(s)); }

static void csi(char f)
{
    int n;
    switch (f) {
    case 'A': T.cy -= P(0, 1); if (T.cy < T.top && T.cy + P(0,1) >= T.top) T.cy = T.top; clamp_cursor(); break;
    case 'B': case 'e': T.cy += P(0, 1); if (T.cy > T.bot && T.cy - P(0,1) <= T.bot) T.cy = T.bot; clamp_cursor(); break;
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
        else clear_cells(0, 0, T.cols - 1, T.rows - 1);
        break;
    case 'K':
        n = T.np ? T.par[0] : 0;
        if (n == 0) clear_cells(T.cx, T.cy, T.cols - 1, T.cy);
        else if (n == 1) clear_cells(0, T.cy, T.cx, T.cy);
        else clear_cells(0, T.cy, T.cols - 1, T.cy);
        break;
    case 'X': n = P(0, 1); clear_cells(T.cx, T.cy, (T.cx + n - 1 < T.cols ? T.cx + n - 1 : T.cols - 1), T.cy); break;
    case 'L': if (T.cy >= T.top && T.cy <= T.bot) scroll_down(T.cy, T.bot, P(0, 1)); break;
    case 'M': if (T.cy >= T.top && T.cy <= T.bot) scroll_up(T.cy, T.bot, P(0, 1)); break;
    case 'S': scroll_up(T.top, T.bot, P(0, 1)); break;
    case 'T': scroll_down(T.top, T.bot, P(0, 1)); break;
    case 'P': {   /* delete chars */
        n = P(0, 1); if (n > T.cols - T.cx) n = T.cols - T.cx;
        memmove(C(T.cx, T.cy), C(T.cx + n, T.cy), sizeof(cell_t) * (size_t)(T.cols - T.cx - n));
        clear_cells(T.cols - n, T.cy, T.cols - 1, T.cy);
        break;
    }
    case '@': {   /* insert blanks */
        n = P(0, 1); if (n > T.cols - T.cx) n = T.cols - T.cx;
        memmove(C(T.cx + n, T.cy), C(T.cx, T.cy), sizeof(cell_t) * (size_t)(T.cols - T.cx - n));
        clear_cells(T.cx, T.cy, T.cx + n - 1, T.cy);
        break;
    }
    case 'm': if (!T.priv) sgr(); break;
    case 'r':
        T.top = P(0, 1) - 1; T.bot = P(1, T.rows) - 1;
        if (T.top < 0) T.top = 0;
        if (T.bot >= T.rows) T.bot = T.rows - 1;
        if (T.top >= T.bot) { T.top = 0; T.bot = T.rows - 1; }
        T.cx = T.cy = 0; T.wrap_next = false;
        break;
    case 's': T.scx = T.cx; T.scy = T.cy; break;
    case 'u': T.cx = T.scx; T.cy = T.scy; clamp_cursor(); break;
    case 'h': case 'l':
        if (T.priv) for (int i = 0; i < T.np; i++) {
            if (T.par[i] == 25) { T.cursor_on = f == 'h'; dirty(T.cy, T.cy); }
            else if (T.par[i] == 1049 || T.par[i] == 47 || T.par[i] == 1047) {
                T.fg = T.bg = DEF; T.attr = 0;
                clear_cells(0, 0, T.cols - 1, T.rows - 1);
            }
        }
        break;
    case 'n':
        if (P(0, 0) == 6) {
            char b[32];
            lv_snprintf(b, sizeof b, "\x1b[%d;%dR", T.cy + 1, T.cx + 1);
            reply(b);
        } else if (P(0, 0) == 5) reply("\x1b[0n");
        break;
    case 'c': if (!T.priv) reply("\x1b[?6c"); break;
    default: break;   /* unknown: ignore */
    }
}

static void feed_byte(uint8_t b)
{
    switch (T.st) {
    case 1:   /* after ESC */
        T.st = 0;
        switch (b) {
        case '[': T.st = 2; T.np = 0; T.priv = false; T.have_par = false; memset(T.par, 0, sizeof T.par); return;
        case ']': T.st = 3; return;
        case '(': case ')': case '*': case '+': case '#': case '%': T.st = 4; return;
        case '7': T.scx = T.cx; T.scy = T.cy; T.sfg = T.fg; T.sbg = T.bg; T.sattr = T.attr; return;
        case '8': T.cx = T.scx; T.cy = T.scy; T.fg = T.sfg; T.bg = T.sbg; T.attr = T.sattr; clamp_cursor(); return;
        case 'D': line_feed(); return;
        case 'E': T.cx = 0; line_feed(); return;
        case 'M':
            if (T.cy == T.top) scroll_down(T.top, T.bot, 1);
            else if (T.cy > 0) T.cy--;
            return;
        case 'c': reset(); return;
        default: return;
        }
    case 2:   /* CSI */
        if (b >= '0' && b <= '9') {
            if (T.np == 0) T.np = 1;
            if (T.par[T.np - 1] < 10000) T.par[T.np - 1] = T.par[T.np - 1] * 10 + (b - '0');
            return;
        }
        if (b == ';') { if (T.np == 0) T.np = 1; if (T.np < 16) T.np++; return; }
        if (b == '?' || b == '>' || b == '=') { T.priv = true; return; }
        if (b >= 0x20 && b < 0x40) return;   /* other intermediates */
        T.st = 0;
        if (b >= 0x40 && b <= 0x7E) csi((char)b);
        return;
    case 3:   /* OSC: until BEL or ST */
        if (b == 7) T.st = 0;
        else if (b == 0x1b) T.st = 5;
        return;
    case 5: T.st = (b == '\\') ? 0 : 3; return;
    case 4: T.st = 0; return;
    default: break;
    }

    /* text state: UTF-8 decode, then controls / printables */
    if (T.u8left) {
        if ((b & 0xC0) == 0x80) {
            T.u8acc = (T.u8acc << 6) | (b & 0x3F);
            if (--T.u8left == 0) put_char(T.u8acc);
            return;
        }
        T.u8left = 0;   /* broken sequence: fall through */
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
    default: break;
    }
    if (b < 0x20 || b == 0x7F) return;   /* BEL, SO/SI etc. */
    put_char(b < 0x80 ? b : 0xFFFD);
}

static lv_color_t col(uint8_t idx, bool fg, bool bold)
{
    if (idx == DEF) return lv_color_hex(fg ? (bold ? 0xFFFFFF : DEF_FG) : DEF_BG);
    if (fg && bold && idx < 8) idx += 8;
    return lv_color_hex(PAL[idx & 15]);
}

static void draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t oa;
    lv_obj_get_coords(T.obj, &oa);
    const lv_area_t *clip = &layer->_clip_area;
    lv_draw_rect_dsc_t rd;
    lv_draw_label_dsc_t ld;
    char buf[T_MAX_COLS * 4 + 1];

    for (int y = 0; y < T.rows; y++) {
        int32_t py = oa.y1 + y * FH;
        if (py > clip->y2 || py + FH - 1 < clip->y1) continue;
        int x = 0;
        while (x < T.cols) {
            const cell_t *c0 = C(x, y);
            bool cur0 = T.cursor_on && y == T.cy && x == T.cx;
            int x1 = x + 1;
            if (!cur0)
                while (x1 < T.cols) {
                    const cell_t *c = C(x1, y);
                    if (c->fg != c0->fg || c->bg != c0->bg || c->attr != c0->attr) break;
                    if (T.cursor_on && y == T.cy && x1 == T.cx) break;
                    x1++;
                }
            bool rev = ((c0->attr & A_REV) != 0) != cur0;
            bool bold = (c0->attr & A_BOLD) != 0;
            lv_color_t fg = col(c0->fg, true, bold), bg = col(c0->bg, false, false);
            if (rev) { lv_color_t t = fg; fg = bg; bg = t; if (c0->bg == DEF) fg = lv_color_hex(DEF_BG); }
            lv_area_t a = { oa.x1 + x * FW, py, oa.x1 + x1 * FW - 1, py + FH - 1 };
            if (rev || c0->bg != DEF) {
                lv_draw_rect_dsc_init(&rd);
                rd.bg_color = bg;
                rd.bg_opa = LV_OPA_COVER;
                lv_draw_rect(layer, &rd, &a);
            }
            int n = 0;
            bool any = false;
            for (int i = x; i < x1; i++) {
                uint32_t ch = C(i, y)->ch;
                buf[n++] = (char)ch;
                if (ch != ' ') any = true;
            }
            buf[n] = 0;
            if (any) {
                lv_draw_label_dsc_init(&ld);
                ld.font = &lv_font_unscii_8;
                ld.color = fg;
                ld.text = buf;
                ld.text_local = 1;   /* LVGL copies it; buf is reused */
                ld.flag = LV_TEXT_FLAG_EXPAND;
                lv_area_t ta = a;
                ta.x2 = ta.x1 + n * FW + FW;
                lv_draw_label(layer, &ld, &ta);
                if (c0->attr & A_UNDER) {
                    lv_draw_rect_dsc_init(&rd);
                    rd.bg_color = fg;
                    rd.bg_opa = LV_OPA_COVER;
                    lv_area_t ua = { a.x1, a.y2, a.x2, a.y2 };
                    lv_draw_rect(layer, &rd, &ua);
                }
            }
            x = x1;
        }
    }
}

void term_open(int cols, int rows, term_write_cb_t reply_cb)
{
    if (T.obj) term_close();
    if (cols > T_MAX_COLS) cols = T_MAX_COLS;
    T.cols = cols; T.rows = rows;
    T.cells = calloc((size_t)(cols * rows), sizeof(cell_t));
    T.reply = reply_cb;
    T.obj = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(T.obj);
    lv_obj_set_size(T.obj, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(T.obj, lv_color_hex(DEF_BG), 0);
    lv_obj_set_style_bg_opa(T.obj, LV_OPA_COVER, 0);
    lv_obj_remove_flag(T.obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(T.obj, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    T.dirty_lo = 0; T.dirty_hi = rows - 1;
    reset();
}

void term_feed(const char *buf, size_t n)
{
    if (!T.obj) return;
    T.dirty_lo = T.rows; T.dirty_hi = -1;
    int oy = T.cy;
    for (size_t i = 0; i < n; i++) feed_byte((uint8_t)buf[i]);
    if (T.cursor_on) dirty(oy < T.cy ? oy : T.cy, oy > T.cy ? oy : T.cy);
    if (T.dirty_hi >= T.dirty_lo) {
        lv_area_t a;
        lv_obj_get_coords(T.obj, &a);
        int32_t y0 = a.y1;
        a.y1 = y0 + T.dirty_lo * FH;
        a.y2 = y0 + (T.dirty_hi + 1) * FH - 1;
        lv_obj_invalidate_area(T.obj, &a);
    }
}

void term_close(void)
{
    if (T.obj) { lv_obj_delete(T.obj); T.obj = NULL; }
    free(T.cells); T.cells = NULL;
}

bool term_is_open(void) { return T.obj != NULL; }

int term_cols_for(int px) { int c = px / FW; return c > T_MAX_COLS ? T_MAX_COLS : c; }
int term_rows_for(int px) { return px / FH; }
