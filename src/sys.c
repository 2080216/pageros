/* PagerOS device state. Brightness goes through /sys/class/backlight (group
 * video); volume through amixer on the first playback control that exists. */
#define _GNU_SOURCE
#include "sys.h"

#include <dirent.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static bool g_sim;
static int sim_bri = 60, sim_vol = 50;
static bool sim_mute;

static char bl_dir[256];
static int bl_max = 100;
static char mixer[64];
static int mixer_card = -1;   /* -1 = default card (no -c), else card index */
static bool g_muted;

static int read_int(const char *path, int dflt)
{
    FILE *f = fopen(path, "r");
    if (!f) return dflt;
    int v = dflt;
    if (fscanf(f, "%d", &v) != 1) v = dflt;
    fclose(f);
    return v;
}

static bool read_str(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)n, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\n")] = 0;
    return ok;
}

static bool write_int(const char *path, int v)
{
    FILE *f = fopen(path, "w");
    if (!f) return false;
    bool ok = fprintf(f, "%d\n", v) > 0;
    return fclose(f) == 0 && ok;
}

/* Run a command and return the first line of its output. */
static bool run_line(const char *cmd, char *buf, size_t n)
{
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    bool ok = fgets(buf, (int)n, p) != NULL;
    pclose(p);
    if (ok) buf[strcspn(buf, "\n")] = 0;
    return ok;
}

/* "-c N " when the chosen control is on a specific card, else "". */
static void card_flag(char *buf, size_t n)
{
    if (mixer_card >= 0) snprintf(buf, n, "-c %d ", mixer_card);
    else buf[0] = 0;
}

/* Does a card have a named control with a real playback percentage (pvolume)? */
static bool probe_control(int card, const char *name)
{
    char cflag[16], cmd[200], out[64];
    if (card >= 0) snprintf(cflag, sizeof cflag, "-c %d ", card); else cflag[0] = 0;
    snprintf(cmd, sizeof cmd, "amixer %s-M sget '%s' 2>/dev/null | grep -m1 -oE '\\[[0-9]+%%\\]'", cflag, name);
    if (run_line(cmd, out, sizeof out) && out[0]) {
        snprintf(mixer, sizeof mixer, "%s", name);
        mixer_card = card;
        return true;
    }
    return false;
}

/* Find a usable volume control. Lazy and re-tried: the PipeWire/ALSA mixer may
 * not exist yet when PagerOS starts, so this runs again until one is found. */
static void ensure_mixer(void)
{
    if (g_sim || mixer[0]) return;
    static const char *names[] = { "Master", "Speaker", "PCM", "Headphone", "DAC", "Playback", "Digital" };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (probe_control(-1, names[i])) return;          /* default card first */
    for (int c = 0; c <= 3; c++)
        for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
            if (probe_control(c, names[i])) return;        /* then real cards */
}

void sys_init(bool simulated)
{
    g_sim = simulated;
    if (g_sim) return;

    glob_t g;
    if (glob("/sys/class/backlight/*", 0, NULL, &g) == 0 && g.gl_pathc) {
        snprintf(bl_dir, sizeof bl_dir, "%s", g.gl_pathv[0]);
        char p[300];
        snprintf(p, sizeof p, "%s/max_brightness", bl_dir);
        bl_max = read_int(p, 100);
        if (bl_max <= 0) bl_max = 100;
    }
    globfree(&g);

    ensure_mixer();
}

void sys_poll(sys_status_t *s)
{
    memset(s, 0, sizeof *s);
    if (g_sim) {
        time_t t = time(NULL);
        s->battery = 76 - (int)(t / 60 % 20);
        s->charging = (t / 30) % 2;
        s->wifi = 70;
        snprintf(s->ssid, sizeof s->ssid, "HomeLAN");
        return;
    }

    s->battery = -1;
    glob_t g;
    if (glob("/sys/class/power_supply/*", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            char p[300], type[32] = "";
            snprintf(p, sizeof p, "%s/type", g.gl_pathv[i]);
            if (!read_str(p, type, sizeof type) || strcmp(type, "Battery")) continue;
            snprintf(p, sizeof p, "%s/capacity", g.gl_pathv[i]);
            s->battery = read_int(p, -1);
            char st[32] = "";
            snprintf(p, sizeof p, "%s/status", g.gl_pathv[i]);
            if (read_str(p, st, sizeof st)) s->charging = !strcmp(st, "Charging") || !strcmp(st, "Full");
            break;
        }
        globfree(&g);
    }

    /* /proc/net/wireless: "wlan0: 0000   58.  -52.  ..." link quality out of 70. */
    s->wifi = -1;
    FILE *f = fopen("/proc/net/wireless", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            char ifn[32]; float q;
            if (sscanf(line, " %31[^:]: %*s %f", ifn, &q) == 2) {
                int pct = (int)(q * 100 / 70);
                s->wifi = pct > 100 ? 100 : pct < 0 ? 0 : pct;
                break;
            }
        }
        fclose(f);
    }
    /* SSID is slow to fetch; refresh it every 15 s. */
    static char ssid[33];
    static time_t ssid_t;
    if (s->wifi >= 0 && time(NULL) - ssid_t > 15) {
        ssid_t = time(NULL);
        if (!run_line("iwgetid -r 2>/dev/null || /usr/sbin/iwgetid -r 2>/dev/null", ssid, sizeof ssid)) ssid[0] = 0;
    }
    snprintf(s->ssid, sizeof s->ssid, "%s", s->wifi >= 0 ? ssid : "");
}

int sys_brightness_get(void)
{
    if (g_sim) return sim_bri;
    if (!bl_dir[0]) return -1;
    char p[300];
    snprintf(p, sizeof p, "%s/brightness", bl_dir);
    int v = read_int(p, -1);
    return v < 0 ? -1 : (v * 100 + bl_max / 2) / bl_max;
}

int sys_brightness_step(int step)
{
    int cur = sys_brightness_get();
    if (cur < 0) return -1;
    int v = cur + step;
    if (v < 5) v = 5;           /* never fully dark: you couldn't see to turn it back up */
    if (v > 100) v = 100;
    if (g_sim) return sim_bri = v;
    char p[300];
    snprintf(p, sizeof p, "%s/brightness", bl_dir);
    write_int(p, (v * bl_max + 50) / 100);
    return sys_brightness_get();
}

int sys_volume_get(void)
{
    if (g_sim) return sim_vol;
    ensure_mixer();
    if (!mixer[0]) return -1;
    char cf[16], cmd[200], out[256];
    card_flag(cf, sizeof cf);
    snprintf(cmd, sizeof cmd, "amixer %s-M sget '%s' 2>/dev/null | grep -m1 -oE '\\[[0-9]+%%\\].*'", cf, mixer);
    if (!run_line(cmd, out, sizeof out)) return -1;
    g_muted = strstr(out, "[off]") != NULL;
    return atoi(out + 1);
}

int sys_volume_step(int step)
{
    if (g_sim) {
        sim_vol += step;
        if (sim_vol < 0) sim_vol = 0;
        if (sim_vol > 100) sim_vol = 100;
        return sim_vol;
    }
    ensure_mixer();
    if (!mixer[0]) return -1;
    char cf[16], cmd[200];
    card_flag(cf, sizeof cf);
    snprintf(cmd, sizeof cmd, "amixer %s-q -M sset '%s' %d%%%c unmute >/dev/null 2>&1",
             cf, mixer, step < 0 ? -step : step, step < 0 ? '-' : '+');
    if (system(cmd) != 0) return -1;
    return sys_volume_get();
}

bool sys_mute_toggle(void)
{
    if (g_sim) return sim_mute = !sim_mute;
    ensure_mixer();
    if (!mixer[0]) return false;
    char cf[16], cmd[200];
    card_flag(cf, sizeof cf);
    snprintf(cmd, sizeof cmd, "amixer %s-q sset '%s' toggle >/dev/null 2>&1", cf, mixer);
    if (system(cmd) != 0) return g_muted;
    sys_volume_get();
    return g_muted;
}

bool sys_muted(void) { return g_sim ? sim_mute : g_muted; }

/* Sleep: cut the backlight. Uses bl_power (0 on / 4 off) if present, else drops
 * brightness to 0; unblanking restores the saved level. */
void sys_display_blank(bool off)
{
    static int saved = -1;
    if (g_sim || !bl_dir[0]) return;
    char p[300];
    snprintf(p, sizeof p, "%s/bl_power", bl_dir);
    FILE *f = fopen(p, "r");
    if (f) {          /* preferred: a real power switch, keeps brightness intact */
        fclose(f);
        write_int(p, off ? 4 : 0);   /* 4 = FB_BLANK_POWERDOWN */
        return;
    }
    snprintf(p, sizeof p, "%s/brightness", bl_dir);
    if (off) {
        if (saved < 0) saved = read_int(p, bl_max);
        write_int(p, 0);
    } else if (saved >= 0) {
        write_int(p, saved);
        saved = -1;
    }
}
