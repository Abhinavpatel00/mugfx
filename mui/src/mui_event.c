/* mui_event.c -- event ring, hit test, capture/bubble routing, focus.
 *
 * The router is the only writer of MuiEvent.phase/handled. Class tables run
 * during both phases; the node's mui_set_handler runs last, once.
 */
#include "internal/mui_internal.h"

#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------- hit test --- */

static bool subtree_visible(const MuiCtx *ui, uint32_t s) {
    for (uint32_t n = s; n; n = ui->parent[n])
        if (!(ui->flags[n] & MUI_FLAG_VISIBLE)) return false;
    return true;
}

MuiId mui_hit_test(MuiCtx *ui, float x, float y) {
    /* reverse preorder: topmost (latest painted) first */
    for (uint32_t i = ui->order_count; i-- > 0;) {
        uint32_t s = ui->order[i].index;
        if ((ui->flags[s] & (MUI_FLAG_VISIBLE | MUI_FLAG_HIT)) !=
            (MUI_FLAG_VISIBLE | MUI_FLAG_HIT))
            continue;
        if (!subtree_visible(ui, s)) continue;
        if (x < ui->box_x[s] || y < ui->box_y[s] ||
            x >= ui->box_x[s] + ui->box_w[s] ||
            y >= ui->box_y[s] + ui->box_h[s])
            continue;
        /* ancestor clip check: a child may sit outside a clipping scroll */
        bool inside = true;
        for (uint32_t n = ui->parent[s]; n; n = ui->parent[n]) {
            if (!(ui->flags[n] & MUI_FLAG_CLIP_CHILD)) continue;
            if (x < ui->box_x[n] || y < ui->box_y[n] ||
                x >= ui->box_x[n] + ui->box_w[n] ||
                y >= ui->box_y[n] + ui->box_h[n]) {
                inside = false;
                break;
            }
        }
        if (inside) return (MuiId){ s, ui->gen[s] };
    }
    return MUI_ID_NIL;
}

/* ----------------------------------------------------------- routing --- */

void mui_route(MuiCtx *ui, MuiEvent *ev, MuiId target) {
    if (!mui_slot_live(ui, target.index) || target.gen != ui->gen[target.index])
        return;

    MuiId path[128];
    uint32_t n = 0;
    for (MuiId c = target; c.index && n < 128;
         c = mui_parent(ui, c))
        path[n++] = c;
    if (!n) return;
    ev->target = target;
    ev->handled = false;

    /* capture: root -> target's parent */
    ev->phase = MUI_PHASE_CAPTURE;
    for (uint32_t i = n; i-- > 1;) {
        const MuiWidgetClass *cls = ui->cls[path[i].index];
        if (cls && cls->on_event &&
            cls->on_event(ui, path[i], ev, mui_data(ui, path[i].index))) {
            ev->handled = true;
            goto done;
        }
    }
    /* bubble: target -> root */
    ev->phase = MUI_PHASE_BUBBLE;
    for (uint32_t i = 0; i < n; ++i) {
        const MuiWidgetClass *cls = ui->cls[path[i].index];
        if (cls && cls->on_event &&
            cls->on_event(ui, path[i], ev, mui_data(ui, path[i].index))) {
            ev->handled = true;
            goto done;
        }
    }
    /* node handler last, only if nobody consumed the event */
    {
        MuiHandlerSlot h = ui->handler[target.index];
        if (h.fn) h.fn(ui, target, ev, h.user);
    }
done:
    ev->phase = MUI_PHASE_BUBBLE;
}

static void fire(MuiCtx *ui, MuiEventType type, MuiId target) {
    MuiEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = (uint16_t)type;
    mui_route(ui, &ev, target);
}

/* ------------------------------------------------------------- focus --- */

static MuiId focusable_ancestor(MuiCtx *ui, uint32_t s) {
    for (uint32_t n = s; n; n = ui->parent[n]) {
        if (ui->flags[n] & MUI_FLAG_FOCUSABLE) {
            if (subtree_visible(ui, n) && (ui->flags[n] & MUI_FLAG_ENABLED))
                return (MuiId){ n, ui->gen[n] };
        }
    }
    return MUI_ID_NIL;
}

MuiId mui_focus(MuiCtx *ui) { return ui->focus_node; }

void mui_set_focus(MuiCtx *ui, MuiId id) {
    if (id.index && (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]))
        id = MUI_ID_NIL;
    if (mui_id_eq(id, ui->focus_node)) return;

    MuiId old = ui->focus_node;
    ui->focus_node = id;

    if (old.index && mui_slot_live(ui, old.index)) {
        ui->state[old.index] &= ~MUI_STATE_FOCUSED;
        fire(ui, MUI_EVENT_FOCUS_OUT, old);
        mui_dirty(ui, old.index, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
    }
    if (id.index) {
        ui->state[id.index] |= MUI_STATE_FOCUSED;
        MuiEvent in;
        memset(&in, 0, sizeof in);
        in.type = MUI_EVENT_FOCUS_IN;
        in.related = old;
        mui_route(ui, &in, id);
        mui_dirty(ui, id.index, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
    }
}

/* scan order[] for the next/prev focusable node, skipping invisible
 * subtrees (preorder keeps them contiguous) */
static void focus_walk(MuiCtx *ui, int dir) {
    if (!ui->order_count) return;
    int64_t start = dir > 0 ? 0 : (int64_t)ui->order_count - 1;
    if (ui->focus_node.index) {
        for (uint32_t i = 0; i < ui->order_count; ++i)
            if (ui->order[i].index == ui->focus_node.index) {
                start = (int64_t)i + dir;
                break;
            }
    }
    uint32_t hidden_depth = 0xFFFFFFFFu;
    int64_t count = (int64_t)ui->order_count;
    for (int64_t step = 0; step < count; ++step) {
        int64_t i = start + dir * step;
        i = ((i % count) + count) % count;
        uint32_t s = ui->order[i].index;
        uint32_t d = ui->depth[s];

        if (hidden_depth != 0xFFFFFFFFu) {
            if (d > hidden_depth) continue;
            hidden_depth = 0xFFFFFFFFu;    /* subtree finished */
        }
        if (!(ui->flags[s] & MUI_FLAG_VISIBLE)) {
            hidden_depth = d;
            continue;
        }
        if ((ui->flags[s] & MUI_FLAG_FOCUSABLE) &&
            (ui->flags[s] & MUI_FLAG_ENABLED) && s != ui->focus_node.index) {
            mui_set_focus(ui, (MuiId){ s, ui->gen[s] });
            return;
        }
    }
}

void mui_focus_next(MuiCtx *ui) { focus_walk(ui, +1); }
void mui_focus_prev(MuiCtx *ui) { focus_walk(ui, -1); }

/* ---------------------------------------------------------------- IME --- */

void mui_set_ime(MuiCtx *ui, bool visible, MuiRect caret_px) {
    if (ui->plat.text_input)
        ui->plat.text_input(ui->plat.user, visible, caret_px);
}

bool mui_clipboard_get(MuiCtx *ui, char *buf, uint32_t cap) {
    return ui->plat.clipboard_get && ui->plat.clipboard_get(ui->plat.user, buf, cap);
}

bool mui_clipboard_set(MuiCtx *ui, const char *text) {
    return ui->plat.clipboard_set &&
           ui->plat.clipboard_set(ui->plat.user, text);
}

void mui_inject(MuiCtx *ui, const MuiEvent *ev) {
    if (!ev) return;
    if (ev->target.index) {
        MuiEvent copy = *ev;
        mui_route(ui, &copy, copy.target);
        return;
    }
    mui_event_push(ui, ev);
}

/* -------------------------------------------------------------- ring --- */

void mui_event_push(MuiCtx *ui, const MuiEvent *ev) {
    uint32_t next = (ui->ring_head + 1) % MUI_EVENT_RING;
    if (next == ui->ring_tail) return;      /* full: drop, never block */
    MuiEvent copy = *ev;
    /* borrowed text spans are copied into ring-owned storage so platform
     * queue slots may be reused before dispatch */
    if (copy.type == MUI_EVENT_TEXT && copy.text.utf8 && copy.text.len) {
        uint32_t len = copy.text.len < 31 ? copy.text.len : 31;
        char *dst = ui->ring_str[ui->ring_str_i];
        memcpy(dst, copy.text.utf8, len);
        dst[len] = '\0';
        copy.text.utf8 = dst;
        ui->ring_str_i = (ui->ring_str_i + 1) % MUI_EVENT_RING;
    }
    ui->ring[ui->ring_head] = copy;
    ui->ring_head = next;
}

/* ------------------------------------------------------- event switch --- */

static void hover_update(MuiCtx *ui, MuiId hit) {
    if (mui_id_eq(hit, ui->hover_node)) return;
    MuiId old = ui->hover_node;
    ui->hover_node = hit;
    if (old.index && mui_slot_live(ui, old.index)) {
        ui->state[old.index] &= ~MUI_STATE_HOVER;
        fire(ui, MUI_EVENT_HOVER_OUT, old);
        mui_dirty(ui, old.index, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
    }
    if (hit.index) {
        ui->state[hit.index] |= MUI_STATE_HOVER;
        fire(ui, MUI_EVENT_HOVER_IN, hit);
        mui_dirty(ui, hit.index, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
    }
}

static void on_resize(MuiCtx *ui, const MuiEvent *ev) {
    float old_sc = ui->scale;
    MuiInsets old_in = ui->insets;
    if (ev->resize.scale > 0) ui->scale = ev->resize.scale;
    ui->insets = ev->resize.insets;
    if (!ui->root_id.index) return;
    MuiLayout l = ui->layout[ui->root_id.index];
    float nw = ev->resize.w ? (float)ev->resize.w / ui->scale : l.w;
    float nh = ev->resize.h ? (float)ev->resize.h / ui->scale : l.h;
    bool changed = (nw != l.w) || (nh != l.h) || (ui->scale != old_sc) ||
                   (memcmp(&old_in, &ui->insets, sizeof old_in) != 0);
    l.w = nw;
    l.h = nh;
    ui->layout[ui->root_id.index] = l;
    if (changed) {
        mui_dirty(ui, ui->root_id.index, MUI_DIRTY_LAYOUT | MUI_DIRTY_PAINT);
        MuiEvent copy = *ev;
        mui_route(ui, &copy, ui->root_id);
    }
}

static void handle_event(MuiCtx *ui, MuiEvent *ev) {
    switch (ev->type) {
    case MUI_EVENT_RESIZE:
        on_resize(ui, ev);
        return;
    case MUI_EVENT_SUSPEND:
        mui_notify_suspend(ui);
        if (ui->root_id.index) {
            MuiEvent copy = *ev;
            mui_route(ui, &copy, ui->root_id);
        }
        return;
    case MUI_EVENT_RESUME:
        mui_notify_resume(ui);
        if (ui->root_id.index) {
            MuiEvent copy = *ev;
            mui_route(ui, &copy, ui->root_id);
        }
        return;
    case MUI_EVENT_QUIT:
        if (ui->root_id.index) {
            MuiEvent copy = *ev;
            mui_route(ui, &copy, ui->root_id);
        }
        return;
    default:
        break;
    }

    switch (ev->type) {
    case MUI_EVENT_POINTER_DOWN: {
        uint32_t id = ev->pointer.id % MUI_MAX_POINTERS;
        MuiPointerState *ps = &ui->pointers[id];
        MuiId hit = mui_hit_test(ui, ev->pointer.pos.x, ev->pointer.pos.y);
        ps->p = ev->pointer;
        ps->p.down = true;
        ps->target = hit;
        ps->capture = MUI_ID_NIL;
        ps->down_pos = ev->pointer.pos;
        ps->down_t = (float)ui->t_now;
        ps->last_t = (float)ui->t_now;
        ps->is_down = 1;

        if (hit.index) {
            MuiId fa = focusable_ancestor(ui, hit.index);
            if (fa.index) mui_set_focus(ui, fa);
        }
        MuiEvent copy = *ev;
        mui_route(ui, &copy, hit);
        mui_gesture_down(ui, ps, ev);
        return;
    }
    case MUI_EVENT_POINTER_MOVE: {
        uint32_t id = ev->pointer.id % MUI_MAX_POINTERS;
        MuiPointerState *ps = &ui->pointers[id];
        if (ps->is_down && ev->pointer.delta.x == 0.0f &&
            ev->pointer.delta.y == 0.0f) {
            ev->pointer.delta.x = ev->pointer.pos.x - ps->p.pos.x;
            ev->pointer.delta.y = ev->pointer.pos.y - ps->p.pos.y;
        }
        float dt = (float)ui->t_now - ps->last_t;
        if (dt > 0.0005f) {
            ps->p.vel.x = ps->p.vel.x * 0.6f + (ev->pointer.delta.x / dt) * 0.4f;
            ps->p.vel.y = ps->p.vel.y * 0.6f + (ev->pointer.delta.y / dt) * 0.4f;
            ps->last_t = (float)ui->t_now;
        }
        ps->p.pos = ev->pointer.pos;
        ps->p.delta = ev->pointer.delta;

        if (ps->is_down) mui_gesture_move(ui, ps, ev);

        MuiId target;
        if (ps->is_down)
            target = ps->capture.index ? ps->capture : ps->target;
        else {
            target = mui_hit_test(ui, ev->pointer.pos.x, ev->pointer.pos.y);
            if (ev->pointer.device != MUI_DEVICE_TOUCH)
                hover_update(ui, target);
        }
        MuiEvent copy = *ev;
        mui_route(ui, &copy, target);
        return;
    }
    case MUI_EVENT_POINTER_UP:
    case MUI_EVENT_POINTER_CANCEL: {
        uint32_t id = ev->pointer.id % MUI_MAX_POINTERS;
        MuiPointerState *ps = &ui->pointers[id];
        if (!ps->is_down) return;
        MuiId target = ps->capture.index ? ps->capture : ps->target;
        MuiEvent copy = *ev;
        mui_route(ui, &copy, target);
        if (ev->type == MUI_EVENT_POINTER_UP) mui_gesture_up(ui, ps, ev);
        ps->is_down = 0;
        ps->capture = MUI_ID_NIL;
        ps->target = MUI_ID_NIL;
        memset(&ps->p.vel, 0, sizeof ps->p.vel);
        if (ev->type == MUI_EVENT_POINTER_CANCEL)
            ui->gesture_count = 0;      /* all recognizers die with the stream */
        return;
    }
    case MUI_EVENT_WHEEL: {
        MuiId hit = ui->hover_node.index
                        ? ui->hover_node
                        : mui_hit_test(ui, ui->pointers[0].p.pos.x,
                                       ui->pointers[0].p.pos.y);
        MuiEvent copy = *ev;
        mui_route(ui, &copy, hit);
        return;
    }
    case MUI_EVENT_KEY_DOWN: {
        if (ev->key.key == MUI_KEY_TAB) {
            if (ev->key.mods & MUI_MOD_SHIFT) mui_focus_prev(ui);
            else mui_focus_next(ui);
            return;
        }
        if (!ui->focus_node.index) return;
        if ((ev->key.key == MUI_KEY_ENTER || ev->key.key == MUI_KEY_SPACE ||
             ev->key.key == MUI_KEY_DPAD_CENTER) && !ev->key.repeat) {
            fire(ui, MUI_EVENT_ACTIVATE, ui->focus_node);
            return;
        }
        MuiEvent copy = *ev;
        mui_route(ui, &copy, ui->focus_node);
        return;
    }
    case MUI_EVENT_KEY_UP:
    case MUI_EVENT_TEXT:
    case MUI_EVENT_TEXT_EDITING: {
        MuiId target = ui->focus_node;
        if (!target.index) return;
        MuiEvent copy = *ev;
        mui_route(ui, &copy, target);
        return;
    }
    default:
        break;
    }
    /* unhandled types still reach handlers for completeness */
    if (ui->root_id.index) {
        MuiEvent copy = *ev;
        mui_route(ui, &copy, ui->root_id);
    }
}

void mui_event_drain(MuiCtx *ui) {
    /* pull everything the platform has, in batches */
    if (ui->plat.poll) {
        MuiEvent buf[64];
        for (;;) {
            uint32_t n = ui->plat.poll(ui->plat.user, buf, 64);
            for (uint32_t i = 0; i < n; ++i) mui_event_push(ui, &buf[i]);
            if (!n) break;
        }
    }
    /* dispatch in FIFO order */
    while (ui->ring_tail != ui->ring_head) {
        MuiEvent ev = ui->ring[ui->ring_tail];
        ui->ring_tail = (ui->ring_tail + 1) % MUI_EVENT_RING;
        handle_event(ui, &ev);
    }
    mui_gesture_tick(ui);
}
