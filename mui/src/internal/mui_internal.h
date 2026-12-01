/* mui_internal.h -- the context: slot map, SoA arrays, pools, counters.
 *
 * One opaque block allocated by mui_create, never reallocated. Include this
 * from implementation .c files only; apps see the opaque MuiCtx in mui.h.
 *
 * House style applies: this struct is data, not an object. Phase functions
 * (style/layout/paint/render) are free functions over MuiCtx*.
 */
#ifndef MUI_INTERNAL_H
#define MUI_INTERNAL_H

#include "mui/mui.h"

#include "mui_layout_internal.h"
#include "mui_render_internal.h"
#include "mui_text_internal.h"

#include "mu/mu_frame_allocator.h"
#include "mu/mu_vm_arena.h"

#define MUI_MAX_POINTERS   16
#define MUI_EVENT_RING     512
#define MUI_DATA_STRIDE    96      /* widget-data bytes per node */
#define MUI_MAX_TIMELINES  64
#define MUI_MAX_TL_ENTRIES 512
#define MUI_FONT_GEN_LIVE(g) (((g) & 1u) != 0)

/* ------------------------------------------------------------- records --- */

typedef struct MuiAnimRec {
    uint32_t node;              /* slot index */
    uint16_t prop;              /* MuiAnimProp */
    uint16_t flags;             /* MUI_ANIMREC_* */
    float    from, to, cur, vel;
    float    t, duration;
    uint16_t preset;
    uint16_t timeline;          /* MUI_TIMELINE_NIL = standalone */
    float    stiffness, damping;
    float    delay;
} MuiAnimRec;

enum {
    MUI_ANIMREC_ACTIVE     = 1u << 0,
    MUI_ANIMREC_SPRING     = 1u << 1,
    MUI_ANIMREC_GESTURE    = 1u << 2,
    MUI_ANIMREC_COLOR_PACK = 1u << 3   /* value holds packed MuiColor */
};

typedef struct MuiTimelineRec {
    uint32_t first_entry;       /* index into tl_entries */
    uint32_t entry_count;
    float    t;                 /* playhead seconds */
    uint8_t  state;             /* 0 stopped, 1 playing, 2 paused */
    uint8_t  _pad[3];
} MuiTimelineRec;

typedef struct MuiGestureRec {
    MuiId    node;
    uint32_t node_slot;
    uint8_t  kind;              /* MUI_GEST_* */
    uint8_t  state;             /* 0 idle, 1 possible, 2 claimed */
    uint8_t  pointer_id;
    uint8_t  _pad;
    MuiVec2  origin;            /* px at claim attempt */
    MuiVec2  last;
    float    t0;
    float    vel_x, vel_y;
} MuiGestureRec;

enum {
    MUI_GEST_TAP = 0, MUI_GEST_LONG_PRESS, MUI_GEST_DRAG,
    MUI_GEST_FLING, MUI_GEST_PINCH, MUI_GEST_ROTATE
};

typedef struct MuiPointerState {
    MuiPointer p;
    MuiId      target;          /* hit node at down */
    MuiId      capture;         /* claimed drag target, NIL otherwise */
    float      down_t;
    float      last_t;          /* last move, for velocity */
    MuiVec2    down_pos;
    uint8_t    is_down;
    uint8_t    _pad[3];
} MuiPointerState;

typedef struct MuiHandlerSlot {
    MuiHandlerFn fn;
    void        *user;
} MuiHandlerSlot;

/* ----------------------------------------------------------------- ctx --- */

struct MuiCtx {
    Gpu         *gpu;           /* borrowed */
    MuiPlatform  plat;          /* copied table + user ptr */
    MuiConfig    cfg;           /* resolved (defaults filled) */
    MuiTheme     theme;         /* installed theme (copy) */

    /* --- node slot map + SoA (index 0 reserved) --- */
    uint32_t  cap;              /* cfg.max_nodes */
    uint32_t *gen;              /* cap entries; odd = live (mui_ctx.c alloc) */
    uint32_t  free_head;
    uint32_t  live_count;

    uint32_t *parent;
    uint32_t *first_child;
    uint32_t *next_sibling;
    uint32_t *prev_sibling;
    uint16_t *depth;
    uint16_t *child_count;

    uint32_t *flags;            /* MUI_FLAG_* */
    uint32_t *state;            /* MUI_STATE_* */
    float    *box_x, *box_y, *box_w, *box_h;     /* px after arrange */
    float    *want_w, *want_h;                  /* dp desired size */
    MuiConstraints *mc;         /* measure-cache constraint tuple */
    uint16_t *style_idx;        /* index into style_pool, 0xFFFF = none */
    const MuiWidgetClass **cls;
    MuiHandlerSlot *handler;
    char    **text_ptr;         /* ctx string-pool span, NULL = no text */
    uint32_t *text_len;
    uint32_t *text_gen;
    MuiId    *image_ref;        /* image nodes */
    MuiLayout *layout;          /* per-node layout params (warm) */
    uint8_t  *data_pool;        /* cap * MUI_DATA_STRIDE */

    /* --- traversal + dirty --- */
    MuiId    *order;            /* preorder, cap entries */
    uint32_t  order_count;
    uint32_t  dirty[4];         /* indexed by MuiDirty bit position:
                                   0 style, 1 layout, 2 paint, 3 order */
    uint32_t  frame_index;

    /* --- frame/environment --- */
    MuiId     root_id;          /* implicit root (slot != 0 once created) */
    float     scale;            /* px per dp, from resize events */
    MuiInsets insets;           /* px */
    bool      suspended;        /* no rendering while backgrounded */

    /* --- per-node extras (parallel arrays, index = slot) --- */
    const char **klass;         /* attached style-class strings (interned) */
    MuiStyle    *override_style;/* inline override when HAS_OVERRIDE */
    uint16_t    *trans_mask;    /* implicit transition mask, 0 = none */
    uint16_t    *trans_anim;    /* MuiAnimPreset for the transition */
    float       *scroll_x;      /* scroll offsets, px (scroll views) */
    float       *scroll_y;

    /* text spans in ring events are copied here so platform queue slots
     * may be reused before dispatch (512 x 32 B) */
    char     ring_str[MUI_EVENT_RING][32];
    uint32_t ring_str_i;

    /* --- style --- */
    MuiStyle *style_pool;       /* cfg.style_pool_size entries (heap) */
    uint32_t  style_count;
    uint16_t *style_hash;       /* open addressing over style_pool */
    uint32_t  style_hash_mask;
    const MuiStyleRule *rules;  /* app rules, copied */
    uint32_t  rule_count;
    MuiStyleRule *gen_rules;    /* theme-derived defaults (rebuilt on set) */
    uint32_t  gen_rule_count;

    /* --- input --- */
    MuiEvent     ring[MUI_EVENT_RING];
    uint32_t     ring_head, ring_tail;
    MuiPointerState pointers[MUI_MAX_POINTERS];
    MuiId        focus_node;
    MuiId        hover_node;
    MuiGestureRec *gestures;    /* cfg.max_gestures */
    uint32_t     gesture_count;
    MuiId        ime_node;      /* node owning the IME right now */

    /* --- animation --- */
    MuiAnimRec *anim;           /* cfg.max_animations + free list */
    uint32_t    anim_count;
    uint32_t    anim_free;      /* head index, 0xFFFFFFFF = none */
    MuiTimelineRec tl[MUI_MAX_TIMELINES];
    MuiTimelineEntry tl_entries[MUI_MAX_TL_ENTRIES];
    uint32_t    tl_entry_count;
    uint16_t    tl_free[MUI_MAX_TIMELINES];

    /* --- subsystems --- */
    MuiTextState   text;
    MuiRenderState render;
    struct MuiPaint  paint;      /* walker + canvas callbacks */
    MuiLayoutPass  layout_stats;

    /* --- persistent scratch --- */
    mu_frame_allocator frame;   /* 3-lane ring; begin each mui_new_frame */
    mu_vm_arena        str_arena;   /* copied strings, chunked */
    mu_vm_arena        run_arena;   /* shaped-run glyph arrays */

    /* --- stats --- */
    MuiStats stats;
    double   t_now;             /* seconds, platform clock */
};

/* ---------------------------------------------------------------- misc --- */

/* Node accessors used across .c files (never exported). */
static inline uint32_t mui_slot(MuiId id) { return id.index; }
static inline bool mui_slot_live(const MuiCtx *ui, uint32_t slot) {
    return slot != 0 && slot < ui->cap && MUI_FONT_GEN_LIVE(ui->gen[slot]);
}

/* Mark node dirty + propagate to ancestors (mui_tree.c). */
void mui_dirty(MuiCtx *ui, uint32_t slot, uint32_t mask);

/* Per-node widget data block (zeroed at creation). */
static inline void *mui_data(MuiCtx *ui, uint32_t slot) {
    return ui->data_pool + (size_t)slot * MUI_DATA_STRIDE;
}

/* Subsystem shutdown, called from mui_destroy before pools are freed. */
void mui_render_shutdown(MuiCtx *ui);
void mui_text_shutdown(MuiCtx *ui);

/* Widget class tables live in mui_widgets.c (composition, not inheritance). */
extern const MuiWidgetClass mui_root_class;
extern const MuiWidgetClass mui_box_class;

/* String pool: copy span, bump text generation if the node's text changed. */
const char *mui_str_intern(MuiCtx *ui, const char *utf8, uint32_t len);

/* Phase entry points (their .c files). */
void mui_style_resolve(MuiCtx *ui);
void mui_event_drain(MuiCtx *ui);      /* ring -> router */
void mui_anim_tick(MuiCtx *ui, float dt);

/* Platform event normalization helpers (backends call these to construct
 * MuiEvent values; they live in mui_event.c). */
void mui_event_push(MuiCtx *ui, const MuiEvent *ev);

/* Capture/bubble dispatch through class tables, then the node handler
 * (mui_event.c). Used directly by gestures and tests. */
void mui_route(MuiCtx *ui, MuiEvent *ev, MuiId target);

/* Gesture recognizers (mui_gesture.c), driven by the pointer events. */
void mui_gesture_down(MuiCtx *ui, struct MuiPointerState *ps, const MuiEvent *ev);
void mui_gesture_move(MuiCtx *ui, struct MuiPointerState *ps, const MuiEvent *ev);
void mui_gesture_up(MuiCtx *ui, struct MuiPointerState *ps, const MuiEvent *ev);
void mui_gesture_tick(MuiCtx *ui);      /* long-press timers, after drain */

/* mui_anim.c <-> mui_style.c: implicit state transitions */
void mui_anim_style_changed(MuiCtx *ui, uint32_t slot,
                            const MuiStyle *old_s, const MuiStyle *new_s);
bool mui_anim_active(MuiCtx *ui, uint32_t slot, uint16_t prop);

#endif /* MUI_INTERNAL_H */
