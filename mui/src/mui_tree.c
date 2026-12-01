/* mui_tree.c -- slot map, order[] flattening, dirty propagation, setters.
 *
 * Slot 0 is reserved (MUI_ID_NIL). Free slots chain through next_sibling
 * (free nodes are in no tree). gen is even = free, odd = live; MuiId.gen
 * snapshots the live value, so a stale id fails mui_slot_live().
 */
#include "internal/mui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ slots --- */

static uint32_t slot_alloc(MuiCtx *ui) {
    uint32_t s = ui->free_head;
    if (!s) {
        fprintf(stderr, "mui: node budget exhausted (%u)\n", ui->cap);
        abort();
    }
    ui->free_head = ui->next_sibling[s];
    ui->gen[s] += 1;                    /* even -> odd = live */
    ui->live_count++;

    ui->parent[s] = 0;
    ui->first_child[s] = 0;
    ui->next_sibling[s] = 0;
    ui->prev_sibling[s] = 0;
    ui->depth[s] = 0;
    ui->child_count[s] = 0;
    ui->flags[s] = MUI_FLAG_VISIBLE | MUI_FLAG_HIT | MUI_FLAG_ENABLED;
    ui->state[s] = 0;
    ui->box_x[s] = ui->box_y[s] = ui->box_w[s] = ui->box_h[s] = 0;
    ui->want_w[s] = ui->want_h[s] = 0;
    memset(&ui->mc[s], 0, sizeof(MuiConstraints));
    ui->style_idx[s] = 0xFFFF;
    ui->cls[s] = NULL;
    ui->handler[s] = (MuiHandlerSlot){0};
    ui->text_ptr[s] = NULL;
    ui->text_len[s] = 0;
    ui->text_gen[s] = 0;
    ui->image_ref[s] = MUI_ID_NIL;
    memset(&ui->layout[s], 0, sizeof(MuiLayout));
    ui->layout[s].w = NAN;
    ui->layout[s].h = NAN;
    ui->layout[s].flex_basis = -1.0f;
    ui->layout[s].max_w = ui->layout[s].max_h = MUI_INF;
    ui->layout[s].col_index = ui->layout[s].row_index = 0xFFFF;
    ui->layout[s].col_span = ui->layout[s].row_span = 1;
    memset(mui_data(ui, s), 0, MUI_DATA_STRIDE);
    ui->klass[s] = NULL;
    memset(&ui->override_style[s], 0, sizeof(MuiStyle));
    ui->trans_mask[s] = 0;
    ui->scroll_x[s] = ui->scroll_y[s] = 0;
    return s;
}

static void slot_free(MuiCtx *ui, uint32_t s) {
    ui->gen[s] += 1;                    /* odd -> even = free */
    ui->live_count--;
    ui->next_sibling[s] = ui->free_head;
    ui->free_head = s;
}

/* ------------------------------------------------------------ dirty --- */

static const uint32_t kDirtyFlags[4] = {
    MUI_FLAG_DIRTY_STYLE,
    MUI_FLAG_DIRTY_LAYOUT,
    MUI_FLAG_DIRTY_PAINT,
    MUI_FLAG_DIRTY_ORDER,
};

void mui_dirty(MuiCtx *ui, uint32_t slot, uint32_t mask) {
    if (!slot || slot >= ui->cap) return;
    uint32_t f = ui->flags[slot];
    for (uint32_t bit = 0; bit < 4; ++bit) {
        if (!(mask & (1u << bit))) continue;
        uint32_t m = kDirtyFlags[bit];
        if (!(f & m)) { f |= m; ui->dirty[bit]++; }
    }
    ui->flags[slot] = f;

    /* propagate layout/paint/order ancestors-up; style stays on the node */
    if (mask & (MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT | MUI_DIRTY_ORDER)) {
        for (uint32_t p = ui->parent[slot]; p; p = ui->parent[p]) {
            uint32_t pf = ui->flags[p];
            for (uint32_t bit = 0; bit < 4; ++bit) {
                if (!(mask & (1u << bit))) continue;
                uint32_t m = kDirtyFlags[bit];
                if (!(pf & m)) { pf |= m; ui->dirty[bit]++; }
            }
            ui->flags[p] = pf;
        }
    }
}

static void clear_dirty_bits(MuiCtx *ui, uint32_t mask) {
    for (uint32_t i = 0; i < ui->order_count; ++i) {
        uint32_t s = ui->order[i].index;
        ui->flags[s] &= ~mask;
    }
}

/* ------------------------------------------------------------- order --- */

void mui_order_rebuild(MuiCtx *ui) {
    ui->order_count = 0;
    uint32_t root = ui->root_id.index;
    if (root && mui_slot_live(ui, root)) {
        ui->order[0].index = root;
        ui->order[0].gen = ui->gen[root];
        ui->order_count = 1;
        ui->depth[root] = 0;
        /* preorder successor walk: O(n), no stack */
        for (uint32_t i = 0; i < ui->order_count; ++i) {
            uint32_t n = ui->order[i].index;
            uint32_t c = ui->first_child[n];
            if (c) {
                ui->depth[c] = (uint16_t)(ui->depth[n] + 1);
                ui->order[ui->order_count].index = c;
                ui->order[ui->order_count].gen = ui->gen[c];
                ui->order_count++;
                continue;
            }
            uint32_t p = n;
            while (p && !ui->next_sibling[p]) p = ui->parent[p];
            if (p) {
                uint32_t sib = ui->next_sibling[p];
                ui->depth[sib] = ui->depth[p];
                ui->order[ui->order_count].index = sib;
                ui->order[ui->order_count].gen = ui->gen[sib];
                ui->order_count++;
            }
        }
    }
    clear_dirty_bits(ui, MUI_FLAG_DIRTY_ORDER);
    ui->dirty[3] = 0;
}

/* -------------------------------------------------------- construction --- */

static void die_bad_id(void) {
    fprintf(stderr, "mui: stale or nil parent id\n");
    abort();
}

MuiId mui_node(MuiCtx *ui, MuiId parent, const MuiWidgetClass *cls) {
    if (parent.index && (!mui_slot_live(ui, parent.index) ||
                         parent.gen != ui->gen[parent.index]))
        die_bad_id();
    uint32_t s = slot_alloc(ui);
    ui->cls[s] = cls;
    if (cls) ui->flags[s] |= cls->default_flags;

    if (parent.index) {
        ui->parent[s] = parent.index;
        ui->depth[s] = (uint16_t)(ui->depth[parent.index] + 1);
        uint32_t tail = ui->first_child[parent.index];
        if (!tail) {
            ui->first_child[parent.index] = s;
        } else {
            while (ui->next_sibling[tail]) tail = ui->next_sibling[tail];
            ui->next_sibling[tail] = s;
            ui->prev_sibling[s] = tail;
        }
        ui->child_count[parent.index]++;
    }
    mui_dirty(ui, s, MUI_DIRTY_STYLE | MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
    if (parent.index) mui_dirty(ui, parent.index, MUI_DIRTY_ORDER);
    MuiId id = { s, ui->gen[s] };
    return id;
}

MuiId mui_root(MuiCtx *ui) {
    if (ui->root_id.index && mui_slot_live(ui, ui->root_id.index))
        return ui->root_id;
    MuiId id = mui_node(ui, MUI_ID_NIL, &mui_root_class);
    ui->root_id = id;
    uint32_t pw = 800, ph = 800;
    if (ui->plat.drawable_size)
        ui->plat.drawable_size(ui->plat.user, &pw, &ph);
    if (!pw) pw = 800;
    if (!ph) ph = 800;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    MuiLayout *l = &ui->layout[id.index];
    l->mode = MUI_DOCK;
    l->w = (float)pw / sc;
    l->h = (float)ph / sc;
    ui->box_w[id.index] = (float)pw;
    ui->box_h[id.index] = (float)ph;
    ui->flags[id.index] |= MUI_FLAG_CLIP_CHILD;
    mui_order_rebuild(ui);
    return id;
}

void mui_remove(MuiCtx *ui, MuiId id) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    uint32_t s = id.index;
    if (s == ui->root_id.index) {
        fprintf(stderr, "mui: refusing to remove the root\n");
        abort();
    }
    uint32_t p = ui->parent[s];

    /* unlink from the parent first so the subtree walk cannot escape it */
    if (p) {
        uint32_t prev = ui->prev_sibling[s], nxt = ui->next_sibling[s];
        if (prev) ui->next_sibling[prev] = nxt;
        else ui->first_child[p] = nxt;
        if (nxt) ui->prev_sibling[nxt] = prev;
        ui->child_count[p]--;
    }

    /* free the subtree with an iterative O(n), O(1)-space postorder walk */
    uint32_t cur = s;
    for (;;) {
        uint32_t child = ui->first_child[cur];
        if (child) {
            ui->first_child[cur] = 0;
            cur = child;
            continue;
        }
        uint32_t nxt = ui->next_sibling[cur];
        uint32_t par = ui->parent[cur];
        bool is_root = (cur == s);
        ui->flags[cur] = 0;
        slot_free(ui, cur);
        if (is_root) break;
        cur = nxt ? nxt : par;
    }

    if (p) mui_dirty(ui, p, MUI_DIRTY_ORDER | MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
}

void mui_remove_all(MuiCtx *ui, MuiId parent) {
    if (!mui_slot_live(ui, parent.index)) return;
    while (ui->first_child[parent.index])
        mui_remove(ui, (MuiId){ ui->first_child[parent.index],
                                ui->gen[ui->first_child[parent.index]] });
}

/* ------------------------------------------------------------ setters --- */

void mui_set_layout(MuiCtx *ui, MuiId id, const MuiLayout *layout) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    if (!layout) return;
    MuiLayout L = *layout;
    if (!isnan(L.w) && L.w <= 0.0f) L.w = NAN;
    if (!isnan(L.h) && L.h <= 0.0f) L.h = NAN;
    if (L.max_w <= 0.0f) L.max_w = MUI_INF;
    if (L.max_h <= 0.0f) L.max_h = MUI_INF;
    if (L.flex_basis == 0.0f) L.flex_basis = -1.0f;
    if (!L.col_span) L.col_span = 1;
    if (!L.row_span) L.row_span = 1;
    if (L.mode != MUI_GRID && L.col_index == 0) L.col_index = 0xFFFF;
    if (L.mode != MUI_GRID && L.row_index == 0) L.row_index = 0xFFFF;
    ui->layout[id.index] = L;
    mui_dirty(ui, id.index, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
}

void mui_set_visible(MuiCtx *ui, MuiId id, bool visible) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    uint32_t s = id.index;
    bool was = (ui->flags[s] & MUI_FLAG_VISIBLE) != 0;
    if (was == visible) return;
    if (visible) ui->flags[s] |= MUI_FLAG_VISIBLE;
    else ui->flags[s] &= ~MUI_FLAG_VISIBLE;
    mui_dirty(ui, s, MUI_DIRTY_ORDER | MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
}

void mui_set_flags(MuiCtx *ui, MuiId id, uint32_t set, uint32_t clr) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    uint32_t s = id.index;
    ui->flags[s] = (ui->flags[s] | set) & ~clr;
    mui_dirty(ui, s, MUI_DIRTY_ORDER | MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
}

void mui_set_state(MuiCtx *ui, MuiId id, uint32_t set, uint32_t clr) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    uint32_t s = id.index;
    uint32_t ns = (ui->state[s] | set) & ~clr;
    if (ns == ui->state[s]) return;
    ui->state[s] = ns;
    mui_dirty(ui, s, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
}

void mui_invalidate(MuiCtx *ui, MuiId id, uint32_t dirty_mask) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    mui_dirty(ui, id.index, dirty_mask);
}

void mui_set_handler(MuiCtx *ui, MuiId id, MuiHandlerFn fn, void *user) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    ui->handler[id.index] = (MuiHandlerSlot){ fn, user };
}

/* ------------------------------------------------------------ queries --- */

MuiId mui_parent(MuiCtx *ui, MuiId id) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index])
        return MUI_ID_NIL;
    uint32_t p = ui->parent[id.index];
    return p ? (MuiId){ p, ui->gen[p] } : MUI_ID_NIL;
}

MuiId mui_first_child(MuiCtx *ui, MuiId id) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index])
        return MUI_ID_NIL;
    uint32_t c = ui->first_child[id.index];
    return c ? (MuiId){ c, ui->gen[c] } : MUI_ID_NIL;
}

MuiId mui_next_sibling(MuiCtx *ui, MuiId id) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index])
        return MUI_ID_NIL;
    uint32_t n = ui->next_sibling[id.index];
    return n ? (MuiId){ n, ui->gen[n] } : MUI_ID_NIL;
}

MuiBox mui_box_of(MuiCtx *ui, MuiId id) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index])
        return (MuiBox){0};
    uint32_t s = id.index;
    MuiBox b = { ui->box_x[s], ui->box_y[s], ui->box_w[s], ui->box_h[s] };
    return b;
}

uint32_t mui_child_count(MuiCtx *ui, MuiId id) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index])
        return 0;
    return ui->child_count[id.index];
}

/* ------------------------------------------------------- environment --- */

void mui_set_insets(MuiCtx *ui, MuiInsets insets) {
    if (memcmp(&ui->insets, &insets, sizeof insets) == 0) return;
    ui->insets = insets;
    if (ui->root_id.index) mui_dirty(ui, ui->root_id.index, MUI_DIRTY_LAYOUT);
}

MuiInsets mui_insets(MuiCtx *ui) { return ui->insets; }

float mui_scale(MuiCtx *ui) { return ui->scale; }

void mui_root_size_px(MuiCtx *ui, float *w, float *h) {
    if (w) *w = ui->root_id.index ? ui->box_w[ui->root_id.index] : 0;
    if (h) *h = ui->root_id.index ? ui->box_h[ui->root_id.index] : 0;
}

MuiSizeClass mui_size_class(MuiCtx *ui, MuiId id) {
    if (!mui_slot_live(ui, id.index)) return MUI_SIZE_COMPACT;
    uint32_t s = id.index;
    float w_px = ui->box_w[s];
    for (uint32_t p = ui->parent[s]; w_px <= 0.0f && p; p = ui->parent[p])
        w_px = ui->box_w[p];
    return mui_size_class_dp(w_px / (ui->scale > 0 ? ui->scale : 1.0f),
                             ui->theme.bp_medium, ui->theme.bp_expanded);
}
