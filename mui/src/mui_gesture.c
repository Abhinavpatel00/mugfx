/* mui_gesture.c -- tap / long-press / drag / fling recognizers.
 *
 * Arbitration follows Android's rules: first recognizer to claim wins, the
 * claimed pointer is captured to the node so drags survive leaving the box.
 * Slop = 10 dp scaled to px. No timers on a thread: long-press is checked
 * once per frame in mui_gesture_tick (deterministic, allocation-free).
 */
#include "internal/mui_internal.h"

#include <math.h>
#include <string.h>

static MuiGestureRec *gest_add(MuiCtx *ui) {
    if (ui->gesture_count >= ui->cfg.max_gestures) return NULL;
    return &ui->gestures[ui->gesture_count++];
}

static void gest_remove_at(MuiCtx *ui, uint32_t i) {
    ui->gestures[i] = ui->gestures[--ui->gesture_count];
}

/* the nearest ancestor that wants drags: a draggable node or a scroller */
static MuiId drag_ancestor(MuiCtx *ui, MuiId from) {
    for (MuiId n = from; n.index; n = mui_parent(ui, n)) {
        uint32_t f = ui->flags[n.index];
        if (f & MUI_FLAG_DRAGGABLE) return n;
        if (f & (MUI_FLAG_SCROLL | MUI_FLAG_SCROLL_X | MUI_FLAG_SCROLL_Y))
            return n;
    }
    return MUI_ID_NIL;
}

static float slop(const MuiCtx *ui) { return 10.0f * (ui->scale > 0 ? ui->scale : 1.0f); }

void mui_gesture_down(MuiCtx *ui, MuiPointerState *ps, const MuiEvent *ev) {
    if (!ps->target.index) return;
    MuiGestureRec *g = gest_add(ui);
    if (!g) return;
    *g = (MuiGestureRec){ .node = ps->target,
                          .node_slot = ps->target.index,
                          .kind = MUI_GEST_TAP,
                          .state = 1,
                          .pointer_id = (uint8_t)(ev->pointer.id % MUI_MAX_POINTERS),
                          .origin = ev->pointer.pos,
                          .last = ev->pointer.pos,
                          .t0 = (float)ui->t_now };
    g = gest_add(ui);
    if (!g) return;
    *g = (MuiGestureRec){ .node = ps->target,
                          .node_slot = ps->target.index,
                          .kind = MUI_GEST_LONG_PRESS,
                          .state = 1,
                          .pointer_id = (uint8_t)(ev->pointer.id % MUI_MAX_POINTERS),
                          .origin = ev->pointer.pos,
                          .last = ev->pointer.pos,
                          .t0 = (float)ui->t_now };
}

void mui_gesture_move(MuiCtx *ui, MuiPointerState *ps, const MuiEvent *ev) {
    float sl = slop(ui);
    for (uint32_t i = 0; i < ui->gesture_count;) {
        MuiGestureRec *g = &ui->gestures[i];
        if (g->pointer_id != (ev->pointer.id % MUI_MAX_POINTERS) ||
            g->state != 1) { i++; continue; }
        float dx = ev->pointer.pos.x - g->origin.x;
        float dy = ev->pointer.pos.y - g->origin.y;
        if (dx * dx + dy * dy <= sl * sl) { i++; continue; }

        if (g->kind == MUI_GEST_TAP) {
            /* slop exceeded: the tap is dead; try to claim a drag.
             * capture the fields BEFORE the swap-remove clobbers them. */
            uint8_t tpid = g->pointer_id;
            MuiVec2 origin = g->origin;
            float t0 = g->t0;
            gest_remove_at(ui, i);
            if (!ps->capture.index) {
                MuiId target = drag_ancestor(ui, ps->target);
                if (target.index) {
                    if (ps->target.index && !mui_id_eq(ps->target, target)) {
                        MuiEvent cancel;
                        memset(&cancel, 0, sizeof cancel);
                        cancel.type = MUI_EVENT_POINTER_CANCEL;
                        cancel.pointer = ev->pointer;
                        mui_route(ui, &cancel, ps->target);
                    }
                    ps->capture = target;
                    MuiGestureRec *d = gest_add(ui);
                    if (d) {
                        *d = (MuiGestureRec){ .node = target,
                                              .node_slot = target.index,
                                              .kind = MUI_GEST_DRAG,
                                              .state = 2,
                                              .pointer_id = tpid,
                                              .origin = origin,
                                              .last = ev->pointer.pos,
                                              .t0 = t0 };
                    }
                }
            }
            continue;                   /* i already points at the next */
        }
        if (g->kind == MUI_GEST_LONG_PRESS) {
            gest_remove_at(ui, i);      /* moving cancels long-press */
            continue;
        }
        g->last = ev->pointer.pos;
        i++;
    }
}

void mui_gesture_up(MuiCtx *ui, MuiPointerState *ps, const MuiEvent *ev) {
    uint8_t pid = (uint8_t)(ev->pointer.id % MUI_MAX_POINTERS);

    /* tap: still possible -> ACTIVATE the original target */
    bool tap = false;
    MuiId tap_node = MUI_ID_NIL;
    for (uint32_t i = 0; i < ui->gesture_count; ++i) {
        MuiGestureRec *g = &ui->gestures[i];
        if (g->pointer_id == pid && g->kind == MUI_GEST_TAP && g->state == 1) {
            tap = true;
            tap_node = g->node;
        }
    }

    /* fling: a claimed drag releases with velocity */
    if (ps->capture.index) {
        float speed = sqrtf(ps->p.vel.x * ps->p.vel.x +
                            ps->p.vel.y * ps->p.vel.y);
        float threshold = 400.0f * (ui->scale > 0 ? ui->scale : 1.0f);
        if (speed > threshold && mui_slot_live(ui, ps->capture.index)) {
            MuiEvent fl;
            memset(&fl, 0, sizeof fl);
            fl.type = MUI_EVENT_FLING;
            fl.gesture.vel = speed;
            fl.gesture.delta.x = ps->p.vel.x;
            fl.gesture.delta.y = ps->p.vel.y;
            mui_route(ui, &fl, ps->capture);
        }
    }

    for (uint32_t i = 0; i < ui->gesture_count;) {
        if (ui->gestures[i].pointer_id == pid) gest_remove_at(ui, i);
        else i++;
    }

    if (tap && mui_slot_live(ui, tap_node.index)) {
        MuiEvent ac;
        memset(&ac, 0, sizeof ac);
        ac.type = MUI_EVENT_ACTIVATE;
        ac.pointer = ev->pointer;
        mui_route(ui, &ac, tap_node);
    }
}

/* called once per frame after the drain: long-press has no thread, and a
 * frame without input must still fire it */
void mui_gesture_tick(MuiCtx *ui) {
    float now = (float)ui->t_now;
    for (uint32_t i = 0; i < ui->gesture_count;) {
        MuiGestureRec *g = &ui->gestures[i];
        if (g->kind == MUI_GEST_LONG_PRESS && g->state == 1 &&
            now - g->t0 >= 0.5f) {
            MuiId node = g->node;
            uint8_t pid = g->pointer_id;
            gest_remove_at(ui, i);
            /* long-press kills the pending tap on the same pointer */
            for (uint32_t j = 0; j < ui->gesture_count;) {
                if (ui->gestures[j].pointer_id == pid &&
                    ui->gestures[j].kind == MUI_GEST_TAP)
                    gest_remove_at(ui, j);
                else j++;
            }
            if (mui_slot_live(ui, node.index)) {
                MuiEvent lp;
                memset(&lp, 0, sizeof lp);
                lp.type = MUI_EVENT_LONG_PRESS;
                mui_route(ui, &lp, node);
            }
            continue;
        }
        i++;
    }
}
