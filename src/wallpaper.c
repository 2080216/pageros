#define _GNU_SOURCE
#include "wallpaper.h"
#include "platform.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <strings.h>

static lv_obj_t *g_parent, *g_wp;
static lv_draw_buf_t *g_snap;  /* bitmap of the current built-in wallpaper */

typedef struct { int x, y, r; unsigned color; float strength; } glow_t;
typedef struct { const char *name; unsigned top, bottom; glow_t g[3]; } builtin_t;
static const builtin_t BUILTINS[] = {
    { "aurora",   0x070B1C, 0x14224A, {{ 250, 10, 120, 0x2EE6C5, 0.55f }, { 40, 170, 130, 0x7B5CFF, 0.50f }, { 160, 80, 90, 0x1B6CFF, 0.18f }} },
    { "ember",    0x120606, 0x2A0E0A, {{ 270, 150, 140, 0xFF6A2B, 0.60f }, { 30, 20, 110, 0xFFC857, 0.30f }, { 160, 90, 80, 0xB0203A, 0.20f }} },
    { "midnight", 0x020308, 0x0A1022, {{ 160, -20, 150, 0x3D7BFF, 0.45f }, { 300, 170, 100, 0x1FB6FF, 0.30f }, { 0, 120, 90, 0x5A3DFF, 0.20f }} },
    { "forest",   0x040C07, 0x0C2416, {{ 60, 0, 130, 0x5BE37D, 0.40f }, { 300, 160, 120, 0xC6F36B, 0.30f }, { 180, 90, 70, 0x1E8A5A, 0.20f }} },
};
#define N_BUILTIN (int)(sizeof BUILTINS / sizeof BUILTINS[0])

static const char *WP_DIRS[] = { "~/.local/share/pageros/wallpapers", "/usr/share/pageros/wallpapers",
                                 "~/.local/share/lumen/wallpapers" /* from before the rename */ };

static void expand(const char *in, char *out, size_t n)
{
    if (in[0] == '~') { const char *h = getenv("HOME"); snprintf(out, n, "%s%s", h ? h : "", in + 1); }
    else snprintf(out, n, "%s", in);
}

static bool has_ext(const char *p, const char *ext)
{
    size_t a = strlen(p), b = strlen(ext);
    return a > b && !strcasecmp(p + a - b, ext);
}

/* Render a built-in wallpaper straight into an RGB565 bitmap: vertical
 * gradient + soft gaussian glows + vignette, ordered-dithered so the 16-bit
 * panel shows smooth gradients instead of bands. Done once per change. */
static lv_obj_t *make_builtin(const builtin_t *b)
{
    lv_draw_buf_t *buf = lv_draw_buf_create(PAGEROS_W, PAGEROS_H, LV_COLOR_FORMAT_RGB565, 0);
    if (!buf) return NULL;
    static const float bayer[4][4] = { {0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5} };
    float tr = (b->top >> 16) & 255, tg = (b->top >> 8) & 255, tb = b->top & 255;
    float br = (b->bottom >> 16) & 255, bg = (b->bottom >> 8) & 255, bb = b->bottom & 255;
    for (int y = 0; y < PAGEROS_H; y++) {
        uint16_t *row = (uint16_t *)(buf->data + y * buf->header.stride);
        float t = (float)y / (PAGEROS_H - 1);
        for (int x = 0; x < PAGEROS_W; x++) {
            float r = tr + (br - tr) * t, g = tg + (bg - tg) * t, bl = tb + (bb - tb) * t;
            for (int k = 0; k < 3; k++) {
                const glow_t *gl = &b->g[k];
                if (!gl->r) continue;
                float dx = (float)(x - gl->x), dy = (float)(y - gl->y);
                float f = gl->strength * expf(-(dx * dx + dy * dy) / (2.0f * gl->r * gl->r * 0.35f));
                r += ((gl->color >> 16) & 255) * f;
                g += ((gl->color >> 8) & 255) * f;
                bl += (gl->color & 255) * f;
            }
            float vx = (x - PAGEROS_W / 2.0f) / (PAGEROS_W / 2.0f), vy = (y - PAGEROS_H / 2.0f) / (PAGEROS_H / 2.0f);
            float vig = 1.0f - 0.28f * (vx * vx + vy * vy) / 2.0f;
            float d = (bayer[y & 3][x & 3] + 0.5f) / 16.0f;   /* 0..1 dither threshold */
            int R = (int)(r * vig / 255.0f * 31.0f + d), G = (int)(g * vig / 255.0f * 63.0f + d),
                B = (int)(bl * vig / 255.0f * 31.0f + d);
            R = R > 31 ? 31 : R < 0 ? 0 : R; G = G > 63 ? 63 : G < 0 ? 0 : G; B = B > 31 ? 31 : B < 0 ? 0 : B;
            row[x] = (uint16_t)((R << 11) | (G << 5) | B);
        }
    }
    g_snap = buf;
    lv_obj_t *img = lv_image_create(g_parent);
    lv_image_set_src(img, g_snap);
    return img;
}

static lv_obj_t *make_file(const char *path)
{
    char src[310];
    snprintf(src, sizeof src, "A:%s", path);
    lv_obj_t *o;
    if (has_ext(path, ".gif")) {
        o = lv_gif_create(g_parent);
        lv_gif_set_src(o, src);
        lv_obj_center(o);
    } else {
        /* Scale to cover 320x170 (crop the overflow), then bake into a bitmap
         * so the scaling isn't redone on every redraw. */
        lv_image_header_t h;
        if (lv_image_decoder_get_info(src, &h) != LV_RESULT_OK || !h.w || !h.h) return NULL;
        uint32_t sx = (uint32_t)PAGEROS_W * 256 / h.w, sy = (uint32_t)PAGEROS_H * 256 / h.h;
        o = lv_image_create(g_parent);
        lv_image_set_src(o, src);
        lv_image_set_scale(o, sx > sy ? sx + 1 : sy + 1);
        lv_obj_set_size(o, PAGEROS_W, PAGEROS_H);
        lv_image_set_inner_align(o, LV_IMAGE_ALIGN_CENTER);
        lv_obj_update_layout(o);
        lv_draw_buf_t *snap = lv_snapshot_take(o, LV_COLOR_FORMAT_RGB565);
        if (snap) {
            lv_obj_delete(o);
            lv_image_cache_drop(src);   /* the full-size decode isn't needed any more */
            g_snap = snap;
            o = lv_image_create(g_parent);
            lv_image_set_src(o, g_snap);
        }
    }
    return o;
}

void wallpaper_init(lv_obj_t *parent)
{
    g_parent = parent;
    lv_obj_set_style_bg_color(parent, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);
}

void wallpaper_set(const char *spec)
{
    if (g_wp) { lv_obj_delete(g_wp); g_wp = NULL; }
    if (g_snap) { lv_draw_buf_destroy(g_snap); g_snap = NULL; }  /* only after its image is gone */
    if (!strncmp(spec, "builtin:", 8)) {
        for (int i = 0; i < N_BUILTIN; i++)
            if (!strcmp(spec + 8, BUILTINS[i].name)) { g_wp = make_builtin(&BUILTINS[i]); break; }
    } else if (spec[0]) {
        char p[300];
        expand(spec, p, sizeof p);
        FILE *f = fopen(p, "rb");
        if (f) { fclose(f); g_wp = make_file(p); }
    }
    if (!g_wp) g_wp = make_builtin(&BUILTINS[0]);
    if (!g_wp) return;
    lv_obj_remove_flag(g_wp, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_to_index(g_wp, 0);
}

void wallpaper_pause(bool paused)
{
    if (g_wp && lv_obj_check_type(g_wp, &lv_gif_class)) {
        if (paused) lv_gif_pause(g_wp); else lv_gif_resume(g_wp);
    }
}

int wallpaper_list(char specs[][300], int max)
{
    int n = 0;
    for (int i = 0; i < N_BUILTIN && n < max; i++) snprintf(specs[n++], 300, "builtin:%s", BUILTINS[i].name);
    for (size_t d = 0; d < sizeof WP_DIRS / sizeof WP_DIRS[0]; d++) {
        char dir[300];
        expand(WP_DIRS[d], dir, sizeof dir);
        DIR *dp = opendir(dir);
        if (!dp) continue;
        struct dirent *de;
        while ((de = readdir(dp)) && n < max) {
            if (!(has_ext(de->d_name, ".png") || has_ext(de->d_name, ".jpg") ||
                  has_ext(de->d_name, ".jpeg") || has_ext(de->d_name, ".gif"))) continue;
            snprintf(specs[n++], 300, "%.200s/%.90s", dir, de->d_name);
        }
        closedir(dp);
    }
    return n;
}

const char *wallpaper_label(const char *spec)
{
    if (!strncmp(spec, "builtin:", 8)) return spec + 8;
    const char *s = strrchr(spec, '/');
    return s ? s + 1 : spec;
}
