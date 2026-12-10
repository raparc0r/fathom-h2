/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * TrueType fonts for the UI, with coverage-aware glyph lookup.
 *
 * Tag text can contain any character. Each font knows which code points its
 * file covers (from the cmap table), so a missing character goes quietly to
 * the fallback font. Hyphen and dash variants are drawn with a glyph the font
 * has. A character that no font in the chain covers is drawn as an outlined
 * box, never left blank.
 */
#ifndef FATHOM_UI_FONTS_H
#define FATHOM_UI_FONTS_H

#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "ui/fontcov.h"

/* `ttf` must stay valid for the font's lifetime. `fallback` may be NULL.
 * cache: how many glyphs (metrics and pictures) the font keeps drawn, at
 * least 1; a glyph not kept is drawn again when next asked for. */
lv_font_t *ui_font_ttf(const void *ttf, size_t len, int px, const lv_font_t *fallback, int cache);
/* A font ui_font_ttf made, given back (its glyph caches with it); nothing may draw with it any more. */
void ui_font_ttf_free(const lv_font_t *font);
/* Every font's table of character pairs given back (made again as each is next asked): at a change of theme */
void ui_font_pairs_trim(void);
size_t ui_font_pairs_bytes(void);   /* (the checks: what those tables hold now) */
/* (the timing: how often a character and the next were answered from those kept, of all asked) */
void ui_font_pair_stats(unsigned *hits, unsigned *asks);

/* Character packs (ui/glyphpack.h): the characters no built-in font has, drawn
 * beforehand. ui_packs_dir: the folder whose glyphs-*.bin are used (NULL:
 * none); packs open are closed, and the folder is looked in again when a
 * character next needs one. Nothing is opened before that: a library with no
 * such character costs nothing.
 * ui_font_pack: the font to put last in a chain, for text of about px pixels:
 * it has what the packs have, in the cell size nearest to px. Always the same
 * font for the same px; NULL when there is no room for another. */
void             ui_packs_dir(const char *dir);
/* The pack whose characters are used where several packs have the same one
 * (Chinese and Japanese share thousands, each drawing them its own way):
 * "ja", "zh-hans"... as in its file's name, glyphs-ID.bin. "" or NULL: none
 * said, and the packs are asked in their names' order. */
void             ui_packs_first(const char *id);
const lv_font_t *ui_font_pack(int px);
/* Tests: the packs as if nothing of them were in memory and the card took
 * page_delay_ms over each page (ui/glyphpack.h, glyphpack_test); 0, 0: as they are. */
void             ui_packs_test(int forget, int page_delay_ms);
/* ...and what has happened since the start: characters drawn empty (their page
 * not in memory), characters drawn from their cell, and the times the screen
 * was asked to draw again because pages had come. */
void             ui_packs_counts(unsigned *empty, unsigned *drawn, unsigned *redraws);
/* 1 once a character a pack would draw (kana, kanji, Hangul) has been met with no pack
 * that has it: the user may want to be told there are packs. clear: asked
 * again only after the next such character. */
int              ui_packs_wanted(int clear);

/* (code-point coverage of a TrueType/OpenType file: ui/fontcov.h) */

#endif
