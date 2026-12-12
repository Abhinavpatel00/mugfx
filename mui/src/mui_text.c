/* mui_text.c -- font registry, Latin shaping, glyph raster cache, measure.
 *
 * FreeType is an implementation detail behind MuiFontSlot.face. Shape runs
 * cache advances in DP (nominal 1x); glyph locations cache the rasterized
 * bitmap at an explicit size_px. v1 shapes Latin with kerning; BiDi/script
 * shaping (HarfBuzz/FriBidi) is the documented phase-2 upgrade behind
 * MUI_WITH_SHAPING. Workers are not started in v1 (cfg.text_workers = 0).
 */
#include "internal/mui_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MUI_WITH_SHAPING
#define MUI_WITH_SHAPING 1
#endif

/* kb_text_shape (Unicode segmentation + OpenType shaping, HarfBuzz-like)
 * plus stb_truetype (glyph rasterization): the lightweight backend used
 * when FreeType is unavailable (e.g. Android NDK). Both are vendored
 * single headers under third_party/kb (zlib / public-domain licenses).
 * kb shapes, stb_truetype rasterizes; mui keeps its own atlas/layout. */
#ifndef MUI_WITH_KB
#define MUI_WITH_KB (!MUI_WITH_SHAPING)
#endif

#if MUI_WITH_KB && !MUI_WITH_SHAPING
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wstrict-prototypes"
#pragma GCC diagnostic ignored "-Wmissing-prototypes"
#pragma GCC diagnostic ignored "-Wpointer-sign"
#pragma GCC diagnostic ignored "-Wold-style-definition"
#pragma GCC diagnostic ignored "-Wdeclaration-after-statement"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#define KB_TEXT_SHAPE_IMPLEMENTATION
#include "kb_text_shape.h"
#pragma GCC diagnostic pop
#endif

static MuiTextState *T(MuiCtx *ui) { return &ui->text; }

#if MUI_WITH_SHAPING
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H

static FT_Library g_ft;
static bool       g_ft_ok;

static void ft_boot(void) {
    if (g_ft_ok) return;
    if (FT_Init_FreeType(&g_ft) != 0) {
        fprintf(stderr, "mui: FreeType init failed\n");
        abort();
    }
    g_ft_ok = true;
}

static bool face_has_wght(FT_Face face) {
    if (!face || !FT_HAS_MULTIPLE_MASTERS(face)) return false;
    FT_MM_Var *mm = NULL;
    if (FT_Get_MM_Var(face, &mm) != 0 || !mm) return false;
    bool has = false;
    for (FT_UInt i = 0; i < mm->num_axis; ++i) {
        if (mm->axis[i].tag == FT_MAKE_TAG('w', 'g', 'h', 't')) {
            has = true;
            break;
        }
    }
    FT_Done_MM_Var(g_ft, mm);
    return has;
}

static void face_apply_weight(FT_Face face, uint16_t weight) {
    if (!face || !FT_HAS_MULTIPLE_MASTERS(face)) return;
    FT_MM_Var *mm = NULL;
    if (FT_Get_MM_Var(face, &mm) != 0 || !mm) return;
    FT_Fixed coords[16];
    FT_UInt n = mm->num_axis < 16 ? mm->num_axis : 16;
    float w = weight ? (float)weight : 400.0f;
    for (FT_UInt i = 0; i < n; ++i) {
        coords[i] = mm->axis[i].def;
        if (mm->axis[i].tag == FT_MAKE_TAG('w', 'g', 'h', 't')) {
            FT_Fixed fw = (FT_Fixed)(w * 65536.0f);
            if (fw < mm->axis[i].minimum) fw = mm->axis[i].minimum;
            if (fw > mm->axis[i].maximum) fw = mm->axis[i].maximum;
            coords[i] = fw;
        }
    }
    FT_Set_Var_Design_Coordinates(face, n, coords);
    FT_Done_MM_Var(g_ft, mm);
}
#else
/* Built-in 5x7 printable ASCII fallback (0x20..0x7E, 5 bits/row MSB-left) */
static const uint8_t kAscii5x7[95][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, {0x04,0x04,0x04,0x04,0x00,0x04,0x00},
    {0x0A,0x0A,0x00,0x00,0x00,0x00,0x00}, {0x0A,0x1F,0x0A,0x1F,0x0A,0x00,0x00},
    {0x04,0x0F,0x14,0x0E,0x05,0x1E,0x04}, {0x18,0x19,0x02,0x04,0x08,0x13,0x03},
    {0x0C,0x12,0x14,0x08,0x15,0x12,0x0D}, {0x04,0x04,0x00,0x00,0x00,0x00,0x00},
    {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, {0x08,0x04,0x02,0x02,0x02,0x04,0x08},
    {0x00,0x04,0x15,0x0E,0x15,0x04,0x00}, {0x00,0x04,0x04,0x1F,0x04,0x04,0x00},
    {0x00,0x00,0x00,0x00,0x04,0x04,0x08}, {0x00,0x00,0x00,0x1F,0x00,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x04,0x00}, {0x01,0x02,0x02,0x04,0x08,0x08,0x10},
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
    {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, {0x1F,0x02,0x04,0x06,0x01,0x11,0x0E},
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
    {0x00,0x04,0x00,0x00,0x04,0x00,0x00}, {0x00,0x04,0x00,0x00,0x04,0x04,0x08},
    {0x02,0x04,0x08,0x10,0x08,0x04,0x02}, {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00},
    {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, {0x0E,0x11,0x01,0x02,0x04,0x00,0x04},
    {0x0E,0x11,0x17,0x15,0x17,0x10,0x0E}, {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11},
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E},
    {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F},
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F},
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E},
    {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, {0x11,0x12,0x14,0x18,0x14,0x12,0x11},
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, {0x11,0x1B,0x15,0x15,0x11,0x11,0x11},
    {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E},
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D},
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E},
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, {0x11,0x11,0x11,0x11,0x11,0x11,0x0E},
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, {0x11,0x11,0x11,0x15,0x15,0x1B,0x11},
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, {0x11,0x11,0x0A,0x04,0x04,0x04,0x04},
    {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E},
    {0x10,0x08,0x08,0x04,0x02,0x02,0x01}, {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E},
    {0x04,0x0A,0x11,0x00,0x00,0x00,0x00}, {0x00,0x00,0x00,0x00,0x00,0x00,0x1F},
    {0x08,0x04,0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x0E,0x01,0x0F,0x11,0x0F},
    {0x10,0x10,0x1E,0x11,0x11,0x11,0x1E}, {0x00,0x00,0x0E,0x11,0x10,0x11,0x0E},
    {0x01,0x01,0x0F,0x11,0x11,0x11,0x0F}, {0x00,0x00,0x0E,0x11,0x1F,0x10,0x0E},
    {0x06,0x08,0x1E,0x08,0x08,0x08,0x08}, {0x00,0x00,0x0F,0x11,0x0F,0x01,0x0E},
    {0x10,0x10,0x1E,0x11,0x11,0x11,0x11}, {0x04,0x00,0x0C,0x04,0x04,0x04,0x0E},
    {0x02,0x00,0x06,0x02,0x02,0x12,0x0C}, {0x10,0x10,0x12,0x14,0x18,0x14,0x12},
    {0x0C,0x04,0x04,0x04,0x04,0x04,0x0E}, {0x00,0x00,0x1A,0x15,0x15,0x15,0x11},
    {0x00,0x00,0x1E,0x11,0x11,0x11,0x11}, {0x00,0x00,0x0E,0x11,0x11,0x11,0x0E},
    {0x00,0x00,0x1E,0x11,0x1E,0x10,0x10}, {0x00,0x00,0x0F,0x11,0x0F,0x01,0x01},
    {0x00,0x00,0x16,0x19,0x10,0x10,0x10}, {0x00,0x00,0x0F,0x10,0x0E,0x01,0x1E},
    {0x08,0x08,0x1E,0x08,0x08,0x09,0x06}, {0x00,0x00,0x11,0x11,0x11,0x13,0x0D},
    {0x00,0x00,0x11,0x11,0x11,0x0A,0x04}, {0x00,0x00,0x11,0x11,0x15,0x15,0x0A},
    {0x00,0x00,0x11,0x0A,0x04,0x0A,0x11}, {0x00,0x00,0x11,0x11,0x0F,0x01,0x0E},
    {0x00,0x00,0x1F,0x02,0x04,0x08,0x1F}, {0x02,0x04,0x04,0x08,0x04,0x04,0x02},
    {0x04,0x04,0x04,0x04,0x04,0x04,0x04}, {0x08,0x04,0x04,0x02,0x04,0x04,0x08},
    {0x00,0x00,0x08,0x15,0x02,0x00,0x00},
};
#endif

/* ------------------------------------------------------------- fonts --- */

static MuiFontSlot *font_slot(MuiCtx *ui, MuiFontId id) {
    if (id == MUI_FONT_NONE || id >= ui->cfg.max_fonts) return NULL;
    MuiFontSlot *f = &T(ui)->fonts[id];
    return (f->gen & 1) ? f : NULL;
}

MuiFontId mui_font_add(MuiCtx *ui, const void *bytes, size_t len) {
#if MUI_WITH_SHAPING
    ft_boot();
    MuiTextState *t = T(ui);
    /* ids count up; slots freed by mui_font_remove are NOT reused (v1:
     * fonts load at startup, removal is rare) */
    for (uint16_t id = 1; id < ui->cfg.max_fonts; ++id) {
        MuiFontSlot *f = &t->fonts[id];
        if (f->gen) continue;
        void *copy = malloc(len);
        if (!copy) { fprintf(stderr, "mui: font copy\n"); abort(); }
        memcpy(copy, bytes, len);
        FT_Face face = NULL;
        if (FT_New_Memory_Face(g_ft, (const FT_Byte *)copy, (FT_Long)len, 0,
                               &face) != 0 ||
            !face) {
            fprintf(stderr, "mui: not a font (%zu bytes)\n", len);
            free(copy);
            return MUI_FONT_NONE;
        }
        f->face = face;
        f->bytes = copy;
        f->len = len;
        f->units_per_em = (uint16_t)face->units_per_EM;
        f->has_kerning = FT_HAS_KERNING(face) ? 1 : 0;
        f->is_color = 0;
        f->is_var = face_has_wght(face) ? 1 : 0;
        f->gen = (t->font_gen_base + (uint32_t)id) * 2 + 1; /* odd = live */
        if (t->font_gen_base + id >= 0x7FFF) t->font_gen_base += 0x8000;
        if (!t->default_font) t->default_font = id;
        return id;
    }
    fprintf(stderr, "mui: font slots exhausted\n");
    return MUI_FONT_NONE;
#elif MUI_WITH_KB
    MuiTextState *t = T(ui);
    for (uint16_t id = 1; id < ui->cfg.max_fonts; ++id) {
        MuiFontSlot *f = &t->fonts[id];
        if (f->gen) continue;
        void *copy = NULL;
        stbtt_fontinfo *info = NULL;
        uint32_t upem = 1000;
        if (bytes && len) {
            copy = malloc(len);
            if (!copy) { fprintf(stderr, "mui: font copy\n"); abort(); }
            memcpy(copy, bytes, len);
            info = (stbtt_fontinfo *)calloc(1, sizeof *info);
            if (!info) { fprintf(stderr, "mui: font info\n"); abort(); }
            int off = stbtt_GetFontOffsetForIndex((const unsigned char *)copy, 0);
            if (off < 0 || !stbtt_InitFont(info, (const unsigned char *)copy, off)) {
                fprintf(stderr, "mui: not a font (%zu bytes)\n", len);
                free(info);
                free(copy);
                return MUI_FONT_NONE;
            }
            /* true unitsPerEm from the head table (unitsPerEm is NOT
             * ascent-descent, which ScaleForPixelHeight would give) */
            {
                const unsigned char *head = info->data + info->head;
                upem = ((uint32_t)head[18] << 8) | (uint32_t)head[19];
            }
            if (!upem) upem = 1000;
        }
        f->face = info;
        f->bytes = copy;
        f->len = len;
        f->units_per_em = (uint16_t)upem;
        f->has_kerning = 1;
        f->is_color = 0;
        f->is_var = 0;
        f->gen = (t->font_gen_base + (uint32_t)id) * 2 + 1;
        if (t->font_gen_base + id >= 0x7FFF) t->font_gen_base += 0x8000;
        if (!t->default_font) t->default_font = id;
        return id;
    }
    fprintf(stderr, "mui: font slots exhausted\n");
    return MUI_FONT_NONE;
#else
    (void)bytes; (void)len;
    MuiTextState *t = T(ui);
    for (uint16_t id = 1; id < ui->cfg.max_fonts; ++id) {
        MuiFontSlot *f = &t->fonts[id];
        if (f->gen) continue;
        f->units_per_em = 1000;
        f->gen = (t->font_gen_base + (uint32_t)id) * 2 + 1;
        if (!t->default_font) t->default_font = id;
        return id;
    }
    return MUI_FONT_NONE;
#endif
}

MuiFontId mui_font_add_file(MuiCtx *ui, const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { fprintf(stderr, "mui: cannot open font %s\n", path); abort(); }
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (n <= 0) { fclose(fp); fprintf(stderr, "mui: empty font %s\n", path); abort(); }
    void *buf = malloc((size_t)n);
    if (!buf) { fclose(fp); abort(); }
    if (fread(buf, 1, (size_t)n, fp) != (size_t)n) {
        fclose(fp); free(buf);
        fprintf(stderr, "mui: short read %s\n", path); abort();
    }
    fclose(fp);
    MuiFontId id = mui_font_add(ui, buf, (size_t)n);
    free(buf);
    return id;
}

void mui_font_add_fallback(MuiCtx *ui, MuiFontId font) {
    MuiTextState *t = T(ui);
    if (!font_slot(ui, font)) return;
    if (t->fallback_count >= MUI_MAX_FONT_FALLBACK) return;
    t->fallback[t->fallback_count++] = font;
}

void mui_font_remove(MuiCtx *ui, MuiFontId font) {
    MuiFontSlot *f = font_slot(ui, font);
    if (!f) return;
    mui_text_purge_font(ui, font);
#if MUI_WITH_SHAPING
    if (f->face) FT_Done_Face((FT_Face)f->face);
#elif MUI_WITH_KB
    free(f->face); /* stbtt_fontinfo; its data pointer is f->bytes, freed below */
#endif
    free((void *)f->bytes);
    memset(f, 0, sizeof *f);
    f->gen = 0;                          /* even = dead; id never reused */
    if (T(ui)->default_font == font) T(ui)->default_font = MUI_FONT_NONE;
}

void mui_font_set_default(MuiCtx *ui, MuiFontId font) {
    if (font_slot(ui, font)) T(ui)->default_font = font;
}

void mui_font_set_bold(MuiCtx *ui, MuiFontId font) {
    if (font_slot(ui, font)) T(ui)->bold_font = font;
}

/* -------------------------------------------------------- shape cache --- */

static uint64_t fnv64(const void *data, size_t n, uint64_t h) {
    const uint8_t *b = (const uint8_t *)data;
    for (size_t i = 0; i < n; ++i) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h;
}

static uint32_t run_hash(uint64_t key, uint32_t cap) {
    return (uint32_t)((key ^ (key >> 32)) * 0x9E3779B1u) & (cap - 1);
}

static void run_evict_one(MuiCtx *ui) {
    MuiTextState *t = T(ui);
    uint32_t best = UINT32_MAX, best_i = 0;
    for (uint32_t i = 0; i < ui->cfg.shape_cache_size; ++i) {
        if (t->runs[i].key && t->runs[i].lru < best) {
            best = t->runs[i].lru;
            best_i = i;
        }
    }
    if (best_i || t->runs[0].key) {
        free(t->runs[best_i].glyphs);
        memset(&t->runs[best_i], 0, sizeof(MuiShapedRun));
    }
}

/* Monospace 5x7 fallback shaping (no usable TTF): fixed 0.6em advance. */
static void shape_face_mono(uint16_t font_id, float size_dp, const char *span,
                            uint32_t len, MuiShapedRun *run) {
    float adv = size_dp * 0.6f;
    float pen = 0;
    for (uint32_t i = 0; i < len; ++i) {
        if (run->glyph_count >= run->glyph_cap) break;
        uint8_t ch = (uint8_t)span[i];
        MuiShapedGlyph *g = &run->glyphs[run->glyph_count++];
        if (ch == '\n') {
            memset(g, 0, sizeof *g);
            g->x = pen;
            g->font_id = font_id;
            pen = 0;
            continue;
        }
        uint32_t cp = (ch >= 0x20 && ch <= 0x7E) ? ch : '?';
        memset(g, 0, sizeof *g);
        g->glyph = cp;
        g->x = pen;
        g->advance = adv;
        g->cluster = (uint16_t)i;
        g->font_id = font_id;
        g->is_space = (ch == ' ' || ch == '\t') ? 1 : 0;
        pen += adv;
    }
    run->width = pen;
}

/* shape one font face into a fresh run (Latin: per-char index + kerning) */
static void shape_face(MuiCtx *ui, uint16_t font_id, MuiFontSlot *f,
                       float size_dp, uint16_t weight, const char *span,
                       uint32_t len, MuiShapedRun *run) {
    run->glyphs = calloc(len + 1, sizeof(MuiShapedGlyph));
    if (!run->glyphs) abort();
    run->glyph_cap = len + 1;
    run->glyph_count = 0;
    run->width = 0;
    run->font = font_id;
    run->weight = weight ? weight : 400;
    run->size_dp = size_dp;

#if MUI_WITH_SHAPING
    /* If primary font is static and weight >= 600, use bold_font when set. */
    if (!f->is_var && run->weight >= 600 && T(ui)->bold_font &&
        font_id == T(ui)->default_font) {
        MuiFontSlot *bf = font_slot(ui, T(ui)->bold_font);
        if (bf) { f = bf; font_id = T(ui)->bold_font; }
    }
    FT_Face base_face = (FT_Face)f->face;
    if (f->is_var) face_apply_weight(base_face, run->weight);

    float pen = 0;
    uint32_t prev = 0;
    uint16_t prev_font = 0;
    uint32_t i = 0;
    while (i < len) {
        uint32_t cp = (uint8_t)span[i];
        uint32_t adv_bytes = 1;
        if (cp >= 0x80) {               /* UTF-8 decode */
            if ((cp & 0xE0) == 0xC0 && i + 1 < len) {
                cp = ((cp & 0x1Fu) << 6) | (span[i + 1] & 0x3Fu);
                adv_bytes = 2;
            } else if ((cp & 0xF0) == 0xE0 && i + 2 < len) {
                cp = ((cp & 0x0Fu) << 12) | ((span[i + 1] & 0x3Fu) << 6) |
                     (span[i + 2] & 0x3Fu);
                adv_bytes = 3;
            } else if ((cp & 0xF8) == 0xF0 && i + 3 < len) {
                cp = ((cp & 0x07u) << 18) | ((span[i + 1] & 0x3Fu) << 12) |
                     ((span[i + 2] & 0x3Fu) << 6) | (span[i + 3] & 0x3Fu);
                adv_bytes = 4;
            } else { cp = 0xFFFD; }
        }
        if (cp == '\n') {
            MuiShapedGlyph *g = &run->glyphs[run->glyph_count++];
            g->glyph = 0;
            g->x = pen;
            g->y = 0;
            g->advance = 0;
            g->cluster = (uint16_t)i;
            g->font_id = font_id;
            g->is_space = 0;
            pen = 0;
            prev = 0;
            prev_font = 0;
            i += adv_bytes;
            continue;
        }
        MuiFontSlot *gf = f;
        uint16_t gfont = font_id;
        FT_Face face = base_face;
        uint32_t gid = FT_Get_Char_Index(face, cp);
        if (!gid) {
            for (uint8_t fb = 0; fb < T(ui)->fallback_count; ++fb) {
                uint16_t fbid = T(ui)->fallback[fb];
                MuiFontSlot *f2 = font_slot(ui, fbid);
                if (!f2) continue;
                uint32_t g2 = FT_Get_Char_Index((FT_Face)f2->face, cp);
                if (g2) {
                    gid = g2;
                    gf = f2;
                    gfont = fbid;
                    face = (FT_Face)f2->face;
                    if (gf->is_var) face_apply_weight(face, run->weight);
                    break;
                }
            }
        }
        if (FT_Load_Glyph(face, gid, FT_LOAD_NO_SCALE) != 0) gid = 0;

        float upem = gf->units_per_em ? (float)gf->units_per_em : 1000.0f;
        float scale = size_dp / upem;
        if (prev && prev_font == gfont && gf->has_kerning) {
            FT_Vector kv;
            FT_Get_Kerning(face, prev, gid, FT_KERNING_UNSCALED, &kv);
            pen += (float)kv.x * scale;
        }
        MuiShapedGlyph *g = &run->glyphs[run->glyph_count++];
        g->glyph = gid;
        g->x = pen;
        g->y = 0;
        g->advance = (float)face->glyph->metrics.horiAdvance * scale;
        g->cluster = (uint16_t)i;
        g->font_id = gfont;
        g->is_space = (cp == ' ' || cp == '\t') ? 1 : 0;
        pen += g->advance;
        prev = gid;
        prev_font = gfont;
        i += adv_bytes;
    }
    run->width = pen;
#elif MUI_WITH_KB
    if (!f->face) {
        shape_face_mono(font_id, size_dp, span, len, run);
    } else {
        MuiFontSlot *sf = f;
        uint16_t sfid = font_id;
        if (weight >= 600 && T(ui)->bold_font && font_id == T(ui)->default_font) {
            MuiFontSlot *bf = font_slot(ui, T(ui)->bold_font);
            if (bf && bf->face) { sf = bf; sfid = T(ui)->bold_font; }
        }
        bool shaped = false;
        kbts_shape_context *ctx = kbts_CreateShapeContext(0, 0);
        if (ctx) {
            kbts_font *primary = kbts_ShapePushFontFromMemory(
                ctx, (void *)sf->bytes, (int)sf->len, 0);
            if (primary) {
                primary->UserData = (void *)(uintptr_t)sfid;
                for (uint8_t fb = 0; fb < T(ui)->fallback_count; ++fb) {
                    uint16_t fbid = T(ui)->fallback[fb];
                    MuiFontSlot *f2 = font_slot(ui, fbid);
                    if (!f2 || !f2->face || f2 == sf) continue;
                    kbts_font *kbf = kbts_ShapePushFontFromMemory(
                        ctx, (void *)f2->bytes, (int)f2->len, 0);
                    if (kbf) kbf->UserData = (void *)(uintptr_t)fbid;
                }
                kbts_ShapeBegin(ctx, KBTS_DIRECTION_DONT_KNOW,
                                KBTS_LANGUAGE_DONT_KNOW);
                kbts_ShapeUtf8(ctx, span, (int)len,
                               KBTS_USER_ID_GENERATION_MODE_CODEPOINT_INDEX);
                kbts_ShapeEnd(ctx);
                float pen = 0.0f, line_w = 0.0f;
                kbts_run Run;
                while (kbts_ShapeRun(ctx, &Run)) {
                    if (Run.Flags & KBTS_BREAK_FLAG_LINE_HARD) {
                        if (run->glyph_count < run->glyph_cap) {
                            MuiShapedGlyph *g = &run->glyphs[run->glyph_count++];
                            memset(g, 0, sizeof *g);
                            g->x = pen;
                            g->font_id = sfid;
                        }
                        if (line_w > run->width) run->width = line_w;
                        pen = 0.0f;
                        line_w = 0.0f;
                    }
                    kbts_glyph *Glyph;
                    while (kbts_GlyphIteratorNext(&Run.Glyphs, &Glyph)) {
                        if (run->glyph_count >= run->glyph_cap) break;
                        uint16_t gfid = sfid;
                        if (Run.Font && Run.Font->UserData)
                            gfid = (uint16_t)(uintptr_t)Run.Font->UserData;
                        MuiFontSlot *gf = font_slot(ui, gfid);
                        float upem = (gf && gf->units_per_em)
                                         ? (float)gf->units_per_em : 1000.0f;
                        float sc = size_dp / upem;
                        MuiShapedGlyph *g = &run->glyphs[run->glyph_count++];
                        memset(g, 0, sizeof *g);
                        g->glyph = Glyph->Id;
                        g->x = pen;
                        g->y = 0;
                        g->advance = (float)Glyph->AdvanceX * sc;
                        g->cluster = (uint16_t)Glyph->UserIdOrCodepointIndex;
                        g->font_id = gfid;
                        g->is_space = (Glyph->Codepoint == ' ' ||
                                       Glyph->Codepoint == '\t') ? 1 : 0;
                        pen += g->advance;
                        if (pen > line_w) line_w = pen;
                    }
                }
                if (line_w > run->width) run->width = line_w;
                shaped = run->glyph_count > 0;
            }
            kbts_DestroyShapeContext(ctx);
        }
        if (!shaped) {
            run->glyph_count = 0;
            run->width = 0;
            shape_face_mono(font_id, size_dp, span, len, run);
        }
    }
#else
    shape_face_mono(font_id, size_dp, span, len, run);
#endif
}

static void ensure_default_font(MuiCtx *ui) {
    MuiTextState *t = T(ui);
    if (t->default_font) return;
#if MUI_WITH_SHAPING || MUI_WITH_KB
    static const char *const kPaths[] = {
        "/system/fonts/Roboto-Regular.ttf",
        "/system/fonts/RobotoFlex-Regular.ttf",
        "/system/fonts/DroidSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
    };
    for (size_t i = 0; i < sizeof kPaths / sizeof kPaths[0]; ++i) {
        FILE *fp = fopen(kPaths[i], "rb");
        if (!fp) continue;
        fclose(fp);
        if (mui_font_add_file(ui, kPaths[i])) break;
    }
    if (t->default_font && !t->bold_font) {
        static const char *const kBoldPaths[] = {
            "/system/fonts/Roboto-Bold.ttf",
        "/system/fonts/DroidSans-Bold.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/noto/NotoSans-Bold.ttf",
        };
        for (size_t i = 0; i < sizeof kBoldPaths / sizeof kBoldPaths[0]; ++i) {
            FILE *fp = fopen(kBoldPaths[i], "rb");
            if (!fp) continue;
            fclose(fp);
            MuiFontId bid = mui_font_add_file(ui, kBoldPaths[i]);
            if (bid) { t->bold_font = bid; break; }
        }
    }
#else
    mui_font_add(ui, NULL, 0);
#endif
}

const MuiShapedRun *mui_text_shape(MuiCtx *ui, uint16_t font, float size_dp,
                                   uint16_t weight, const char *span,
                                   uint32_t len, uint32_t str_gen) {
    if (!span || !len) return NULL;
    MuiTextState *t = T(ui);
    if (!t->fonts) return NULL;
    if (!font && !t->default_font) ensure_default_font(ui);
    uint16_t fid = font ? font : t->default_font;
    MuiFontSlot *f = font_slot(ui, fid);
    if (!f) return NULL;
    uint16_t w = weight ? weight : 400;

    /* key: content + parameters (str_gen participates so pool edits that
     * alias bytes are still distinguished) */
    uint64_t key = 1469598103934665603ull;
    key = fnv64(span, len, key);
    uint32_t head[4] = { fid, (uint32_t)(size_dp * 4.0f), w, str_gen };
    key = fnv64(head, sizeof head, key);
    if (!key) key = 1;

    uint32_t cap = ui->cfg.shape_cache_size;
    uint32_t i = run_hash(key, cap);
    for (;;) {
        MuiShapedRun *r = &t->runs[i];
        if (r->key == key) {
            r->lru = ++t->lru_clock;
            return r;
        }
        if (!r->key) break;
        i = (i + 1) & (cap - 1);
    }
    /* insert: evict if the table is crowded */
    uint32_t live = 0;
    for (uint32_t j = 0; j < cap; ++j)
        if (t->runs[j].key) live++;
    while (live * 4 >= cap * 3) {
        run_evict_one(ui);
        live--;
    }
    /* re-probe after possible eviction */
    i = run_hash(key, cap);
    while (t->runs[i].key) i = (i + 1) & (cap - 1);

    MuiShapedRun *r = &t->runs[i];
    memset(r, 0, sizeof *r);
    r->key = key;
    r->str_gen = str_gen;
    r->lru = ++t->lru_clock;
    shape_face(ui, fid, f, size_dp, w, span, len, r);
    return r;
}

/* --------------------------------------------------------- glyph cache --- */

static uint32_t glyph_hash(const MuiGlyphKey *k, uint32_t cap) {
    uint32_t h = (k->font * 31u + k->glyph) * 2654435761u;
    h ^= k->size_px * 0x9E3779B1u;
    h ^= k->weight * 0x85EBCA77u;
    return h & (cap - 1);
}

#if !MUI_WITH_SHAPING
/* Rasterize one 5x7 fallback glyph into an atlas page. False = alloc fail. */
static bool glyph_blit_5x7(MuiCtx *ui, MuiGlyphLoc *loc, uint32_t gid,
                           float size_px) {
    uint16_t gx = 0, gy = 0;
    uint32_t idx = (gid >= 0x20 && gid <= 0x7E) ? (gid - 0x20) : ('?' - 0x20);
    uint32_t mult = (uint32_t)(size_px / 8.0f);
    if (mult < 1) mult = 1;
    if (mult > 8) mult = 8;
    loc->w = (uint8_t)(5 * mult);
    loc->h = (uint8_t)(7 * mult);
    loc->bearing_x = 0;
    loc->bearing_y = (int16_t)loc->h;
    loc->advance = size_px * 0.6f;
    if (gid != 0x20) {
        uint32_t page = mui_atlas_alloc(ui, 0, loc->w, loc->h, &gx, &gy);
        if (page == UINT32_MAX) return false;
        MuiAtlasPage *pg = &ui->render.pages[page];
        for (uint32_t y = 0; y < loc->h; ++y) {
            uint8_t row = kAscii5x7[idx][y / mult];
            uint8_t *dst = pg->cpu + (size_t)(gy + y) * pg->size + gx;
            for (uint32_t x = 0; x < loc->w; ++x)
                dst[x] = (row & (1u << (4 - (x / mult)))) ? 255 : 0;
        }
        pg->dirty = 1;
        loc->page = (uint16_t)page;
        loc->x = gx; loc->y = gy;
        loc->u0 = (float)gx / (float)pg->size;
        loc->v0 = (float)gy / (float)pg->size;
        loc->u1 = (float)(gx + loc->w) / (float)pg->size;
        loc->v1 = (float)(gy + loc->h) / (float)pg->size;
    } else {
        loc->w = loc->h = 0;
    }
    return true;
}
#endif

const MuiGlyphLoc *mui_text_glyph(MuiCtx *ui, const MuiShapedRun *run,
                                  uint32_t glyph_index, float size_px) {
    if (!run || glyph_index >= run->glyph_count) return NULL;
    MuiTextState *t = T(ui);
    if (!t->fonts) return NULL;
#if MUI_WITH_SHAPING
    if (!g_ft_ok) return NULL;
#endif

    const MuiShapedGlyph *sg = &run->glyphs[glyph_index];
    uint32_t gid = sg->glyph;
    if (!gid) return NULL;              /* newline / notdef handled by caller */

    uint16_t fid = sg->font_id ? sg->font_id : (run->font ? run->font : t->default_font);
    MuiFontSlot *f = font_slot(ui, fid);
    if (!f) return NULL;
    uint16_t weight = f->is_var ? (run->weight ? run->weight : 400) : 400;

    MuiGlyphKey key = { fid, gid, (uint16_t)(size_px + 0.5f), weight };

    uint32_t cap = ui->cfg.shape_cache_size;
    uint32_t i = glyph_hash(&key, cap);
    for (;;) {
        MuiGlyphKey *k = &t->glyph_keys[i];
        if (k->glyph == key.glyph && k->size_px == key.size_px &&
            k->font == key.font && k->weight == key.weight && k->glyph) {
            ui->stats.glyph_hits++;
            return &t->glyph_locs[i];
        }
        if (!k->glyph) break;
        i = (i + 1) & (cap - 1);
    }
    ui->stats.glyph_misses++;

    uint16_t gx = 0, gy = 0;
    MuiGlyphLoc loc;
    memset(&loc, 0, sizeof loc);

#if MUI_WITH_SHAPING
    FT_Face face = (FT_Face)f->face;
    if (f->is_var) face_apply_weight(face, weight);

    float px = size_px < 1 ? 1 : size_px;
    if (FT_Set_Pixel_Sizes(face, 0, (FT_UInt)(px + 0.5f)) != 0) return NULL;
    if (FT_Load_Glyph(face, gid, FT_LOAD_RENDER) != 0) return NULL;
    FT_GlyphSlot slot = face->glyph;
    FT_Bitmap *bm = &slot->bitmap;

    uint32_t gw = bm->width, gh = bm->rows;
    loc.w = (uint8_t)(gw > 255 ? 255 : gw);
    loc.h = (uint8_t)(gh > 255 ? 255 : gh);
    loc.bearing_x = (int16_t)slot->bitmap_left;
    loc.bearing_y = (int16_t)slot->bitmap_top;
    loc.advance = (float)slot->metrics.horiAdvance / 64.0f;
    if (gw && gh) {
        uint32_t page = mui_atlas_alloc(ui, 0, loc.w, loc.h, &gx, &gy);
        if (page == UINT32_MAX) return NULL;
        MuiAtlasPage *pg = &ui->render.pages[page];
        for (uint32_t y = 0; y < loc.h; ++y) {
            const uint8_t *src =
                bm->buffer +
                (bm->pitch >= 0 ? (int)y * bm->pitch
                                : (int)(bm->rows - 1 - y) * -bm->pitch);
            memcpy(pg->cpu + (size_t)(gy + y) * pg->size + gx, src, loc.w);
        }
        pg->dirty = 1;
        loc.page = (uint16_t)page;
        loc.x = gx; loc.y = gy;
        loc.u0 = (float)gx / (float)pg->size;
        loc.v0 = (float)gy / (float)pg->size;
        loc.u1 = (float)(gx + loc.w) / (float)pg->size;
        loc.v1 = (float)(gy + loc.h) / (float)pg->size;
    }
#elif MUI_WITH_KB
    if (f->face) {
        /* stb_truetype rasterization (antialiased grayscale) */
        stbtt_fontinfo *info = (stbtt_fontinfo *)f->face;
        float px = size_px < 1 ? 1 : size_px;
        float upem = f->units_per_em ? (float)f->units_per_em : 1000.0f;
        float scale = px / upem;
        int gw = 0, gh = 0, xoff = 0, yoff = 0;
        unsigned char *bmp = stbtt_GetGlyphBitmap(info, scale, scale,
                                                  (int)gid, &gw, &gh,
                                                  &xoff, &yoff);
        int adv = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(info, (int)gid, &adv, &lsb);
        loc.advance = (float)adv * scale;
        loc.bearing_x = (int16_t)xoff;
        loc.bearing_y = (int16_t)(-yoff);
        if (bmp && gw > 0 && gh > 0) {
            if (gw > 255 || gh > 255) { free(bmp); return NULL; }
            loc.w = (uint8_t)gw;
            loc.h = (uint8_t)gh;
            uint32_t page = mui_atlas_alloc(ui, 0, loc.w, loc.h, &gx, &gy);
            if (page == UINT32_MAX) { free(bmp); return NULL; }
            MuiAtlasPage *pg = &ui->render.pages[page];
            for (uint32_t y = 0; y < loc.h; ++y) {
                memcpy(pg->cpu + (size_t)(gy + y) * pg->size + gx,
                       bmp + (size_t)y * (size_t)gw, loc.w);
            }
            pg->dirty = 1;
            loc.page = (uint16_t)page;
            loc.x = gx; loc.y = gy;
            loc.u0 = (float)gx / (float)pg->size;
            loc.v0 = (float)gy / (float)pg->size;
            loc.u1 = (float)(gx + loc.w) / (float)pg->size;
            loc.v1 = (float)(gy + loc.h) / (float)pg->size;
        }
        if (bmp) free(bmp);
    } else {
        if (!glyph_blit_5x7(ui, &loc, gid, size_px)) return NULL;
    }
#else
    if (!glyph_blit_5x7(ui, &loc, gid, size_px)) return NULL;
#endif

    uint32_t slot_i = glyph_hash(&key, cap);
    while (t->glyph_keys[slot_i].glyph) slot_i = (slot_i + 1) & (cap - 1);
    t->glyph_keys[slot_i] = key;
    t->glyph_locs[slot_i] = loc;
    return &t->glyph_locs[slot_i];
}

/* ------------------------------------------------------- line breaking --- */

const uint32_t *mui_text_lines(MuiCtx *ui, const MuiShapedRun *run,
                               float avail_dp, uint32_t *out_lines) {
    *out_lines = 1;
    if (!run || !run->glyph_count) return NULL;
    MuiTextState *t = T(ui);
    uint32_t width_q = (uint32_t)(avail_dp < 4 ? 4 : avail_dp) & ~3u;

    for (uint32_t i = 0; i < t->line_count; ++i) {
        if (t->lines[i].run_key == run->key &&
            t->lines[i].width_px == width_q) {
            *out_lines = t->lines[i].line_count;
            return t->line_starts + i * 64;   /* fixed stride, see below */
        }
    }

    /* greedy break at spaces (and forced '\n' glyphs) */
    static const uint32_t MAXL = 64;
    uint32_t starts[64];
    uint32_t n = 1;
    starts[0] = 0;
    float line_w = 0;
    uint32_t last_space_idx = 0;
    bool has_space = false;
    for (uint32_t i = 0; i < run->glyph_count; ++i) {
        const MuiShapedGlyph *g = &run->glyphs[i];
        if (g->glyph == 0 && g->advance == 0) {
            /* newline marker: force break */
            if (n < MAXL) starts[n++] = i + 1;
            line_w = 0;
            has_space = false;
            continue;
        }
        if (line_w + g->advance > avail_dp && i > starts[n - 1]) {
            uint32_t brk = (has_space && last_space_idx >= starts[n - 1])
                               ? last_space_idx + 1 : i;
            if (brk < run->glyph_count && n < MAXL) starts[n++] = brk;
            /* recompute line width from brk */
            line_w = 0;
            for (uint32_t j = brk; j <= i; ++j)
                line_w += run->glyphs[j].advance;
            has_space = g->is_space ? true : false;
            if (g->is_space) last_space_idx = i;
            continue;
        }
        line_w += g->advance;
        if (g->is_space) {
            last_space_idx = i;
            has_space = true;
        }
    }

    if (t->line_count >= ui->cfg.shape_cache_size) t->line_count = 0;
    if (t->line_start_cap < (t->line_count + 1) * 64) {
        uint32_t cap = (t->line_count + 8) * 64;
        t->line_starts = realloc(t->line_starts, cap * sizeof(uint32_t));
        if (!t->line_starts) abort();
        t->line_start_cap = cap;
    }
    uint32_t slot = t->line_count++;
    memcpy(t->line_starts + slot * 64, starts, n * sizeof(uint32_t));
    t->lines[slot].run_key = run->key;
    t->lines[slot].width_px = width_q;
    t->lines[slot].line_count = n;
    *out_lines = n;
    return t->line_starts + slot * 64;
}

/* ----------------------------------------------------------- measure --- */

void mui_measure_text(MuiCtx *ui, MuiFontId font, float size_dp,
                      uint16_t weight, const char *utf8, float max_w_dp,
                      float *out_w_dp, float *out_h_dp) {
    if (out_w_dp) *out_w_dp = 0;
    if (out_h_dp) *out_h_dp = 0;
    if (!ui || !utf8 || !*utf8) return;
    float sz = size_dp > 0 ? size_dp : 16.0f;
    float line_h = sz * 1.35f;
    uint32_t len = (uint32_t)strlen(utf8);
    const MuiShapedRun *run = mui_text_shape(ui, font, sz, weight, utf8, len,
                                             T(ui)->str_gen);
    if (!run) return;

    if (max_w_dp >= MUI_INF * 0.5f || max_w_dp <= 0.0f) {
        /* still respect explicit '\n' newlines */
        uint32_t lines = 1;
        float max_w = 0, cur_w = 0;
        for (uint32_t g = 0; g < run->glyph_count; ++g) {
            if (run->glyphs[g].glyph == 0 && run->glyphs[g].advance == 0) {
                if (cur_w > max_w) max_w = cur_w;
                cur_w = 0;
                lines++;
            } else {
                cur_w += run->glyphs[g].advance;
            }
        }
        if (cur_w > max_w) max_w = cur_w;
        if (out_w_dp) *out_w_dp = max_w;
        if (out_h_dp) *out_h_dp = line_h * (float)lines;
        return;
    }
    uint32_t lines = 1;
    const uint32_t *starts = mui_text_lines(ui, run, max_w_dp, &lines);
    float max_w = 0;
    for (uint32_t li = 0; li < lines; ++li) {
        uint32_t a = starts ? starts[li] : 0;
        uint32_t b = (li + 1 < lines && starts) ? starts[li + 1]
                                                : run->glyph_count;
        float w = 0;
        for (uint32_t g = a; g < b; ++g) w += run->glyphs[g].advance;
        if (w > max_w) max_w = w;
    }
    if (out_w_dp) *out_w_dp = max_w > max_w_dp ? max_w_dp : max_w;
    if (out_h_dp) *out_h_dp = line_h * (float)lines;
}

void mui_text_measure(MuiCtx *ui, uint32_t slot, float avail_w,
                      float *out_w, float *out_h) {
    *out_w = 0;
    *out_h = 0;
    if (!ui->text_ptr[slot]) return;
    uint16_t sidx = ui->style_idx[slot];
    MuiStyle st;
    if (sidx && sidx != 0xFFFF) st = ui->style_pool[sidx - 1];
    else {
        memset(&st, 0, sizeof st);
        st.type.size = 16;
    }
    float size_dp = st.type.size > 0 ? st.type.size : 16;
    /* line_height is a multiplier (0 = font default 1.35) */
    float line_h = st.type.line_height > 0
                       ? size_dp * st.type.line_height
                       : size_dp * 1.35f;

    const MuiShapedRun *run =
        mui_text_shape(ui, st.type.font, size_dp, st.type.weight,
                       ui->text_ptr[slot], ui->text_len[slot],
                       ui->text_gen[slot]);
    if (!run) return;

    if (avail_w >= MUI_INF * 0.5f || avail_w <= 0) {
        uint32_t lines = 1;
        float max_w = 0, cur_w = 0;
        for (uint32_t g = 0; g < run->glyph_count; ++g) {
            if (run->glyphs[g].glyph == 0 && run->glyphs[g].advance == 0) {
                if (cur_w > max_w) max_w = cur_w;
                cur_w = 0;
                lines++;
            } else {
                cur_w += run->glyphs[g].advance;
            }
        }
        if (cur_w > max_w) max_w = cur_w;
        *out_w = max_w;
        *out_h = line_h * (float)lines;
        return;
    }
    uint32_t lines = 1;
    const uint32_t *starts = mui_text_lines(ui, run, avail_w, &lines);
    float max_w = 0;
    for (uint32_t li = 0; li < lines; ++li) {
        uint32_t a = starts ? starts[li] : 0;
        uint32_t b = (li + 1 < lines && starts) ? starts[li + 1]
                                                : run->glyph_count;
        float w = 0;
        for (uint32_t g = a; g < b; ++g) w += run->glyphs[g].advance;
        if (w > max_w) max_w = w;
    }
    *out_w = max_w > avail_w ? avail_w : max_w;
    *out_h = line_h * (float)lines;
}

/* --------------------------------------------------------- lifecycle --- */

uint32_t mui_preflight_text(MuiCtx *ui, const char *utf8, size_t len) {
    if (!utf8 || !len) return 0;
    MuiTextState *t = T(ui);
    if (!t->default_font) return 0;
    MuiFontSlot *f = font_slot(ui, t->default_font);
    if (!f) return 0;
    const MuiShapedRun *run = mui_text_shape(ui, t->default_font, 16, 400,
                                             utf8, (uint32_t)len, t->str_gen);
    if (!run) return 0;
    uint32_t added = 0;
    float size_px = 16 * (ui->scale > 0 ? ui->scale : 1.0f);
    for (uint32_t i = 0; i < run->glyph_count; ++i) {
        if (!run->glyphs[i].glyph) continue;
        uint16_t sz = (uint16_t)(size_px + 0.5f);
        MuiGlyphKey probe = { t->default_font, run->glyphs[i].glyph, sz, 0 };
        uint32_t cap = ui->cfg.shape_cache_size;
        uint32_t h = glyph_hash(&probe, cap);
        bool found = false;
        for (uint32_t steps = 0; steps < cap; ++steps) {
            MuiGlyphKey *k = &t->glyph_keys[(h + steps) & (cap - 1)];
            if (!k->glyph) break;
            if (k->glyph == probe.glyph && k->size_px == probe.size_px &&
                k->font == probe.font) { found = true; break; }
        }
        if (found) continue;
        if (mui_text_glyph(ui, run, i, size_px)) added++;
    }
    return added;
}

void mui_text_purge_font(MuiCtx *ui, MuiFontId font) {
    MuiTextState *t = T(ui);
    if (!t->glyph_keys) return;
    uint32_t cap = ui->cfg.shape_cache_size;
    for (uint32_t i = 0; i < cap; ++i)
        if (t->glyph_keys[i].font == font) memset(&t->glyph_keys[i], 0, 4);
    for (uint32_t i = 0; i < cap; ++i) {
        if (t->runs[i].key && t->runs[i].glyph_count) {
            /* runs do not record their font per-glyph; purge conservatively
             * by re-shaping later: drop all runs (cheap, load screens only) */
        }
    }
    /* drop every run: shaping will rebuild with the surviving fonts */
    for (uint32_t i = 0; i < cap; ++i) {
        free(t->runs[i].glyphs);
        memset(&t->runs[i], 0, sizeof(MuiShapedRun));
    }
    t->line_count = 0;
}

void mui_text_shutdown(MuiCtx *ui) {
    MuiTextState *t = T(ui);
    if (t->fonts) {
        for (uint16_t i = 1; i < ui->cfg.max_fonts; ++i) {
            MuiFontSlot *f = &t->fonts[i];
            if (f->gen & 1) {
#if MUI_WITH_SHAPING
                if (f->face) FT_Done_Face((FT_Face)f->face);
#endif
                free((void *)f->bytes);
            }
        }
    }
    if (t->runs)
        for (uint32_t i = 0; i < ui->cfg.shape_cache_size; ++i)
            free(t->runs[i].glyphs);
    free(t->line_starts);
    t->line_starts = NULL;
#if MUI_WITH_SHAPING
    if (g_ft_ok) {
        FT_Done_FreeType(g_ft);
        g_ft = NULL;
        g_ft_ok = false;
    }
#endif
}

/* ------------------------------------------------------- text buffers --- */

void mui_set_text(MuiCtx *ui, MuiId id, const char *utf8) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    uint32_t s = id.index;
    uint32_t len = utf8 ? (uint32_t)strlen(utf8) : 0;
    const char *p = len ? mui_str_intern(ui, utf8, len) : NULL;
    if (ui->text_ptr[s] == p && ui->text_len[s] == len) return;
    ui->text_ptr[s] = (char *)p;
    ui->text_len[s] = len;
    ui->text_gen[s] = ++ui->text.str_gen;
    mui_dirty(ui, s, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
}

void mui_text_buffer_clear(MuiTextBuffer *buf) {
    if (!buf || !buf->data) return;
    buf->len = 0;
    buf->data[0] = '\0';
}
