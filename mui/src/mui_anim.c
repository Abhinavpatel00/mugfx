/* mui_anim.c -- springs, easings, implicit transitions, fling, timelines.
 *
 * Anim records live packed in anim[] (swap-remove: records hold no external
 * references). An anim is a mutator with timing: it writes style/layout/
 * scroll fields and sets the same dirty bits the direct setters do.
 */
#include "internal/mui_internal.h"

#include <math.h>
#include <string.h>

/* -------------------------------------------------------------- easing --- */

static float ease_k(uint16_t preset, float t) {
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    switch (preset) {
    case MUI_EASE_LINEAR:
        return t;
    case MUI_EASE_IN_OUT_CUBIC:
        return t < 0.5f ? 4 * t * t * t : 1.0f - powf(-2 * t + 2, 3) / 2;
    case MUI_EASE_OUT_QUINT:
        return 1.0f - powf(1 - t, 5);
    case MUI_EASE_OUT_BACK: {
        const float c1 = 1.70158f, c3 = c1 + 1;
        return 1 + c3 * powf(t - 1, 3) + c1 * powf(t - 1, 2);
    }
    case MUI_EASE_OUT_CUBIC:
    default: {
        float u = 1 - t;
        return 1 - u * u * u;
    }
    }
}

static void spring_params(uint16_t preset, float *stiff, float *damp) {
    switch (preset) {
    case MUI_SPRING_SOFT:      *stiff = 120.0f; *damp = 22.0f; break;
    case MUI_SPRING_BOUNCY:    *stiff = 260.0f; *damp = 12.0f; break;
    default:                   *stiff = 300.0f; *damp = 30.0f; break; /* critical */
    }
}

/* -------------------------------------------------------------- records --- */

static MuiAnimRec *anim_find(MuiCtx *ui, uint32_t node, uint16_t prop) {
    for (uint32_t i = 0; i < ui->anim_count; ++i)
        if (ui->anim[i].node == node && ui->anim[i].prop == prop)
            return &ui->anim[i];
    return NULL;
}

static void anim_remove_at(MuiCtx *ui, uint32_t i) {
    ui->anim[i] = ui->anim[--ui->anim_count];
}

static float color_to_f(MuiColor c) {
    union { uint32_t u; float f; } x;
    x.u = (uint32_t)c.r | ((uint32_t)c.g << 8) | ((uint32_t)c.b << 16) |
          ((uint32_t)c.a << 24);
    return x.f;
}

static MuiColor f_to_color(float f) {
    union { uint32_t u; float f; } x;
    x.f = f;
    return MUI_RGBA(x.u & 0xFF, (x.u >> 8) & 0xFF, (x.u >> 16) & 0xFF,
                    (x.u >> 24) & 0xFF);
}

/* ensure the node owns a private style (animations must not write into a
 * deduplicated pool slot shared with other nodes) */
static MuiStyle *own_style(MuiCtx *ui, uint32_t s) {
    if (!(ui->flags[s] & MUI_FLAG_HAS_OVERRIDE)) {
        uint16_t idx = ui->style_idx[s];
        if (idx && idx != 0xFFFF)
            ui->override_style[s] = ui->style_pool[idx - 1];
        else
            memset(&ui->override_style[s], 0, sizeof(MuiStyle));
        ui->flags[s] |= MUI_FLAG_HAS_OVERRIDE;
    }
    return &ui->override_style[s];
}

static void anim_write(MuiCtx *ui, const MuiAnimRec *a) {
    uint32_t s = a->node;
    if (!mui_slot_live(ui, s)) return;
    switch (a->prop) {
    case MUI_PROP_OPACITY: {
        float v = a->cur < 0.0f ? 0.0f : (a->cur > 1.0f ? 1.0f : a->cur);
        /* Keep > 0 so patch() recognizes explicit zero opacity. */
        own_style(ui, s)->opacity = v < 0.001f ? 0.001f : v;
        mui_dirty(ui, s, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
        break;
    }
    case MUI_PROP_BG_COLOR:
        own_style(ui, s)->bg = f_to_color(a->cur);
        mui_dirty(ui, s, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
        break;
    case MUI_PROP_FG_COLOR:
        own_style(ui, s)->fg = f_to_color(a->cur);
        mui_dirty(ui, s, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
        break;
    case MUI_PROP_BORDER_COLOR:
        own_style(ui, s)->border_color = f_to_color(a->cur);
        mui_dirty(ui, s, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
        break;
    case MUI_PROP_WIDTH:
        ui->layout[s].w = a->cur;
        mui_dirty(ui, s, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
        break;
    case MUI_PROP_HEIGHT:
        ui->layout[s].h = a->cur;
        mui_dirty(ui, s, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
        break;
    case MUI_PROP_PADDING:
        for (int i = 0; i < 4; ++i) ui->layout[s].padding[i] = a->cur;
        mui_dirty(ui, s, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
        break;
    case MUI_PROP_GAP:
        ui->layout[s].gap = a->cur;
        mui_dirty(ui, s, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
        break;
    case MUI_PROP_SCROLL_X:
        ui->scroll_x[s] = a->cur;
        mui_dirty(ui, s, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
        break;
    case MUI_PROP_SCROLL_Y:
        ui->scroll_y[s] = a->cur;
        mui_dirty(ui, s, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
        break;
    case MUI_PROP_RADIUS: {
        MuiStyle *ov = own_style(ui, s);
        for (int i = 0; i < 4; ++i) ov->radius[i] = a->cur;
        mui_dirty(ui, s, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
        break;
    }
    default:
        break;
    }
}

/* current value of a prop (for retargeting) */
static float anim_read(MuiCtx *ui, uint32_t s, uint16_t prop) {
    uint16_t idx = ui->style_idx[s];
    const MuiStyle *st = (idx && idx != 0xFFFF) ? &ui->style_pool[idx - 1] : NULL;
    switch (prop) {
    case MUI_PROP_OPACITY:      return st ? st->opacity : 1.0f;
    case MUI_PROP_BG_COLOR:     return st ? color_to_f(st->bg) : 0.0f;
    case MUI_PROP_FG_COLOR:     return st ? color_to_f(st->fg) : 0.0f;
    case MUI_PROP_BORDER_COLOR: return st ? color_to_f(st->border_color) : 0.0f;
    case MUI_PROP_WIDTH:        return ui->layout[s].w;
    case MUI_PROP_HEIGHT:       return ui->layout[s].h;
    case MUI_PROP_SCROLL_X:     return ui->scroll_x[s];
    case MUI_PROP_SCROLL_Y:     return ui->scroll_y[s];
    case MUI_PROP_GAP:          return ui->layout[s].gap;
    case MUI_PROP_PADDING:      return ui->layout[s].padding[0];
    case MUI_PROP_RADIUS:       return st ? st->radius[0] : 0.0f;
    default:                    return 0.0f;
    }
}

/* ------------------------------------------------------------- public --- */

static bool is_color_prop(uint16_t prop) {
    return prop == MUI_PROP_BG_COLOR || prop == MUI_PROP_FG_COLOR ||
           prop == MUI_PROP_BORDER_COLOR;
}

static float lerp_color_f(float from_f, float to_f, float k) {
    MuiColor a = f_to_color(from_f), b = f_to_color(to_f);
    if (k < 0.0f) k = 0.0f;
    if (k > 1.0f) k = 1.0f;
    MuiColor c = {
        (uint8_t)(a.r + (b.r - a.r) * k + 0.5f),
        (uint8_t)(a.g + (b.g - a.g) * k + 0.5f),
        (uint8_t)(a.b + (b.b - a.b) * k + 0.5f),
        (uint8_t)(a.a + (b.a - a.a) * k + 0.5f),
    };
    return color_to_f(c);
}

void mui_animate(MuiCtx *ui, MuiId id, MuiAnimProp prop, float to,
                 const MuiAnimParams *params) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    MuiAnimParams p = params ? *params : MUI_ANIM_DEFAULT;

    MuiAnimRec *a = anim_find(ui, id.index, (uint16_t)prop);
    if (!a) {
        if (ui->anim_count >= ui->cfg.max_animations) return; /* budget: snap */
        a = &ui->anim[ui->anim_count++];
        memset(a, 0, sizeof *a);
        a->node = id.index;
        a->prop = (uint16_t)prop;
        a->timeline = 0xFFFF;           /* standalone */
        a->cur = anim_read(ui, id.index, (uint16_t)prop);
        a->from = a->cur;
    } else {
        a->from = a->cur;               /* interruptible: keep velocity */
    }
    a->to = to;
    a->t = 0;
    a->delay = p.delay;
    a->preset = p.preset;
    a->duration = p.duration > 0 ? p.duration : 0.30f;
    a->flags = MUI_ANIMREC_ACTIVE;
    if (is_color_prop((uint16_t)prop)) {
        a->flags |= MUI_ANIMREC_COLOR_PACK;
        if (a->preset >= MUI_SPRING_SOFT) a->preset = MUI_EASE_OUT_CUBIC;
    } else if (p.preset >= MUI_SPRING_SOFT) {
        a->flags |= MUI_ANIMREC_SPRING;
        a->stiffness = p.stiffness;
        a->damping = p.damping;
        if (a->stiffness <= 0 || a->damping <= 0)
            spring_params(p.preset, &a->stiffness, &a->damping);
    }
}

void mui_anim_stop(MuiCtx *ui, MuiId id, MuiAnimProp prop) {
    if (!mui_slot_live(ui, id.index)) return;
    for (uint32_t i = 0; i < ui->anim_count;) {
        if (ui->anim[i].node == id.index &&
            (prop == MUI_PROP_COUNT || ui->anim[i].prop == (uint16_t)prop))
            anim_remove_at(ui, i);
        else i++;
    }
}

void mui_style_transition(MuiCtx *ui, MuiId id, uint16_t mask,
                          MuiAnimPreset preset) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    ui->trans_mask[id.index] = mask;
    ui->trans_anim[id.index] = preset;
}

void mui_fling(MuiCtx *ui, MuiId id, MuiAnimProp prop, float velocity,
               float friction) {
    if (!mui_slot_live(ui, id.index)) return;
    if (ui->anim_count >= ui->cfg.max_animations) return;
    /* one fling per (node, prop): replace */
    MuiAnimRec *a = anim_find(ui, id.index, (uint16_t)prop);
    if (!a) {
        a = &ui->anim[ui->anim_count++];
        memset(a, 0, sizeof *a);
        a->node = id.index;
        a->prop = (uint16_t)prop;
        a->timeline = 0xFFFF;           /* standalone */
    }
    a->cur = anim_read(ui, id.index, (uint16_t)prop);
    a->from = a->cur;
    a->to = a->cur;
    a->vel = velocity;
    a->t = 0;
    a->duration = friction > 0 ? friction : 3.0f; /* decay rate in flags use */
    a->flags = MUI_ANIMREC_ACTIVE | MUI_ANIMREC_GESTURE;
    a->stiffness = 0;
    a->damping = friction > 0 ? friction : 3.0f;
}

/* ---------------------------------------------------------- timelines --- */

MuiTimelineId mui_timeline_play(MuiCtx *ui,
                                const MuiTimelineEntry *entries,
                                uint32_t count) {
    if (!count || ui->tl_entry_count + count > MUI_MAX_TL_ENTRIES)
        return MUI_TIMELINE_NIL;
    uint16_t tid = MUI_TIMELINE_NIL;
    for (uint16_t i = 0; i < MUI_MAX_TIMELINES; ++i)
        if (ui->tl[i].state == 0 && ui->tl[i].entry_count == 0) { tid = i; break; }
    if (tid == MUI_TIMELINE_NIL) return MUI_TIMELINE_NIL;

    MuiTimelineRec *tl = &ui->tl[tid];
    tl->first_entry = ui->tl_entry_count;
    tl->entry_count = count;
    tl->t = 0;
    tl->state = 1;
    memcpy(&ui->tl_entries[ui->tl_entry_count], entries,
           count * sizeof(MuiTimelineEntry));
    ui->tl_entry_count += count;

    /* spawn each entry as a delayed anim bound to this timeline */
    for (uint32_t i = 0; i < count; ++i) {
        const MuiTimelineEntry *e = &entries[i];
        if (!mui_slot_live(ui, e->node.index)) continue;
        if (ui->anim_count >= ui->cfg.max_animations) break;
        MuiAnimRec *a = &ui->anim[ui->anim_count++];
        memset(a, 0, sizeof *a);
        a->node = e->node.index;
        a->prop = (uint16_t)e->prop;
        a->cur = anim_read(ui, e->node.index, (uint16_t)e->prop);
        a->from = a->cur;
        a->to = e->to;
        a->t = 0;
        a->delay = e->delay;
        a->duration = e->duration > 0 ? e->duration : 0.3f;
        a->preset = e->preset;
        a->timeline = tid;
        a->flags = MUI_ANIMREC_ACTIVE;
        if (e->preset >= MUI_SPRING_SOFT) {
            a->flags |= MUI_ANIMREC_SPRING;
            spring_params(e->preset, &a->stiffness, &a->damping);
        }
    }
    return tid;
}

static void timeline_clear(MuiCtx *ui, uint16_t tid) {
    MuiTimelineRec *tl = &ui->tl[tid];
    for (uint32_t i = 0; i < ui->anim_count;)
        if (ui->anim[i].timeline == tid) anim_remove_at(ui, i);
        else i++;
    tl->state = 0;
    tl->entry_count = 0;
    /* compact the entry table when it is fully drained */
    if (ui->tl_entry_count) {
        bool any = false;
        for (uint16_t t = 0; t < MUI_MAX_TIMELINES; ++t)
            if (ui->tl[t].entry_count) { any = true; break; }
        if (!any) ui->tl_entry_count = 0;
    }
}

void mui_timeline_pause(MuiCtx *ui, MuiTimelineId id) {
    if (id < MUI_MAX_TIMELINES && ui->tl[id].state == 1)
        ui->tl[id].state = 2;
}

void mui_timeline_resume(MuiCtx *ui, MuiTimelineId id) {
    if (id < MUI_MAX_TIMELINES && ui->tl[id].state == 2)
        ui->tl[id].state = 1;
}

void mui_timeline_seek(MuiCtx *ui, MuiTimelineId id, float t) {
    if (id >= MUI_MAX_TIMELINES) return;
    ui->tl[id].t = t;
    for (uint32_t i = 0; i < ui->anim_count; ++i) {
        MuiAnimRec *a = &ui->anim[i];
        if (a->timeline != id) continue;
        float local = t - a->delay;
        a->t = local < 0 ? 0 : local;
    }
}

void mui_timeline_stop(MuiCtx *ui, MuiTimelineId id) {
    if (id < MUI_MAX_TIMELINES && ui->tl[id].entry_count)
        timeline_clear(ui, (uint16_t)id);
}

/* ---------------------------------------------------------------- tick --- */

void mui_anim_tick(MuiCtx *ui, float dt) {
    for (uint32_t i = 0; i < ui->anim_count;) {
        MuiAnimRec *a = &ui->anim[i];
        if (!mui_slot_live(ui, a->node)) { anim_remove_at(ui, i); continue; }
        if (a->timeline != 0xFFFF && ui->tl[a->timeline].state != 1) {
            i++;
            continue;
        }

        if (a->delay > 0) {
            a->delay -= dt;
            if (a->delay > 0) { i++; continue; }
            dt = -a->delay;             /* consume the overshoot */
            a->delay = 0;
        }
        a->t += dt;

        if (a->flags & MUI_ANIMREC_GESTURE) {
            /* fling: velocity decay on the scroll offset */
            float damp = a->damping;
            a->vel *= expf(-damp * dt);
            a->cur += a->vel * dt;
            if (a->cur > 0.0f) { a->cur = 0.0f; a->vel = 0.0f; }
            uint32_t ch = ui->first_child[a->node];
            if (ch && a->prop == MUI_PROP_SCROLL_Y) {
                float min_sy = -(ui->box_h[ch] - ui->box_h[a->node]);
                if (min_sy > 0.0f) min_sy = 0.0f;
                if (a->cur < min_sy) { a->cur = min_sy; a->vel = 0.0f; }
            }
            anim_write(ui, a);
            if (fabsf(a->vel) < 30.0f) { anim_remove_at(ui, i); continue; }
            i++;
            continue;
        }

        if (a->flags & MUI_ANIMREC_SPRING) {
            /* semi-implicit Euler toward `to` at a capped substep */
            float h = dt > 1.0f / 240.0f ? 1.0f / 240.0f : dt;
            float remaining = dt;
            while (remaining > 0) {
                float step = remaining < h ? remaining : h;
                float acc = -a->stiffness * (a->cur - a->to) - a->damping * a->vel;
                a->vel += acc * step;
                a->cur += a->vel * step;
                remaining -= step;
            }
            anim_write(ui, a);
            if (fabsf(a->cur - a->to) < 0.001f && fabsf(a->vel) < 0.01f) {
                a->cur = a->to;
                anim_write(ui, a);
                anim_remove_at(ui, i);
                continue;
            }
            i++;
            continue;
        }

        /* time-based easing */
        float k = ease_k(a->preset, a->duration > 0 ? a->t / a->duration : 1);
        if (a->flags & MUI_ANIMREC_COLOR_PACK)
            a->cur = lerp_color_f(a->from, a->to, k);
        else
            a->cur = a->from + (a->to - a->from) * k;
        anim_write(ui, a);
        if (a->t >= a->duration) {
            a->cur = a->to;
            anim_write(ui, a);
            anim_remove_at(ui, i);
            continue;
        }
        i++;
    }
}

/* --------------------------------------------------- style.c hooks --- */

bool mui_anim_active(MuiCtx *ui, uint32_t slot, uint16_t prop) {
    for (uint32_t i = 0; i < ui->anim_count; ++i)
        if (ui->anim[i].node == slot && ui->anim[i].prop == prop) return true;
    return false;
}

static void trans_one(MuiCtx *ui, uint32_t slot, uint16_t prop,
                      float from_v, float to_v, MuiAnimPreset preset) {
    bool col = is_color_prop(prop);
    if (col) {
        if (memcmp(&from_v, &to_v, sizeof(float)) == 0) return;
    } else if (fabsf(from_v - to_v) < 0.0001f) {
        return;
    }
    if (ui->anim_count >= ui->cfg.max_animations) return;
    MuiAnimRec *a = anim_find(ui, slot, prop);
    if (!a) {
        a = &ui->anim[ui->anim_count++];
        memset(a, 0, sizeof *a);
        a->node = slot;
        a->prop = prop;
        a->timeline = 0xFFFF;
    }
    a->from = from_v;
    a->cur = from_v;
    a->to = to_v;
    a->t = 0;
    a->delay = 0;
    a->duration = 0.20f;
    a->preset = preset ? preset : MUI_EASE_OUT_CUBIC;
    a->flags = MUI_ANIMREC_ACTIVE;
    a->vel = 0;
    if (col) {
        a->flags |= MUI_ANIMREC_COLOR_PACK;
        if (a->preset >= MUI_SPRING_SOFT) a->preset = MUI_EASE_OUT_CUBIC;
    } else if (a->preset >= MUI_SPRING_SOFT) {
        a->flags |= MUI_ANIMREC_SPRING;
        spring_params(a->preset, &a->stiffness, &a->damping);
    }
}

/* resolver noticed a state-driven style change on a node with a
 * transition mask: park the masked fields at their OLD values and animate
 * them to the new ones (the anim system then owns those override fields). */
void mui_anim_style_changed(MuiCtx *ui, uint32_t slot,
                            const MuiStyle *old_s, const MuiStyle *new_s) {
    uint16_t tm = ui->trans_mask[slot];
    if (!tm) return;
    MuiAnimPreset preset = ui->trans_anim[slot];
    MuiStyle *ov = own_style(ui, slot);   /* clone of NEW (resolver hashed it) */

    if (tm & MUI_TRANSITION_COLOR) {
        if (!mui_anim_active(ui, slot, MUI_PROP_BG_COLOR)) {
            ov->bg = old_s->bg;
            trans_one(ui, slot, MUI_PROP_BG_COLOR, color_to_f(old_s->bg),
                      color_to_f(new_s->bg), preset);
        }
        if (!mui_anim_active(ui, slot, MUI_PROP_FG_COLOR)) {
            ov->fg = old_s->fg;
            trans_one(ui, slot, MUI_PROP_FG_COLOR, color_to_f(old_s->fg),
                      color_to_f(new_s->fg), preset);
        }
        if (!mui_anim_active(ui, slot, MUI_PROP_BORDER_COLOR)) {
            ov->border_color = old_s->border_color;
            trans_one(ui, slot, MUI_PROP_BORDER_COLOR,
                      color_to_f(old_s->border_color),
                      color_to_f(new_s->border_color), preset);
        }
    }
    if ((tm & MUI_TRANSITION_OPACITY) &&
        !mui_anim_active(ui, slot, MUI_PROP_OPACITY)) {
        ov->opacity = old_s->opacity;
        trans_one(ui, slot, MUI_PROP_OPACITY, old_s->opacity, new_s->opacity,
                  preset);
    }
    if ((tm & MUI_TRANSITION_RADIUS) &&
        !mui_anim_active(ui, slot, MUI_PROP_RADIUS)) {
        for (int i = 0; i < 4; ++i) ov->radius[i] = old_s->radius[i];
        trans_one(ui, slot, MUI_PROP_RADIUS, old_s->radius[0],
                  new_s->radius[0], preset);
    }
    if ((tm & MUI_TRANSITION_PADDING) &&
        !mui_anim_active(ui, slot, MUI_PROP_PADDING)) {
        for (int i = 0; i < 4; ++i) ov->padding[i] = old_s->padding[i];
        trans_one(ui, slot, MUI_PROP_PADDING, old_s->padding[0],
                  new_s->padding[0], preset);
    }
    if ((tm & MUI_TRANSITION_GAP) && !mui_anim_active(ui, slot, MUI_PROP_GAP)) {
        ov->gap = old_s->gap;
        trans_one(ui, slot, MUI_PROP_GAP, old_s->gap, new_s->gap, preset);
    }
}
