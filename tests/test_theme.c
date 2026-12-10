/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Themes written by the theme editor: read back the same, and made ones readable. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui/theme.h"
#include "test_util.h"

/* every field a theme file holds (not where it was loaded from) */
static int same(const theme_t *a, const theme_t *b)
{
    theme_t x = *a, y = *b;
    memset(x.dir, 0, sizeof x.dir); memset(y.dir, 0, sizeof y.dir);
    memset(x.file, 0, sizeof x.file); memset(y.file, 0, sizeof y.file);
    x.status = y.status = THEME_OK;
    memset(x.note, 0, sizeof x.note); memset(y.note, 0, sizeof y.note);
    x.unknown_keys = y.unknown_keys = 0;
    x.format = y.format = 0;
    return !memcmp(&x, &y, sizeof x);
}

static void round_trip(const char *path)
{
    theme_t a, b;
    char err[512], text[8192];
    CHECKF(theme_load_file(path, &a, err, sizeof err) == 0, "%s: %s", path, err);
    int n = theme_format(&a, text, sizeof text);
    CHECKF(n > 0, "%s: format", path);
    CHECKF(theme_parse(text, &b, err, sizeof err) == 0, "%s: reparse: %s", path, err);
    CHECKF(b.unknown_keys == 0, "%s: %d unknown keys written", path, b.unknown_keys);
    CHECKF(same(&a, &b), "%s: not the same after writing it out", path);
}

int main(void)
{
    const char *files[] = {"assets/themes/studio-mint.theme", "assets/themes/studio-ember.theme",
                           "assets/themes/studio-pastel.theme", "assets/themes/pixel-pastel.theme"};
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) round_trip(files[i]);

    /* a name with a ';' (a comment in the file) still reads back as a name */
    theme_t t, u;
    char err[512], text[8192];
    if (theme_load_file(files[0], &t, err, sizeof err)) { printf("FAIL: %s\n", err); return 1; }
    snprintf(t.name, sizeof t.name, "Mine; for night");
    t.font_px[1] = 22;
    snprintf(t.icon[0], sizeof t.icon[0], "icons/play.png");
    CHECKF(theme_format(&t, text, sizeof text) > 0, "format");
    CHECKF(theme_parse(text, &u, err, sizeof err) == 0, "reparse: %s", err);
    CHECKF(!strcmp(u.name, "Mine, for night"), "name: %s", u.name);
    CHECKF(u.font_px[1] == 22 && !strcmp(u.icon[0], "icons/play.png"), "sizes and icons kept");
    CHECKF(theme_format(&t, text, 64) == -1, "too small a buffer says so");

    /* [popup] bar_color and bar_bg (the volume and brightness bar's lit part and its track): a
     * colour of [color] by its name, which may come after it, or #RRGGBB; written back; wrong, refused */
    {
        static const char head[] = "[theme]\nname = P\n";
        static const char cols[] = "[color]\nbg = #101010\nsurface = #303030\ntext = #F0F0F0\ntext_muted = #B0B0B0\n"
                                   "select_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n";
        char ini[1024];
        theme_t p, q;
        snprintf(ini, sizeof ini, "%s[popup]\nbar_color = text\nbar_bg = #223344\n%s", head, cols);
        CHECKF(theme_parse(ini, &p, err, sizeof err) == 0, "popup bar: %s", err);
        CHECKF(p.popup.has_bar_color && p.popup.bar_color == 0xF0F0F0 && p.popup.has_bar_bg && p.popup.bar_bg == 0x223344, "popup bar colours");
        CHECKF(theme_format(&p, text, sizeof text) > 0 && theme_parse(text, &q, err, sizeof err) == 0 &&
               q.popup.has_bar_color && q.popup.role_bar_color == p.popup.role_bar_color && q.popup.bar_bg == 0x223344, "popup bar written back: %s", err);
        snprintf(ini, sizeof ini, "%s%s", head, cols);
        CHECKF(theme_parse(ini, &p, err, sizeof err) == 0 && !p.popup.has_bar_color && !p.popup.has_bar_bg, "no popup bar said: %s", err);
        snprintf(ini, sizeof ini, "%s[popup]\nbar_bg = red\n%s", head, cols);
        CHECKF(theme_parse(ini, &p, err, sizeof err) != 0 && strstr(err, "[popup] bar_bg = red"), "a wrong popup bar colour: %s", err);
    }

    /* a file saved with a byte-order mark (Notepad's "UTF-8") reads the same: its
     * first line was "not key = value", and the theme refused */
    CHECKF(theme_format(&t, text, sizeof text) > 0, "format");
    static char bom[8192 + 4];
    snprintf(bom, sizeof bom, "\xEF\xBB\xBF%s", "[theme]\nname = Marked\n");
    snprintf(bom + strlen(bom), sizeof bom - strlen(bom), "%s", strstr(text, "[color]"));
    CHECKF(theme_parse(bom, &u, err, sizeof err) == 0, "with a byte-order mark: %s", err);
    CHECKF(!strcmp(u.name, "Marked") && u.bg == t.bg && u.unknown_keys == 0, "and its first section is read");
    CHECKF(theme_parse(bom + 3, &u, err, sizeof err) == 0 && !strcmp(u.name, "Marked"), "as without one: %s", err);

    /* HSL: there and back within a step */
    for (uint32_t c = 0; c < 0x1000000; c += 0x010307 * 37) {
        int h, s, l;
        theme_to_hsl(c, &h, &s, &l);
        uint32_t d = theme_from_hsl(h, s, l);
        for (int sh = 0; sh < 24; sh += 8) {
            int x = (int)((c >> sh) & 0xff), y = (int)((d >> sh) & 0xff);
            CHECKF(abs(x - y) <= 4, "%06X -> %d,%d,%d -> %06X", (unsigned)c, h, s, l, (unsigned)d);
        }
    }
    CHECKF(theme_from_hsl(0, 100, 50) == 0xFF0000 && theme_from_hsl(120, 100, 50) == 0x00FF00 &&
          theme_from_hsl(240, 100, 50) == 0x0000FF && theme_from_hsl(0, 0, 100) == 0xFFFFFF, "primaries");

    /* theme_fit reaches the contrast asked for */
    uint32_t bgs[] = {0x000000, 0x101826, 0x777777, 0xF6F5F2, 0xFFFFFF};
    for (size_t i = 0; i < sizeof bgs / sizeof bgs[0]; i++)
        for (uint32_t c = 0; c < 0x1000000; c += 0x0B0D11 * 13)
            CHECKF(theme_contrast(theme_fit(c, bgs[i], 4.5), bgs[i]) >= 4.5 || bgs[i] == 0x777777,
                  "fit %06X on %06X", (unsigned)c, (unsigned)bgs[i]);

    /* any accent, dark or light, makes a theme that passes every rule */
    int made = 0;
    for (int dark = 0; dark < 2; dark++)
        for (int hue = 0; hue < 360; hue += 5)
            for (int sat = 0; sat <= 100; sat += 10) {
                theme_t m = t;
                theme_make(&m, dark, hue, sat);
                int f = theme_validate(&m, err, sizeof err);
                CHECKF(f == 0, "%s hue %d sat %d: %s", dark ? "dark" : "light", hue, sat, err);
                theme_accent(&m, (hue + 137) % 360, 100 - sat);
                f = theme_validate(&m, err, sizeof err);
                CHECKF(f == 0, "accent changed: %s", err);
                made++;
            }
    printf("%d made themes checked\n", made);
    /* a mistake is named by its line in the file, empty lines counted (they weren't: "line 3" for the fifth) */
    CHECKF(theme_parse("[theme]\nname = A\n\n[color]\nbg = red\n", &u, err, sizeof err) == -1 &&
           strstr(err, "line 5: bg: colour must look like #RRGGBB"), "the line of a mistake: %s", err);

    /* files a theme names: inside its folder, "/" between folders. A font outside is said once, on its
     * own line (it was said again on every [font] line after it) */
    {
        static char ini[8192];
        const char *colours = strstr(text, "[color]");
        snprintf(ini, sizeof ini, "[theme]\nname = P\n[font]\nfile = ../a.ttf\nmeta = 16\nbody = 20\nsmall = no\n%s", colours ? colours : "");
        CHECKF(theme_parse(ini, &u, err, sizeof err) == -1 && strstr(err, "line 4: [font] file = ../a.ttf: font files must be inside the theme's folder"),
               "a font outside: %s", err);
        const char *first = strstr(err, "must be inside");
        CHECKF(first && !strstr(first + 1, "must be inside"), "said once: %s", err);
        static const struct { const char *ini, *says; } paths[] = {
            {"[font]\nextra = fonts\\a.ttf\n", "[font] extra = fonts\\a.ttf: use / between folders (no \\ or :)"},
            {"[font]\nfile_title = C:a.ttf\n", "[font] file_title = C:a.ttf: use / between folders"},
            {"[font]\nfile = /a.ttf\n", "[font] file = /a.ttf: font files must be inside the theme's folder"},
            {"[icons]\nplay = icons\\play.png\n", "[icons] play = icons\\play.png: use / between folders (no \\ or :)"},
            {"[icons]\nwifi = D:wifi.png\n", "[icons] wifi = D:wifi.png: use / between folders"},
            {"[icons]\npause = a/../../b.png\n", "[icons] pause = a/../../b.png: icon files must be inside the theme's folder"},
        };
        for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) {
            snprintf(ini, sizeof ini, "[theme]\nname = P\n%s%s", paths[i].ini, colours ? colours : "");
            CHECKF(theme_parse(ini, &u, err, sizeof err) == -1 && strstr(err, paths[i].says), "%s: %s", paths[i].says, err);
        }
        snprintf(ini, sizeof ini, "[theme]\nname = P\n[font]\nfile = fonts/My Font.ttf\n[icons]\nplay = icons/play.png\n%s", colours ? colours : "");
        CHECKF(theme_parse(ini, &u, err, sizeof err) == 0, "folders with /: %s", err);
        CHECK(theme_path_check("a/b.png") == THEME_PATH_OK && theme_path_check("Night....png") == THEME_PATH_OUTSIDE &&
              theme_path_check("a\\b.png") == THEME_PATH_SEPARATOR && theme_path_check("\\b.png") == THEME_PATH_SEPARATOR);

        /* every value read as written, in the docs' spelling: one Fathom guessed at ("15px" was 15, "big" 0,
         * "Light" dark, format 2 read as 1) is refused, its line named with what it takes */
        static const struct { const char *ini, *says; } strict[] = {
            {"[font]\nbody = 15px\n", "line 4: [font] body = 15px: a size from 6 to 64 px"},
            {"[font]\ntitle = +22\n", "line 4: [font] title = +22: a size from 6 to 64 px"},
            {"[font]\nmeta = 5\n", "line 4: [font] meta = 5: a size from 6 to 64 px"},
            {"[font]\nfamily = Atkinson\n", "line 4: [font] family = Atkinson: atkinson, arkpixel, galmuri or vt323"},
            {"[font]\nfile =\n", "line 4: [font] file = : a font file in the theme's folder (fonts/MyFont.ttf)"},
            {"[icons]\nplay =\n", "line 4: [icons] play = : an icon file in the theme's folder (icons/play.png)"},
            {"[shape]\nradius = big\n", "line 4: [shape] radius = big: 0 to 20 px"},
            {"[shape]\nradius = 21\n", "line 4: [shape] radius = 21: 0 to 20 px"},
            {"[shape]\nradius = 10px\n", "line 4: [shape] radius = 10px: 0 to 20 px"},
            {"[shape]\ncorner = Round\n", "line 4: [shape] corner = Round: round, stepped or square"},
            {"[shape]\nselection = Bar\n", "line 4: [shape] selection = Bar: pill or bar"},
            {"[shape]\nplaying = eq\n", "line 4: [shape] playing = eq: dot or equalizer"},
            {"[decor]\nicons = Pixel\n", "line 4: [decor] icons = Pixel: line or pixel"},
            {"[theme]\nbase = Light\n", "line 4: [theme] base = Light: dark or light"},
            {"[theme]\nbase = \n", "line 4: [theme] base = : dark or light"},
            {"[theme]\nformat = 2\n", "line 4: [theme] format = 2: written for a newer Fathom (theme format 2; this one reads 1)"},
            {"[theme]\nformat = 1.0\n", "line 4: [theme] format = 1.0: 1"},
            {"[theme]\nformat = one\n", "line 4: [theme] format = one: 1"},
            {"[theme]\nformat = 0\n", "line 4: [theme] format = 0: 1"},
            {"[font] body = 20\n", "line 3: bad section"},
        };
        for (size_t i = 0; i < sizeof strict / sizeof strict[0]; i++) {
            snprintf(ini, sizeof ini, "[theme]\nname = P\n%s%s", strict[i].ini, colours ? colours : "");
            CHECKF(theme_parse(ini, &u, err, sizeof err) == -1 && strstr(err, strict[i].says), "%s: %s", strict[i].says, err);
        }
        /* ...and as the docs write them: read */
        snprintf(ini, sizeof ini, "[theme]\nname = P\nformat = 1\nbase = light   ; light\n%s[font]\nfamily = vt323\nbody = 6\n"
                                  "head = 64\nsmall = yes\n[shape]  ; its shapes\nradius = 0\ncorner = stepped\n", colours ? colours : "");
        CHECKF(theme_parse(ini, &u, err, sizeof err) == 0, "as the docs write them: %s", err);
        CHECK(u.format == THEME_FORMAT && !u.dark && !strcmp(u.font, "vt323") && u.font_px[THEME_PX_BODY] == 6 &&
              u.font_px[THEME_PX_HEAD] == 64 && u.radius == 0 && u.corner == THEME_CORNER_STEPPED);
    }

    /* [theme] preview: the theme list's picture of it, a file inside its folder, written back as read; the file
     * itself checked by theme_preview_file (a PNG of at most 160 x 120, else a warning: not shown) */
    {
        static char ini[8192];
        const char *colours = strstr(text, "[color]");
        snprintf(ini, sizeof ini, "[theme]\nname = P\npreview = pictures/preview.png\n%s", colours ? colours : "");
        CHECKF(theme_parse(ini, &u, err, sizeof err) == 0 && !strcmp(u.preview, "pictures/preview.png"), "preview read: %s", err);
        static char again[8192];
        theme_t v;
        CHECKF(theme_format(&u, again, sizeof again) > 0 && strstr(again, "preview  = pictures/preview.png") &&
               theme_parse(again, &v, err, sizeof err) == 0 && !strcmp(v.preview, u.preview), "preview written back: %s", again);
        static const struct { const char *ini, *says; } bad[] = {
            {"[theme]\npreview =\n", "line 4: [theme] preview = : a PNG file in the theme's folder (preview.png)"},
            {"[theme]\npreview = ../a.png\n", "line 4: [theme] preview = ../a.png: the preview must be inside the theme's folder"},
            {"[theme]\npreview = a\\b.png\n", "line 4: [theme] preview = a\\b.png: use / between folders (no \\ or :)"},
        };
        for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            snprintf(ini, sizeof ini, "[theme]\nname = P\n%s%s", bad[i].ini, colours ? colours : "");
            CHECKF(theme_parse(ini, &u, err, sizeof err) == -1 && strstr(err, bad[i].says), "%s: %s", bad[i].says, err);
        }
        int w = 0, h = 0;
        char msg[256];
        const char *lt = "tests/data/themes/Layout Test/";
        char p[256];
        snprintf(p, sizeof p, "%sdot-play.png", lt);
        CHECKF(theme_preview_file(p, "dot-play.png", &w, &h, msg, sizeof msg) == 0 && w == 12 && h == 12, "a small PNG: %s", msg);
        snprintf(p, sizeof p, "%sback.png", lt);
        CHECKF(theme_preview_file(p, "back.png", &w, &h, msg, sizeof msg) == -1 &&
               !strcmp(msg, "preview back.png is 320x212, over 160x120 (not shown)"), "too large: %s", msg);
        snprintf(p, sizeof p, "%stheme.ini", lt);
        CHECKF(theme_preview_file(p, "theme.ini", &w, &h, msg, sizeof msg) == -1 && !strcmp(msg, "preview theme.ini isn't a PNG"),
               "not a PNG: %s", msg);
        snprintf(p, sizeof p, "%snone.png", lt);
        CHECKF(theme_preview_file(p, "none.png", &w, &h, msg, sizeof msg) == -1 && !strcmp(msg, "preview none.png not found"),
               "not there: %s", msg);
    }
    return t_result();
}
