/* mui_layout.c -- measure (top-down, memoized) + arrange (preorder).
 *
 * All math runs in dp; one final sweep converts boxes to px (multiplied by
 * the platform scale). Modes: flex, grid, stack, dock, absolute, relative,
 * constraint, flow. Invisible subtrees are skipped entirely.
 */
#include "internal/mui_internal.h"

#include <math.h>
#include <string.h>

#define MUI_DP_INF MUI_INF

static void clear_layout_bits(MuiCtx *ui);

static bool vis(const MuiCtx *ui, uint32_t s) {
    return (ui->flags[s] & MUI_FLAG_VISIBLE) != 0;
}

static float padding_sum(const MuiLayout *l, int axis) {
    /* CSS order: top, right, bottom, left */
    return axis == 0 ? l->padding[1] + l->padding[3]
                     : l->padding[0] + l->padding[2];
}

static float resolve_dim(float spec, float want, float avail) {
    if (isnan(spec)) return want;
    if (spec >= MUI_DP_INF * 0.5f)
        return avail < MUI_DP_INF * 0.5f ? avail : want;
    return spec;
}

static bool has_docked_child(const MuiCtx *ui, uint32_t s) {
    for (uint32_t c = ui->first_child[s]; c; c = ui->next_sibling[c]) {
        if (!vis(ui, c) || (ui->flags[c] & MUI_FLAG_OVERLAY)) continue;
        if (ui->layout[c].dock != MUI_DOCK_NONE) return true;
    }
    return false;
}

/* ------------------------------------------------------------- measure --- */

void mui_measure_node(MuiCtx *ui, uint32_t s, const MuiConstraints *in) {
    MuiLayout *L = &ui->layout[s];

    if ((ui->flags[s] & MUI_FLAG_MEASURED) &&
        !(ui->flags[s] & MUI_FLAG_DIRTY_LAYOUT) &&
        ui->mc[s].min_w == in->min_w && ui->mc[s].max_w == in->max_w &&
        ui->mc[s].min_h == in->min_h && ui->mc[s].max_h == in->max_h)
        return;

    float pad_x = padding_sum(L, 0), pad_y = padding_sum(L, 1);
    float own_w = (!isnan(L->w) && L->w < MUI_DP_INF * 0.5f) ? L->w : in->max_w;
    float own_h = (!isnan(L->h) && L->h < MUI_DP_INF * 0.5f) ? L->h : in->max_h;
    if (L->max_w > 0 && L->max_w < own_w) own_w = L->max_w;
    if (L->max_h > 0 && L->max_h < own_h) own_h = L->max_h;
    float avail_w = own_w - pad_x;
    float avail_h = own_h - pad_y;
    if (avail_w < 0) avail_w = 0;
    if (avail_h < 0) avail_h = 0;

    /* scroll view: the scroll axis is unbounded for content */
    bool scroll_y = (ui->flags[s] & (MUI_FLAG_SCROLL | MUI_FLAG_SCROLL_Y)) != 0;
    bool scroll_x = (ui->flags[s] & (MUI_FLAG_SCROLL | MUI_FLAG_SCROLL_X)) != 0;

    /* child constraints by mode (loose; combine after) */
    MuiConstraints cin = { 0, scroll_x ? MUI_DP_INF : avail_w,
                           0, scroll_y ? MUI_DP_INF : avail_h };
    if (L->mode == MUI_STACK || L->mode == MUI_ABSOLUTE ||
        L->mode == MUI_RELATIVE || L->mode == MUI_CONSTRAINT) {
        cin = (MuiConstraints){ 0, scroll_x ? MUI_DP_INF : avail_w,
                                0, scroll_y ? MUI_DP_INF : avail_h };
    } else if (L->mode == MUI_GRID && L->col_count > 0) {
        float gapx = L->gap * (L->col_count > 1 ? L->col_count - 1 : 0);
        float cw = (avail_w - gapx) / (float)L->col_count;
        cin.max_w = scroll_x ? MUI_DP_INF : (cw > 0 ? cw : 0);
        cin.max_h = scroll_y ? MUI_DP_INF : MUI_DP_INF;
    }

    /* measure visible children (they fill the want_* cache) */
    float want_w = 0, want_h = 0;
    for (uint32_t c = ui->first_child[s]; c; c = ui->next_sibling[c]) {
        if (!vis(ui, c)) continue;
        mui_measure_node(ui, c, &cin);
    }

    MuiLayoutMode eff_mode = (L->mode == MUI_DOCK && !has_docked_child(ui, s))
                                 ? MUI_FLEX : (MuiLayoutMode)L->mode;
    bool flex_mode = eff_mode == MUI_FLOW || eff_mode == MUI_FLEX;
    if (flex_mode) {
        bool rowm = eff_mode == MUI_FLOW || L->dir == MUI_ROW;
        bool do_wrap = (eff_mode == MUI_FLOW || L->wrap) && rowm;
        float line_main = 0, line_cross = 0, done_cross = 0;
        for (uint32_t c = ui->first_child[s]; c; c = ui->next_sibling[c]) {
            if (!vis(ui, c) || (ui->flags[c] & (MUI_FLAG_OVERLAY | MUI_FLAG_FLOATING)))
                continue;
            float m = rowm ? ui->want_w[c] : ui->want_h[c];
            float cr = rowm ? ui->want_h[c] : ui->want_w[c];
            if (do_wrap && line_main > 0 && line_main + L->gap + m > avail_w) {
                done_cross += line_cross + L->cross_gap;
                line_main = 0;
                line_cross = 0;
            }
            line_main += (line_main > 0 ? L->gap : 0) + m;
            if (cr > line_cross) line_cross = cr;
        }
        if (rowm) {
            want_w = line_main;
            want_h = done_cross + line_cross;
        } else {
            want_w = line_cross;
            want_h = line_main;
        }
    } else switch (eff_mode) {
    case MUI_STACK:
        for (uint32_t c = ui->first_child[s]; c; c = ui->next_sibling[c]) {
            if (!vis(ui, c)) continue;
            if (ui->want_w[c] > want_w) want_w = ui->want_w[c];
            if (ui->want_h[c] > want_h) want_h = ui->want_h[c];
        }
        break;
    case MUI_DOCK: {
        /* docked sizes are fixed by their own layout; the fill child hugs */
        float l = 0, r = 0, t = 0, b = 0, fw = 0, fh = 0;
        bool has_fill = false;
        for (uint32_t c = ui->first_child[s]; c; c = ui->next_sibling[c]) {
            if (!vis(ui, c) || (ui->flags[c] & MUI_FLAG_OVERLAY)) continue;
            MuiLayout *C = &ui->layout[c];
            float w = resolve_dim(C->w, ui->want_w[c], avail_w);
            float h = resolve_dim(C->h, ui->want_h[c], avail_h);
            switch (C->dock) {
            case MUI_DOCK_LEFT:  l += w + L->gap; break;
            case MUI_DOCK_RIGHT: r += w + L->gap; break;
            case MUI_DOCK_TOP:   t += h + L->gap; break;
            case MUI_DOCK_BOTTOM:b += h + L->gap; break;
            default:
                has_fill = true;
                fw = ui->want_w[c]; fh = ui->want_h[c];
                break;
            }
        }
        want_w = (has_fill ? fw : 0) + l + r;
        want_h = (has_fill ? fh : 0) + t + b;
        break;
    }
    case MUI_ABSOLUTE:
    case MUI_RELATIVE:
    case MUI_CONSTRAINT:
        want_w = 0; want_h = 0;
        for (uint32_t c = ui->first_child[s]; c; c = ui->next_sibling[c]) {
            if (!vis(ui, c)) continue;
            MuiLayout *C = &ui->layout[c];
            float x = C->x + (C->mode == MUI_ABSOLUTE || C->mode == MUI_RELATIVE
                              ? 0 : 0);
            float y = C->y;
            float w = resolve_dim(C->w, ui->want_w[c], avail_w);
            float h = resolve_dim(C->h, ui->want_h[c], avail_h);
            if (x + w > want_w) want_w = x + w;
            if (y + h > want_h) want_h = y + h;
        }
        break;
    case MUI_GRID: {
        uint32_t cols = L->col_count ? L->col_count : 1;
        float gapx = L->gap * (cols > 1 ? cols - 1 : 0);
        /* columns: fixed/fr tracks or equal; rows: max of row content */
        float tracks[MUI_MAX_TRACKS];
        float fixed_sum = 0, fr_sum = 0;
        uint32_t ntracks = L->col_count ? L->col_count : cols;
        if (ntracks > MUI_MAX_TRACKS) ntracks = MUI_MAX_TRACKS;
        for (uint32_t i = 0; i < ntracks; ++i) {
            MuiTrack *t = &L->col_tracks[i];
            if (L->col_count && t->kind == MUI_TRACK_FIXED) {
                tracks[i] = t->value; fixed_sum += t->value;
            } else if (L->col_count && t->kind == MUI_TRACK_FR) {
                fr_sum += t->value; tracks[i] = 0;
            } else {
                tracks[i] = 0;         /* auto / equal: from content */
            }
        }
        float content_w = 0;
        if (L->col_count) {
            float fr_left = avail_w - fixed_sum - gapx;
            for (uint32_t i = 0; i < ntracks; ++i) {
                MuiTrack *t = &L->col_tracks[i];
                if (t->kind == MUI_TRACK_FR && fr_sum > 0)
                    tracks[i] = fr_left * (t->value / fr_sum);
            }
            /* auto tracks: max child want in that column */
            uint32_t idx = 0;
            for (uint32_t c = ui->first_child[s]; c; c = ui->next_sibling[c]) {
                if (!vis(ui, c)) continue;
                MuiLayout *C = &ui->layout[c];
                uint32_t col = C->col_index != 0xFFFF ? C->col_index
                                                      : idx % ntracks;
                if (col < ntracks && L->col_tracks[col].kind == MUI_TRACK_AUTO &&
                    ui->want_w[c] > tracks[col])
                    tracks[col] = ui->want_w[c];
                idx++;
            }
            for (uint32_t i = 0; i < ntracks; ++i) content_w += tracks[i];
            content_w += gapx;
        } else {
            content_w = avail_w;
        }
        /* row heights: max want per row */
        float row_h = 0;
        uint32_t rows = 0, idx = 0;
        for (uint32_t c = ui->first_child[s]; c; c = ui->next_sibling[c]) {
            if (!vis(ui, c)) continue;
            uint32_t row = idx / cols;
            if (ui->want_h[c] > row_h) row_h = ui->want_h[c];
            rows = row + 1;
            idx++;
        }
        want_w = content_w;
        want_h = rows ? row_h * rows + L->cross_gap * (rows > 0 ? rows - 1 : 0)
                      : 0;
        break;
    }
    default:
        break;
    }

    if (ui->cls[s] && ui->cls[s]->measure) {
        MuiConstraints mout = { 0, 0, 0, 0 };
        ui->cls[s]->measure(ui, (MuiId){ s, ui->gen[s] }, cin,
                            mui_data(ui, s), &mout);
        if (mout.min_w > want_w) want_w = mout.min_w;
        if (mout.min_h > want_h) want_h = mout.min_h;
    } else if (!ui->first_child[s] && ui->text_len[s] > 0) {
        float tw = 0, th = 0;
        mui_text_measure(ui, s, avail_w < MUI_DP_INF * 0.5f ? avail_w : 0.0f,
                         &tw, &th);
        if (tw > want_w) want_w = tw;
        if (th > want_h) want_h = th;
    }

    want_w += pad_x;
    want_h += pad_y;

    /* own fixed size, aspect, min/max (MUI_INF fills during arrange, not measure) */
    if (!isnan(L->w) && L->w < MUI_DP_INF * 0.5f) want_w = L->w;
    if (!isnan(L->h) && L->h < MUI_DP_INF * 0.5f) want_h = L->h;
    if (L->aspect > 0 && isnan(L->w) && !isnan(L->h)) want_w = want_h * L->aspect;
    if (L->aspect > 0 && isnan(L->h) && !isnan(L->w)) want_h = want_w / L->aspect;
    if (want_w < L->min_w) want_w = L->min_w;
    if (want_h < L->min_h) want_h = L->min_h;
    if (want_w > L->max_w) want_w = L->max_w;
    if (want_h > L->max_h) want_h = L->max_h;

    ui->want_w[s] = want_w;
    ui->want_h[s] = want_h;
    ui->mc[s] = *in;
    ui->flags[s] |= MUI_FLAG_MEASURED;
    ui->flags[s] &= ~MUI_FLAG_DIRTY_LAYOUT;
}

/* ------------------------------------------------------------- arrange --- */

typedef struct ContentRect { float x, y, w, h; } ContentRect;

static ContentRect content_of(const MuiCtx *ui, uint32_t s) {
    const MuiLayout *L = &ui->layout[s];
    ContentRect r = { ui->box_x[s] + L->padding[3],
                      ui->box_y[s] + L->padding[0],
                      ui->box_w[s] - padding_sum(L, 0),
                      ui->box_h[s] - padding_sum(L, 1) };
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    if (s == ui->root_id.index) {
        float sc = ui->scale > 0 ? ui->scale : 1.0f;
        float it = ui->insets.top / sc, il = ui->insets.left / sc,
              ir = ui->insets.right / sc, ib = ui->insets.bottom / sc;
        r.x += il; r.y += it;
        r.w -= il + ir; r.h -= it + ib;
        if (r.w < 0) r.w = 0;
        if (r.h < 0) r.h = 0;
    }
    return r;
}

static void set_box(MuiCtx *ui, uint32_t s, float x, float y, float w, float h) {
    ui->box_x[s] = x;
    ui->box_y[s] = y;
    ui->box_w[s] = w;
    ui->box_h[s] = h;
}

static void arrange_flex(MuiCtx *ui, uint32_t p, ContentRect c) {
    MuiLayout *L = &ui->layout[p];
    bool row = (L->mode == MUI_FLOW) || (L->dir == MUI_ROW);

    /* count visible children first (frame arena for the index list) */
    uint32_t n = 0;
    for (uint32_t ch = ui->first_child[p]; ch; ch = ui->next_sibling[ch])
        if (vis(ui, ch) && !(ui->flags[ch] & MUI_FLAG_OVERLAY)) n++;
    uint32_t *k = mu_frame_allocator_alloc(&ui->frame, n * sizeof(uint32_t), 4);
    n = 0;
    for (uint32_t ch = ui->first_child[p]; ch; ch = ui->next_sibling[ch]) {
        if (!vis(ui, ch)) continue;
        if (ui->flags[ch] & MUI_FLAG_OVERLAY) {
            set_box(ui, ch, c.x, c.y, c.w, c.h);
            continue;
        }
        k[n++] = ch;
    }

    float main_avail = row ? c.w : c.h;
    float cross_avail = row ? c.h : c.w;
    float gap = L->gap;

    /* measure main sizes (fixed preferred, else want) */
    float total = 0;
    float max_cross = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t ch = k[i];
        MuiLayout *C = &ui->layout[ch];
        float m = row ? resolve_dim(C->w, ui->want_w[ch], main_avail)
                      : resolve_dim(C->h, ui->want_h[ch], main_avail);
        total += m;
        float cr = row ? resolve_dim(C->h, ui->want_h[ch], cross_avail)
                       : resolve_dim(C->w, ui->want_w[ch], cross_avail);
        if (cr > max_cross) max_cross = cr;
    }
    if (n > 1) total += gap * (float)(n - 1);

    float free_main = main_avail - total;
    /* grow/shrink distribution (single pass, proportional) */
    float grow_sum = 0, shrink_base = 0;
    for (uint32_t i = 0; i < n; ++i) {
        MuiLayout *C = &ui->layout[k[i]];
        grow_sum += C->flex_grow;
        float m = row ? resolve_dim(C->w, ui->want_w[k[i]], main_avail)
                      : resolve_dim(C->h, ui->want_h[k[i]], main_avail);
        shrink_base += m * (C->flex_shrink > 0 ? C->flex_shrink : 0);
    }

    float cursor = row ? c.x : c.y;
    /* line breaking (wrap) */
    float line_cross = 0;
    float line_main_used = 0;
    uint32_t line_start = 0;
    float line_origin_cross = row ? c.y : c.x;

    for (uint32_t i = 0; i <= n; ++i) {
        bool end = i == n;
        uint32_t ch = end ? 0 : k[i];
        MuiLayout *C = end ? NULL : &ui->layout[ch];
        float m = 0, cr = 0;
        if (!end) {
            m = row ? resolve_dim(C->w, ui->want_w[ch], main_avail)
                    : resolve_dim(C->h, ui->want_h[ch], main_avail);
            if (free_main > 0 && grow_sum > 0 && C->flex_grow > 0)
                m += free_main * (C->flex_grow / grow_sum);
            else if (free_main < 0 && shrink_base > 0 &&
                     (C->flex_shrink > 0)) {
                float part = (m * C->flex_shrink) / shrink_base;
                m += free_main * part;
                if (m < 0) m = 0;
            }
            cr = row ? resolve_dim(C->h, ui->want_h[ch], cross_avail)
                     : resolve_dim(C->w, ui->want_w[ch], cross_avail);
        }

        bool wrap_now = false;
        if (!end && L->wrap && line_main_used > 0 &&
            line_main_used + gap + m > main_avail + 0.5f)
            wrap_now = true;
        if (end || wrap_now) {
            /* close the line [line_start, i) */
            float used = line_main_used;
            float extra = 0;
            if (L->main_align == MUI_ALIGN_SPACE_BETWEEN && i - line_start > 1)
                extra = (main_avail - used) / (float)(i - line_start - 1);
            else if (L->main_align == MUI_ALIGN_SPACE_AROUND &&
                     i - line_start > 0) {
                extra = (main_avail - used) / (float)(i - line_start);
                cursor += extra * 0.5f;
            } else if (L->main_align == MUI_ALIGN_CENTER)
                cursor += (main_avail - used) * 0.5f;
            else if (L->main_align == MUI_ALIGN_END)
                cursor += main_avail - used;

            float cross_pos = line_origin_cross;
            if (L->cross_align == MUI_ALIGN_CENTER)
                cross_pos += (cross_avail - line_cross) * 0.5f;
            else if (L->cross_align == MUI_ALIGN_END)
                cross_pos += cross_avail - line_cross;

            float cur2 = cursor;
            for (uint32_t j = line_start; j < i; ++j) {
                uint32_t cc = k[j];
                MuiLayout *CL = &ui->layout[cc];
                float jm = row ? resolve_dim(CL->w, ui->want_w[cc], main_avail)
                               : resolve_dim(CL->h, ui->want_h[cc], main_avail);
                if (free_main > 0 && grow_sum > 0 && CL->flex_grow > 0)
                    jm += free_main * (CL->flex_grow / grow_sum);
                else if (free_main < 0 && shrink_base > 0 && CL->flex_shrink > 0) {
                    jm += free_main * ((jm * CL->flex_shrink) / shrink_base);
                    if (jm < 0) jm = 0;
                }
                float jcr = row ? resolve_dim(CL->h, ui->want_h[cc], cross_avail)
                                : resolve_dim(CL->w, ui->want_w[cc], cross_avail);
                float jc = cross_pos;
                float jcross = jcr;
                if (L->cross_align == MUI_ALIGN_STRETCH) {
                    if (row ? isnan(CL->h) : isnan(CL->w)) {
                        jcross = line_cross > 0 ? line_cross : cross_avail;
                        if (jcross > cross_avail) jcross = cross_avail;
                    }
                    jc = cross_pos;
                } else if (!row && isnan(CL->w) && CL->flex_grow > 0 && cross_avail > jcross) {
                    /* column child with flex_grow stretches horizontally too */
                    jcross = cross_avail;
                } else if (row && isnan(CL->h) && (ui->flags[cc] & (MUI_FLAG_SCROLL | MUI_FLAG_SCROLL_Y))) {
                    /* scrollable child in a row stretches vertically */
                    jcross = cross_avail;
                }
                if (row)
                    set_box(ui, cc, cur2, jc, jm, jcross);
                else
                    set_box(ui, cc, jc, cur2, jcross, jm);
                cur2 += jm + gap + extra;
            }
            if (end) break;
            /* start a new line */
            cursor = row ? c.x : c.y;
            line_origin_cross = (row ? c.y : c.x) + line_cross + L->cross_gap;
            line_main_used = 0;
            line_cross = 0;
            line_start = i;
            /* fall through to add i to the new line */
        }
        if (!end) {
            line_main_used += (line_main_used > 0 ? gap : 0) + m;
            if (cr > line_cross) line_cross = cr;
        }
    }
}

static void arrange_dock(MuiCtx *ui, uint32_t p, ContentRect c) {
    MuiLayout *L = &ui->layout[p];
    float gap = L->gap;
    float l = c.x, r = c.x + c.w, t = c.y, b = c.y + c.h;
    uint32_t fill = 0;
    for (uint32_t ch = ui->first_child[p]; ch; ch = ui->next_sibling[ch]) {
        if (!vis(ui, ch)) continue;
        if (ui->flags[ch] & MUI_FLAG_OVERLAY) {
            set_box(ui, ch, c.x, c.y, c.w, c.h);
            continue;
        }
        MuiLayout *C = &ui->layout[ch];
        float w = resolve_dim(C->w, ui->want_w[ch], r - l);
        float h = resolve_dim(C->h, ui->want_h[ch], b - t);
        switch (C->dock) {
        case MUI_DOCK_LEFT:
            set_box(ui, ch, l, t, w, b - t);
            l += w + gap;
            break;
        case MUI_DOCK_RIGHT:
            r -= w + gap;
            set_box(ui, ch, r, t, w, b - t);
            break;
        case MUI_DOCK_TOP:
            set_box(ui, ch, l, t, r - l, h);
            t += h + gap;
            break;
        case MUI_DOCK_BOTTOM:
            b -= h + gap;
            set_box(ui, ch, l, b, r - l, h);
            break;
        default:
            fill = ch;
            break;
        }
    }
    if (fill) set_box(ui, fill, l, t, r - l > 0 ? r - l : 0,
                      b - t > 0 ? b - t : 0);
}

void mui_arrange_children(MuiCtx *ui, uint32_t p) {
    if (!vis(ui, p)) return;
    MuiLayout *L = &ui->layout[p];
    ContentRect c = content_of(ui, p);
    MuiLayoutMode eff_mode = (L->mode == MUI_DOCK && !has_docked_child(ui, p))
                                 ? MUI_FLEX : (MuiLayoutMode)L->mode;

    switch (eff_mode) {
    case MUI_FLEX:
    case MUI_FLOW:
        arrange_flex(ui, p, c);
        break;
    case MUI_DOCK:
        arrange_dock(ui, p, c);
        break;
    case MUI_STACK:
        for (uint32_t ch = ui->first_child[p]; ch; ch = ui->next_sibling[ch]) {
            if (!vis(ui, ch)) continue;
            MuiLayout *C = &ui->layout[ch];
            float w = resolve_dim(C->w, ui->want_w[ch], c.w);
            float h = resolve_dim(C->h, ui->want_h[ch], c.h);
            float x = c.x, y = c.y;
            if (C->rel_align_x == MUI_ALIGN_CENTER) x += (c.w - w) * 0.5f;
            else if (C->rel_align_x == MUI_ALIGN_END) x += c.w - w;
            x += C->x;
            if (C->rel_align_y == MUI_ALIGN_CENTER) y += (c.h - h) * 0.5f;
            else if (C->rel_align_y == MUI_ALIGN_END) y += c.h - h;
            y += C->y;
            set_box(ui, ch, x, y, w, h);
        }
        break;
    case MUI_ABSOLUTE:
        for (uint32_t ch = ui->first_child[p]; ch; ch = ui->next_sibling[ch]) {
            if (!vis(ui, ch)) continue;
            MuiLayout *C = &ui->layout[ch];
            float w = resolve_dim(C->w, ui->want_w[ch], c.w);
            float h = resolve_dim(C->h, ui->want_h[ch], c.h);
            set_box(ui, ch, c.x + C->x, c.y + C->y, w, h);
        }
        break;
    case MUI_RELATIVE:
        for (uint32_t ch = ui->first_child[p]; ch; ch = ui->next_sibling[ch]) {
            if (!vis(ui, ch)) continue;
            MuiLayout *C = &ui->layout[ch];
            float w = resolve_dim(C->w, ui->want_w[ch], c.w);
            float h = resolve_dim(C->h, ui->want_h[ch], c.h);
            float x = c.x + C->x, y = c.y + C->y;
            if (C->rel_before) {
                uint32_t b = C->rel_before;
                if (mui_slot_live(ui, b)) {
                    if (C->rel_align_x == MUI_ALIGN_END)
                        x = ui->box_x[b] - w - C->x;
                    else x = ui->box_x[b] + ui->box_w[b] + C->x;
                }
            }
            if (C->rel_after) {
                uint32_t a = C->rel_after;
                if (mui_slot_live(ui, a)) {
                    if (C->rel_align_y == MUI_ALIGN_END)
                        y = ui->box_y[a] - h - C->y;
                    else y = ui->box_y[a] + ui->box_h[a] + C->y;
                }
            }
            set_box(ui, ch, x, y, w, h);
        }
        break;
    case MUI_CONSTRAINT:
        for (uint32_t ch = ui->first_child[p]; ch; ch = ui->next_sibling[ch]) {
            if (!vis(ui, ch)) continue;
            MuiLayout *C = &ui->layout[ch];
            float w = !isnan(C->w) ? C->w : ui->want_w[ch];
            float h = !isnan(C->h) ? C->h : ui->want_h[ch];
            float l = C->anchor_off[0], r = C->anchor_off[1];
            float t = C->anchor_off[2], b = C->anchor_off[3];
            float x = c.x + C->x, y = c.y + C->y;
            bool has_l = (C->anchors & MUI_ANCHOR_LEFT) && !isnan(l);
            bool has_r = (C->anchors & MUI_ANCHOR_RIGHT) && !isnan(r);
            bool has_t = (C->anchors & MUI_ANCHOR_TOP) && !isnan(t);
            bool has_b = (C->anchors & MUI_ANCHOR_BOTTOM) && !isnan(b);
            if (has_l && has_r) { x = c.x + l; w = c.w - l - r; }
            else if (has_l) x = c.x + l;
            else if (has_r) x = c.x + c.w - r - w;
            if (has_t && has_b) { y = c.y + t; h = c.h - t - b; }
            else if (has_t) y = c.y + t;
            else if (has_b) y = c.y + c.h - b - h;
            if (C->anchors & MUI_ANCHOR_CENTER_X) x = c.x + (c.w - w) * 0.5f;
            if (C->anchors & MUI_ANCHOR_CENTER_Y) y = c.y + (c.h - h) * 0.5f;
            set_box(ui, ch, x, y, w, h);
        }
        break;
    case MUI_GRID: {
        uint32_t cols = L->col_count ? L->col_count : 1;
        if (cols > MUI_MAX_TRACKS) cols = MUI_MAX_TRACKS;
        float gapx = L->gap, gapy = L->cross_gap;

        float tracks[MUI_MAX_TRACKS];
        float fixed_sum = 0, fr_sum = 0;
        for (uint32_t i = 0; i < (L->col_count ? L->col_count : cols); ++i) {
            MuiTrack *t = &L->col_tracks[i];
            if (L->col_count && t->kind == MUI_TRACK_FIXED) {
                tracks[i] = t->value; fixed_sum += t->value;
            } else if (L->col_count && t->kind == MUI_TRACK_FR) {
                fr_sum += t->value; tracks[i] = 0;
            } else tracks[i] = 0;
        }
        uint32_t nt = L->col_count ? L->col_count : cols;
        if (nt > MUI_MAX_TRACKS) nt = MUI_MAX_TRACKS;
        if (L->col_count && fr_sum > 0) {
            float left = c.w - fixed_sum - gapx * (nt > 1 ? nt - 1 : 0);
            for (uint32_t i = 0; i < nt; ++i)
                if (L->col_tracks[i].kind == MUI_TRACK_FR)
                    tracks[i] = left * (L->col_tracks[i].value / fr_sum);
        }
        if (!L->col_count) {
            float each = nt > 0 ? (c.w - gapx * (nt - 1)) / (float)nt : c.w;
            for (uint32_t i = 0; i < nt; ++i) tracks[i] = each > 0 ? each : 0;
        } else {
            /* auto columns from content */
            uint32_t idx = 0;
            for (uint32_t ch = ui->first_child[p]; ch; ch = ui->next_sibling[ch]) {
                if (!vis(ui, ch)) continue;
                MuiLayout *C = &ui->layout[ch];
                uint32_t col = C->col_index != 0xFFFF ? C->col_index : idx % nt;
                if (col < nt && L->col_tracks[col].kind == MUI_TRACK_AUTO &&
                    ui->want_w[ch] > tracks[col])
                    tracks[col] = ui->want_w[ch];
                idx++;
            }
        }

        /* row heights from content (single row heuristic per row index) */
        float row_h[MUI_MAX_TRACKS * 4];
        uint32_t row_cap = sizeof row_h / sizeof row_h[0];
        memset(row_h, 0, sizeof row_h);
        uint32_t idx = 0, max_row = 0;
        for (uint32_t ch = ui->first_child[p]; ch; ch = ui->next_sibling[ch]) {
            if (!vis(ui, ch)) continue;
            MuiLayout *C = &ui->layout[ch];
            uint32_t row = C->row_index != 0xFFFF ? C->row_index : idx / cols;
            if (row < row_cap) {
                if (ui->want_h[ch] > row_h[row]) row_h[row] = ui->want_h[ch];
                if (row + 1 > max_row) max_row = row + 1;
            }
            idx++;
        }

        float x0 = c.x;
        idx = 0;
        for (uint32_t ch = ui->first_child[p]; ch; ch = ui->next_sibling[ch]) {
            if (!vis(ui, ch)) continue;
            MuiLayout *C = &ui->layout[ch];
            uint32_t col = C->col_index != 0xFFFF ? C->col_index : idx % cols;
            uint32_t row = C->row_index != 0xFFFF ? C->row_index : idx / cols;
            if (col >= nt) col = nt - 1;
            float x = x0;
            for (uint32_t i = 0; i < col; ++i) x += tracks[i] + gapx;
            float y = c.y;
            for (uint32_t i = 0; i < row && i < row_cap; ++i)
                y += row_h[i] + gapy;
            float span_w = tracks[col];
            for (uint32_t s2 = 1; s2 < C->col_span && col + s2 < nt; ++s2)
                span_w += tracks[col + s2] + gapx;
            float span_h = row < row_cap ? row_h[row] : 0;
            float w = !isnan(C->w) ? C->w : span_w;
            float h = !isnan(C->h) ? C->h : span_h;
            if (C->col_span > 1 || C->row_span > 1) {
                /* multi-row span: add following row heights */
                for (uint32_t s2 = 1; s2 < C->row_span && row + s2 < row_cap;
                     ++s2)
                    span_h += row_h[row + s2] + gapy;
                if (isnan(C->h)) h = span_h;
            }
            set_box(ui, ch, x, y, w, h);
            idx++;
        }
        (void)max_row;
        break;
    }
    }

    /* scroll: shift the content child by the offset and clamp */
    if (ui->flags[p] & (MUI_FLAG_SCROLL | MUI_FLAG_SCROLL_X | MUI_FLAG_SCROLL_Y)) {
        uint32_t ch = ui->first_child[p];
        while (ch && !vis(ui, ch)) ch = ui->next_sibling[ch];
        if (ch) {
            float sc = ui->scale > 0 ? ui->scale : 1.0f;
            float sx = ui->scroll_x[p] / sc, sy = ui->scroll_y[p] / sc;
            if (sx > 0) sx = 0;
            if (sy > 0) sy = 0;
            float max_sx = 0, max_sy = 0;
            if (ui->flags[p] & (MUI_FLAG_SCROLL | MUI_FLAG_SCROLL_X))
                max_sx = ui->box_w[ch] - c.w;
            if (ui->flags[p] & (MUI_FLAG_SCROLL | MUI_FLAG_SCROLL_Y))
                max_sy = ui->box_h[ch] - c.h;
            if (max_sx < 0) max_sx = 0;
            if (max_sy < 0) max_sy = 0;
            if (sx < -max_sx) sx = -max_sx;
            if (sy < -max_sy) sy = -max_sy;
            ui->scroll_x[p] = sx * sc;
            ui->scroll_y[p] = sy * sc;
            ui->box_x[ch] += sx;
            ui->box_y[ch] += sy;
        }
    }
}

/* ---------------------------------------------------------------- run --- */

void mui_layout_run(MuiCtx *ui, MuiLayoutPass *out) {
    if (!ui->root_id.index || !mui_slot_live(ui, ui->root_id.index)) return;
    uint32_t root = ui->root_id.index;
    if (ui->scale <= 0) ui->scale = 1.0f;

    MuiLayout *R = &ui->layout[root];
    MuiConstraints root_in = {
        0, !isnan(R->w) ? R->w : MUI_DP_INF,
        0, !isnan(R->h) ? R->h : MUI_DP_INF,
    };
    mui_measure_node(ui, root, &root_in);

    /* root box from its layout (window size, dp) */
    float w = isnan(R->w) ? ui->want_w[root] : R->w;
    float h = isnan(R->h) ? ui->want_h[root] : R->h;
    set_box(ui, root, 0, 0, w, h);

    /* preorder: parents already have boxes when we arrange their children */
    for (uint32_t i = 0; i < ui->order_count; ++i)
        mui_arrange_children(ui, ui->order[i].index);

    /* dp -> px sweep */
    float sc = ui->scale;
    for (uint32_t i = 0; i < ui->order_count; ++i) {
        uint32_t s = ui->order[i].index;
        ui->box_x[s] *= sc;
        ui->box_y[s] *= sc;
        ui->box_w[s] *= sc;
        ui->box_h[s] *= sc;
    }

    clear_layout_bits(ui);
    if (out) out->nodes_visited = ui->order_count;
}

static void clear_layout_bits(MuiCtx *ui) {
    for (uint32_t i = 0; i < ui->order_count; ++i)
        ui->flags[ui->order[i].index] &= ~MUI_FLAG_DIRTY_LAYOUT;
}

/* ----------------------------------------------------------- queries --- */

MuiSizeClass mui_size_class_dp(float box_w_dp, float bp_medium, float bp_expanded) {
    if (box_w_dp >= bp_expanded) return MUI_SIZE_EXPANDED;
    if (box_w_dp >= bp_medium) return MUI_SIZE_MEDIUM;
    return MUI_SIZE_COMPACT;
}
