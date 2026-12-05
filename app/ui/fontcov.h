/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Code-point coverage of a TrueType/OpenType file (its cmap), without LVGL. */
#ifndef FATHOM_UI_FONTCOV_H
#define FATHOM_UI_FONTCOV_H

#include <stddef.h>
#include <stdint.h>

typedef struct font_cov font_cov_t;
font_cov_t *font_cov_new(const void *ttf, size_t len);   /* NULL if no usable cmap */
int         font_cov_has(const font_cov_t *c, uint32_t cp);
void        font_cov_free(font_cov_t *c);

#endif
