/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * The fuzzer's "font" target: a font that ui/fontcov.c's check takes is read
 * by stb_truetype as LVGL's tiny_ttf reads one (from memory, the same calls:
 * metrics, each glyph's box and bitmap, kerning by kern and GPOS), from a
 * buffer of exactly its size, so ASan sees any read the check let through.
 * Compiled on its own (build.sh) with LVGL's stb_truetype_htcw.h.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_HEAP_FACTOR_SIZE_32 50
#define STBTT_HEAP_FACTOR_SIZE_128 20
#define STBTT_HEAP_FACTOR_SIZE_DEFAULT 10
#define STBTT_assert(x) ((void)0)   /* (as on the H2: LVGL is built with NDEBUG) */
#include "stb_truetype_htcw.h"

#include "ui/fontcov.h"

void t_font(const uint8_t *d, size_t n);

void t_font(const uint8_t *d, size_t n)
{
    font_cov_t *c = font_cov_new(d, n);
    if (!c) return;
    uint8_t *f = malloc(n ? n : 1);
    if (!f) { font_cov_free(c); return; }
    memcpy(f, d, n);
    stbtt_fontinfo info;
    if (stbtt_InitFont(&info, f, stbtt_GetFontOffsetForIndex(f, 0))) {
        static const int sizes[] = {12, 24, 60};
        int kern = stbtt_KernTableCheck(&info);
        /* the characters a theme draws first, then the font's own first ones */
        uint32_t cps[48];
        int ncp = 0;
        static const uint32_t usual[] = {'A', 'V', 'a', 'g', '0', ' ', '.', 0xe9, 0x2026, 0x3042, 0xfffd};
        for (size_t i = 0; i < sizeof usual / sizeof usual[0]; i++) cps[ncp++] = usual[i];
        for (uint32_t cp = 0; cp < 0x30000 && ncp < 48; cp = cp < 0x3000 ? cp + 1 : cp + 97)
            if (font_cov_has(c, cp)) cps[ncp++] = cp;
        static unsigned char bmp[256 * 256];
        for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
            float scale = stbtt_ScaleForMappingEmToPixels(&info, (float)sizes[s]);
            int asc, desc, gap;
            stbtt_GetFontVMetrics(&info, &asc, &desc, &gap);
            int prev = 0;
            for (int i = 0; i < ncp; i++) {
                int g = stbtt_FindGlyphIndex(&info, (int)cps[i]);
                int adv, lsb, x1, y1, x2, y2;
                stbtt_GetGlyphHMetrics(&info, g, &adv, &lsb);
                stbtt_GetGlyphBitmapBox(&info, g, scale, scale, &x1, &y1, &x2, &y2);
                /* (tiny_ttf, patches/lvgl/0005: a box to 1024 px a side; here to 256) */
                long long w = (long long)x2 - x1 + 1, h = (long long)y2 - y1 + 1;
                if (w > 0 && h > 0 && w <= 256 && h <= 256)
                    stbtt_MakeGlyphBitmap(&info, bmp, (int)w, (int)h, (int)w, scale, scale, g);
                if (kern) {
                    (void)stbtt_GetGlyphKernAdvance(&info, prev, g);
                    (void)stbtt_GetGlyphKernAdvance(&info, g, 0);
                }
                prev = g;
            }
        }
    }
    free(f);
    font_cov_free(c);
}
