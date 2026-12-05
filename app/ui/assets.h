/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Themes and fonts. Built-in themes come from the assets folder (assets/ in the
 * repo, fathom/assets on the H2's card); contributed ones from a themes folder
 * on the card (fathom/themes), each as NAME.theme or a folder NAME/ holding
 * theme.ini and its fonts. Fonts are loaded only when a theme that uses them is
 * shown, and kept for next time (32 MiB of RAM).
 */
#ifndef FATHOM_UI_ASSETS_H
#define FATHOM_UI_ASSETS_H

#include "ui/layout.h"
#include "ui/theme.h"
#include "ui/ui.h"

#define UI_MAX_THEMES 32

/* The theme catalogue: the built-in themes first (Studio Mint, the default,
 * at index 0), then the contributed ones by name. Each has its status and a
 * note (the first warning or the error). user_dir may be NULL. Returns the
 * count, or -1 if not even a built-in theme loads. */
int ui_load_themes(const char *assets_dir, const char *user_dir, theme_t *themes, int max);
/* user_dir's themes read again into themes, after Fathom's own there as ui_load_themes read them
 * (they change only with an update, which starts the player again: not read again). The count in
 * all, or -1 if themes has none of Fathom's own. */
int ui_reload_user_themes(const char *user_dir, theme_t *themes, int max);

/* The theme editor's files in user_dir: t written over `file` (relative to
 * user_dir, as theme_t.file) or, with file "", to a new NAME.theme after its
 * name; the file written goes in saved. Written beside, then moved over, so a
 * power cut leaves the old file or the new one. 0 = written. ui_theme_delete
 * removes a NAME.theme, or a theme with its own folder (file "NAME/theme.ini":
 * the folder and all in it, its pictures, layouts and fonts): 0 = removed. */
int ui_theme_write(const char *user_dir, const theme_t *t, const char *file, char *saved, size_t cap);
int ui_theme_delete(const char *user_dir, const char *file);

/* The fonts for a theme (its own files, or a built-in family). NULL if they
 * can't be loaded. Suitable as ui_hooks_t.fonts. */
const ui_fonts_t *ui_theme_fonts(const theme_t *t);

/* A theme's own header icon (THEME_ICON_*), decoded once; NULL if it has none
 * (or it can't be used): the built-in symbol is drawn instead. Suitable as
 * ui_hooks_t.icon. */
const lv_image_dsc_t *ui_theme_icon(const theme_t *t, int which);

/* A size of a theme's font beside its five text sizes, for a layout that asks
 * for one ("font = 40"); kept for next time, a few at most. NULL if there is
 * no room for another or it can't be made. Suitable as ui_hooks_t.font_px. */
const lv_font_t *ui_theme_font_px(const theme_t *t, int px, int face);   /* face: LFACE_* ([font] extra or not) */

/* A picture's RGBA pixels (w x h) dithered for the panel's 16 bits: an ordered pattern under one
 * of its steps, so gradients don't band; colours it shows exactly stay exactly so, and so do the
 * n colours in keep (0xRRGGBB: the theme's, which Fathom draws undithered beside the picture). */
void ui_dither_565(uint8_t *rgba, int w, int h, const uint32_t *keep, int n);
/* A picture of a theme's own, for its layouts: a PNG in its folder, no larger
 * than the screen, read once. Only one theme's pictures are kept: asking for
 * another theme's gives the first's memory back (nothing may still draw them).
 * NULL if it can't be read or the theme's pictures would take more than
 * LAYOUT_PICTURE_BUDGET. Suitable as ui_hooks_t.picture. */
const lv_image_dsc_t *ui_theme_picture(const theme_t *t, const char *file);
/* A theme's preview for the theme list ([theme] preview: a PNG of at most 160 x 120 in its folder), read when
 * asked for and kept until another is (one at a time, outside the pictures' budget); t NULL lets it go. NULL if
 * the theme has none or it can't be shown. Suitable as ui_hooks_t.preview. */
const lv_image_dsc_t *ui_theme_preview(const theme_t *t);

/* The theme t is the one in use now, its screens made again: what another
 * theme had of its own (its pictures, the fonts at its layouts' own sizes) is
 * given back: every size t didn't ask for (ui_theme_font_px) since it was
 * last applied. A theme with no pictures never asked for any, and the last
 * one's stayed; and the fonts filled their few places for good, the next
 * theme's sizes falling back to its nearest one. Suitable as
 * ui_hooks_t.theme_applied. */
void ui_theme_applied(const theme_t *t);
/* (tests) How many fonts at a layout's own sizes are kept now */
int ui_theme_px_fonts(void);

/* The boot logo (logo.png in the assets folder, 320x240), decoded; NULL if
 * it's missing. ui_logo_release() frees it once nothing draws it. */
const lv_image_dsc_t *ui_logo(void);
void ui_logo_release(void);

#endif
