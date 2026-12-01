/* mui_layout_internal.h -- measure/arrange working set and entry points.
 *
 * Both passes iterate order[] (preorder flatten); measure runs in reverse,
 * arrange forward. All math in dp; px conversion once at arrange end.
 */
#ifndef MUI_LAYOUT_INTERNAL_H
#define MUI_LAYOUT_INTERNAL_H

#include "mui/mui.h"
#include "mui/mui_types.h"

typedef struct MuiLayoutPass {
    float        scale;          /* px per dp for this frame */
    MuiInsets    insets;         /* px, from platform resize events */
    float        root_w, root_h; /* px */
    MuiConstraints root_c;       /* dp constraints handed to the root */
    uint32_t     measure_hits, measure_misses;
    uint32_t     nodes_visited;
} MuiLayoutPass;

/* Public mui_layout() dispatches here when dirty_layout != 0. */
void mui_layout_run(MuiCtx *ui, MuiLayoutPass *out_stats);

/* Flatten topology into order[] (preorder, children contiguous). */
void mui_order_rebuild(MuiCtx *ui);

/* Measure one node subtree under `in`; writes want_w/want_h + the constraint
 * tuple used (measure cache). Shared by the flex/grid/auto paths. */
void mui_measure_node(MuiCtx *ui, uint32_t slot, const MuiConstraints *in);

/* Place one node's children according to layout.mode; writes absolute
 * box_* in dp (px conversion happens in mui_layout_run's final sweep). */
void mui_arrange_children(MuiCtx *ui, uint32_t parent_slot);

/* Size class from a box width in dp against theme breakpoints. */
MuiSizeClass mui_size_class_dp(float box_w_dp, float bp_medium, float bp_expanded);

/* Hit test: topmost visible, clip-aware node under (x,y) px. */
MuiId mui_hit_test(MuiCtx *ui, float x, float y);

#endif /* MUI_LAYOUT_INTERNAL_H */
