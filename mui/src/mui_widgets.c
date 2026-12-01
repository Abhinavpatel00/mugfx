/* mui_widgets.c -- built-in widgets as static-const MuiWidgetClass tables.
 *
 * Composition over inheritance: every widget is a plain node + class table +
 * small POD payload in ui->data_pool (<= MUI_DATA_STRIDE bytes). Constructors
 * set no inline MuiStyle overrides so theme switches restyle everything.
 */
#include "internal/mui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------- helpers / events --- */

static void fire_event(MuiCtx *ui, MuiEventType type, MuiId target) {
    MuiEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = (uint16_t)type;
    mui_route(ui, &ev, target);
}

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static void ensure_overlay_last(MuiCtx *ui) {
    /* Keep any MUI_FLAG_OVERLAY child of root at the tail of root's sibling
     * list so overlays always paint last and hit-test first. */
    uint32_t root = ui->root_id.index;
    if (!root) return;
    uint32_t ov = 0;
    for (uint32_t c = ui->first_child[root]; c; c = ui->next_sibling[c]) {
        if (ui->flags[c] & MUI_FLAG_OVERLAY) { ov = c; break; }
    }
    if (!ov || !ui->next_sibling[ov]) return;

    uint32_t prev = ui->prev_sibling[ov], nxt = ui->next_sibling[ov];
    if (prev) ui->next_sibling[prev] = nxt;
    else ui->first_child[root] = nxt;
    if (nxt) ui->prev_sibling[nxt] = prev;

    uint32_t tail = ui->first_child[root];
    while (tail && ui->next_sibling[tail]) tail = ui->next_sibling[tail];
    if (tail) {
        ui->next_sibling[tail] = ov;
        ui->prev_sibling[ov] = tail;
    } else {
        ui->first_child[root] = ov;
        ui->prev_sibling[ov] = 0;
    }
    ui->next_sibling[ov] = 0;
    mui_dirty(ui, root, MUI_DIRTY_ORDER | MUI_DIRTY_PAINT);
}

/* -------------------------------------------------------- root & box --- */

const MuiWidgetClass mui_root_class = {
    .name = "root",
};

const MuiWidgetClass mui_box_class = {
    .name = "box",
};

MuiId mui_box(MuiCtx *ui, MuiId parent, const MuiLayout *layout) {
    MuiId id = mui_node(ui, parent, &mui_box_class);
    /* Plain containers shouldn't swallow hits meant for ancestors unless
     * given a handler, except root children still route children first. */
    ui->flags[id.index] &= ~MUI_FLAG_HIT;
    if (layout) mui_set_layout(ui, id, layout);
    if (parent.index == ui->root_id.index) ensure_overlay_last(ui);
    return id;
}

/* ----------------------------------------------------- label & button --- */

static const MuiWidgetClass label_class = {
    .name = "label",
};

MuiId mui_label(MuiCtx *ui, MuiId parent, const char *utf8) {
    MuiId id = mui_node(ui, parent, &label_class);
    ui->flags[id.index] &= ~MUI_FLAG_HIT;   /* clicks pass through to row/btn */
    if (utf8) mui_set_text(ui, id, utf8);
    return id;
}

MuiId mui_rich_text(MuiCtx *ui, MuiId parent, const char *utf8) {
    return mui_label(ui, parent, utf8);
}

static bool press_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    (void)data;
    if (ev->type == MUI_EVENT_POINTER_DOWN) {
        mui_set_state(ui, id, MUI_STATE_PRESSED, 0);
        return false;
    }
    if (ev->type == MUI_EVENT_POINTER_UP ||
        ev->type == MUI_EVENT_POINTER_CANCEL) {
        mui_set_state(ui, id, 0, MUI_STATE_PRESSED);
        return false;
    }
    return false;
}

static const MuiWidgetClass button_class = {
    .name = "button",
    .on_event = press_event,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_FOCUSABLE | MUI_FLAG_HIGHLIGHT,
};

MuiId mui_button(MuiCtx *ui, MuiId parent, const char *label) {
    MuiId id = mui_node(ui, parent, &button_class);
    mui_set_layout(ui, id, &(MuiLayout){
        .padding = { 8.0f, 16.0f, 8.0f, 16.0f },
        .min_h   = 36.0f,
    });
    if (label) mui_set_text(ui, id, label);
    return id;
}

/* -------------------------------------------------------------- image --- */

static void image_measure(MuiCtx *ui, MuiId id, MuiConstraints in,
                          void *data, MuiConstraints *out) {
    (void)in; (void)data;
    MuiImage img = ui->image_ref[id.index];
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    if (img.index && img.index < ui->render.images.cap) {
        const MuiImageSlot *is = &ui->render.images.slots[img.index];
        if ((is->gen & 1) && is->w && is->h) {
            out->min_w = (float)is->w / sc;
            out->min_h = (float)is->h / sc;
            return;
        }
    }
    out->min_w = 64.0f;
    out->min_h = 64.0f;
}

static void image_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                        const MuiStyle *st, void *data, MuiPaint *p) {
    (void)data;
    MuiRect r = { box->x, box->y, box->w, box->h };
    if (st->bg.a) mui_paint_rounded_rect(p, r, st->radius, st->bg);
    mui_paint_image(p, r, ui->image_ref[id.index],
                    (MuiColor){ 255, 255, 255, 255 });
}

static const MuiWidgetClass image_class = {
    .name     = "image",
    .measure  = image_measure,
    .on_paint = image_paint,
};

MuiId mui_image(MuiCtx *ui, MuiId parent, MuiImage image) {
    MuiId id = mui_node(ui, parent, &image_class);
    ui->flags[id.index] &= ~MUI_FLAG_HIT;
    ui->image_ref[id.index] = image;
    return id;
}

/* ------------------------------------------------------------- slider --- */

typedef struct SliderData {
    float *val;
    float  min, max;
} SliderData;
_Static_assert(sizeof(SliderData) <= MUI_DATA_STRIDE, "SliderData fits");

static void slider_measure(MuiCtx *ui, MuiId id, MuiConstraints in,
                           void *data, MuiConstraints *out) {
    (void)ui; (void)id; (void)in; (void)data;
    out->min_w = 160.0f;
    out->min_h = 28.0f;
}

static void slider_set_from_x(MuiCtx *ui, MuiId id, SliderData *d, float px_x) {
    if (!d->val) return;
    uint32_t s = id.index;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    float pad = 10.0f * sc;
    float x0 = ui->box_x[s] + pad;
    float w  = ui->box_w[s] - 2.0f * pad;
    float t  = (w > 1.0f) ? clampf((px_x - x0) / w, 0.0f, 1.0f) : 0.0f;
    float nv = d->min + t * (d->max - d->min);
    if (fabsf(nv - *d->val) > 1e-6f) {
        *d->val = nv;
        mui_invalidate(ui, id, MUI_DIRTY_PAINT);
        fire_event(ui, MUI_EVENT_VALUE_CHANGED, id);
    }
}

static bool slider_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    SliderData *d = data;
    if (ev->type == MUI_EVENT_POINTER_DOWN) {
        mui_set_state(ui, id, MUI_STATE_PRESSED, 0);
        slider_set_from_x(ui, id, d, ev->pointer.pos.x);
        return true;
    }
    if (ev->type == MUI_EVENT_POINTER_MOVE &&
        (ui->state[id.index] & MUI_STATE_PRESSED)) {
        slider_set_from_x(ui, id, d, ev->pointer.pos.x);
        return true;
    }
    if (ev->type == MUI_EVENT_POINTER_UP ||
        ev->type == MUI_EVENT_POINTER_CANCEL) {
        mui_set_state(ui, id, 0, MUI_STATE_PRESSED);
        return true;
    }
    if (ev->type == MUI_EVENT_KEY_DOWN && d->val) {
        float step = (d->max - d->min) * 0.05f;
        if (ev->key.key == MUI_KEY_LEFT || ev->key.key == MUI_KEY_DOWN) {
            *d->val = clampf(*d->val - step, d->min, d->max);
            mui_invalidate(ui, id, MUI_DIRTY_PAINT);
            fire_event(ui, MUI_EVENT_VALUE_CHANGED, id);
            return true;
        }
        if (ev->key.key == MUI_KEY_RIGHT || ev->key.key == MUI_KEY_UP) {
            *d->val = clampf(*d->val + step, d->min, d->max);
            mui_invalidate(ui, id, MUI_DIRTY_PAINT);
            fire_event(ui, MUI_EVENT_VALUE_CHANGED, id);
            return true;
        }
    }
    return false;
}

static void slider_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                         const MuiStyle *st, void *data, MuiPaint *p) {
    (void)id;
    SliderData *d = data;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    float v = d->val ? *d->val : d->min;
    float span = (d->max > d->min) ? (d->max - d->min) : 1.0f;
    float t = clampf((v - d->min) / span, 0.0f, 1.0f);

    float thumb_r = 9.0f * sc;
    float track_h = 6.0f * sc;
    float x0 = box->x + thumb_r;
    float tw = box->w - 2.0f * thumb_r;
    if (tw < 1.0f) tw = 1.0f;
    float cy = box->y + box->h * 0.5f;

    float tr_rad[4] = { track_h * 0.5f, track_h * 0.5f,
                        track_h * 0.5f, track_h * 0.5f };
    mui_paint_rounded_rect(p, (MuiRect){ x0, cy - track_h * 0.5f, tw, track_h },
                           tr_rad, st->bg);
    if (t > 0.001f) {
        mui_paint_rounded_rect(
            p, (MuiRect){ x0, cy - track_h * 0.5f, tw * t, track_h },
            tr_rad, st->fg);
    }

    float tx = x0 + tw * t;
    float th_rad[4] = { thumb_r, thumb_r, thumb_r, thumb_r };
    mui_paint_rounded_rect(
        p, (MuiRect){ tx - thumb_r, cy - thumb_r, thumb_r * 2.0f, thumb_r * 2.0f },
        th_rad, st->fg);
}

static const MuiWidgetClass slider_class = {
    .name          = "slider",
    .data_size     = sizeof(SliderData),
    .data_align    = _Alignof(SliderData),
    .measure       = slider_measure,
    .on_event      = slider_event,
    .on_paint      = slider_paint,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_FOCUSABLE |
                     MUI_FLAG_DRAGGABLE | MUI_FLAG_HIGHLIGHT,
};

MuiId mui_slider(MuiCtx *ui, MuiId parent, float *value, float min, float max) {
    MuiId id = mui_node(ui, parent, &slider_class);
    SliderData *d = mui_data(ui, id.index);
    d->val = value;
    d->min = min;
    d->max = max;
    mui_set_layout(ui, id, &(MuiLayout){
        .w = MUI_INF, .min_w = 140.0f, .h = 28.0f,
    });
    return id;
}

/* ------------------------------------------------------------- switch --- */

typedef struct SwitchData { bool *val; } SwitchData;
_Static_assert(sizeof(SwitchData) <= MUI_DATA_STRIDE, "SwitchData fits");

static void switch_measure(MuiCtx *ui, MuiId id, MuiConstraints in,
                           void *data, MuiConstraints *out) {
    (void)ui; (void)id; (void)in; (void)data;
    out->min_w = 46.0f;
    out->min_h = 26.0f;
}

static bool switch_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    SwitchData *d = data;
    if (ev->type == MUI_EVENT_ACTIVATE && d->val) {
        *d->val = !*d->val;
        if (*d->val) mui_set_state(ui, id, MUI_STATE_CHECKED, 0);
        else         mui_set_state(ui, id, 0, MUI_STATE_CHECKED);
        fire_event(ui, MUI_EVENT_VALUE_CHANGED, id);
        return true;
    }
    return false;
}

static void switch_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                         const MuiStyle *st, void *data, MuiPaint *p) {
    (void)id;
    SwitchData *d = data;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    bool on = d->val && *d->val;

    float pw = 46.0f * sc, ph = 26.0f * sc;
    float px = box->x, py = box->y + (box->h - ph) * 0.5f;
    float pr[4] = { ph * 0.5f, ph * 0.5f, ph * 0.5f, ph * 0.5f };
    mui_paint_rounded_rect(p, (MuiRect){ px, py, pw, ph }, pr, st->bg);

    float d_sz = 20.0f * sc;
    float pad  = 3.0f * sc;
    float kx   = on ? (px + pw - pad - d_sz) : (px + pad);
    float ky   = py + (ph - d_sz) * 0.5f;
    float kr[4] = { d_sz * 0.5f, d_sz * 0.5f, d_sz * 0.5f, d_sz * 0.5f };
    mui_paint_rounded_rect(p, (MuiRect){ kx, ky, d_sz, d_sz }, kr, st->fg);
}

static const MuiWidgetClass switch_class = {
    .name          = "switch",
    .data_size     = sizeof(SwitchData),
    .data_align    = _Alignof(SwitchData),
    .measure       = switch_measure,
    .on_event      = switch_event,
    .on_paint      = switch_paint,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_FOCUSABLE | MUI_FLAG_HIGHLIGHT,
};

MuiId mui_switch(MuiCtx *ui, MuiId parent, bool *value) {
    MuiId id = mui_node(ui, parent, &switch_class);
    SwitchData *d = mui_data(ui, id.index);
    d->val = value;
    if (value && *value) mui_set_state(ui, id, MUI_STATE_CHECKED, 0);
    return id;
}

/* ----------------------------------------------------------- checkbox --- */

typedef struct CheckData { bool *val; } CheckData;
_Static_assert(sizeof(CheckData) <= MUI_DATA_STRIDE, "CheckData fits");

static void check_measure(MuiCtx *ui, MuiId id, MuiConstraints in,
                          void *data, MuiConstraints *out) {
    (void)in; (void)data;
    float tw = 0, th = 0;
    if (ui->text_len[id.index])
        mui_text_measure(ui, id.index, 0.0f, &tw, &th);
    out->min_w = 20.0f + (tw > 0.0f ? 8.0f + tw : 0.0f);
    out->min_h = th > 24.0f ? th : 24.0f;
}

static bool check_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    CheckData *d = data;
    if (ev->type == MUI_EVENT_ACTIVATE && d->val) {
        *d->val = !*d->val;
        if (*d->val) mui_set_state(ui, id, MUI_STATE_CHECKED, 0);
        else         mui_set_state(ui, id, 0, MUI_STATE_CHECKED);
        fire_event(ui, MUI_EVENT_VALUE_CHANGED, id);
        return true;
    }
    return false;
}

static void check_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                        const MuiStyle *st, void *data, MuiPaint *p) {
    CheckData *d = data;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    bool on = d->val && *d->val;

    float bsz = 20.0f * sc;
    float bx = box->x;
    float by = box->y + (box->h - bsz) * 0.5f;
    MuiRect ind = { bx, by, bsz, bsz };
    float rad[4] = { st->radius[0] * sc, st->radius[1] * sc,
                     st->radius[2] * sc, st->radius[3] * sc };
    if (st->bg.a) mui_paint_rounded_rect(p, ind, rad, st->bg);
    if (st->border_width > 0 && st->border_color.a)
        mui_paint_border(p, ind, rad, st->border_width * sc, st->border_color);

    if (on) {
        MuiVec2 a = { bx + bsz * 0.22f, by + bsz * 0.52f };
        MuiVec2 m = { bx + bsz * 0.44f, by + bsz * 0.74f };
        MuiVec2 b = { bx + bsz * 0.78f, by + bsz * 0.28f };
        mui_paint_line(p, a, m, 2.2f * sc, st->fg);
        mui_paint_line(p, m, b, 2.2f * sc, st->fg);
    }

    uint32_t s = id.index;
    if (ui->text_len[s] && ui->text_ptr[s]) {
        float lx = bx + bsz + 8.0f * sc;
        MuiRect lr = { lx, box->y, box->w - (lx - box->x), box->h };
        mui_paint_text_span(ui, p, lr, ui->text_ptr[s], ui->text_len[s],
                            ui->text_gen[s],
                            st->type.size > 0 ? st->type.size : 15.0f,
                            ui->theme.colors[MUI_T_ON_SURFACE], MUI_TEXT_LEFT);
    }
}

static const MuiWidgetClass checkbox_class = {
    .name          = "checkbox",
    .data_size     = sizeof(CheckData),
    .data_align    = _Alignof(CheckData),
    .measure       = check_measure,
    .on_event      = check_event,
    .on_paint      = check_paint,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_FOCUSABLE | MUI_FLAG_HIGHLIGHT,
};

MuiId mui_checkbox(MuiCtx *ui, MuiId parent, bool *value, const char *label) {
    MuiId id = mui_node(ui, parent, &checkbox_class);
    CheckData *d = mui_data(ui, id.index);
    d->val = value;
    if (label) mui_set_text(ui, id, label);
    if (value && *value) mui_set_state(ui, id, MUI_STATE_CHECKED, 0);
    return id;
}

/* -------------------------------------------------------------- radio --- */

typedef struct RadioData {
    uint32_t *group;
    uint32_t  val;
} RadioData;
_Static_assert(sizeof(RadioData) <= MUI_DATA_STRIDE, "RadioData fits");

static const MuiWidgetClass radio_class;

static bool radio_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    RadioData *d = data;
    if (ev->type == MUI_EVENT_ACTIVATE && d->group) {
        if (*d->group != d->val) {
            *d->group = d->val;
            /* Sync sibling radios bound to the same group pointer. */
            uint32_t par = ui->parent[id.index];
            for (uint32_t c = par ? ui->first_child[par] : 0; c;
                 c = ui->next_sibling[c]) {
                if (ui->cls[c] != &radio_class) continue;
                RadioData *rd = mui_data(ui, c);
                if (rd->group == d->group) {
                    MuiId cid = { c, ui->gen[c] };
                    if (rd->val == *d->group)
                        mui_set_state(ui, cid, MUI_STATE_CHECKED, 0);
                    else
                        mui_set_state(ui, cid, 0, MUI_STATE_CHECKED);
                }
            }
            fire_event(ui, MUI_EVENT_VALUE_CHANGED, id);
        }
        return true;
    }
    return false;
}

static void radio_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                        const MuiStyle *st, void *data, MuiPaint *p) {
    RadioData *d = data;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    bool on = d->group && (*d->group == d->val);

    float bsz = 20.0f * sc;
    float bx  = box->x;
    float by  = box->y + (box->h - bsz) * 0.5f;
    float rad[4] = { bsz * 0.5f, bsz * 0.5f, bsz * 0.5f, bsz * 0.5f };
    mui_paint_border(p, (MuiRect){ bx, by, bsz, bsz }, rad,
                     (st->border_width > 0 ? st->border_width : 2.0f) * sc,
                     st->border_color.a ? st->border_color : st->fg);
    if (on) {
        float dot = 10.0f * sc;
        float dr[4] = { dot * 0.5f, dot * 0.5f, dot * 0.5f, dot * 0.5f };
        mui_paint_rounded_rect(
            p, (MuiRect){ bx + (bsz - dot) * 0.5f, by + (bsz - dot) * 0.5f,
                          dot, dot },
            dr, st->fg);
    }

    uint32_t s = id.index;
    if (ui->text_len[s] && ui->text_ptr[s]) {
        float lx = bx + bsz + 8.0f * sc;
        MuiRect lr = { lx, box->y, box->w - (lx - box->x), box->h };
        mui_paint_text_span(ui, p, lr, ui->text_ptr[s], ui->text_len[s],
                            ui->text_gen[s],
                            st->type.size > 0 ? st->type.size : 15.0f,
                            ui->theme.colors[MUI_T_ON_SURFACE], MUI_TEXT_LEFT);
    }
}

static const MuiWidgetClass radio_class = {
    .name          = "radio",
    .data_size     = sizeof(RadioData),
    .data_align    = _Alignof(RadioData),
    .measure       = check_measure,
    .on_event      = radio_event,
    .on_paint      = radio_paint,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_FOCUSABLE | MUI_FLAG_HIGHLIGHT,
};

MuiId mui_radio(MuiCtx *ui, MuiId parent, uint32_t *group_value,
                uint32_t this_value, const char *label) {
    MuiId id = mui_node(ui, parent, &radio_class);
    RadioData *d = mui_data(ui, id.index);
    d->group = group_value;
    d->val   = this_value;
    if (label) mui_set_text(ui, id, label);
    if (group_value && *group_value == this_value)
        mui_set_state(ui, id, MUI_STATE_CHECKED, 0);
    return id;
}

/* ----------------------------------------------------------- progress --- */

typedef struct ProgressData { float *val01; } ProgressData;
_Static_assert(sizeof(ProgressData) <= MUI_DATA_STRIDE, "ProgressData fits");

static void progress_measure(MuiCtx *ui, MuiId id, MuiConstraints in,
                             void *data, MuiConstraints *out) {
    (void)ui; (void)id; (void)in; (void)data;
    out->min_w = 140.0f;
    out->min_h = 8.0f;
}

static void progress_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                           const MuiStyle *st, void *data, MuiPaint *p) {
    (void)ui; (void)id;
    ProgressData *d = data;
    float t = d->val01 ? clampf(*d->val01, 0.0f, 1.0f) : 0.0f;
    float r[4] = { box->h * 0.5f, box->h * 0.5f, box->h * 0.5f, box->h * 0.5f };
    mui_paint_rounded_rect(p, (MuiRect){ box->x, box->y, box->w, box->h },
                           r, st->bg);
    if (t > 0.001f) {
        mui_paint_rounded_rect(
            p, (MuiRect){ box->x, box->y, box->w * t, box->h }, r, st->fg);
    }
}

static const MuiWidgetClass progress_class = {
    .name       = "progress",
    .data_size  = sizeof(ProgressData),
    .data_align = _Alignof(ProgressData),
    .measure    = progress_measure,
    .on_paint   = progress_paint,
};

MuiId mui_progress(MuiCtx *ui, MuiId parent, float *value01) {
    MuiId id = mui_node(ui, parent, &progress_class);
    ui->flags[id.index] &= ~MUI_FLAG_HIT;
    ProgressData *d = mui_data(ui, id.index);
    d->val01 = value01;
    mui_set_layout(ui, id, &(MuiLayout){
        .w = MUI_INF, .min_w = 120.0f, .h = 8.0f,
    });
    return id;
}

/* --------------------------------------------------------- text field --- */

typedef struct TextFieldData {
    MuiTextBuffer *buf;
    const char    *placeholder;
    uint32_t       placeholder_len;
    uint32_t       caret;
    uint32_t       edit_gen;
} TextFieldData;
_Static_assert(sizeof(TextFieldData) <= MUI_DATA_STRIDE, "TextFieldData fits");

static void tf_measure(MuiCtx *ui, MuiId id, MuiConstraints in,
                       void *data, MuiConstraints *out) {
    (void)ui; (void)id; (void)in; (void)data;
    out->min_w = 160.0f;
    out->min_h = 40.0f;
}

static uint32_t utf8_prev(const char *s, uint32_t pos) {
    if (!pos) return 0;
    pos--;
    while (pos > 0 && ((uint8_t)s[pos] & 0xC0u) == 0x80u) pos--;
    return pos;
}

static uint32_t utf8_next(const char *s, uint32_t len, uint32_t pos) {
    if (pos >= len) return len;
    pos++;
    while (pos < len && ((uint8_t)s[pos] & 0xC0u) == 0x80u) pos++;
    return pos;
}

static void tf_insert(TextFieldData *d, const char *txt, uint32_t n) {
    MuiTextBuffer *b = d->buf;
    if (!b || !b->data || b->cap < 2 || !n) return;
    if (d->caret > b->len) d->caret = b->len;
    uint32_t room = (b->cap - 1 > b->len) ? (b->cap - 1 - b->len) : 0;
    if (n > room) n = room;
    if (!n) return;
    memmove(b->data + d->caret + n, b->data + d->caret,
            b->len - d->caret + 1);
    memcpy(b->data + d->caret, txt, n);
    b->len += n;
    d->caret += n;
    b->data[b->len] = '\0';
    d->edit_gen++;
}

static bool tf_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    TextFieldData *d = data;
    MuiTextBuffer *b = d->buf;
    if (ev->type == MUI_EVENT_FOCUS_IN) {
        if (b && d->caret > b->len) d->caret = b->len;
        MuiBox bx = mui_box_of(ui, id);
        mui_set_ime(ui, true, (MuiRect){ bx.x, bx.y, bx.w, bx.h });
        mui_invalidate(ui, id, MUI_DIRTY_PAINT);
        return false;
    }
    if (ev->type == MUI_EVENT_FOCUS_OUT) {
        mui_set_ime(ui, false, (MuiRect){ 0, 0, 0, 0 });
        mui_invalidate(ui, id, MUI_DIRTY_PAINT);
        return false;
    }
    if (ev->type == MUI_EVENT_POINTER_DOWN && b) {
        mui_set_focus(ui, id);
        float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
        float rel_x = (ev->pointer.pos.x - (ui->box_x[id.index] + 12.0f * sc)) / sc;
        if (rel_x <= 0.0f || !b->len) {
            d->caret = 0;
        } else {
            const MuiShapedRun *run =
                mui_text_shape(ui, 0, 16.0f, 400, b->data, b->len, d->edit_gen);
            uint32_t best = b->len;
            if (run) {
                for (uint32_t g = 0; g < run->glyph_count; ++g) {
                    if (rel_x < run->glyphs[g].x + run->glyphs[g].advance * 0.5f) {
                        best = run->glyphs[g].cluster;
                        break;
                    }
                }
            }
            d->caret = best > b->len ? b->len : best;
        }
        mui_invalidate(ui, id, MUI_DIRTY_PAINT);
        return true;
    }
    if (ev->type == MUI_EVENT_TEXT && b) {
        tf_insert(d, ev->text.utf8, ev->text.len);
        mui_invalidate(ui, id, MUI_DIRTY_PAINT);
        fire_event(ui, MUI_EVENT_VALUE_CHANGED, id);
        return true;
    }
    if (ev->type == MUI_EVENT_KEY_DOWN && b) {
        if (d->caret > b->len) d->caret = b->len;
        switch (ev->key.key) {
        case MUI_KEY_LEFT:
            d->caret = utf8_prev(b->data, d->caret);
            mui_invalidate(ui, id, MUI_DIRTY_PAINT);
            return true;
        case MUI_KEY_RIGHT:
            d->caret = utf8_next(b->data, b->len, d->caret);
            mui_invalidate(ui, id, MUI_DIRTY_PAINT);
            return true;
        case MUI_KEY_HOME:
            d->caret = 0;
            mui_invalidate(ui, id, MUI_DIRTY_PAINT);
            return true;
        case MUI_KEY_END:
            d->caret = b->len;
            mui_invalidate(ui, id, MUI_DIRTY_PAINT);
            return true;
        case MUI_KEY_BACKSPACE:
            if (d->caret > 0) {
                uint32_t p = utf8_prev(b->data, d->caret);
                uint32_t rem = d->caret - p;
                memmove(b->data + p, b->data + d->caret, b->len - d->caret + 1);
                b->len -= rem;
                d->caret = p;
                d->edit_gen++;
                mui_invalidate(ui, id, MUI_DIRTY_PAINT);
                fire_event(ui, MUI_EVENT_VALUE_CHANGED, id);
            }
            return true;
        case MUI_KEY_DELETE:
            if (d->caret < b->len) {
                uint32_t nx = utf8_next(b->data, b->len, d->caret);
                uint32_t rem = nx - d->caret;
                memmove(b->data + d->caret, b->data + nx, b->len - nx + 1);
                b->len -= rem;
                d->edit_gen++;
                mui_invalidate(ui, id, MUI_DIRTY_PAINT);
                fire_event(ui, MUI_EVENT_VALUE_CHANGED, id);
            }
            return true;
        case MUI_KEY_V:
            if (ev->key.mods & MUI_MOD_CTRL) {
                char clip[256];
                if (mui_clipboard_get(ui, clip, sizeof clip)) {
                    tf_insert(d, clip, (uint32_t)strlen(clip));
                    mui_invalidate(ui, id, MUI_DIRTY_PAINT);
                    fire_event(ui, MUI_EVENT_VALUE_CHANGED, id);
                }
                return true;
            }
            break;
        case MUI_KEY_C:
            if ((ev->key.mods & MUI_MOD_CTRL) && b->data) {
                mui_clipboard_set(ui, b->data);
                return true;
            }
            break;
        case MUI_KEY_ENTER:
            fire_event(ui, MUI_EVENT_ACTIVATE, id);
            return true;
        default:
            break;
        }
    }
    return false;
}

static void tf_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                     const MuiStyle *st, void *data, MuiPaint *p) {
    TextFieldData *d = data;
    MuiTextBuffer *b = d->buf;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    MuiRect r = { box->x, box->y, box->w, box->h };
    float rad[4] = { st->radius[0] * sc, st->radius[1] * sc,
                     st->radius[2] * sc, st->radius[3] * sc };
    if (st->bg.a) mui_paint_rounded_rect(p, r, rad, st->bg);
    if (st->border_width > 0 && st->border_color.a)
        mui_paint_border(p, r, rad, st->border_width * sc, st->border_color);

    float pad_x = 12.0f * sc;
    MuiRect inner = { box->x + pad_x, box->y,
                      box->w > 2.0f * pad_x ? box->w - 2.0f * pad_x : 0.0f,
                      box->h };
    mui_paint_push_clip(p, inner, NULL);

    float sz = st->type.size > 0 ? st->type.size : 16.0f;
    if (b && b->data && b->len > 0) {
        mui_paint_text_span(ui, p, inner, b->data, b->len, d->edit_gen, sz,
                            st->fg, MUI_TEXT_LEFT);
    } else if (d->placeholder && d->placeholder_len) {
        mui_paint_text_span(ui, p, inner, d->placeholder, d->placeholder_len, 1,
                            sz, ui->theme.colors[MUI_T_ON_SURFACE_VARIANT],
                            MUI_TEXT_LEFT);
    }

    if (ui->state[id.index] & MUI_STATE_FOCUSED) {
        float cx = inner.x;
        if (b && b->data && d->caret > 0) {
            uint32_t cl = d->caret > b->len ? b->len : d->caret;
            const MuiShapedRun *run =
                mui_text_shape(ui, 0, sz, 400, b->data, cl, d->edit_gen);
            if (run) cx += run->width * sc;
        }
        float ch = sz * 1.25f * sc;
        float cy = box->y + (box->h - ch) * 0.5f;
        mui_paint_rect(p, (MuiRect){ cx, cy, 2.0f * sc, ch },
                       ui->theme.colors[MUI_T_PRIMARY]);
    }
    mui_paint_pop_clip(p);
}

static const MuiWidgetClass textfield_class = {
    .name          = "textfield",
    .data_size     = sizeof(TextFieldData),
    .data_align    = _Alignof(TextFieldData),
    .measure       = tf_measure,
    .on_event      = tf_event,
    .on_paint      = tf_paint,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_FOCUSABLE,
};

MuiId mui_text_field(MuiCtx *ui, MuiId parent, MuiTextBuffer *buffer,
                     const char *placeholder) {
    MuiId id = mui_node(ui, parent, &textfield_class);
    TextFieldData *d = mui_data(ui, id.index);
    d->buf = buffer;
    d->caret = buffer ? buffer->len : 0;
    d->edit_gen = 1;
    if (placeholder) {
        uint32_t len = (uint32_t)strlen(placeholder);
        d->placeholder = mui_str_intern(ui, placeholder, len);
        d->placeholder_len = len;
    }
    mui_set_layout(ui, id, &(MuiLayout){
        .w = MUI_INF, .min_w = 140.0f, .h = 40.0f,
    });
    return id;
}

/* ------------------------------------------- scroll, list, grid_view --- */

static bool scroll_handle_motion(MuiCtx *ui, MuiId id, const MuiEvent *ev) {
    uint32_t s = id.index;
    if (ev->type == MUI_EVENT_POINTER_DOWN) {
        mui_anim_stop(ui, id, MUI_PROP_SCROLL_Y);
        mui_anim_stop(ui, id, MUI_PROP_SCROLL_X);
        return false;
    }
    if (ev->type == MUI_EVENT_WHEEL) {
        ui->scroll_x[s] += ev->wheel.delta.x;
        ui->scroll_y[s] += ev->wheel.delta.y;
        mui_dirty(ui, s, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
        return true;
    }
    if (ev->type == MUI_EVENT_POINTER_MOVE && ev->pointer.down) {
        if (ui->flags[s] & (MUI_FLAG_SCROLL | MUI_FLAG_SCROLL_X))
            ui->scroll_x[s] += ev->pointer.delta.x;
        if (ui->flags[s] & (MUI_FLAG_SCROLL | MUI_FLAG_SCROLL_Y))
            ui->scroll_y[s] += ev->pointer.delta.y;
        mui_dirty(ui, s, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
        return true;
    }
    if (ev->type == MUI_EVENT_FLING) {
        mui_fling(ui, id, MUI_PROP_SCROLL_Y, ev->gesture.delta.y, 4.2f);
        return true;
    }
    return false;
}

static bool scroll_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    (void)data;
    return scroll_handle_motion(ui, id, ev);
}

static void scroll_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                         const MuiStyle *st, void *data, MuiPaint *p) {
    (void)data;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    if (st->bg.a) {
        float rad[4] = { st->radius[0] * sc, st->radius[1] * sc,
                         st->radius[2] * sc, st->radius[3] * sc };
        mui_paint_rounded_rect(p, (MuiRect){ box->x, box->y, box->w, box->h },
                               rad, st->bg);
    }
    uint32_t ch = ui->first_child[id.index];
    while (ch && !(ui->flags[ch] & MUI_FLAG_VISIBLE)) ch = ui->next_sibling[ch];
    if (!ch || box->h <= 1.0f) return;
    float content_h = ui->box_h[ch];
    if (content_h <= box->h + 2.0f) return;
    float ratio = box->h / content_h;
    float thumb_h = box->h * ratio;
    if (thumb_h < 28.0f * sc) thumb_h = 28.0f * sc;
    if (thumb_h > box->h - 8.0f * sc) thumb_h = box->h - 8.0f * sc;
    float max_sy = content_h - box->h;
    float t = max_sy > 0.0f ? clampf(-ui->scroll_y[id.index] / max_sy, 0.0f, 1.0f) : 0.0f;
    float pad = 3.0f * sc;
    float tw = 2.5f * sc;
    float ty = box->y + pad + (box->h - 2.0f * pad - thumb_h) * t;
    float tr[4] = { tw * 0.5f, tw * 0.5f, tw * 0.5f, tw * 0.5f };
    MuiColor tc = ui->theme.colors[MUI_T_ON_SURFACE_VARIANT];
    tc.a = 90;
    mui_paint_rounded_rect(p, (MuiRect){ box->x + box->w - tw - 2.5f * sc, ty, tw, thumb_h },
                           tr, tc);
}

static const MuiWidgetClass scroll_class = {
    .name          = "scroll",
    .on_event      = scroll_event,
    .on_paint      = scroll_paint,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_CLIP_CHILD |
                     MUI_FLAG_SCROLL_Y | MUI_FLAG_DRAGGABLE,
};

void mui_scroll_get(MuiCtx *ui, MuiId scroll_content, float *out_x_px, float *out_y_px) {
    if (out_x_px) *out_x_px = 0.0f;
    if (out_y_px) *out_y_px = 0.0f;
    if (!ui || !mui_slot_live(ui, scroll_content.index)) return;
    uint32_t vp = ui->parent[scroll_content.index];
    if (!vp) return;
    if (out_x_px) *out_x_px = ui->scroll_x[vp];
    if (out_y_px) *out_y_px = ui->scroll_y[vp];
}

void mui_scroll_set(MuiCtx *ui, MuiId scroll_content, float x_px, float y_px) {
    if (!ui || !mui_slot_live(ui, scroll_content.index)) return;
    uint32_t vp = ui->parent[scroll_content.index];
    if (!vp) return;
    mui_anim_stop(ui, (MuiId){ vp, ui->gen[vp] }, MUI_PROP_SCROLL_X);
    mui_anim_stop(ui, (MuiId){ vp, ui->gen[vp] }, MUI_PROP_SCROLL_Y);
    ui->scroll_x[vp] = x_px;
    ui->scroll_y[vp] = y_px;
    mui_dirty(ui, vp, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
}

MuiId mui_scroll(MuiCtx *ui, MuiId parent, const MuiLayout *content_layout) {
    MuiId vp = mui_node(ui, parent, &scroll_class);
    mui_set_layout(ui, vp, &(MuiLayout){
        .mode = MUI_FLEX, .flex_grow = 1.0f, .flex_shrink = 1.0f, .w = MUI_INF,
    });
    MuiId content = mui_box(ui, vp, content_layout);
    ui->layout[content.index].w = MUI_INF;
    return content;
}

#define MUI_LIST_POOL 24u

typedef struct RowSlotData {
    uint32_t bound_index;
    uint32_t list_slot;
} RowSlotData;
_Static_assert(sizeof(RowSlotData) <= MUI_DATA_STRIDE, "RowSlotData fits");

typedef struct ListData {
    MuiRowFn on_row;
    void    *user;
    MuiId    content;
    uint32_t count;       /* rows for list, total cells for grid_view */
    uint32_t cols;        /* 1 for list, >=1 for grid_view */
    float    cell_w;      /* 0 = fill width */
    float    cell_h;
    uint32_t pool_size;
} ListData;
_Static_assert(sizeof(ListData) <= MUI_DATA_STRIDE, "ListData fits");

static const MuiWidgetClass row_slot_class = {
    .name          = "row",
    .data_size     = sizeof(RowSlotData),
    .data_align    = _Alignof(RowSlotData),
    .on_event      = press_event,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_HIGHLIGHT,
};

static void list_bind_slot(MuiCtx *ui, ListData *d, MuiId slot_id, uint32_t idx) {
    RowSlotData *rs = mui_data(ui, slot_id.index);
    rs->bound_index = idx;
    if (d->on_row) d->on_row(ui, slot_id, idx, d->user);

    uint32_t cols = d->cols ? d->cols : 1u;
    uint32_t r = idx / cols, c = idx % cols;
    MuiLayout *L = &ui->layout[slot_id.index];
    L->x = (float)c * d->cell_w;
    L->y = (float)r * d->cell_h;
    L->w = (d->cols > 1 && d->cell_w > 0.0f) ? d->cell_w : MUI_INF;
    L->h = d->cell_h;
    mui_set_visible(ui, slot_id, true);
    mui_dirty(ui, slot_id.index,
              MUI_DIRTY_STYLE | MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
}

static void list_sync_window(MuiCtx *ui, uint32_t list_s) {
    ListData *d = mui_data(ui, list_s);
    if (!d->content.index || !d->pool_size || d->cell_h <= 0.0f) return;

    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    uint32_t cols = d->cols ? d->cols : 1u;
    uint32_t total_rows = (d->count + cols - 1u) / cols;
    float max_sy_dp = (float)total_rows * d->cell_h - (ui->box_h[list_s] / sc);
    if (max_sy_dp < 0.0f) max_sy_dp = 0.0f;

    float sy_dp = -ui->scroll_y[list_s] / sc;
    if (sy_dp < 0.0f) sy_dp = 0.0f;
    if (sy_dp > max_sy_dp) sy_dp = max_sy_dp;

    uint32_t first_row = (uint32_t)floorf(sy_dp / d->cell_h);
    uint32_t first_idx = first_row * cols;
    if (first_idx >= d->count) first_idx = d->count ? d->count - 1u : 0u;
    uint32_t win_end = first_idx + d->pool_size;
    if (win_end > d->count) win_end = d->count;

    /* Mark which target indices [first_idx, win_end) are already bound. */
    uint8_t covered[MUI_LIST_POOL];
    memset(covered, 0, sizeof covered);
    for (uint32_t c = ui->first_child[d->content.index]; c;
         c = ui->next_sibling[c]) {
        RowSlotData *rs = mui_data(ui, c);
        if (rs->bound_index >= first_idx && rs->bound_index < win_end)
            covered[rs->bound_index - first_idx] = 1;
    }

    uint32_t assign = 0;
    for (uint32_t c = ui->first_child[d->content.index]; c;
         c = ui->next_sibling[c]) {
        RowSlotData *rs = mui_data(ui, c);
        if (rs->bound_index >= first_idx && rs->bound_index < win_end) continue;
        while (assign < (win_end - first_idx) && covered[assign]) assign++;
        MuiId cid = { c, ui->gen[c] };
        if (assign < (win_end - first_idx)) {
            covered[assign] = 1;
            list_bind_slot(ui, d, cid, first_idx + assign);
            assign++;
        } else {
            rs->bound_index = UINT32_MAX;
            mui_set_visible(ui, cid, false);
        }
    }
}

static bool list_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    (void)data;
    if (scroll_handle_motion(ui, id, ev)) {
        list_sync_window(ui, id.index);
        return true;
    }
    if (ev->phase == MUI_PHASE_BUBBLE && ev->type == MUI_EVENT_ACTIVATE &&
        ev->target.index != id.index) {
        /* Forward row activation to the list's app handler if installed. */
        MuiHandlerSlot h = ui->handler[id.index];
        if (h.fn) h.fn(ui, id, ev, h.user);
    }
    return false;
}

static void list_measure(MuiCtx *ui, MuiId id, MuiConstraints in,
                         void *data, MuiConstraints *out) {
    ListData *d = data;
    if (ui->box_h[id.index] > 0.0f) list_sync_window(ui, id.index);
    uint32_t cols = d->cols ? d->cols : 1u;
    uint32_t rows = (d->count + cols - 1u) / cols;
    float nat_h = (float)rows * d->cell_h;
    out->min_w = d->cols > 1 ? (float)d->cols * d->cell_w : 200.0f;
    out->min_h = (in.max_h < MUI_INF * 0.5f && in.max_h < nat_h) ? in.max_h : nat_h;
}

static const MuiWidgetClass list_class = {
    .name          = "list",
    .data_size     = sizeof(ListData),
    .data_align    = _Alignof(ListData),
    .measure       = list_measure,
    .on_event      = list_event,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_CLIP_CHILD |
                     MUI_FLAG_SCROLL_Y | MUI_FLAG_DRAGGABLE,
};

static MuiId make_virtual_view(MuiCtx *ui, MuiId parent, uint32_t cols,
                               uint32_t count, float cell_w, float cell_h,
                               MuiRowFn fn, void *user) {
    MuiId id = mui_node(ui, parent, &list_class);
    ListData *d = mui_data(ui, id.index);
    d->on_row = fn;
    d->user   = user;
    d->count  = count;
    d->cols   = cols ? cols : 1u;
    d->cell_w = cell_w;
    d->cell_h = cell_h > 0.0f ? cell_h : 40.0f;

    uint32_t total_rows = (count + d->cols - 1u) / d->cols;
    d->content = mui_box(ui, id, &(MuiLayout){
        .mode = MUI_ABSOLUTE,
        .w    = MUI_INF,
        .h    = total_rows ? (float)total_rows * d->cell_h : 1.0f,
    });

    uint32_t pool = count < MUI_LIST_POOL ? count : MUI_LIST_POOL;
    d->pool_size = pool;
    for (uint32_t i = 0; i < pool; ++i) {
        MuiId r = mui_node(ui, d->content, &row_slot_class);
        RowSlotData *rs = mui_data(ui, r.index);
        rs->bound_index = UINT32_MAX;
        rs->list_slot   = id.index;
        list_bind_slot(ui, d, r, i);
    }
    return id;
}

MuiId mui_list(MuiCtx *ui, MuiId parent, uint32_t row_count, float row_h,
               MuiRowFn on_row, void *user) {
    return make_virtual_view(ui, parent, 1, row_count, 0.0f, row_h,
                             on_row, user);
}

MuiId mui_grid_view(MuiCtx *ui, MuiId parent, uint32_t cols,
                    uint32_t row_count, float cell_w, float cell_h,
                    MuiRowFn on_cell, void *user) {
    uint32_t c = cols ? cols : 1u;
    return make_virtual_view(ui, parent, c, c * row_count, cell_w, cell_h,
                             on_cell, user);
}

/* ----------------------------------------------------- split & tabs --- */

typedef struct SplitData {
    float  *ratio;
    uint8_t dir;
} SplitData;
_Static_assert(sizeof(SplitData) <= MUI_DATA_STRIDE, "SplitData fits");

static const MuiWidgetClass split_class = {
    .name       = "split",
    .data_size  = sizeof(SplitData),
    .data_align = _Alignof(SplitData),
};

MuiId mui_split(MuiCtx *ui, MuiId parent, MuiDir dir, float *ratio) {
    MuiId id = mui_node(ui, parent, &split_class);
    SplitData *d = mui_data(ui, id.index);
    d->ratio = ratio;
    d->dir   = (uint8_t)dir;
    mui_set_layout(ui, id, &(MuiLayout){
        .mode = MUI_FLEX, .dir = dir, .flex_grow = 1.0f, .gap = 6.0f,
    });
    return id;
}

#define MUI_MAX_TABS 8u

typedef struct TabsData {
    MuiId    bar;
    uint32_t pages[MUI_MAX_TABS];
    uint32_t btns[MUI_MAX_TABS];
    uint16_t count;
    uint16_t selected;
} TabsData;
_Static_assert(sizeof(TabsData) <= MUI_DATA_STRIDE, "TabsData fits");

typedef struct TabBtnData {
    MuiId    tabs;
    uint16_t index;
} TabBtnData;
_Static_assert(sizeof(TabBtnData) <= MUI_DATA_STRIDE, "TabBtnData fits");

static bool tab_btn_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    press_event(ui, id, ev, data);
    TabBtnData *tb = data;
    if (ev->type == MUI_EVENT_ACTIVATE) {
        mui_tab_select(ui, tb->tabs, tb->index);
        return true;
    }
    return false;
}

static const MuiWidgetClass tab_btn_class = {
    .name          = "tab",
    .data_size     = sizeof(TabBtnData),
    .data_align    = _Alignof(TabBtnData),
    .on_event      = tab_btn_event,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_FOCUSABLE | MUI_FLAG_HIGHLIGHT,
};

static const MuiWidgetClass tabs_class = {
    .name       = "tabs",
    .data_size  = sizeof(TabsData),
    .data_align = _Alignof(TabsData),
};

MuiId mui_tabs(MuiCtx *ui, MuiId parent) {
    MuiId id = mui_node(ui, parent, &tabs_class);
    ui->flags[id.index] &= ~MUI_FLAG_HIT;
    mui_set_layout(ui, id, &(MuiLayout){
        .mode = MUI_FLEX, .dir = MUI_COLUMN, .flex_grow = 1.0f, .gap = 12.0f,
    });
    TabsData *d = mui_data(ui, id.index);
    d->bar = mui_box(ui, id, &(MuiLayout){
        .mode = MUI_FLEX, .dir = MUI_ROW, .w = MUI_INF, .h = 40.0f,
        .cross_align = MUI_ALIGN_CENTER, .gap = 4.0f,
    });
    return id;
}

void mui_tab_add(MuiCtx *ui, MuiId tabs, const char *title, MuiId page) {
    if (!mui_slot_live(ui, tabs.index) || ui->cls[tabs.index] != &tabs_class)
        return;
    TabsData *d = mui_data(ui, tabs.index);
    if (d->count >= MUI_MAX_TABS) return;

    uint16_t idx = d->count++;
    MuiId btn = mui_node(ui, d->bar, &tab_btn_class);
    mui_set_layout(ui, btn, &(MuiLayout){
        .padding = { 8.0f, 16.0f, 8.0f, 16.0f }, .h = 36.0f,
    });
    if (title) mui_set_text(ui, btn, title);
    TabBtnData *tb = mui_data(ui, btn.index);
    tb->tabs  = tabs;
    tb->index = idx;

    d->btns[idx]  = btn.index;
    d->pages[idx] = page.index;
    if (mui_slot_live(ui, page.index)) {
        ui->layout[page.index].flex_grow = 1.0f;
        ui->layout[page.index].w = MUI_INF;
    }
    mui_tab_select(ui, tabs, d->selected);
}

void mui_tab_select(MuiCtx *ui, MuiId tabs, uint32_t index) {
    if (!mui_slot_live(ui, tabs.index) || ui->cls[tabs.index] != &tabs_class)
        return;
    TabsData *d = mui_data(ui, tabs.index);
    if (index >= d->count) return;
    d->selected = (uint16_t)index;
    for (uint16_t i = 0; i < d->count; ++i) {
        uint32_t bs = d->btns[i], ps = d->pages[i];
        if (mui_slot_live(ui, bs)) {
            MuiId bid = { bs, ui->gen[bs] };
            if (i == index) mui_set_state(ui, bid, MUI_STATE_SELECTED, 0);
            else            mui_set_state(ui, bid, 0, MUI_STATE_SELECTED);
        }
        if (mui_slot_live(ui, ps))
            mui_set_visible(ui, (MuiId){ ps, ui->gen[ps] }, i == index);
    }
}

/* ---------------------------------------------------------- overlays --- */

static const MuiWidgetClass overlay_class = {
    .name          = "overlay",
    .default_flags = MUI_FLAG_OVERLAY,
};

MuiId mui_overlay(MuiCtx *ui) {
    MuiId root = mui_root(ui);
    for (uint32_t c = ui->first_child[root.index]; c; c = ui->next_sibling[c]) {
        if (ui->cls[c] == &overlay_class)
            return (MuiId){ c, ui->gen[c] };
    }
    MuiId ov = mui_node(ui, root, &overlay_class);
    ui->flags[ov.index] = (ui->flags[ov.index] & ~MUI_FLAG_HIT) | MUI_FLAG_OVERLAY;
    mui_set_layout(ui, ov, &(MuiLayout){
        .mode = MUI_STACK, .w = MUI_INF, .h = MUI_INF,
    });
    ensure_overlay_last(ui);
    return ov;
}

static bool scrim_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    (void)data;
    if (ev->phase == MUI_PHASE_BUBBLE &&
        ev->type == MUI_EVENT_POINTER_DOWN &&
        ev->target.index == id.index) {
        mui_remove(ui, id);
        return true;
    }
    return false;
}

static const MuiWidgetClass scrim_class = {
    .name          = "scrim",
    .on_event      = scrim_event,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_FOCUS_STOP,
};

static const MuiWidgetClass dialog_class = {
    .name          = "dialog",
    .default_flags = MUI_FLAG_HIT,
};

static const MuiWidgetClass popup_class = {
    .name          = "popup",
    .default_flags = MUI_FLAG_HIT,
};

MuiId mui_dialog(MuiCtx *ui, const char *title) {
    MuiId ov = mui_overlay(ui);
    MuiId scrim = mui_node(ui, ov, &scrim_class);
    mui_set_layout(ui, scrim, &(MuiLayout){
        .mode = MUI_STACK, .w = MUI_INF, .h = MUI_INF,
    });
    mui_style(ui, scrim, &(MuiStyle){ .bg = MUI_RGBA(0, 0, 0, 48), .blur = 14.0f });

    MuiId card = mui_node(ui, scrim, &dialog_class);
    mui_set_layout(ui, card, &(MuiLayout){
        .mode        = MUI_FLEX,
        .dir         = MUI_COLUMN,
        .min_w       = 320.0f,
        .padding     = { 16.0f, 16.0f, 16.0f, 16.0f },
        .gap         = 8.0f,
        .rel_align_x = MUI_ALIGN_CENTER,
        .rel_align_y = MUI_ALIGN_CENTER,
    });
    if (title) mui_label(ui, card, title);
    return card;
}

MuiId mui_popup(MuiCtx *ui, MuiId anchor, MuiRect anchor_rect_px) {
    (void)anchor;
    MuiId ov = mui_overlay(ui);
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    MuiId pop = mui_node(ui, ov, &popup_class);
    mui_set_layout(ui, pop, &(MuiLayout){
        .mode    = MUI_FLEX,
        .dir     = MUI_COLUMN,
        .x       = anchor_rect_px.x / sc,
        .y       = (anchor_rect_px.y + anchor_rect_px.h) / sc,
        .min_w   = 160.0f,
        .padding = { 6.0f, 6.0f, 6.0f, 6.0f },
        .gap     = 2.0f,
    });
    return pop;
}

void mui_popup_close(MuiCtx *ui, MuiId popup) {
    if (!mui_slot_live(ui, popup.index)) return;
    uint32_t par = ui->parent[popup.index];
    if (par && ui->cls[par] == &scrim_class)
        mui_remove(ui, (MuiId){ par, ui->gen[par] });
    else
        mui_remove(ui, popup);
}

MuiId mui_menu(MuiCtx *ui, MuiId anchor) {
    MuiBox b = mui_box_of(ui, anchor);
    return mui_popup(ui, anchor, (MuiRect){ b.x, b.y, b.w, b.h });
}

static const MuiWidgetClass menu_item_class = {
    .name          = "menu_item",
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_FOCUSABLE | MUI_FLAG_HIGHLIGHT,
};

void mui_menu_item(MuiCtx *ui, MuiId menu, const char *label,
                   MuiHandlerFn on_pick, void *user) {
    MuiId item = mui_node(ui, menu, &menu_item_class);
    mui_set_layout(ui, item, &(MuiLayout){
        .w = MUI_INF, .padding = { 8.0f, 12.0f, 8.0f, 12.0f }, .min_h = 32.0f,
    });
    if (label) mui_set_text(ui, item, label);
    if (on_pick) mui_set_handler(ui, item, on_pick, user);
}

MuiId mui_tooltip(MuiCtx *ui, MuiId target, const char *text) {
    MuiBox b = mui_box_of(ui, target);
    MuiId tip = mui_popup(ui, target, (MuiRect){ b.x, b.y, b.w, b.h + 4.0f });
    ui->flags[tip.index] &= ~MUI_FLAG_HIT;
    if (text) mui_label(ui, tip, text);
    return tip;
}

/* ------------------------------------------------------------ canvas --- */

typedef struct CanvasData {
    MuiCanvasFn fn;
    void       *user;
} CanvasData;
_Static_assert(sizeof(CanvasData) <= MUI_DATA_STRIDE, "CanvasData fits");

static void canvas_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                         const MuiStyle *st, void *data, MuiPaint *p) {
    CanvasData *d = data;
    if (st->bg.a)
        mui_paint_rounded_rect(p, (MuiRect){ box->x, box->y, box->w, box->h },
                               st->radius, st->bg);
    if (d->fn) d->fn(ui, id, box, st, d->user, p);
}

static const MuiWidgetClass canvas_class = {
    .name       = "canvas",
    .data_size  = sizeof(CanvasData),
    .data_align = _Alignof(CanvasData),
    .on_paint   = canvas_paint,
};

MuiId mui_canvas(MuiCtx *ui, MuiId parent, MuiCanvasFn fn, void *user) {
    MuiId id = mui_node(ui, parent, &canvas_class);
    ui->flags[id.index] &= ~MUI_FLAG_HIT;
    CanvasData *d = mui_data(ui, id.index);
    d->fn   = fn;
    d->user = user;
    return id;
}
