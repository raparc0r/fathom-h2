/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * theme-check: check themes against the format and the legibility rules
 * (THEMES.md), the same way the player does when it lists them.
 *
 *   theme-check [--strict] THEME...
 *
 * THEME is a NAME.theme file or a folder holding theme.ini (and its fonts), or
 * that theme.ini (its folder is checked).
 * Errors (the player can't use the theme) always fail; warnings (it loads,
 * with a note) fail only with --strict, as for the built-in themes.
 * Font and icon files are checked as the player checks them (theme.c:
 * theme_font_file, theme_icon_file): there, no larger than the player takes,
 * a font it can read, a PNG. A folder's layouts (nowplaying.layout ...) are
 * read and checked with their pictures: one the player would not use is an
 * error here (on the player the theme still loads, and that screen is
 * Fathom's own).
 *
 * tools/themes/fathom_theme_check.py does the same with Python alone, for
 * people who don't build Fathom; the tests hold the two to the same answers.
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../../app/ui/layout.h"
#include "../../app/ui/theme.h"

/* The last part of a path, as the player would have it in theme_t.file (a folder's real name for "." or "x/") */
static void base_name(const char *path, char *out, size_t cap)
{
    char real[PATH_MAX];
    const char *p = realpath(path, real) ? real : path;
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/') n--;
    size_t b = n;
    while (b && p[b - 1] != '/') b--;
    snprintf(out, cap, "%.*s", (int)(n - b), p + b);
}

int main(int argc, char **argv)
{
    int strict = 0, errors = 0, warnings = 0, n = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--strict")) { strict = 1; continue; }
        n++;
        char arg[1024], path[1200], dir[1024], base[PATH_MAX];
        struct stat st;
        snprintf(arg, sizeof arg, "%s", argv[i]);
        size_t al = strlen(arg);
        while (al > 1 && arg[al - 1] == '/') arg[--al] = '\0';   /* ("Theme/": the folder Theme) */
        /* a folder's theme.ini named itself: that folder, with the layouts in it (as the Python checker) */
        const char *slash = strrchr(arg, '/');
        if (!strcmp(slash ? slash + 1 : arg, "theme.ini") && !(stat(arg, &st) == 0 && S_ISDIR(st.st_mode))) {
            if (slash == arg) snprintf(arg, sizeof arg, "/");
            else if (slash) arg[slash - arg] = '\0';
            else snprintf(arg, sizeof arg, ".");
        }
        int is_dir = stat(arg, &st) == 0 && S_ISDIR(st.st_mode);
        base_name(arg, base, sizeof base);
        if (is_dir) {
            snprintf(dir, sizeof dir, "%s", arg);
            snprintf(path, sizeof path, "%s/theme.ini", arg);
            /* (the player keeps "NAME/theme.ini" in theme_t.file: a longer name and it is not used) */
            if (strlen(base) + sizeof "/theme.ini" > sizeof ((theme_t *)0)->file) {
                printf("ERROR %s: its folder's name is too long (%d characters at most)\n", argv[i],
                       (int)(sizeof ((theme_t *)0)->file - sizeof "/theme.ini"));
                errors++;
                continue;
            }
        } else {
            snprintf(path, sizeof path, "%s", arg);
            snprintf(dir, sizeof dir, "%s", arg);
            char *s = strrchr(dir, '/');
            if (s == dir) dir[1] = '\0';
            else if (s) *s = '\0';
            else snprintf(dir, sizeof dir, ".");
            /* (...and "NAME.theme" there: a longer name, and the editor could neither save it nor delete it) */
            if (strlen(base) >= sizeof ((theme_t *)0)->file) {
                printf("ERROR %s: its file name is too long (%d characters at most)\n", argv[i], (int)sizeof ((theme_t *)0)->file - 1);
                errors++;
                continue;
            }
        }
        theme_t t;
        char err[2048];
        if (theme_load_file(path, &t, err, sizeof err)) {
            printf("ERROR %s\n%s", argv[i], err);
            errors++;
            continue;
        }
        /* its files: fonts and icons, as the player checks them */
        static char files[4096];
        files[0] = '\0';
        int bad = 0, w = 0;
        const char *fonts[3] = {t.font_file, t.font_file_title, t.font_file_extra};
        for (int f = 0; f < 3; f++) {
            if (!fonts[f][0]) continue;
            char fp[2400], msg[512];
            snprintf(fp, sizeof fp, "%s/%s", dir, fonts[f]);
            if (theme_font_file(fp, fonts[f], NULL, msg, sizeof msg)) {
                snprintf(files + strlen(files), sizeof files - strlen(files), "%s\n", msg);
                bad = 1;
            }
        }
        for (int ic = 0; ic < THEME_ICON_N; ic++) {
            if (!t.icon[ic][0]) continue;
            char fp[2400], msg[512];
            int iw, ih;
            snprintf(fp, sizeof fp, "%s/%s", dir, t.icon[ic]);
            if (theme_icon_file(fp, t.icon[ic], &iw, &ih, msg, sizeof msg)) bad = 1;
            else if (iw != THEME_ICON_PX || ih != THEME_ICON_PX) {
                snprintf(msg, sizeof msg, "icon %s is %dx%d, not %dx%d", t.icon[ic], iw, ih, THEME_ICON_PX, THEME_ICON_PX);
                w++;
            } else continue;
            snprintf(files + strlen(files), sizeof files - strlen(files), "%s\n", msg);
        }
        if (t.preview[0]) {                        /* the theme list's picture of it: a warning if it can't be shown */
            char fp[2400], msg[512];
            int pw, ph;
            snprintf(fp, sizeof fp, "%s/%s", dir, t.preview);
            if (theme_preview_file(fp, t.preview, &pw, &ph, msg, sizeof msg)) {
                snprintf(files + strlen(files), sizeof files - strlen(files), "%s\n", msg);
                w++;
            }
        }
        w += theme_validate(&t, err, sizeof err);
        /* a folder's layouts: refused (the player would use its own: an error here), or warned of */
        static char lay[4096];
        layout_report_t rep;
        memset(&rep, 0, sizeof rep);
        lay[0] = '\0';
        int refused = 0, laid = 0;
        if (is_dir) layout_check_theme(dir, &t, &rep, lay, sizeof lay);
        for (int s = 0; s < LAYOUT_N; s++) {
            laid += rep.status[s] != LAYOUT_NONE;
            refused += rep.status[s] == LAYOUT_REFUSED;
            w += rep.status[s] == LAYOUT_WARN;
        }
        printf("%s %s (%s): text %.1f, muted %.1f, selection %.1f, signal %.1f%s",
               refused || bad ? "ERROR" : w ? "WARN " : "ok   ", argv[i], t.name,
               theme_contrast(t.text, t.bg), theme_contrast(t.text_muted, t.bg),
               theme_contrast(t.select_fg, t.select_bg), theme_contrast(t.signal, t.bg),
               t.unknown_keys ? " (some settings ignored: newer format?)" : "");
        if (laid) printf("; pictures %ld KB of %d KB", (rep.picture_bytes + 1023) / 1024, LAYOUT_PICTURE_BUDGET / 1024);
        printf("\n%s%s%s", files, err, lay);
        if (refused || bad) { errors++; continue; }
        warnings += w != 0;
    }
    if (!n) { fprintf(stderr, "usage: %s [--strict] THEME.theme|THEME_DIR...\n", argv[0]); return 2; }
    return errors || (strict && warnings) ? 1 : 0;
}
