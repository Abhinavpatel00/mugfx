/* mui_types.h -- leaf types for the mui UI toolkit. C17.
 *
 * No dependencies beyond libc. Every other mui header includes this one.
 * Handles mirror vk_mobile.h: {index, gen} with index 0 reserved as NIL.
 */
#ifndef MUI_TYPES_H
#define MUI_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------------------------------------------------------------- ids --- */

/* Opaque UI context; defined in mui.h, declared here so every header can
 * take MuiCtx* without a visibility warning. */
typedef struct MuiCtx MuiCtx;

typedef struct MuiId {
    uint32_t index;   /* 0 = nil, never a live node */
    uint32_t gen;     /* bumped on slot recycle; stale ids fail in debug */
} MuiId;

#define MUI_ID_NIL ((MuiId){0, 0})

static inline bool mui_id_valid(MuiId id) { return id.index != 0; }
static inline bool mui_id_eq(MuiId a, MuiId b) {
    return a.index == b.index && a.gen == b.gen;
}

/* Image handles share the {index, gen} shape but live in the image cache's
 * own slot table -- they are NOT nodes and never consume node slots. */
typedef MuiId MuiImage;
#define MUI_IMAGE_NIL MUI_ID_NIL

/* ------------------------------------------------------------- geometry --- */

typedef struct MuiVec2 { float x, y; } MuiVec2;

typedef struct MuiRect {
    float x, y, w, h;
} MuiRect;

/* Layout box in dp (pre-scale) or px (post-scale) depending on the phase
 * that produced it; see mui_layout.h. */
typedef struct MuiBox {
    float x, y, w, h;
} MuiBox;

typedef struct MuiInsets {
    float top, right, bottom, left;
} MuiInsets;

#define MUI_INF (1.0e30f)

/* ---------------------------------------------------------------- color --- */

/* Straight (non-premultiplied) sRGB. Premultiplication happens when vertices
 * are emitted; gradients interpolate in sRGB (documented approximation). */
typedef struct MuiColor {
    uint8_t r, g, b, a;
} MuiColor;

#define MUI_RGBA(r, g, b, a) ((MuiColor){(uint8_t)(r), (uint8_t)(g), (uint8_t)(b), (uint8_t)(a)})
#define MUI_RGB(r, g, b)     MUI_RGBA(r, g, b, 255)

/* OKLab (L in 0..1, a/b roughly -0.4..0.4) -> sRGB MuiColor (alpha 255).
 * Perceptually uniform color definition; out-of-gamut channels clamp. */
MuiColor mui_color_oklab(float L, float a, float b);

/* ---------------------------------------------------------------- enums --- */

typedef enum MuiDir {
    MUI_COLUMN = 0,
    MUI_ROW
} MuiDir;

typedef enum MuiAlign {
    MUI_ALIGN_START = 0,
    MUI_ALIGN_CENTER,
    MUI_ALIGN_END,
    MUI_ALIGN_STRETCH,
    MUI_ALIGN_SPACE_BETWEEN,
    MUI_ALIGN_SPACE_AROUND
} MuiAlign;

typedef enum MuiDock {
    MUI_DOCK_NONE = 0,
    MUI_DOCK_LEFT,
    MUI_DOCK_RIGHT,
    MUI_DOCK_TOP,
    MUI_DOCK_BOTTOM,
    MUI_DOCK_FILL
} MuiDock;

/* Size classes: container-width breakpoints from the theme (600/840 dp). */
typedef enum MuiSizeClass {
    MUI_SIZE_COMPACT = 0,
    MUI_SIZE_MEDIUM,
    MUI_SIZE_EXPANDED
} MuiSizeClass;

/* Per-node widget state; drives style-rule matching (state masks). */
enum {
    MUI_STATE_HOVER    = 1u << 0,
    MUI_STATE_PRESSED  = 1u << 1,
    MUI_STATE_FOCUSED  = 1u << 2,
    MUI_STATE_DISABLED = 1u << 3,
    MUI_STATE_CHECKED  = 1u << 4,
    MUI_STATE_SELECTED = 1u << 5,
    MUI_STATE_BUSY     = 1u << 6
};

/* Node flags (internal storage is one u32; these are the public bits). */
enum {
    MUI_FLAG_VISIBLE     = 1u << 0,
    MUI_FLAG_ENABLED     = 1u << 1,
    MUI_FLAG_FOCUSABLE   = 1u << 2,
    MUI_FLAG_HIT         = 1u << 3,   /* participates in hit testing */
    MUI_FLAG_CLIP_CHILD  = 1u << 4,   /* clip descendants to this box */
    MUI_FLAG_SCROLL_X    = 1u << 5,
    MUI_FLAG_SCROLL_Y    = 1u << 6,
    MUI_FLAG_SCROLL      = 1u << 7,
    MUI_FLAG_OVERLAY     = 1u << 8,   /* lives in the overlay layer (popup/dialog) */
    MUI_FLAG_FLOATING    = 1u << 9,   /* excluded from normal flow measurement */
    MUI_FLAG_FOCUS_BREAK = 1u << 10,  /* resets focus traversal after itself */
    MUI_FLAG_FOCUS_STOP  = 1u << 11,  /* traversal cannot leave through here */
    MUI_FLAG_DRAGGABLE   = 1u << 12,
    MUI_FLAG_HIGHLIGHT   = 1u << 13,  /* press-visual candidate */
    MUI_FLAG_DIRTY_ORDER = 1u << 14,  /* internal: topology changed */
    /* internal phase-dirty bits (cleared by their phase pass) */
    MUI_FLAG_DIRTY_STYLE = 1u << 15,
    MUI_FLAG_DIRTY_LAYOUT = 1u << 16,
    MUI_FLAG_DIRTY_PAINT = 1u << 17,
    MUI_FLAG_HAS_OVERRIDE = 1u << 18, /* node carries an inline MuiStyle */
    MUI_FLAG_MEASURED     = 1u << 19, /* internal: want_* cache is valid */
    MUI_FLAG_DIRTY_MASK   = MUI_FLAG_DIRTY_STYLE | MUI_FLAG_DIRTY_LAYOUT |
                            MUI_FLAG_DIRTY_PAINT | MUI_FLAG_DIRTY_ORDER
};

/* Dirty bits used by mui_invalidate() and the mutators. */
typedef enum MuiDirty {
    MUI_DIRTY_STYLE = 1u << 0,
    MUI_DIRTY_LAYOUT = 1u << 1,
    MUI_DIRTY_PAINT  = 1u << 2,
    MUI_DIRTY_ORDER  = 1u << 3
} MuiDirty;

/* --------------------------------------------------------------- stats --- */

typedef struct MuiStats {
    uint32_t nodes;
    uint32_t visible_nodes;
    uint32_t dirty_frames;       /* frames where layout actually ran */
    uint32_t layout_passes;      /* measure+arrange executions */
    uint32_t paint_builds;
    uint32_t draw_runs;          /* batch runs recorded last frame */
    uint32_t draw_calls;         /* vk_mobile draws issued last frame */
    uint32_t glyph_hits, glyph_misses;
    uint32_t shape_hits, shape_misses;
    uint32_t atlas_pages;
    uint32_t anims_active;
    uint32_t allocs_frame;       /* must be 0 in steady state (debug rule) */
    float    ms_input;
    float    ms_layout;
    float    ms_paint;
    float    ms_record;
} MuiStats;

#endif /* MUI_TYPES_H */
