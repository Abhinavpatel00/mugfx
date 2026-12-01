/* mui_layout.h -- layout parameters: flex, grid, stack, dock, absolute,
 * relative, constraint, flow. One POD struct, one setter, no subclasses.
 *
 * All public sizes are dp (density-independent). The engine multiplies by
 * the platform scale exactly once, at the end of the arrange pass.
 */
#ifndef MUI_LAYOUT_H
#define MUI_LAYOUT_H

#include "mui_types.h"

#define MUI_MAX_TRACKS 8   /* grid tracks per axis that fit in the struct */

typedef enum MuiLayoutMode {
    MUI_FLEX = 0,       /* default */
    MUI_GRID,
    MUI_STACK,          /* children overlaid, z = sibling order */
    MUI_DOCK,
    MUI_ABSOLUTE,
    MUI_RELATIVE,
    MUI_CONSTRAINT,     /* single-node anchors, analytic solve */
    MUI_FLOW            /* inline line-wrap (chips, tags) */
} MuiLayoutMode;

typedef enum MuiTrackKind {
    MUI_TRACK_FIXED = 0, /* value px */
    MUI_TRACK_FR,        /* value = fraction */
    MUI_TRACK_AUTO       /* measured content */
} MuiTrackKind;

typedef struct MuiTrack {
    uint8_t kind;        /* MuiTrackKind */
    uint8_t _pad[3];
    float   value;
} MuiTrack;

/* MUI_CONSTRAINT anchors (or-ed). Offsets follow anchor order:
 * left/right/top/bottom/center offsets in that order; -1 = unset. */
enum {
    MUI_ANCHOR_LEFT    = 1u << 0,
    MUI_ANCHOR_RIGHT   = 1u << 1,
    MUI_ANCHOR_TOP     = 1u << 2,
    MUI_ANCHOR_BOTTOM  = 1u << 3,
    MUI_ANCHOR_CENTER_X = 1u << 4,
    MUI_ANCHOR_CENTER_Y = 1u << 5
};

typedef struct MuiLayout {
    uint8_t mode;            /* MuiLayoutMode */

    /* size: NAN = hug/measure content; both set = fixed box */
    float w, h;
    float min_w, min_h, max_w, max_h;   /* MUI_INF = unbounded */
    float aspect;             /* 0 = none, else w/h */

    /* margins + padding (dp), CSS order top,right,bottom,left */
    float margin[4];
    float padding[4];
    float gap, cross_gap;     /* flex/flow/grid gutters */

    /* flex (children of a MUI_FLEX parent) */
    float flex_grow, flex_shrink, flex_basis;  /* basis < 0 = content */
    uint8_t dir;              /* MuiDir (for this node as a flex parent) */
    uint8_t wrap;             /* flex-wrap */
    uint8_t main_align;       /* MuiAlign on main axis */
    uint8_t cross_align;      /* MuiAlign on cross axis */

    /* grid (children of a MUI_GRID parent, or this node as grid container) */
    MuiTrack col_tracks[MUI_MAX_TRACKS];
    MuiTrack row_tracks[MUI_MAX_TRACKS];
    uint8_t  col_count, row_count;   /* 0 = auto from children */
    uint8_t  col_span, row_span;     /* this child's span, 1 = none */
    uint16_t col_index, row_index;   /* 0xFFFF = auto-place */

    /* dock */
    uint8_t dock;             /* MuiDock, for children of a MUI_DOCK parent */

    /* absolute / relative offsets (dp) */
    float x, y;
    uint16_t rel_before, rel_after;   /* MuiId.index of anchor sibling, 0 = parent */
    uint8_t  rel_align_x, rel_align_y;/* MuiAlign */

    /* constraint (this node alone; parent = reference box) */
    uint16_t anchors;         /* MUI_ANCHOR_* mask */
    float    anchor_off[4];   /* left, right, top, bottom (NAN = unset) */
} MuiLayout;

/* Constraints handed to measure passes. */
typedef struct MuiConstraints {
    float min_w, max_w, min_h, max_h;
} MuiConstraints;

#define MUI_CONSTRAINTS_LOOSE  ((MuiConstraints){0, MUI_INF, 0, MUI_INF})

/* Breakpoints live in the theme; these are the defaults (dp). */
#define MUI_BP_MEDIUM    600.0f
#define MUI_BP_EXPANDED  840.0f

/* ------------------------------------------------------------- queries --- */

/* Size class of a node's own box (container query). Requires an arranged
 * tree; returns COMPACT before the first layout. */
MuiSizeClass mui_size_class(struct MuiCtx *ui, MuiId id);

/* Current root size in px and dp scale factor. */
void     mui_root_size_px(struct MuiCtx *ui, float *w, float *h);
float    mui_scale(struct MuiCtx *ui);

/* Insets pushed by the platform each resize; root children are padded by
 * these automatically. Usually set internally -- exposed for tests. */
void mui_set_insets(struct MuiCtx *ui, MuiInsets insets);
MuiInsets mui_insets(struct MuiCtx *ui);

#endif /* MUI_LAYOUT_H */
