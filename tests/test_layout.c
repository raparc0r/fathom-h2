/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Layout files (app/ui/layout.c): Fathom's own read as written, a layout's
 * mistakes each refused with a reason that names the line, and an element's
 * place, states and text worked out. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ui/layout.h"
#include "test_util.h"

static layout_t L;
static char err[4096];

#define HEAD "[layout]\nformat = 1\n"

/* text is refused, and the reason has `want` in it */
static void refused(const char *text, const char *want)
{
    int r = layout_parse(text, LAYOUT_NOWPLAYING, &L, err, sizeof err);
    CHECKF(r == -1, "not refused: %s", text);
    CHECKF(strstr(err, want) != NULL, "\"%s\" not in: %s", want, err);
}

/* The cases file: each layout read, and what was made of it against what its first line says */
static void run_cases(const char *path)
{
    static char file[256 * 1024];
    FILE *f = fopen(path, "rb");
    size_t len = f ? fread(file, 1, sizeof file - 1, f) : 0;
    if (f) fclose(f);
    file[len] = '\0';
    theme_t mint;
    CHECK(theme_load_file("assets/themes/studio-mint.theme", &mint, err, sizeof err) == 0);
    int n = 0;
    char *first = strstr(file, "\n=== ");                  /* (a case's first line starts a line) */
    for (char *c = first ? first + 1 : NULL; c; ) {
        char *eol = strchr(c, '\n'), *next = eol ? strstr(eol, "\n=== ") : NULL;
        if (!eol) break;
        *eol = '\0';
        if (next) next[1] = '\0';                          /* (the case's text ends before the next's first line) */
        char name[64] = "", expect[16] = "", words[200] = "";
        sscanf(c + 4, "%63[^|]| %15[a-z] | %199[^\n]", name, expect, words);
        while (name[0] && name[strlen(name) - 1] == ' ') name[strlen(name) - 1] = '\0';
        char msg[2048] = "";
        /* ("name @header": a header's layout; "@list", "@home", "@albums" ...: that list's) */
        layout_screen_t scr = LAYOUT_NOWPLAYING;
        const char *at = strrchr(name, '@');
        for (int k = 0; at && k < LAYOUT_N; k++)
            if (!strncmp(LAYOUT_FILES[k], at + 1, strlen(at + 1)) && !strcmp(LAYOUT_FILES[k] + strlen(at + 1), ".layout"))
                scr = (layout_screen_t)k;
        /* ("^40", "^20bottom", "^none" in its name: read and checked under that header, a theme's header.layout's) */
        layout_header_t hd = LAYOUT_HEADER_STD;
        const char *hat = strchr(name, '^');
        if (hat && !strncmp(hat + 1, "none", 4)) hd.off = 1;
        else if (hat) hd = (layout_header_t){(uint8_t)atoi(hat + 1), !strncmp(hat + 1 + strspn(hat + 1, "0123456789"), "bottom", 6), 0};
        layout_use_header(hd);
        int r = layout_parse(eol + 1, scr, &L, err, sizeof err);
        int w = r ? 0 : layout_validate(&L, &mint, msg, sizeof msg);
        layout_use_header(LAYOUT_HEADER_STD);
        if (!strcmp(expect, "refused"))
            CHECKF(r == -1 && strstr(err, words), "case %s: refused with \"%s\"? %s", name, words, r ? err : "it was read");
        else if (!strcmp(expect, "warn"))
            CHECKF(r == 0 && w > 0 && strstr(msg, words), "case %s: warned with \"%s\"? %s%s", name, words, err, msg);
        else if (!strcmp(expect, "ok"))
            CHECKF(r == 0 && w == 0, "case %s: read without a word? %s%s", name, err, msg);
        else
            CHECKF(0, "case %s: \"%s\" is not ok, warn or refused", name, expect);
        if (!strncmp(name, "one-reason", 10)) CHECKF(!strchr(err, '\n') || !strchr(err, '\n')[1], "case %s: one reason? %s", name, err);
        n++;
        c = next ? next + 1 : NULL;
        if (c) memcpy(c, "===", 3);
    }
    CHECKF(n >= 60, "%d cases read from %s", n, path);
}

/* A file of a theme's folder: written whole, or taken away */
static void write_file(const char *dir, const char *name, const char *text)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    CHECKF(f != NULL, "can't write %s", path);
    if (f) { fputs(text, f); fclose(f); }
}

static void unlink_in(const char *dir, const char *name)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    unlink(path);
}

static const layout_elem_t *el(const char *id)
{
    for (int i = 0; i < L.n; i++) if (!strcmp(L.el[i].id, id)) return &L.el[i];
    printf("FAIL no element %s\n", id);
    t_fails++;
    return &L.el[0];
}

/* (the same two strings are in tools/themes/test_checker.py) */
#define UPPER_IN  "a\xC3\xA0\xC3\xA9\xC3\xBC \xC3\x9F\xC3\xBF \xC4\x85\xC4\x8D\xC5\x99 \xCE\xB1\xCF\x82 \xD0\xB6\xD1\x91 z9!"
#define UPPER_OUT "A\xC3\x80\xC3\x89\xC3\x9C \xC3\x9F\xC3\xBF \xC4\x84\xC4\x8C\xC5\x98 \xCE\x91\xCE\xA3 \xD0\x96\xD0\x81 Z9!"

int main(void)
{
    /* Fathom's own Now Playing: read without a word, and as written */
    CHECKF(layout_parse(layout_builtin(LAYOUT_NOWPLAYING), LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0, "builtin: %s", err);
    CHECK(L.format == 1 && L.n == 12 && L.bg.set);
    const layout_elem_t *e = el("art");
    CHECK(e->kind == LK_COVER && e->x == 12 && e->y == 6 && e->w == 136 && e->h == 136 && e->radius == LAYOUT_RADIUS_THEME);
    e = el("title");
    CHECK(e->kind == LK_TEXT && e->wrap && e->h == 64 && e->font == LFONT_TITLE);
    CHECK_STR(layout_str(&L, e->text), "{title}");
    e = el("artist");
    CHECK(e->h_font == LFONT_SUB && e->h == LAYOUT_UNSET && e->valign == LVALIGN_BOTTOM && e->overflow == LOVER_SCROLL);
    CHECK(e->color.role == LCOL_ARTIST);
    e = el("format");
    CHECK(e->between[0] >= 0 && !strcmp(L.el[e->between[0]].id, "album") && !strcmp(L.el[e->between[1]].id, "next"));
    CHECK(e->radius == LAYOUT_RADIUS_PILL && e->pad == 8 && e->bg.role == LCOL_CHIP_BG && e->valign == LVALIGN_CAPS);
    /* a favourite's heart: after the format's chip, 10 px on, in the accent, for a favourite alone */
    e = el("favourite");
    CHECK(e->kind == LK_IMAGE && e->right_of >= 0 && !strcmp(L.el[e->right_of].id, "format") && e->right_of_gap == 10);
    CHECK(e->x == LAYOUT_UNSET && e->y == LAYOUT_UNSET && e->color.set && e->color.role == LCOL_SELECT_BG);
    CHECK_STR(layout_str(&L, e->file), "heart.png");
    CHECK(layout_shown(e, LAYOUT_BIT(LF_favourite)) && !layout_shown(e, 0));
    /* right_of: a text before it, and nothing else placing it */
    refused(HEAD "[text a]\nx = 0\ny = 0\ntext = {title}\n[image h]\nright_of = a\nx = 4\nfile = h.png\n", "right_of places it");
    refused(HEAD "[image h]\nright_of = a\nfile = h.png\n[text a]\nx = 0\ny = 0\ntext = {title}\n", "a text before it");
    refused(HEAD "[text a]\nx = 0\ny = 0\ntext = {title}\n[box b]\nright_of = a\nw = 4\nh = 4\nbg = text\n", "right_of");
    CHECK(layout_parse(HEAD "[text a]\nx = 0\ny = 0\ntext = {title}\n[image h]\nright_of = a\nfile = h.png\n", LAYOUT_NOWPLAYING,
                       &L, err, sizeof err) == 0 && el("h")->right_of_gap == 6);
    CHECKF(layout_parse(layout_builtin(LAYOUT_NOWPLAYING), LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0, "builtin: %s", err);
    e = el("position");
    CHECK(e->n_state == 1 && e->state[0].prop == LP_COLOR && e->state[0].on.flag == LF_scrubbing &&
          e->state[0].color.role == LCOL_SIGNAL);
    CHECK(layout_state(e, LP_COLOR, 0) == NULL);
    CHECK(layout_state(e, LP_COLOR, LAYOUT_BIT(LF_scrubbing)) == &e->state[0]);
    e = el("remaining");
    CHECK(e->right == 12 && e->x == LAYOUT_UNSET && e->n_when == 1 && e->when[0].neg && e->when[0].flag == LF_radio);
    CHECK(layout_shown(e, 0) && !layout_shown(e, LAYOUT_BIT(LF_radio)));
    e = el("state");
    CHECK(layout_shown(e, LAYOUT_BIT(LF_radio)) && !layout_shown(e, LAYOUT_BIT(LF_playing)));
    e = el("output");
    CHECK(e->gives_way >= 0 && !strcmp(L.el[e->gives_way].id, "state") && e->align == LALIGN_CENTER);
    e = el("bar");
    CHECK(e->kind == LK_PROGRESS && e->style == LSTYLE_THEME && e->segments == 24 && e->marker && e->radius == 3);
    /* ...and nothing to warn of, with any of the built-in themes */
    static const char *const themes[] = {"assets/themes/studio-mint.theme", "assets/themes/studio-ember.theme",
                                         "assets/themes/studio-pastel.theme", "assets/themes/pixel-pastel.theme"};
    for (size_t i = 0; i < sizeof themes / sizeof themes[0]; i++) {
        theme_t t;
        char msg[1024];
        CHECKF(theme_load_file(themes[i], &t, err, sizeof err) == 0, "%s: %s", themes[i], err);
        CHECKF(layout_validate(&L, &t, msg, sizeof msg) == 0, "%s: %s", themes[i], msg);
        /* ...and the layouts a theme in one file brings beside it, named after it
         * (pixel-pastel.nowplaying.layout ...): each usable, with nothing to warn of (neither
         * checker reads them: the player alone does) */
        const char *base = strrchr(themes[i], '/') + 1;
        snprintf(t.own, sizeof t.own, "%.*s", (int)(strlen(base) - 6), base);
        layout_report_t *r = calloc(1, sizeof *r);
        char all[2048] = "";
        if (r) {
            layout_check_theme("assets/themes", &t, r, all, sizeof all);
            int own = 0;
            for (int s = 0; s < LAYOUT_N; s++) {
                CHECKF(r->status[s] == LAYOUT_NONE || r->status[s] == LAYOUT_OK, "%s: %s: %s", themes[i], LAYOUT_FILES[s], r->note[s]);
                own += r->status[s] != LAYOUT_NONE;
            }
            /* (Pixel Pastel's three: found by its name, so a change in how they are named shows here) */
            if (!strcmp(t.own, "pixel-pastel")) CHECKF(own == 3, "pixel-pastel's own layouts found: %d", own);
            free(r);
        }
    }
    /* ...nor of the header: its title ends before the icons, which sit left of the battery; nothing of its own behind it */
    CHECKF(layout_parse(layout_builtin(LAYOUT_HEADER), LAYOUT_HEADER, &L, err, sizeof err) == 0, "builtin header: %s", err);
    CHECK(L.n == 3 && !L.bg.set);
    e = el("title");
    CHECK(e->ends_before >= 0 && !strcmp(L.el[e->ends_before].id, "status") && e->space == 8 && e->valign == LVALIGN_MIDDLE && e->h == 28);
    e = el("status");
    CHECK(e->kind == LK_ICONS && e->left_of >= 0 && !strcmp(L.el[e->left_of].id, "battery") && e->space == 6 && e->gap == 6 &&
          e->w == LAYOUT_ICONS_W && e->h == 20 && e->y == 4);
    for (size_t i = 0; i < sizeof themes / sizeof themes[0]; i++) {
        theme_t t;
        char msg[1024];
        CHECK(theme_load_file(themes[i], &t, err, sizeof err) == 0);
        CHECKF(layout_validate(&L, &t, msg, sizeof msg) == 0, "%s: the header: %s", themes[i], msg);
    }
    /* ...nor of the lists: five rows of 38 px, 42 apart, in the theme's colours; Home's own is the same */
    CHECKF(layout_parse(layout_builtin(LAYOUT_LIST), LAYOUT_LIST, &L, err, sizeof err) == 0, "builtin list: %s", err);
    {
        int cw, ch;
        layout_cell(&L, &cw, &ch);
        CHECK(L.n == 0 && L.list.rows == 5 && L.list.gap == 4 && L.list.margin_l == 6 && L.list.margin_r == 6 && cw == 320 && ch == 42);
        CHECK(L.list.font == LFONT_BODY && L.list.value_font == LFONT_VALUE && L.list.sel_style == LSEL_THEME &&
              L.list.sel_radius == LAYOUT_RADIUS_THEME && L.list.selected_color.role == LCOL_SELECT_FG);
        CHECK(!strcmp(layout_builtin(LAYOUT_HOME), layout_builtin(LAYOUT_LIST)));
    }
    for (size_t i = 0; i < sizeof themes / sizeof themes[0]; i++) {
        theme_t t;
        char msg[1024];
        CHECK(theme_load_file(themes[i], &t, err, sizeof err) == 0);
        CHECKF(layout_validate(&L, &t, msg, sizeof msg) == 0, "%s: the lists: %s", themes[i], msg);
    }
    CHECK(layout_parse(layout_builtin(LAYOUT_NOWPLAYING), LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
    /* the file in assets is the one compiled in (tools/themes/embed_layouts.py) */
    {
        FILE *f = fopen("assets/layouts/nowplaying.layout", "rb");
        static char file[LAYOUT_FILE_MAX + 1];
        size_t n = f ? fread(file, 1, LAYOUT_FILE_MAX, f) : 0;
        if (f) fclose(f);
        file[n] = '\0';
        CHECK(f != NULL && !strcmp(file, layout_builtin(LAYOUT_NOWPLAYING)));
        CHECK(layout_load_file("assets/layouts/nowplaying.layout", LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
    }

    /* places: from the left or the right, the top or the bottom; between the two when both are given */
    CHECK(layout_parse(HEAD "[box a]\nx = 10\ny = 20\nw = 30\nh = 40\nbg = surface\n"
                            "[box b]\nright = 12\nbottom = 8\nw = 100\nh = 10\nbg = #102030\n"
                            "[box c]\nx = 10\nright = 20\ny = 5\nbottom = 7\nborder = 1\n"
                            "[text d]\nright = 12\ny = 186\ntext = {remaining}\n",
                       LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
    int x, y, w, h;
    layout_place(el("a"), 320, 212, 0, 0, &x, &y, &w, &h);
    CHECK(x == 10 && y == 20 && w == 30 && h == 40);
    layout_place(el("b"), 320, 212, 0, 0, &x, &y, &w, &h);
    CHECK(x == 208 && y == 194 && w == 100 && h == 10);
    CHECK(el("b")->bg.role == LCOL_OWN && el("b")->bg.rgb == 0x102030);
    layout_place(el("c"), 320, 212, 0, 0, &x, &y, &w, &h);
    CHECK(x == 10 && y == 5 && w == 290 && h == 200);
    CHECK(el("c")->border_color.set);                       /* a border with no colour said: one it can be seen in */
    layout_place(el("d"), 320, 212, 44, 18, &x, &y, &w, &h);   /* as wide as its text: against the right edge */
    CHECK(x == 264 && y == 186 && w == 44 && h == 18);
    /* Now Playing without the header: its area is the whole screen, the header's 212 px under it otherwise */
    CHECK(layout_parse(HEAD "[screen]\nheader = hide\n[box a]\nx = 0\nbottom = 0\nw = 320\nh = 10\nbg = surface\n",
                       LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
    {
        int cw, ch;
        layout_cell(&L, &cw, &ch);
        CHECK(L.no_header && cw == 320 && ch == 240);
        layout_place(el("a"), cw, ch, 0, 0, &x, &y, &w, &h);
        CHECK(y == 230);
        CHECK(layout_parse(HEAD "[screen]\nheader = show\n", LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
        layout_cell(&L, &cw, &ch);
        CHECK(!L.no_header && ch == 212);
    }

    /* texts: the calls filled in */
    const char *v[LC_N] = {0};
    v[LC_position] = "1:23";
    v[LC_length] = "3:33";
    char out[64];
    layout_expand("{position} / {length}", v, out, sizeof out);
    CHECK_STR(out, "1:23 / 3:33");
    layout_expand("{{{title}} x", v, out, sizeof out);      /* "{{": a brace; a call with nothing to say: nothing */
    CHECK_STR(out, "{} x");
    v[LC_title] = "Caf\xC3\xA9";
    CHECK(layout_expand("{title}", v, out, 5) == 3);         /* cut, never inside a character */
    CHECK_STR(out, "Caf");
    CHECK(layout_expand("{title}", v, out, 6) == 5);
    CHECK(layout_expand("{title}!", v, out, 6) == 5);        /* a whole character at the cut: kept */
    CHECK_STR(out, "Caf\xC3\xA9");
    v[LC_title] = "\xE6\x9D\xB1\xE4\xBA\xAC";              /* (two characters of three bytes) */
    CHECK(layout_expand("{title}", v, out, 6) == 3);
    CHECK(layout_expand("{title}x", v, out, 7) == 6);

    /* a comment is ";" at a line's start or after a space; quotes keep a text's spaces */
    CHECK(layout_parse(HEAD "; all of it\n[text a]   ; the first\nx = 1\ny = 2\ntext = \" {artist};{album} \"  ; both\n",
                       LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
    CHECK_STR(layout_str(&L, el("a")->text), " {artist};{album} ");
    /* a byte-order mark and Windows' line ends read the same */
    CHECK(layout_parse("\xEF\xBB\xBF[layout]\r\nformat = 1\r\n[text a]\r\nx = 1\r\ny = 2\r\ntext = {title}\r\n",
                       LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
    CHECK_STR(layout_str(&L, el("a")->text), "{title}");
    /* states: the last line that holds wins; a picture's file may change with one */
    CHECK(layout_parse(HEAD "[image a]\nx = 1\ny = 2\nfile = a.png\nfile.paused = b.png\nfile.radio = c.png\nopacity.!playing = 40\n",
                       LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
    e = el("a");
    CHECK_STR(layout_str(&L, layout_state(e, LP_FILE, LAYOUT_BIT(LF_paused) | LAYOUT_BIT(LF_radio))->v), "c.png");
    CHECK_STR(layout_str(&L, layout_state(e, LP_FILE, LAYOUT_BIT(LF_paused))->v), "b.png");
    CHECK(layout_state(e, LP_OPACITY, 0)->v == 40 && layout_state(e, LP_OPACITY, LAYOUT_BIT(LF_playing)) == NULL);
    const char *pics[8];
    CHECK(layout_pictures(&L, pics, 8) == 3 && !strcmp(pics[0], "a.png") && !strcmp(pics[2], "c.png"));
    /* text sizes of its own: each counted once */
    CHECK(layout_parse(HEAD "[text a]\nx = 1\ny = 2\ntext = a\nfont = 40\n[text b]\nx = 1\ny = 50\ntext = b\nfont = 40\n"
                            "[text c]\nx = 1\ny = 90\ntext = c\nfont = 12\n", LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
    int sizes[4];
    CHECK(layout_font_sizes(&L, sizes, 4) == 2 && sizes[0] == 40 && sizes[1] == 12);
    {   /* ...and the fonts the player makes for them: a size in each face it is drawn in, a face the theme has no
         * file for being its main font (the same font) */
        theme_t t;
        int keys[8];
        CHECK(theme_load_file("assets/themes/studio-mint.theme", &t, err, sizeof err) == 0);
        CHECK(layout_parse(HEAD "[text a]\nx = 1\ny = 2\ntext = a\nfont = 40\n[text b]\nx = 1\ny = 50\ntext = b\nfont = 40\nface = extra\n",
                           LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
        CHECK(layout_font_keys(&L, &t, keys, 8) == 1 && keys[0] == LAYOUT_FONT_KEY(LFACE_MAIN, 40));
        snprintf(t.font_file_extra, sizeof t.font_file_extra, "fonts/other.ttf");
        CHECK(layout_font_keys(&L, &t, keys, 8) == 2 && keys[1] == LAYOUT_FONT_KEY(LFACE_EXTRA, 40));
        CHECK(layout_font_sizes(&L, sizes, 4) == 1);                 /* (one size all the same) */
        /* a list's selected row in bold at its size: Atkinson has a heavier cut, VT323 none */
        CHECK(layout_parse(HEAD "[list]\nfont = 20\n[selection]\nbold = yes\n", LAYOUT_LIST, &L, err, sizeof err) == 0);
        CHECK(layout_font_keys(&L, &t, keys, 8) == 2 && keys[0] == LAYOUT_FONT_KEY(LFACE_BOLD, 20) && keys[1] == LAYOUT_FONT_KEY(LFACE_MAIN, 20));
        snprintf(t.font, sizeof t.font, "vt323");
        CHECK(layout_font_keys(&L, &t, keys, 8) == 1 && keys[0] == LAYOUT_FONT_KEY(LFACE_MAIN, 20));
        CHECK(layout_font_keys(&L, NULL, keys, 8) == 2);             /* (no theme: each face its own) */
        CHECK(layout_parse(HEAD "[text a]\nx = 1\ny = 2\ntext = a\nfont = 40\n[text b]\nx = 1\ny = 50\ntext = b\nfont = 40\n"
                                "[text c]\nx = 1\ny = 90\ntext = c\nfont = 12\n", LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);   /* (as before) */
    }
    {   /* ...and the small one is warned of, as a theme's own sizes are */
        theme_t t;
        char msg[512];
        CHECK(theme_load_file("assets/themes/studio-mint.theme", &t, err, sizeof err) == 0);
        CHECK(layout_validate(&L, &t, msg, sizeof msg) == 1 && strstr(msg, "[text c] text is 12 px"));
        /* text too faint on what is behind it; an element past the screen's edge */
        CHECK(layout_parse(HEAD "[text a]\nx = 1\ny = 2\ntext = a\ncolor = surface\n[box b]\nx = 300\ny = 2\nw = 40\nh = 4\nbg = text\n",
                           LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
        CHECK(layout_validate(&L, &t, msg, sizeof msg) == 2 && strstr(msg, "[text a] text on what is behind it") &&
              strstr(msg, "[box b] reaches outside"));
    }

    {   /* the test theme's layout with its pictures: nothing to say, and what its pictures take */
        theme_t t;
        layout_report_t r;
        char all[2048];
        CHECK(theme_load_file("tests/data/themes/Layout Test/theme.ini", &t, err, sizeof err) == 0);
        layout_check_theme("tests/data/themes/Layout Test", &t, &r, all, sizeof all);
        CHECKF(r.status[LAYOUT_NOWPLAYING] == LAYOUT_OK && !all[0], "the test theme's layout: %s", all);
        CHECKF(r.picture_bytes == 320 * 212 * 2 + 14 * 14 * 3 + 2 * 12 * 12 * 3, "its pictures: %ld bytes", r.picture_bytes);
        int alpha;
        CHECK(layout_png_info("tests/data/themes/Layout Test/back.png", &w, &h, &alpha) == 0 && w == 320 && h == 212 && !alpha);
        CHECK(layout_png_info("tests/data/themes/Layout Test/knob.png", &w, &h, &alpha) == 0 && w == 14 && h == 14 && alpha);
        CHECK(layout_png_info("tests/data/themes/Layout Test/theme.ini", &w, &h, &alpha) == -1);
        CHECK(layout_png_info("tests/data/themes/Layout Test/none.png", &w, &h, &alpha) == -1);
        layout_check_theme("tests/data/themes", &t, &r, all, sizeof all);     /* a folder with no layout: none */
        CHECK(r.status[LAYOUT_NOWPLAYING] == LAYOUT_NONE && !all[0]);
    }

    {   /* a theme's own text sizes, all its layouts' together: 24 at most (each layout's 6 at most). Now Playing
         * 6, the header 6, and each of the seven lists' 2 make 26: none of its layouts is used; one list fewer,
         * 24: all are. (The same theme for the Python checker: test_checker.py.) */
        theme_t t;
        layout_report_t r;
        char all[4096], dir[] = "/tmp/fathom-sizes-XXXXXX", path[256];
        CHECK(theme_load_file("tests/data/themes/Layout Test/theme.ini", &t, err, sizeof err) == 0);
        CHECK(mkdtemp(dir) != NULL);
        int px = 15;
        for (int s = 0; s < LAYOUT_N; s++) {
            snprintf(path, sizeof path, "%s/%s", dir, LAYOUT_FILES[s]);
            FILE *f = fopen(path, "w");
            if (!f) continue;
            fprintf(f, HEAD);
            if (s == LAYOUT_FOOTER) ;           /* (a footer: no sizes of its own here) */
            else if (layout_is_list((layout_screen_t)s)) {
                fprintf(f, "[list]\nrows = 3\nfont = %d\nvalue_font = %d\n", px, px + 1);
                px += 2;
            } else
                for (int i = 0; i < 6; i++, px++) fprintf(f, "[text t%d]\nx = 1\ny = 1\ntext = a\nfont = %d\n", i, px);
            fclose(f);
        }
        layout_check_theme(dir, &t, &r, all, sizeof all);
        CHECKF(px == 15 + 26 && strstr(all, "more than 24 text sizes"), "26 sizes: %s", all);
        for (int s = 0; s < LAYOUT_N; s++) CHECKF(r.status[s] == LAYOUT_REFUSED, "26 sizes: %s refused", LAYOUT_FILES[s]);
        snprintf(path, sizeof path, "%s/%s", dir, LAYOUT_FILES[LAYOUT_STATIONS]);
        unlink(path);
        layout_check_theme(dir, &t, &r, all, sizeof all);
        CHECKF(!strstr(all, "text sizes"), "24 sizes: %s", all);
        for (int s = 0; s < LAYOUT_STATIONS; s++) CHECKF(r.status[s] != LAYOUT_REFUSED, "24 sizes: %s used", LAYOUT_FILES[s]);
        for (int s = 0; s < LAYOUT_N; s++) {
            snprintf(path, sizeof path, "%s/%s", dir, LAYOUT_FILES[s]);
            unlink(path);
        }
        rmdir(dir);
    }
    {   /* the header's height, place and show: a theme's other layouts are checked (and read) for what it leaves of the
         * screen, the header read first; the header in use is as it was after (the same in test_checker.py) */
        theme_t t;
        layout_report_t r;
        char all[4096], dir[] = "/tmp/fathom-header-XXXXXX";
        CHECK(theme_load_file("tests/data/themes/Layout Test/theme.ini", &t, err, sizeof err) == 0);
        CHECK(mkdtemp(dir) != NULL);
        /* (16 rows 4 apart: rows of 9 px under the standard header, of 8 under one of 40: refused there) */
        static const char rows16[] = HEAD "[list]\nrows = 16\ngap = 4\n";
        write_file(dir, "list.layout", rows16);
        write_file(dir, "header.layout", HEAD "[screen]\nheight = 40\n");
        layout_check_theme(dir, &t, &r, all, sizeof all);
        CHECKF(r.status[LAYOUT_HEADER] == LAYOUT_OK && r.status[LAYOUT_LIST] == LAYOUT_REFUSED && strstr(all, "leave rows of 8 px"),
               "a 40 px header: %s", all);
        CHECK(r.header.h == 40 && !r.header.bottom && !r.header.off);
        layout_header_t now = layout_header();
        CHECK(now.h == LAYOUT_HEADER_H && !now.bottom && !now.off);          /* (put back) */
        CHECK(layout_area_y() == 28 && layout_area_h() == 212);
        /* at the foot, 20 px: the rows have 220 px; and read for the theme's header, whatever is in use */
        write_file(dir, "header.layout", HEAD "[screen]\nheight = 20\nplace = bottom\n");
        layout_check_theme(dir, &t, &r, all, sizeof all);
        CHECKF(r.status[LAYOUT_LIST] == LAYOUT_OK && r.header.h == 20 && r.header.bottom, "a 20 px header at the foot: %s", all);
        CHECK(layout_load_checked(dir, LAYOUT_LIST, &r, &L) == 0 && layout_header().h == LAYOUT_HEADER_H);
        {
            int cw, ch;
            layout_use_header(r.header);
            layout_cell(&L, &cw, &ch);
            CHECK(ch == 220 / 16 && layout_area_y() == 0 && layout_area_h() == 220);
            layout_use_header(LAYOUT_HEADER_STD);
        }
        /* a header refused (a key it hasn't) is Fathom's own: the standard one, and the rows are checked under it */
        write_file(dir, "header.layout", HEAD "[screen]\nheight = 40\nwidth = 3\n");
        layout_check_theme(dir, &t, &r, all, sizeof all);
        CHECKF(r.status[LAYOUT_HEADER] == LAYOUT_REFUSED && r.status[LAYOUT_LIST] == LAYOUT_OK && r.header.h == LAYOUT_HEADER_H,
               "a header refused: %s", all);
        /* no header: something on the lists must show the battery (the footer, a picture that follows it) */
        write_file(dir, "header.layout", HEAD "[screen]\nshow = no\n");
        write_file(dir, "list.layout", HEAD "[list]\nrows = 5\nbottom = 24\n");
        write_file(dir, "footer.layout", HEAD "[screen]\nheight = 24\n[text where]\nx = 8\ny = 4\ntext = {place}\n");
        layout_check_theme(dir, &t, &r, all, sizeof all);
        CHECKF(r.status[LAYOUT_HEADER] == LAYOUT_WARN && r.header.off &&
               strstr(r.note[LAYOUT_HEADER], "[screen] show = no: nothing on the lists shows the battery"), "no battery: %s", all);
        CHECK(strstr(all, "header.layout") != NULL);
        write_file(dir, "footer.layout", HEAD "[screen]\nheight = 24\n[text where]\nx = 8\ny = 4\ntext = {place}\n"
                                              "[text battery]\nright = 8\ny = 4\ntext = {battery}\n");
        layout_check_theme(dir, &t, &r, all, sizeof all);
        CHECKF(r.status[LAYOUT_HEADER] == LAYOUT_OK && r.status[LAYOUT_FOOTER] == LAYOUT_OK, "the footer's battery: %s", all);
        write_file(dir, "footer.layout", HEAD "[screen]\nheight = 24\n[progress battery]\nright = 8\ny = 8\nw = 40\nh = 8\n"
                                              "source = battery\n");
        layout_check_theme(dir, &t, &r, all, sizeof all);
        CHECKF(r.status[LAYOUT_HEADER] == LAYOUT_OK, "a bar of the battery: %s", all);
        unlink_in(dir, "footer.layout");                 /* (none: nothing shows it) */
        layout_check_theme(dir, &t, &r, all, sizeof all);
        CHECKF(r.status[LAYOUT_HEADER] == LAYOUT_WARN, "no footer: %s", all);
        unlink_in(dir, "header.layout");
        unlink_in(dir, "list.layout");
        rmdir(dir);
    }
    {   /* Fathom's own Now Playing and lists, under any header a theme may have: read and checked without a word */
        theme_t t;
        char msg[2048];
        static char np[LAYOUT_FILE_MAX + 1], np_short[LAYOUT_FILE_MAX + 1];   /* (the files in assets: those compiled in) */
        for (int k = 0; k < 2; k++) {
            FILE *f = fopen(k ? "assets/layouts/nowplaying-short.layout" : "assets/layouts/nowplaying.layout", "rb");
            char *to = k ? np_short : np;
            size_t n = f ? fread(to, 1, LAYOUT_FILE_MAX, f) : 0;
            if (f) fclose(f);
            to[n] = '\0';
            CHECK(n > 0);
        }
        CHECK(theme_load_file("assets/themes/studio-mint.theme", &t, err, sizeof err) == 0);
        static const layout_header_t H[] = {{16, 0, 0}, {28, 0, 0}, {29, 0, 0}, {40, 0, 0}, {16, 1, 0}, {28, 1, 0}, {40, 1, 0}, {28, 0, 1}};
        for (size_t i = 0; i < sizeof H / sizeof H[0]; i++) {
            layout_use_header(H[i]);
            for (int s = 0; s < 2; s++) {
                layout_screen_t scr = s ? LAYOUT_LIST : LAYOUT_NOWPLAYING;
                CHECKF(layout_parse(layout_builtin(scr), scr, &L, err, sizeof err) == 0, "Fathom's %s under %d px%s%s: %s",
                       LAYOUT_FILES[scr], H[i].h, H[i].bottom ? " at the foot" : "", H[i].off ? " (none)" : "", err);
                CHECKF(layout_validate(&L, &t, msg, sizeof msg) == 0, "Fathom's %s under %d px: %s", LAYOUT_FILES[scr], H[i].h, msg);
                /* (and its lowest line ends inside: a text without h as one of 24 px, a line of meta at 18) */
                for (int k = 0; s == 0 && k < L.n; k++)
                    if (L.el[k].y != LAYOUT_UNSET)
                        CHECKF(L.el[k].y + (L.el[k].h != LAYOUT_UNSET ? L.el[k].h : 24) <= layout_area_h(),
                               "Fathom's Now Playing under %d px: an element at y %d, the area %d high", H[i].h, L.el[k].y, layout_area_h());
            }
            /* under a header taller than its own: the short one, drawn closer */
            CHECKF(!strcmp(layout_builtin(LAYOUT_NOWPLAYING), H[i].h > 28 && !H[i].off ? np_short : np),
                   "Fathom's Now Playing under %d px: %s", H[i].h, H[i].h > 28 && !H[i].off ? "the short one" : "its own");
        }
        layout_use_header(LAYOUT_HEADER_STD);
    }

    /* the cases both readers are held to (tests/data/layouts-cases.txt): refused with
     * the reason and its line, read without a word, or warned of */
    run_cases("tests/data/layouts-cases.txt");
    refused("[layout]\nformat = 2\n[whatever x]\nq = 1\n", "line 2: written for a newer Fathom");
    {   /* what is said of a key and its state is said whole (cut at 320 bytes, a long one lost its end) */
        static char text[1024], want[600];
        char states[401];
        memset(states, 'q', 400);
        states[400] = '\0';
        snprintf(text, sizeof text, HEAD "[text a]\nx = 1\ny = 1\ntext = a\nopacity.%s = abc\n", states);
        snprintf(want, sizeof want, "[text a] opacity.%s = abc", states);
        refused(text, want);
    }
    CHECK(strstr(err, "whatever") == NULL);                 /* (the rest of a newer file isn't read) */
    {   /* every mistake of a file is said, not the first alone */
        refused(HEAD "[text a]\nx = 1\ny = 1\ntext = {nope}\ncolor = nope\n[box b]\nx = 1\n", "{nope} is not a call");
        CHECK(strstr(err, "color = nope") && strstr(err, "[box b]: a box needs its size"));
    }
    {   /* more elements than a layout holds; a file of nonsense, and one cut anywhere: refused or read, never worse */
        static char big[LAYOUT_FILE_MAX];
        size_t n = (size_t)snprintf(big, sizeof big, HEAD);
        for (int i = 0; i <= LAYOUT_MAX_ELEMS; i++)
            n += (size_t)snprintf(big + n, sizeof big - n, "[box b%d]\nx = 1\ny = 1\nw = 2\nh = 2\nbg = bg\n", i);
        refused(big, "more than 48 elements");
        /* ...and as many as it holds: all kept (read into room for the most, then kept at
         * their number), read into again, and given back */
        n = (size_t)snprintf(big, sizeof big, HEAD);
        for (int i = 0; i < LAYOUT_MAX_ELEMS; i++)
            n += (size_t)snprintf(big + n, sizeof big - n, "[box b%d]\nx = 1\ny = 1\nw = 2\nh = 2\nbg = bg\n", i);
        CHECKF(layout_parse(big, LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0, "full: %s", err);
        CHECK(L.n == LAYOUT_MAX_ELEMS && !strcmp(L.el[0].id, "b0") && !strcmp(L.el[LAYOUT_MAX_ELEMS - 1].id, "b47"));
        CHECK(layout_parse(HEAD "[box a]\nx = 1\ny = 1\nw = 2\nh = 2\nbg = bg\n", LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0);
        CHECK(L.n == 1 && !strcmp(L.el[0].id, "a") && L.el[0].w == 2);
        CHECK(layout_parse(HEAD, LAYOUT_NOWPLAYING, &L, err, sizeof err) == 0 && L.n == 0 && L.el != NULL);
        layout_release(&L);
        CHECK(L.n == 0 && L.el == NULL);
        const char *own = layout_builtin(LAYOUT_NOWPLAYING);
        size_t len = strlen(own);
        for (size_t cut = 0; cut < len; cut += 7) {
            memcpy(big, own, cut);
            big[cut] = '\0';
            layout_parse(big, LAYOUT_NOWPLAYING, &L, err, sizeof err);
        }
        unsigned seed = 12345;
        for (int round = 0; round < 200; round++) {
            memcpy(big, own, len + 1);
            for (int k = 0; k < 6; k++) {
                seed = seed * 1103515245u + 12345u;
                big[(seed >> 8) % len] = (char)(seed >> 20);
            }
            layout_parse(big, LAYOUT_NOWPLAYING, &L, err, sizeof err);
        }
        /* a text as long as the pool: refused, not written past it */
        n = (size_t)snprintf(big, sizeof big, HEAD);
        for (int i = 0; i < 40; i++) {
            n += (size_t)snprintf(big + n, sizeof big - n, "[text t%d]\nx = 1\ny = 1\ntext = ", i);
            memset(big + n, 'a', 90);
            n += 90;
            n += (size_t)snprintf(big + n, sizeof big - n, "\n");
        }
        refused(big, "texts are too long together");
    }
    /* "case = upper": the same capitals as the stand-alone checker's (test_checker.py), never longer */
    {
        char s[] = UPPER_IN;
        layout_upper(s);
        CHECKF(!strcmp(s, UPPER_OUT), "capitals: %s", s);
    }
    /* a header that names what plays (a call or a state of Now Playing's, in its text, a state's
     * text or a when) is told it; one with every screen's alone (Fathom's own) isn't */
    {
        static const struct { const char *text; int np; } H[] = {
            {"[text a]\nx = 1\ny = 1\ntext = {screen} {clock} {date} {clock12}\n", 0},
            {"[text a]\nx = 1\ny = 1\ntext = {screen}\nwhen = playing, !charging\ncolor.sleep = signal\n", 0},
            {"[text a]\nx = 1\ny = 1\ntext = {{title}} {screen}\n", 0},      /* (a brace, not the call) */
            {"[text a]\nx = 1\ny = 1\ntext = {screen} {title}\n", 1},
            {"[text a]\nx = 1\ny = 1\ntext = {screen}\nwhen = active\n", 1},
            {"[text a]\nx = 1\ny = 1\ntext = {screen}\ncolor.radio = signal\n", 1},
            {"[text a]\nx = 1\ny = 1\ntext = {screen}\ntext.paused = {percent}%\n", 1},
            {"[box a]\nx = 1\ny = 1\nw = 4\nh = 4\nbg = bg\nwhen = !year\n", 1},
        };
        char t[512];
        for (int i = 0; i < (int)(sizeof H / sizeof H[0]); i++) {
            snprintf(t, sizeof t, HEAD "%s", H[i].text);
            CHECKF(layout_parse(t, LAYOUT_HEADER, &L, err, sizeof err) == 0, "header %d: %s", i, err);
            CHECKF(layout_names_np(&L) == H[i].np, "header %d: names what plays %d", i, layout_names_np(&L));
        }
        CHECK(layout_parse(layout_builtin(LAYOUT_HEADER), LAYOUT_HEADER, &L, err, sizeof err) == 0 && !layout_names_np(&L));
    }
    /* [icon_images]: each icon's picture where its name says, tint, and the names that aren't icons kept to be
     * warned of; the pictures among those the layout names (counted in the theme's budget) */
    {
        CHECK(layout_parse(HEAD "[icon_images]\ntint = yes\nalbums = a/disc.png\nmoving = arrows.png\nvinyl = v.png\n",
                           LAYOUT_HOME, &L, err, sizeof err) == 0);
        CHECK(L.icon_tint == 1 && !strcmp(layout_str(&L, L.icon_image[LII_albums]), "a/disc.png") &&
              !strcmp(layout_str(&L, L.icon_image[LII_moving]), "arrows.png") && !L.icon_image[LII_songs]);
        CHECK(L.n_icon_unknown == 1 && !strcmp(layout_str(&L, L.icon_unknown[0]), "vinyl"));
        const char *named[LAYOUT_PICTURE_REFS];
        CHECK(layout_pictures(&L, named, LAYOUT_PICTURE_REFS) == 2 && !strcmp(named[0], "a/disc.png"));
        CHECK(!strcmp(LAYOUT_ICON_IMAGES[LII_now_playing], "now_playing") && !strcmp(LAYOUT_ICON_IMAGES[LII_N - 1], "moving"));
        CHECK(layout_parse(HEAD "[list]\ntiles = 3\nrows = 2\ntile_icon = 40\n", LAYOUT_HOME, &L, err, sizeof err) == 0 &&
              layout_tile_icon_room(&L) == 40);
        CHECK(layout_parse(HEAD "[list]\ntiles = 3\nrows = 4\n", LAYOUT_HOME, &L, err, sizeof err) == 0 &&
              layout_tile_icon_room(&L) == 39);   /* (tiles of 100 x 49: 49 less 8 of padding and 2 over the name) */
    }
    /* [pane]: Home's picture beside its rows, read; its picture as large as it holds (less its name's line), or its
     * size; its name's size among the layout's own */
    {
        CHECK(layout_parse(HEAD "[list]\nmargin_right = 150\n[pane]\nx = 170\ny = 10\nw = 140\nh = 190\nshow = selected\n"
                                "border = 2\nradius = pill\nbg = surface\nname = yes\nfont = 18\n", LAYOUT_HOME, &L, err, sizeof err) == 0);
        CHECK(L.pane.on && L.pane.x == 170 && L.pane.w == 140 && L.pane.show == LPANE_SELECTED && L.pane.radius == LAYOUT_RADIUS_PILL &&
              L.pane.bg.set && L.pane.name && L.pane.font == LFONT_PX && L.pane.font_px == 18);
        CHECK(layout_pane_size(&L, 0) == 128 && layout_pane_size(&L, 30) == 128);   /* (140 less 2 x (4 + 2); 190 leaves room) */
        int sz[8];
        CHECK(layout_font_sizes(&L, sz, 8) == 1 && sz[0] == 18);
        CHECK(layout_parse(HEAD "[list]\nmargin_right = 150\n[pane]\nx = 170\ny = 0\nw = 150\nh = 100\nsize = 60\n", LAYOUT_HOME,
                           &L, err, sizeof err) == 0 && layout_pane_size(&L, 0) == 60 && layout_pane_size(&L, 40) == 52);
        CHECK(layout_parse(HEAD "[list]\nrows = 6\n", LAYOUT_HOME, &L, err, sizeof err) == 0 && !L.pane.on);
    }
    /* the albums' grid: tiles across and rows read in albums.layout, its cell a tile; a cover as large as the tile
     * holds less the name's line (or the whole tile less its padding with tile_name = no), never past 136 */
    {
        int gw, gh;
        CHECK(layout_parse(HEAD "[list]\ntiles = 3\n", LAYOUT_ALBUMS, &L, err, sizeof err) == 0 && L.list.tiles == 3 &&
              L.list.rows == LAYOUT_TILE_ROWS && !L.grid_no_name);
        layout_cell(&L, &gw, &gh);
        CHECK(gw == 100 && gh == 66);                 /* ((320 - 2 x 6 - 2 x 4) / 3; 212 / 3 - 4) */
        CHECK(layout_grid_cover(&L, 18) == 38 && layout_grid_cover(&L, 0) == 58);
        CHECK(layout_parse(HEAD "[list]\ntiles = 4\nrows = 2\ntile_name = no\n", LAYOUT_ALBUMS, &L, err, sizeof err) == 0 &&
              L.list.tiles == 4 && L.grid_no_name && layout_grid_cover(&L, 0) == 66);   /* (74 x 102: 74 less 8) */
        CHECK(layout_parse(HEAD "[list]\ntiles = 2\nrows = 2\ngap = 0\nmargin = 0\n", LAYOUT_ALBUMS, &L, err, sizeof err) == 0 &&
              layout_grid_cover(&L, 0) == 98 && layout_grid_cover(&L, 90) == 0);       /* (160 x 106; a name of 90 px leaves 6) */
    }
    /* a strip that follows a value: its frames spread over 0 to max; the first with no max */
    CHECK(layout_follow_frame(8, 0, 100) == 0 && layout_follow_frame(8, 50, 100) == 4 && layout_follow_frame(8, 99, 100) == 7 &&
          layout_follow_frame(8, 100, 100) == 7 && layout_follow_frame(8, 140, 100) == 7 && layout_follow_frame(8, 40, 0) == 0);
    /* the cover's colours: art is one art_text reads on at 7:1. A colour neither white nor near-black
     * reads on is moved the shorter way (a red darkened for white, a blue of the sky lightened for
     * near-black); one that reads is the cover's as it is; art_dim is 30 % of the cover's own */
    {
        static const struct { uint32_t cover, art, text; } arts[] = {
            {0xFF0000, 0xB60000, 0xFFFFFF}, {0x1E90FF, 0x3BA0FF, 0x111111}, {0x00AA44, 0x20B65C, 0x111111},
            {0xFFD700, 0xFFD700, 0x111111}, {0x5B2A86, 0x5B2A86, 0xFFFFFF},
        };
        theme_t th = {0};
        layout_color_t art = {0}, dim = {0}, text = {0};
        art.role = LCOL_ART; dim.role = LCOL_ART_DIM; text.role = LCOL_ART_TEXT;
        for (size_t i = 0; i < sizeof arts / sizeof arts[0]; i++) {
            layout_set_art(1, arts[i].cover);
            CHECK(layout_rgb(art, &th) == arts[i].art && layout_rgb(text, &th) == arts[i].text);
            CHECK(theme_contrast(layout_rgb(text, &th), layout_rgb(art, &th)) >= 7.0);
            CHECK(layout_rgb(dim, &th) == (((arts[i].cover >> 16 & 255) * 30 / 100) << 16 | ((arts[i].cover >> 8 & 255) * 30 / 100) << 8 |
                                           ((arts[i].cover & 255) * 30 / 100)));
        }
        CHECK(layout_set_art(1, 0x5B2A86) == 0 && layout_set_art(1, 0xFF0000) == 1);   /* (the same: nothing to draw again) */
        th.signal = 0xFF0000;                         /* no cover: the theme's accent, as it is */
        layout_set_art(0, 0);
        CHECK(layout_rgb(art, &th) == 0xFF0000);
    }
    /* [list] cover_radius: the rows' pictures' corners, px or pill; unsaid, the theme's */
    {
        layout_t LR;
        char er[200];
        CHECK(layout_parse(HEAD "[list]\nrows = 4\n", LAYOUT_LIST, &LR, er, sizeof er) == 0 && LR.list.cover_radius == 0);
        CHECK(layout_parse(HEAD "[list]\nrows = 4\ncover_radius = 0\n", LAYOUT_LIST, &LR, er, sizeof er) == 0 && LR.list.cover_radius == 1);
        CHECK(layout_parse(HEAD "[list]\nrows = 4\ncover_radius = 12\n", LAYOUT_LIST, &LR, er, sizeof er) == 0 && LR.list.cover_radius == 13);
        CHECK(layout_parse(HEAD "[list]\nrows = 4\ncover_radius = pill\n", LAYOUT_LIST, &LR, er, sizeof er) == 0 && LR.list.cover_radius == 255);
    }
    return t_result();
}
