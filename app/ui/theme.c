/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "theme.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "ui/fontcov.h"
#include "ui/layout.h"

static const char *const VETTED_FONTS[] = { "atkinson", "arkpixel", "galmuri", "vt323" };

const char *const THEME_ICON_KEYS[THEME_ICON_N] = {"play", "pause", "shuffle", "repeat", "repeat_one", "charging",
                                                   "stop", "bluetooth", "wifi"};

uint32_t theme_rgb565(uint32_t rgb)
{
    uint32_t r = (rgb >> 16) & 0xff, g = (rgb >> 8) & 0xff, b = rgb & 0xff;
    r = ((r >> 3) << 3) | (r >> 5);
    g = ((g >> 2) << 2) | (g >> 6);
    b = ((b >> 3) << 3) | (b >> 5);
    return (r << 16) | (g << 8) | b;
}

/* A channel's linear light: worked out once for the 256 values (pow() in software, the H2's
 * build having no floating point unit, for every contrast of every theme at each start) */
static double channel(uint32_t c8)
{
    static double lin[256];
    static int ready;
    if (!ready) {
        for (int i = 0; i < 256; i++) {
            double c = i / 255.0;
            lin[i] = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
        }
        ready = 1;
    }
    return lin[c8 & 0xff];
}

static double luminance(uint32_t rgb)
{
    rgb = theme_rgb565(rgb);
    return 0.2126 * channel((rgb >> 16) & 0xff) + 0.7152 * channel((rgb >> 8) & 0xff) +
           0.0722 * channel(rgb & 0xff);
}

double theme_contrast(uint32_t a, uint32_t b)
{
    double la = luminance(a), lb = luminance(b);
    if (la < lb) { double t = la; la = lb; lb = t; }
    return (la + 0.05) / (lb + 0.05);
}

static void errf(char *err, size_t cap, const char *fmt, ...)
{
    if (!err || cap == 0) return;
    size_t len = strlen(err);
    if (len + 1 >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err + len, cap - len, fmt, ap);
    va_end(ap);
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

static int parse_color(const char *v, uint32_t *out)
{
    if (v[0] != '#' || strlen(v) != 7) return -1;
    for (int i = 1; i < 7; i++) if (!isxdigit((unsigned char)v[i])) return -1;
    *out = (uint32_t)strtoul(v + 1, NULL, 16);
    return 0;
}

static int pick(const char *v, const char *const *opts, int n)
{
    for (int i = 0; i < n; i++) if (!strcmp(v, opts[i])) return i;
    return -1;
}

int theme_pixel_family(const char *family)
{
    return !strcmp(family, "arkpixel") || !strcmp(family, "galmuri");
}

const char *theme_folder(const theme_t *t)
{
    size_t n = strlen(t->file);
    return t->dir[0] && (t->builtin || (n > 10 && !strcmp(t->file + n - 10, "/theme.ini"))) ? t->dir : NULL;
}

const char *const THEME_COLOR_NAMES[16] = {"bg", "surface", "text", "text_muted", "select_bg", "select_fg", "signal", "info",
                                           "mode", "battery", "warning", "danger", "artist", "album", "chip_bg", "chip_fg"};

uint32_t theme_color(const theme_t *t, int role)
{
    const uint32_t c[16] = {t->bg, t->surface, t->text, t->text_muted, t->select_bg, t->select_fg, t->signal, t->info,
                            t->mode, t->battery, t->warning, t->danger, t->artist, t->album, t->chip_bg, t->chip_fg};
    return role >= 0 && role < 16 ? c[role] : 0;
}

/* A whole number in lo..hi, written as one; -1 when not */
static int whole(const char *v, int lo, int hi)
{
    if (!*v || strlen(v) > 4) return -1;
    for (const char *s = v; *s; s++) if (*s < '0' || *s > '9') return -1;
    int n = atoi(v);
    return n < lo || n > hi ? -1 : n;
}

int theme_parse(const char *text, theme_t *t, char *err, size_t errcap)
{
    if (err && errcap) err[0] = '\0';
    memset(t, 0, sizeof *t);
    t->dark = 1;
    t->radius = 10;
    strcpy(t->font, "atkinson");
    t->popup.role_bg = t->popup.role_color = t->popup.role_border_color = t->popup.role_bar_color = t->popup.role_bar_bg = -1;
    t->popup.border = 2;
    t->popup.radius = -1;
    t->popup.pad = 14;
    uint32_t have = 0;   /* bitmask of required colours seen */
    enum { R_BG = 1, R_SURF = 2, R_TEXT = 4, R_MUTED = 8, R_SELBG = 16, R_SELFG = 32, R_SIG = 64 };
    int set_info = 0, set_mode = 0, set_batt = 0, set_warn = 0, set_danger = 0;
    int set_artist = 0, set_album = 0, set_chip_bg = 0, set_chip_fg = 0, set_icons = 0;

    char section[32] = "";
    char *copy = strdup(text ? text : "");
    if (!copy) { errf(err, errcap, "out of memory\n"); return -1; }
    int lineno = 0, bad = 0;
    /* (a byte-order mark, as Notepad's "UTF-8" saves one: not part of the first line) */
    char *start = !strncmp(copy, "\xEF\xBB\xBF", 3) ? copy + 3 : copy;
    /* (line by line, the empty ones counted: "line 12" is the file's twelfth) */
    for (char *line = start, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        lineno++;
        char *semi = strchr(line, ';');
        if (semi) *semi = '\0';
        char *l = trim(line);
        if (!*l) continue;
        if (*l == '[') {
            char *end = strchr(l, ']');
            /* (nothing after the ']' but a comment: "[font] body = 20" was the section alone) */
            if (!end || end[1]) { errf(err, errcap, "line %d: bad section\n", lineno); bad++; continue; }
            *end = '\0';
            snprintf(section, sizeof section, "%s", l + 1);
            continue;
        }
        char *eq = strchr(l, '=');
        if (!eq) { errf(err, errcap, "line %d: expected key = value\n", lineno); bad++; continue; }
        *eq = '\0';
        char *k = trim(l), *v = trim(eq + 1);

        if (!strcmp(section, "theme")) {
            if (!strcmp(k, "name")) snprintf(t->name, sizeof t->name, "%s", v);
            else if (!strcmp(k, "author")) snprintf(t->author, sizeof t->author, "%s", v);
            else if (!strcmp(k, "licence") || !strcmp(k, "license")) snprintf(t->licence, sizeof t->licence, "%s", v);
            else if (!strcmp(k, "preview")) {     /* (a picture of the theme for the theme list: inside its folder) */
                int where = theme_path_check(v);
                if (!*v) {
                    errf(err, errcap, "line %d: [theme] preview = : a PNG file in the theme's folder (preview.png)\n", lineno);
                    bad++;
                } else if (where != THEME_PATH_OK) {
                    errf(err, errcap, "line %d: [theme] preview = %s: %s\n", lineno, v,
                         where == THEME_PATH_OUTSIDE ? "the preview must be inside the theme's folder" : "use / between folders (no \\ or :)");
                    bad++;
                } else snprintf(t->preview, sizeof t->preview, "%s", v);
            }
            else if (!strcmp(k, "format")) {
                /* (a newer format's file may mean other things by its keys: not read as this one's) */
                int f = whole(v, 0, 9999);
                if (f > THEME_FORMAT) {
                    errf(err, errcap, "line %d: [theme] format = %s: written for a newer Fathom (theme format %d; this one reads %d)\n",
                         lineno, v, f, THEME_FORMAT);
                    bad++;
                } else if (f != THEME_FORMAT) {
                    errf(err, errcap, "line %d: [theme] format = %s: %d\n", lineno, v, THEME_FORMAT);
                    bad++;
                } else {
                    t->format = f;
                }
            } else if (!strcmp(k, "base")) {
                static const char *const bases[] = {"dark", "light"};
                int b = pick(v, bases, 2);   /* (anything but "light" was dark: "Light" too) */
                if (b < 0) { errf(err, errcap, "line %d: [theme] base = %s: dark or light\n", lineno, v); bad++; }
                else t->dark = b == 0;
            }
            else t->unknown_keys++;
            continue;
        }
        if (!strcmp(section, "color")) {
            struct { const char *key; uint32_t *dst; uint32_t bit; int *flag; } map[] = {
                {"bg", &t->bg, R_BG, NULL}, {"surface", &t->surface, R_SURF, NULL},
                {"text", &t->text, R_TEXT, NULL}, {"text_muted", &t->text_muted, R_MUTED, NULL},
                {"select_bg", &t->select_bg, R_SELBG, NULL}, {"select_fg", &t->select_fg, R_SELFG, NULL},
                {"signal", &t->signal, R_SIG, NULL}, {"info", &t->info, 0, &set_info},
                {"mode", &t->mode, 0, &set_mode}, {"battery", &t->battery, 0, &set_batt},
                {"warning", &t->warning, 0, &set_warn}, {"danger", &t->danger, 0, &set_danger},
                {"artist", &t->artist, 0, &set_artist}, {"album", &t->album, 0, &set_album},
                {"chip_bg", &t->chip_bg, 0, &set_chip_bg}, {"chip_fg", &t->chip_fg, 0, &set_chip_fg},
            };
            size_t i;
            for (i = 0; i < sizeof map / sizeof map[0]; i++) {
                if (strcmp(k, map[i].key)) continue;
                if (parse_color(v, map[i].dst)) {
                    errf(err, errcap, "line %d: %s: colour must look like #RRGGBB\n", lineno, k);
                    bad++;
                } else {
                    have |= map[i].bit;
                    if (map[i].flag) *map[i].flag = 1;
                }
                break;
            }
            if (i == sizeof map / sizeof map[0]) t->unknown_keys++;   /* a newer colour role: ignored */
            continue;
        }
        if (!strcmp(section, "font")) {
            static const char *const roles[THEME_PX_N] = {"meta", "body", "sub", "title", "head"};
            int role = -1;
            for (int r = 0; r < THEME_PX_N; r++)
                if (!strcmp(k, roles[r])) role = r;
            if (!strcmp(k, "family")) {
                /* (one of Fathom's own, as written: "Atkinson" loaded with a warning, in the default font) */
                if (pick(v, VETTED_FONTS, (int)(sizeof VETTED_FONTS / sizeof VETTED_FONTS[0])) < 0) {
                    errf(err, errcap, "line %d: [font] family = %s: atkinson, arkpixel, galmuri or vt323\n", lineno, v);
                    bad++;
                } else {
                    snprintf(t->font, sizeof t->font, "%s", v);
                }
            }
            else if (!strcmp(k, "file") || !strcmp(k, "file_title") || !strcmp(k, "extra")) {
                char *dst = k[0] == 'e' ? t->font_file_extra : k[4] ? t->font_file_title : t->font_file;
                snprintf(dst, sizeof t->font_file, "%s", v);
                /* (said of its own line alone: every [font] line after one outside said so again) */
                int where = theme_path_check(v);
                if (!*v) {                    /* (none named: as if the line weren't there) */
                    errf(err, errcap, "line %d: [font] %s = : a font file in the theme's folder (fonts/MyFont.ttf)\n", lineno, k);
                    bad++;
                } else if (where != THEME_PATH_OK) {
                    errf(err, errcap, "line %d: [font] %s = %s: %s\n", lineno, k, v,
                         where == THEME_PATH_OUTSIDE ? "font files must be inside the theme's folder" : "use / between folders (no \\ or :)");
                    bad++;
                }
            }
            else if (!strcmp(k, "small")) {           /* text under 15 px, chosen: not warned of */
                if (!strcmp(v, "yes") || !strcmp(v, "no")) t->small_text = !strcmp(v, "yes");
                else { errf(err, errcap, "line %d: [font] small = %s: yes or no\n", lineno, v); bad++; }
            }
            else if (role >= 0) {
                int px = whole(v, 6, 64);     /* (as written: "15px" was 15) */
                if (px < 0) { errf(err, errcap, "line %d: [font] %s = %s: a size from 6 to 64 px\n", lineno, k, v); bad++; }
                else t->font_px[role] = px;
            } else {
                t->unknown_keys++;
            }
            continue;
        }
        if (!strcmp(section, "icons")) {
            int which = -1;
            for (int ic = 0; ic < THEME_ICON_N; ic++)
                if (!strcmp(k, THEME_ICON_KEYS[ic])) which = ic;
            if (which < 0) { t->unknown_keys++; continue; }
            int where = theme_path_check(v);
            if (!*v) {                        /* (none named: Fathom's own, without a word) */
                errf(err, errcap, "line %d: [icons] %s = : an icon file in the theme's folder (icons/play.png)\n", lineno, k);
                bad++;
            } else if (where != THEME_PATH_OK) {
                errf(err, errcap, "line %d: [icons] %s = %s: %s\n", lineno, k, v,
                     where == THEME_PATH_OUTSIDE ? "icon files must be inside the theme's folder" : "use / between folders (no \\ or :)");
                bad++;
            } else {
                snprintf(t->icon[which], sizeof t->icon[which], "%s", v);
            }
            continue;
        }
        if (!strcmp(section, "popup")) {
            static const char *const faces[] = {"main", "extra"}, *const places[] = {"bottom", "middle", "top"};
            int n;
            t->popup.any = 1;
            if (!strcmp(k, "bar_color") || !strcmp(k, "bar_bg")) {
                int lit = k[4] == 'c';
                int *has = lit ? &t->popup.has_bar_color : &t->popup.has_bar_bg, *role = lit ? &t->popup.role_bar_color : &t->popup.role_bar_bg;
                uint32_t *rgb = lit ? &t->popup.bar_color : &t->popup.bar_bg;
                int r = pick(v, THEME_COLOR_NAMES, 16);
                if (r >= 0) { *role = r; *has = 1; }
                else if (!parse_color(v, rgb)) { *role = -1; *has = 1; }
                else { errf(err, errcap, "line %d: [popup] %s = %s: #RRGGBB or a colour of [color]\n", lineno, k, v); bad++; }
            } else if (!strcmp(k, "bg") || !strcmp(k, "color") || !strcmp(k, "border_color")) {
                int *has = k[0] == 'b' && k[1] == 'g' ? &t->popup.has_bg : k[0] == 'c' ? &t->popup.has_color : &t->popup.has_border_color;
                int *role = k[0] == 'b' && k[1] == 'g' ? &t->popup.role_bg : k[0] == 'c' ? &t->popup.role_color : &t->popup.role_border_color;
                uint32_t *rgb = k[0] == 'b' && k[1] == 'g' ? &t->popup.bg : k[0] == 'c' ? &t->popup.color : &t->popup.border_color;
                int r = pick(v, THEME_COLOR_NAMES, 16);
                if (r >= 0) { *role = r; *has = 1; }
                else if (!parse_color(v, rgb)) { *role = -1; *has = 1; }
                else { errf(err, errcap, "line %d: [popup] %s = %s: #RRGGBB or a colour of [color]\n", lineno, k, v); bad++; }
            } else if (!strcmp(k, "border")) {
                if ((n = whole(v, 0, 6)) < 0) { errf(err, errcap, "line %d: [popup] border = %s: 0 to 6 px\n", lineno, v); bad++; }
                else t->popup.border = n;
            } else if (!strcmp(k, "radius")) {
                if (!strcmp(v, "pill")) t->popup.radius = THEME_POPUP_PILL;
                else if ((n = whole(v, 0, 40)) < 0) { errf(err, errcap, "line %d: [popup] radius = %s: 0 to 40 px, or pill\n", lineno, v); bad++; }
                else t->popup.radius = n;
            } else if (!strcmp(k, "pad")) {
                if ((n = whole(v, 0, 24)) < 0) { errf(err, errcap, "line %d: [popup] pad = %s: 0 to 24 px\n", lineno, v); bad++; }
                else t->popup.pad = n;
            } else if (!strcmp(k, "font")) {
                if ((n = whole(v, 8, 40)) < 0) { errf(err, errcap, "line %d: [popup] font = %s: a size from 8 to 40 px\n", lineno, v); bad++; }
                else t->popup.font_px = n;
            } else if (!strcmp(k, "face")) {
                if ((n = pick(v, faces, 2)) < 0) { errf(err, errcap, "line %d: [popup] face = %s: main or extra\n", lineno, v); bad++; }
                else t->popup.face = n;
            } else if (!strcmp(k, "place")) {
                if ((n = pick(v, places, 3)) < 0) { errf(err, errcap, "line %d: [popup] place = %s: top, middle or bottom\n", lineno, v); bad++; }
                else t->popup.place = n;
            } else {
                t->unknown_keys++;
            }
            continue;
        }
        const char *allowed = "";       /* (what the key takes: said when it's given something else) */
        int ok = 1;
        if (!strcmp(section, "shape")) {
            static const char *const sel[] = {"pill", "bar"}, *const cor[] = {"round", "stepped", "square"},
                                     *const sh[] = {"none", "hard"}, *const pr[] = {"bar", "segments"},
                                     *const cu[] = {"none", "arrow"}, *const pl[] = {"dot", "equalizer"},
                                     *const mo[] = {"smooth", "stepped"};
            int r = -1;
            if (!strcmp(k, "selection")) { r = pick(v, sel, 2); t->selection_bar = r; allowed = "pill or bar"; }
            else if (!strcmp(k, "corner")) { r = pick(v, cor, 3); t->corner = (theme_corner_t)r; allowed = "round, stepped or square"; }
            else if (!strcmp(k, "radius")) { r = whole(v, 0, 20); if (r >= 0) t->radius = r; allowed = "0 to 20 px"; }   /* ("big" was 0) */
            else if (!strcmp(k, "shadow")) { r = pick(v, sh, 2); t->shadow_hard = r; allowed = "none or hard"; }
            else if (!strcmp(k, "progress")) { r = pick(v, pr, 2); t->progress_segments = r; allowed = "bar or segments"; }
            else if (!strcmp(k, "cursor")) { r = pick(v, cu, 2); t->cursor_arrow = r; allowed = "none or arrow"; }
            else if (!strcmp(k, "playing")) { r = pick(v, pl, 2); t->playing_equalizer = r; allowed = "dot or equalizer"; }
            else if (!strcmp(k, "motion")) { r = pick(v, mo, 2); t->motion_stepped = r; allowed = "smooth or stepped"; }
            else { t->unknown_keys++; continue; }   /* a newer key: ignored */
            ok = r >= 0;
        } else if ((!strcmp(section, "art") && !strcmp(k, "style")) ||
                   (!strcmp(section, "decor") && !strcmp(k, "header_pattern"))) {
            continue;               /* once planned, never drawn: older themes have them (not "unknown") */
        } else if (!strcmp(section, "decor") && !strcmp(k, "icons")) {
            static const char *const ic[] = {"line", "pixel"};
            int r = pick(v, ic, 2); t->icons_pixel = r; ok = r >= 0;
            allowed = "line or pixel";
            set_icons = 1;
        } else {
            t->unknown_keys++;      /* a newer format's section or key: ignored */
            continue;
        }
        if (!ok) { errf(err, errcap, "line %d: [%s] %s = %s: %s\n", lineno, section, k, v, allowed); bad++; }
    }
    free(copy);

    static const char *const req[] = {"bg", "surface", "text", "text_muted", "select_bg", "select_fg", "signal"};
    for (int i = 0; i < 7; i++)
        if (!(have & (1u << i))) { errf(err, errcap, "missing colour: %s\n", req[i]); bad++; }
    if (!t->name[0]) { errf(err, errcap, "missing [theme] name\n"); bad++; }
    if (!set_info) t->info = t->signal;
    if (!set_mode) t->mode = t->signal;
    if (!set_batt) t->battery = t->text_muted;
    if (!set_warn) t->warning = t->dark ? 0xFFC845 : 0x8A5A00;
    if (!set_danger) t->danger = t->dark ? 0xFF6B6B : 0xB3261E;
    if (!set_artist) t->artist = t->text_muted;
    if (!set_icons) t->icons_pixel = !t->font_file[0] && theme_pixel_family(t->font);   /* (as before the key) */
    if (!set_album) t->album = t->text_muted;
    /* the format chip: a pale surface, or (stepped corners) a block of info colour */
    if (!set_chip_bg) t->chip_bg = t->corner == THEME_CORNER_STEPPED ? t->info : t->surface;
    if (!set_chip_fg) t->chip_fg = t->corner == THEME_CORNER_STEPPED ? t->select_fg : t->text;
    /* [popup]'s colours named after [color]'s, which may come after it: now, with them all read */
    if (t->popup.role_bg >= 0) t->popup.bg = theme_color(t, t->popup.role_bg);
    if (t->popup.role_color >= 0) t->popup.color = theme_color(t, t->popup.role_color);
    if (t->popup.role_border_color >= 0) t->popup.border_color = theme_color(t, t->popup.role_border_color);
    if (t->popup.role_bar_color >= 0) t->popup.bar_color = theme_color(t, t->popup.role_bar_color);
    if (t->popup.role_bar_bg >= 0) t->popup.bar_bg = theme_color(t, t->popup.role_bar_bg);
    return bad ? -1 : 0;
}

int theme_load_file(const char *path, theme_t *t, char *err, size_t errcap)
{
    FILE *f = fopen(path, "rbe");
    if (!f) { if (err && errcap) snprintf(err, errcap, "cannot open %s\n", path); return -1; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len < 0 || len > 64 * 1024) { fclose(f); if (err && errcap) snprintf(err, errcap, "%s: too large\n", path); return -1; }
    char *buf = malloc((size_t)len + 1);
    if (!buf) { fclose(f); return -1; }
    size_t got = fread(buf, 1, (size_t)len, f);
    fclose(f);
    if (got != (size_t)len) {
        /* (read short: not the theme. Parsed as far as it came, past its
         * required colours it passed with defaults for the rest, and the
         * editor could then save it back short) */
        free(buf);
        if (err && errcap) snprintf(err, errcap, "%s: can't be read\n", path);
        return -1;
    }
    buf[got] = '\0';
    int r = theme_parse(buf, t, err, errcap);
    free(buf);
    return r;
}

int theme_path_check(const char *name)
{
    if (name[0] == '/' || strstr(name, "..")) return THEME_PATH_OUTSIDE;
    if (strpbrk(name, "\\:")) return THEME_PATH_SEPARATOR;
    return THEME_PATH_OK;
}

int theme_font_file(const char *path, const char *name, struct font_cov **cov, char *msg, size_t cap)
{
    struct stat st;
    msg[0] = '\0';
    if (cov) *cov = NULL;
    if (stat(path, &st) || !S_ISREG(st.st_mode)) snprintf(msg, cap, "font file %s not found", name);
    else if (st.st_size == 0) snprintf(msg, cap, "font file %s is empty", name);
    else if (st.st_size > THEME_FONT_FILE_MAX) snprintf(msg, cap, "font file %s is %lld KB, over 2 MB", name, ((long long)st.st_size + 1023) / 1024);
    else {
        /* read whole, as the player reads it to draw from */
        FILE *f = fopen(path, "rbe");
        size_t len = (size_t)st.st_size;
        void *data = f ? malloc(len) : NULL;
        int got = data && fread(data, 1, len, f) == len;
        if (f) fclose(f);
        font_cov_t *c = got ? font_cov_new(data, len) : NULL;
        free(data);
        if (!got) snprintf(msg, cap, "font file %s can't be read", name);
        else if (!c) snprintf(msg, cap, "font file %s isn't a font the player can read (TrueType or OpenType)", name);
        else if (cov) *cov = c;
        else font_cov_free(c);
    }
    return msg[0] ? -1 : 0;
}

int theme_icon_file(const char *path, const char *name, int *w, int *h, char *msg, size_t cap)
{
    struct stat st;
    int alpha;
    msg[0] = '\0';
    if (stat(path, &st) || !S_ISREG(st.st_mode)) snprintf(msg, cap, "icon %s not found", name);
    else if (st.st_size == 0) snprintf(msg, cap, "icon %s is empty", name);
    else if (st.st_size > THEME_ICON_FILE_MAX) snprintf(msg, cap, "icon %s is %lld KB, over 64 KB", name, ((long long)st.st_size + 1023) / 1024);
    else if (layout_png_info(path, w, h, &alpha)) snprintf(msg, cap, "icon %s isn't a PNG", name);
    return msg[0] ? -1 : 0;
}

int theme_preview_file(const char *path, const char *name, int *w, int *h, char *msg, size_t cap)
{
    struct stat st;
    int alpha;
    msg[0] = '\0';
    if (stat(path, &st) || !S_ISREG(st.st_mode)) snprintf(msg, cap, "preview %s not found", name);
    else if (st.st_size == 0) snprintf(msg, cap, "preview %s is empty", name);
    else if (st.st_size > THEME_PREVIEW_FILE_MAX)
        snprintf(msg, cap, "preview %s is %lld KB, over %d KB", name, ((long long)st.st_size + 1023) / 1024, THEME_PREVIEW_FILE_MAX / 1024);   /* (KB rounded up: a byte over is "129 KB, over 128 KB") */
    else if (layout_png_info(path, w, h, &alpha)) snprintf(msg, cap, "preview %s isn't a PNG", name);
    else if (*w > THEME_PREVIEW_W || *h > THEME_PREVIEW_H)
        snprintf(msg, cap, "preview %s is %dx%d, over %dx%d (not shown)", name, *w, *h, THEME_PREVIEW_W, THEME_PREVIEW_H);
    return msg[0] ? -1 : 0;
}

int theme_validate(const theme_t *t, char *err, size_t errcap)
{
    if (err && errcap) err[0] = '\0';
    int fails = 0;
    struct { const char *fg_name; uint32_t fg; const char *bg_name; uint32_t bg; double min; } pairs[] = {
        {"text", t->text, "bg", t->bg, 7.0},
        {"text_muted", t->text_muted, "bg", t->bg, 4.5},
        {"select_fg", t->select_fg, "select_bg", t->select_bg, 7.0},
        {"text", t->text, "surface", t->surface, 7.0},
        {"signal", t->signal, "bg", t->bg, 4.5},
        {"info", t->info, "bg", t->bg, 4.5},
        {"mode", t->mode, "bg", t->bg, 4.5},
        {"battery", t->battery, "bg", t->bg, 4.5},
        {"warning", t->warning, "bg", t->bg, 4.5},
        {"danger", t->danger, "bg", t->bg, 4.5},
        {"artist", t->artist, "bg", t->bg, 4.5},
        {"album", t->album, "bg", t->bg, 4.5},
        {"chip_fg", t->chip_fg, "chip_bg", t->chip_bg, 4.5},
    };
    for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
        double c = theme_contrast(pairs[i].fg, pairs[i].bg);
        if (c < pairs[i].min) {
            errf(err, errcap, "%s on %s: %.1f < %.1f\n", pairs[i].fg_name, pairs[i].bg_name, c, pairs[i].min);
            fails++;
        }
    }
    if (!t->font_file[0]) {
        int vetted = 0;
        for (size_t i = 0; i < sizeof VETTED_FONTS / sizeof VETTED_FONTS[0]; i++)
            if (!strcmp(t->font, VETTED_FONTS[i])) vetted = 1;
        if (!vetted) { errf(err, errcap, "font %s is not a built-in family\n", t->font); fails++; }
    }
    if (t->popup.has_bg || t->popup.has_color) {      /* [popup]'s words on its ground */
        double c = theme_contrast(t->popup.has_color ? t->popup.color : t->text, t->popup.has_bg ? t->popup.bg : t->surface);
        if (c < 4.5) { errf(err, errcap, "[popup] color on its bg: %.1f < 4.5\n", c); fails++; }
    }
    if (t->popup.face && (!t->font_file_extra[0] || !t->popup.font_px)) {
        errf(err, errcap, "[popup] face = extra needs [font] extra and [popup] font (px)\n");
        fails++;
    }
    static const char *const roles[THEME_PX_N] = {"meta", "body", "sub", "title", "head"};
    for (int r = 0; r < THEME_PX_N && !t->small_text; r++)
        if (t->font_px[r] && t->font_px[r] < THEME_MIN_PX) {
            errf(err, errcap, "%s text is %d px, under %d px\n", roles[r], t->font_px[r], THEME_MIN_PX);
            fails++;
        }
    return fails;
}

/* ---------- writing a theme out (the theme editor) ---------- */

typedef struct { char *p; size_t cap, len; int over; } out_t;

static void put(out_t *o, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(o->p + o->len, o->len < o->cap ? o->cap - o->len : 0, fmt, ap);
    va_end(ap);
    if (n < 0 || o->len + (size_t)n >= o->cap) o->over = 1;
    else o->len += (size_t)n;
}

/* A value as the parser reads it back: one line, no ';' (a comment there) */
static void put_text(out_t *o, const char *key, const char *v)
{
    char s[128];
    size_t n = 0;
    for (; *v && n + 1 < sizeof s; v++) s[n++] = *v == ';' ? ',' : *v == '\n' || *v == '\r' ? ' ' : *v;
    s[n] = '\0';
    put(o, "%-8s = %s\n", key, s);
}

int theme_format(const theme_t *t, char *out, size_t cap)
{
    if (!out || !cap) return -1;
    out_t o = {out, cap, 0, 0};
    out[0] = '\0';
    put(&o, "; Made on the player with Fathom's theme editor (THEMES.md explains every key)\n\n[theme]\n");
    put_text(&o, "name", t->name);
    if (t->author[0]) put_text(&o, "author", t->author);
    if (t->licence[0]) put_text(&o, "licence", t->licence);
    if (t->preview[0]) put_text(&o, "preview", t->preview);
    put(&o, "format   = 1\nbase     = %s\n\n[color]\n", t->dark ? "dark" : "light");
    const struct { const char *k; uint32_t v; } col[] = {
        {"bg", t->bg}, {"surface", t->surface}, {"text", t->text}, {"text_muted", t->text_muted},
        {"select_bg", t->select_bg}, {"select_fg", t->select_fg}, {"signal", t->signal}, {"info", t->info},
        {"mode", t->mode}, {"battery", t->battery}, {"warning", t->warning}, {"danger", t->danger},
        {"artist", t->artist}, {"album", t->album}, {"chip_bg", t->chip_bg}, {"chip_fg", t->chip_fg},
    };
    for (size_t i = 0; i < sizeof col / sizeof col[0]; i++) put(&o, "%-11s = #%06X\n", col[i].k, (unsigned)(col[i].v & 0xFFFFFF));
    put(&o, "\n[font]\n");
    if (t->font_file[0]) {
        put_text(&o, "file", t->font_file);
        if (t->font_file_title[0]) put_text(&o, "file_title", t->font_file_title);
    } else {
        put_text(&o, "family", t->font);
    }
    if (t->font_file_extra[0]) put_text(&o, "extra", t->font_file_extra);
    static const char *const roles[THEME_PX_N] = {"meta", "body", "sub", "title", "head"};
    for (int r = 0; r < THEME_PX_N; r++)
        if (t->font_px[r]) put(&o, "%-8s = %d\n", roles[r], t->font_px[r]);
    if (t->small_text) put(&o, "small    = yes\n");
    static const char *const cor[] = {"round", "stepped", "square"};
    put(&o, "\n[shape]\nselection = %s\ncorner    = %s\nradius    = %d\nshadow    = %s\nprogress  = %s\n"
            "cursor    = %s\nplaying   = %s\nmotion    = %s\n",
        t->selection_bar ? "bar" : "pill", cor[t->corner >= 0 && t->corner <= 2 ? t->corner : 0], t->radius,
        t->shadow_hard ? "hard" : "none", t->progress_segments ? "segments" : "bar", t->cursor_arrow ? "arrow" : "none",
        t->playing_equalizer ? "equalizer" : "dot", t->motion_stepped ? "stepped" : "smooth");
    int icons = 0;
    for (int i = 0; i < THEME_ICON_N; i++) icons |= t->icon[i][0] != '\0';
    if (icons) {
        put(&o, "\n[icons]\n");
        for (int i = 0; i < THEME_ICON_N; i++)
            if (t->icon[i][0]) put_text(&o, THEME_ICON_KEYS[i], t->icon[i]);
    }
    put(&o, "\n[decor]\nicons = %s\n", t->icons_pixel ? "pixel" : "line");
    if (t->popup.any) {                            /* (kept as the file had it) */
        static const char *const places[] = {"bottom", "middle", "top"};
        put(&o, "\n[popup]\n");
        const struct { const char *k; int has, role; uint32_t rgb; } c[] = {
            {"bg", t->popup.has_bg, t->popup.role_bg, t->popup.bg}, {"color", t->popup.has_color, t->popup.role_color, t->popup.color},
            {"border_color", t->popup.has_border_color, t->popup.role_border_color, t->popup.border_color},
            {"bar_color", t->popup.has_bar_color, t->popup.role_bar_color, t->popup.bar_color},
            {"bar_bg", t->popup.has_bar_bg, t->popup.role_bar_bg, t->popup.bar_bg}};
        for (int i = 0; i < 5; i++) {
            if (!c[i].has) continue;
            if (c[i].role >= 0) put(&o, "%-12s = %s\n", c[i].k, THEME_COLOR_NAMES[c[i].role]);
            else put(&o, "%-12s = #%06X\n", c[i].k, (unsigned)(c[i].rgb & 0xFFFFFF));
        }
        put(&o, "border       = %d\n", t->popup.border);
        if (t->popup.radius == THEME_POPUP_PILL) put(&o, "radius       = pill\n");
        else if (t->popup.radius >= 0) put(&o, "radius       = %d\n", t->popup.radius);
        put(&o, "pad          = %d\n", t->popup.pad);
        if (t->popup.font_px) put(&o, "font         = %d\n", t->popup.font_px);
        if (t->popup.face) put(&o, "face         = extra\n");
        put(&o, "place        = %s\n", places[t->popup.place % 3]);
    }
    return o.over ? -1 : (int)o.len;
}

/* ---------- colours by hue, saturation and lightness ---------- */

void theme_to_hsl(uint32_t rgb, int *h, int *s, int *l)
{
    double r = ((rgb >> 16) & 0xff) / 255.0, g = ((rgb >> 8) & 0xff) / 255.0, b = (rgb & 0xff) / 255.0;
    double mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    double L = (mx + mn) / 2, d = mx - mn, H = 0, S = 0;
    if (d > 1e-9) {
        S = d / (1 - fabs(2 * L - 1));
        if (mx == r) H = fmod((g - b) / d + 6, 6);
        else if (mx == g) H = (b - r) / d + 2;
        else H = (r - g) / d + 4;
        H *= 60;
    }
    *h = (int)lround(H) % 360;
    *s = (int)lround(S * 100);
    *l = (int)lround(L * 100);
}

uint32_t theme_from_hsl(int h, int s, int l)
{
    h = ((h % 360) + 360) % 360;
    if (s < 0) s = 0;
    if (s > 100) s = 100;
    if (l < 0) l = 0;
    if (l > 100) l = 100;
    double S = s / 100.0, L = l / 100.0, C = (1 - fabs(2 * L - 1)) * S, X = C * (1 - fabs(fmod(h / 60.0, 2) - 1)),
           m = L - C / 2, r = 0, g = 0, b = 0;
    if (h < 60) { r = C; g = X; }
    else if (h < 120) { r = X; g = C; }
    else if (h < 180) { g = C; b = X; }
    else if (h < 240) { g = X; b = C; }
    else if (h < 300) { r = X; b = C; }
    else { r = C; b = X; }
    uint32_t R = (uint32_t)lround((r + m) * 255), G = (uint32_t)lround((g + m) * 255), B = (uint32_t)lround((b + m) * 255);
    return (R << 16) | (G << 8) | B;
}

uint32_t theme_fit(uint32_t c, uint32_t bg, double min)
{
    if (theme_contrast(c, bg) >= min) return c;
    double lc = luminance(c), lb = luminance(bg);
    int up = lc > lb || (lc == lb && lb < 0.18);   /* away from bg */
    int h, s, l;
    theme_to_hsl(c, &h, &s, &l);
    for (int pass = 0; pass < 2; pass++, up = !up)   /* (no room that way: the other) */
        for (int i = l; up ? i <= 100 : i >= 0; i += up ? 1 : -1) {
            uint32_t x = theme_from_hsl(h, s, i);
            if (theme_contrast(x, bg) >= min) return x;
        }
    return luminance(bg) < 0.18 ? 0xFFFFFF : 0x000000;
}

void theme_accent(theme_t *t, int hue, int sat)
{
    /* the selection's text: near black on a light accent (dark themes), near
     * white on a dark one; the accent moves until both read */
    uint32_t fg = t->dark ? theme_from_hsl(hue, 60, 8) : theme_from_hsl(hue, 30, 97);
    uint32_t acc = theme_from_hsl(hue, sat, t->dark ? 62 : 36);
    acc = theme_fit(acc, t->bg, 4.6);
    acc = theme_fit(acc, fg, 7.1);
    t->select_bg = t->signal = t->mode = acc;
    t->select_fg = theme_fit(fg, acc, 7.1);
}

void theme_make(theme_t *t, int dark, int hue, int sat)
{
    t->dark = dark;
    if (dark) {
        t->bg = theme_from_hsl(hue, 14, 7);
        t->surface = theme_from_hsl(hue, 14, 15);
        t->text = theme_from_hsl(hue, 20, 94);
        t->text_muted = theme_from_hsl(hue, 10, 68);
        t->warning = 0xFFC845;
        t->danger = 0xFF6B6B;
    } else {
        t->bg = theme_from_hsl(hue, 20, 96);
        t->surface = theme_from_hsl(hue, 14, 88);
        t->text = theme_from_hsl(hue, 20, 10);
        t->text_muted = theme_from_hsl(hue, 8, 36);
        t->warning = 0x8A5A00;
        t->danger = 0xB3261E;
    }
    t->text = theme_fit(theme_fit(t->text, t->bg, 7.1), t->surface, 7.1);
    t->text_muted = theme_fit(t->text_muted, t->bg, 4.6);
    t->warning = theme_fit(t->warning, t->bg, 4.6);
    t->danger = theme_fit(t->danger, t->bg, 4.6);
    t->info = t->battery = t->artist = t->album = t->text_muted;
    t->chip_bg = t->surface;
    t->chip_fg = t->text;
    theme_accent(t, hue, sat);
}
