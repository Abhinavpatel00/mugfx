/* mui_text_internal.h -- font registry, shaping cache, glyph cache.
 *
 * FreeType/HarfBuzz types never appear here: the header compiles with
 * MUI_WITH_SHAPING=0 (Latin-only fallback path). Faces themselves are
 * opaque void* slots owned by mui_text.c.
 */
#ifndef MUI_TEXT_INTERNAL_H
#define MUI_TEXT_INTERNAL_H

#include "mui/mui.h"
#include "mui/mui_types.h"

#define MUI_MAX_FONT_FALLBACK 8

typedef struct MuiFontSlot {
    void       *face;        /* FT_Face (shaping on) or mui_fallback_face */
    const void *bytes;       /* copied font bytes, ctx-owned */
    size_t      len;
    uint16_t    units_per_em;
    uint16_t    _pad;
    uint8_t     has_kerning;
    uint8_t     is_color;    /* CBDT/sbix emoji font */
    uint8_t     is_var;      /* variable font with wght axis */
    uint8_t     _pad2;
    uint32_t    gen;         /* odd = live, same rule as nodes */
} MuiFontSlot;

/* Glyph location inside an atlas page (filled by mui_atlas_alloc + blit). */
typedef struct MuiGlyphLoc {
    uint16_t page;
    uint16_t x, y;           /* px in page */
    uint8_t  w, h;           /* px, <= 255 (glyphs are small) */
    uint8_t  _pad[2];
    int16_t  bearing_x, bearing_y;
    float    advance;        /* px at rasterized size */
    float    u0, v0, u1, v1; /* precomputed page UVs */
} MuiGlyphLoc;

typedef struct MuiGlyphKey {
    uint32_t font;
    uint32_t glyph;          /* glyph index */
    uint16_t size_px;        /* rasterized px */
    uint16_t weight;
} MuiGlyphKey;

typedef struct MuiShapedGlyph {
    uint32_t glyph;
    float    x, y;           /* offset from pen, px */
    float    advance;
    uint16_t cluster;        /* byte offset into the source span */
    uint16_t font_id;        /* font slot that owns `glyph` */
    uint8_t  is_space;       /* breakable whitespace */
    uint8_t  _pad[3];
} MuiShapedGlyph;

typedef struct MuiShapedRun {
    uint64_t key;            /* FNV-1a of (font,size,features,dir,level,script,span) */
    uint32_t str_gen;        /* string-pool generation the run was shaped from */
    uint32_t glyph_count;
    float    width;          /* dp at the shaped size */
    uint64_t lru;
    MuiShapedGlyph *glyphs;  /* into the run arena */
    uint32_t glyph_cap;
    uint16_t level;          /* bidi level */
    uint16_t font;           /* primary font slot requested */
    uint16_t weight;         /* requested weight */
    uint16_t _pad;
    float    size_dp;
} MuiShapedRun;

typedef struct MuiLineBreak {
    uint64_t run_key;
    uint32_t width_px;       /* available width, quantized to 4 px */
    uint32_t line_count;
    /* line starts follow in the line arena */
} MuiLineBreak;

typedef struct MuiTextState {
    MuiFontSlot *fonts;             /* cfg.max_fonts */
    uint32_t     font_gen_base;     /* alloc counter */
    uint16_t     fallback[MUI_MAX_FONT_FALLBACK];
    uint8_t      fallback_count;
    uint16_t     default_font;
    uint16_t     bold_font;
    uint32_t     default_size_px;   /* resolved at scale changes */

    /* caches: open-addressed tables over fixed arrays (mu_hash32 pattern) */
    MuiShapedRun *runs;             /* cfg.shape_cache_size */
    uint32_t      run_count;
    uint64_t      lru_clock;

    MuiGlyphKey  *glyph_keys;       /* cfg.glyph_cache_size */
    MuiGlyphLoc  *glyph_locs;
    uint32_t      glyph_count;

    MuiLineBreak *lines;            /* cfg.line_cache_size (internal cfg) */
    uint32_t      line_count;
    uint32_t     *line_starts;      /* line_count * max lines arena */
    uint32_t      line_start_cap;

    uint32_t      str_gen;          /* bumped on any text edit */

    /* shape job queue (text_workers > 0); mu_spsc stored in mui_text.c */
    void         *job_queue;
    void         *workers;
} MuiTextState;

/* Shaping entry used by paint: returns NULL on miss (caller enqueues/sync
 * shapes). `span` is ctx-owned string storage. */
const MuiShapedRun *mui_text_shape(MuiCtx *ui, uint16_t font, float size_dp,
                                   uint16_t weight, const char *span,
                                   uint32_t len, uint32_t str_gen);

/* Resolve a shaped glyph to its atlas location, rasterizing on miss. */
const MuiGlyphLoc *mui_text_glyph(MuiCtx *ui, const MuiShapedRun *run,
                                  uint32_t glyph_index, float size_px);

/* Line-break a run into `avail_px` (cached). Returns line-start offsets
 * into run->glyphs; count in *out_lines. */
const uint32_t *mui_text_lines(MuiCtx *ui, const MuiShapedRun *run,
                               float avail_px, uint32_t *out_lines);

/* Desired size (dp) of a node's text under `avail_w` (dp, INF = one line).
 * Used by the measure pass for any node carrying text. */
void mui_text_measure(MuiCtx *ui, uint32_t slot, float avail_w,
                      float *out_w, float *out_h);

#endif /* MUI_TEXT_INTERNAL_H */
