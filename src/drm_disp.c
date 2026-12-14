/* PagerOS DRM display backend (no libdrm, kernel uapi only).
 *
 * Why: writes through /dev/fb0 go through the kernel's fbdev "deferred I/O",
 * which on the stock CardputerZero panel driver waits HZ/20 (50 ms) before
 * sending anything, capping the screen at ~20 fps. Drawing into a DRM dumb
 * buffer and calling DIRTYFB with the changed rectangles makes the driver send
 * them over SPI right away.
 *
 * While an app runs, PagerOS closes the device so the app (or the kernel's
 * fbdev console) gets the panel back; it reopens and redraws afterwards. */
#define _GNU_SOURCE
#include "drm_disp.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <time.h>
#include <unistd.h>

#include <drm/drm.h>
#include <drm/drm_mode.h>

/* PAGEROS_<name>, or the old LUMEN_<name> from before the rename. */
static const char *env_compat(const char *name)
{
    char k[64];
    snprintf(k, sizeof k, "PAGEROS_%s", name);
    const char *v = getenv(k);
    if (v) return v;
    snprintf(k, sizeof k, "LUMEN_%s", name);
    return getenv(k);
}

static struct {
    char path[128];
    int fd;
    uint32_t conn_id, crtc_id, fb_id, handle;
    struct drm_mode_modeinfo mode;
    uint8_t *map;
    uint32_t pitch;
    size_t size;
    int w, h;
    struct drm_clip_rect clips[16];
    int nclips;
    bool stats;
    uint32_t stat_t0, stat_flushes, stat_px, stat_us;
} g = { .fd = -1 };

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do r = ioctl(fd, req, arg); while (r == -1 && (errno == EINTR || errno == EAGAIN));
    return r;
}

static void drm_close(void)
{
    if (g.fd < 0) return;
    if (g.map) { munmap(g.map, g.size); g.map = NULL; }
    if (g.fb_id) { xioctl(g.fd, DRM_IOCTL_MODE_RMFB, &g.fb_id); g.fb_id = 0; }
    if (g.handle) {
        struct drm_mode_destroy_dumb d = { .handle = g.handle };
        xioctl(g.fd, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
        g.handle = 0;
    }
    close(g.fd);
    g.fd = -1;
}

/* Find a connected connector, its first mode, and a CRTC for it. */
static bool pick_output(void)
{
    struct drm_mode_card_res res = {0};
    if (xioctl(g.fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) return false;
    uint32_t conns[16], crtcs[16], encs[16];
    if (res.count_connectors > 16 || res.count_crtcs > 16 || res.count_encoders > 16) return false;
    res.connector_id_ptr = (uintptr_t)conns;
    res.crtc_id_ptr = (uintptr_t)crtcs;
    res.encoder_id_ptr = (uintptr_t)encs;
    res.count_fbs = 0;
    if (xioctl(g.fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) return false;

    for (uint32_t i = 0; i < res.count_connectors; i++) {
        struct drm_mode_get_connector c = { .connector_id = conns[i] };
        if (xioctl(g.fd, DRM_IOCTL_MODE_GETCONNECTOR, &c)) continue;
        if (c.connection != 1 || !c.count_modes) continue;
        struct drm_mode_modeinfo modes[8];
        uint32_t encids[8];
        uint32_t nm = c.count_modes > 8 ? 8 : c.count_modes, ne = c.count_encoders > 8 ? 8 : c.count_encoders;
        struct drm_mode_get_connector c2 = { .connector_id = conns[i], .count_modes = nm,
            .modes_ptr = (uintptr_t)modes, .count_encoders = ne, .encoders_ptr = (uintptr_t)encids };
        if (xioctl(g.fd, DRM_IOCTL_MODE_GETCONNECTOR, &c2)) continue;
        g.conn_id = conns[i];
        g.mode = modes[0];
        for (uint32_t k = 0; k < c2.count_modes && k < nm; k++)
            if (modes[k].type & DRM_MODE_TYPE_PREFERRED) { g.mode = modes[k]; break; }
        /* CRTC: the encoder's current one, else the first it can drive. */
        for (uint32_t e = 0; e < ne; e++) {
            struct drm_mode_get_encoder enc = { .encoder_id = encids[e] };
            if (xioctl(g.fd, DRM_IOCTL_MODE_GETENCODER, &enc)) continue;
            if (enc.crtc_id) { g.crtc_id = enc.crtc_id; return true; }
            for (uint32_t k = 0; k < res.count_crtcs; k++)
                if (enc.possible_crtcs & (1u << k)) { g.crtc_id = crtcs[k]; return true; }
        }
    }
    return false;
}

static bool drm_open(void)
{
    g.fd = open(g.path, O_RDWR | O_CLOEXEC);
    if (g.fd < 0) { LV_LOG_WARN("drm: open %s: %s", g.path, strerror(errno)); return false; }
    if (!pick_output()) { LV_LOG_WARN("drm: no connected output"); drm_close(); return false; }
    g.w = g.mode.hdisplay;
    g.h = g.mode.vdisplay;

    struct drm_mode_create_dumb cd = { .width = (uint32_t)g.w, .height = (uint32_t)g.h, .bpp = 16 };
    if (xioctl(g.fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd)) { LV_LOG_WARN("drm: create dumb failed"); drm_close(); return false; }
    g.handle = cd.handle;
    g.pitch = cd.pitch;
    g.size = cd.size;

    struct drm_mode_fb_cmd fb = { .width = (uint32_t)g.w, .height = (uint32_t)g.h, .pitch = g.pitch,
                                  .bpp = 16, .depth = 16, .handle = g.handle };
    if (xioctl(g.fd, DRM_IOCTL_MODE_ADDFB, &fb)) { LV_LOG_WARN("drm: addfb failed"); drm_close(); return false; }
    g.fb_id = fb.fb_id;

    struct drm_mode_map_dumb md = { .handle = g.handle };
    if (xioctl(g.fd, DRM_IOCTL_MODE_MAP_DUMB, &md)) { drm_close(); return false; }
    g.map = mmap(NULL, g.size, PROT_READ | PROT_WRITE, MAP_SHARED, g.fd, (off_t)md.offset);
    if (g.map == MAP_FAILED) { g.map = NULL; drm_close(); return false; }
    memset(g.map, 0, g.size);

    struct drm_mode_crtc crtc = { .crtc_id = g.crtc_id, .fb_id = g.fb_id, .set_connectors_ptr = (uintptr_t)&g.conn_id,
                                  .count_connectors = 1, .mode = g.mode, .mode_valid = 1 };
    if (xioctl(g.fd, DRM_IOCTL_MODE_SETCRTC, &crtc)) {
        LV_LOG_WARN("drm: setcrtc failed: %s (is another program holding the display?)", strerror(errno));
        drm_close();
        return false;
    }
    /* Push the cleared (black) buffer to the panel right away. On this MIPI-DBI
     * panel SETCRTC alone doesn't flush its RAM, so without this the panel keeps
     * showing the previous app's last frame until LVGL's first redraw. */
    struct drm_clip_rect full = { 0, 0, (unsigned short)g.w, (unsigned short)g.h };
    struct drm_mode_fb_dirty_cmd d0 = { .fb_id = g.fb_id, .num_clips = 1, .clips_ptr = (uintptr_t)&full };
    xioctl(g.fd, DRM_IOCTL_MODE_DIRTYFB, &d0);
    return true;
}

static void flush_cb(lv_display_t *disp, const lv_area_t *a, uint8_t *px)
{
    if (g.map) {
        int32_t w = lv_area_get_width(a);
        uint32_t src_stride = lv_draw_buf_width_to_stride((uint32_t)w, LV_COLOR_FORMAT_RGB565);
        for (int32_t y = a->y1; y <= a->y2; y++)
            memcpy(g.map + (size_t)y * g.pitch + (size_t)a->x1 * 2, px + (size_t)(y - a->y1) * src_stride, (size_t)w * 2);
        if (g.nclips < 16) {
            g.clips[g.nclips++] = (struct drm_clip_rect){ (unsigned short)a->x1, (unsigned short)a->y1,
                                                         (unsigned short)(a->x2 + 1), (unsigned short)(a->y2 + 1) };
        } else {   /* too many pieces: just mark the whole screen */
            g.clips[0] = (struct drm_clip_rect){ 0, 0, (unsigned short)g.w, (unsigned short)g.h };
            g.nclips = 1;
        }
        if (g.stats) g.stat_px += (uint32_t)(w * lv_area_get_height(a));
        if (lv_display_flush_is_last(disp)) {
            uint32_t t = lv_tick_get();
            struct timespec t0, t1;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            struct drm_mode_fb_dirty_cmd d = { .fb_id = g.fb_id, .num_clips = (uint32_t)g.nclips,
                                               .clips_ptr = (uintptr_t)g.clips };
            xioctl(g.fd, DRM_IOCTL_MODE_DIRTYFB, &d);
            clock_gettime(CLOCK_MONOTONIC, &t1);
            g.nclips = 0;
            if (g.stats) {
                g.stat_flushes++;
                g.stat_us += (uint32_t)((t1.tv_sec - t0.tv_sec) * 1000000 + (t1.tv_nsec - t0.tv_nsec) / 1000);
                if ((uint32_t)(t - g.stat_t0) >= 1000) {
                    fprintf(stderr, "drm: %u frames/s, %u kpx/s, send %u us/frame\n", g.stat_flushes,
                            g.stat_px / 1000, g.stat_flushes ? g.stat_us / g.stat_flushes : 0);
                    g.stat_t0 = t; g.stat_flushes = g.stat_px = g.stat_us = 0;
                }
            }
        }
    }
    lv_display_flush_ready(disp);
}

lv_display_t *drm_disp_create(const char *path)
{
    snprintf(g.path, sizeof g.path, "%s", path);
    g.stats = env_compat("STATS") != NULL;
    if (!drm_open()) return NULL;
    lv_display_t *disp = lv_display_create(g.w, g.h);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    /* Two 1/4-screen draw buffers; LVGL renders into them, flush copies to the dumb buffer. */
    size_t bsz = lv_draw_buf_width_to_stride((uint32_t)g.w, LV_COLOR_FORMAT_RGB565) * (size_t)(g.h / 4);
    void *b1 = malloc(bsz), *b2 = malloc(bsz);
    lv_display_set_buffers(disp, b1, b2, (uint32_t)bsz, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush_cb);
    LV_LOG_USER("drm: %s %dx%d, conn %u crtc %u", g.path, g.w, g.h, g.conn_id, g.crtc_id);
    return disp;
}

/* Before handing over, copy our current frame onto the panel through /dev/fb0,
 * so that during the gap before the app starts drawing the panel shows our
 * frame, not whatever the previous app left there. The write must happen AFTER
 * drm_close() drops DRM master: while PagerOS is master the fbdev layer is
 * inactive and a write to /dev/fb0 never reaches the panel. */
static void seed_fbdev(const uint8_t *src, int w, int h, uint32_t pitch)
{
    int fd = open("/dev/fb0", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    size_t row = (size_t)w * 2;
    for (int y = 0; y < h; y++)
        if (pwrite(fd, src + (size_t)y * pitch, row, (off_t)(y * row)) != (ssize_t)row) break;
    close(fd);
}

void drm_disp_release(void)
{
    static uint8_t snap[320 * 170 * 4];
    int w = g.w, h = g.h;
    uint32_t pitch = g.pitch;
    bool have = g.map && (size_t)pitch * (size_t)h <= sizeof snap;
    if (have) memcpy(snap, g.map, (size_t)pitch * (size_t)h);
    drm_close();                     /* drop DRM master first... */
    if (have) seed_fbdev(snap, w, h, pitch);  /* ...then the fbdev write reaches the panel */
}

/* Wipe the panel to black through /dev/fb0. Call this only while PagerOS is NOT
 * DRM master (e.g. just before reacquiring), when the fbdev path is live, so it
 * clears the frame the previous app left the same way the app drew it. */
static void blank_fbdev(void)
{
    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0) return;
    struct fb_var_screeninfo v;
    size_t bytes = (g.w ? (size_t)g.w * (size_t)g.h * 2 : 0);
    if (!ioctl(fd, FBIOGET_VSCREENINFO, &v))
        bytes = (size_t)v.xres_virtual * v.yres_virtual * (v.bits_per_pixel / 8);
    if (bytes) {
        void *z = calloc(1, bytes);
        if (z) { if (write(fd, z, bytes) < 0) { /* ignore */ } free(z); }
    }
    close(fd);
}

bool drm_disp_reacquire(void)
{
    if (g.fd >= 0) return true;
    blank_fbdev();        /* clear the previous app before we take DRM back */
    return drm_open();
}
