/* mui.h -- retained-mode UI toolkit for mugfx. Umbrella header.
 *
 * Model: one flat node tree (slot map + SoA), four dirty counters as the
 * scheduler, static-const class tables instead of inheritance, everything
 * rendered through one batched vk_mobile pass.
 *
 * Ownership (normative, full table in DESIGN.md 18.6):
 *   app owns window, Gpu, surface; mui_create borrows Gpu + MuiPlatform.
 *   mui owns every GPU object it creates; mui_destroy runs BEFORE
 *   gpu_destroy. Strings/images passed in are copied (ahb path excepted).
 *   Value pointers are borrowed for the node's lifetime.
 */
#ifndef MUI_H
#define MUI_H

#include "mui_types.h"
#include "mui_layout.h"
#include "mui_style.h"
#include "mui_input.h"
#include "mui_anim.h"
#include "mui_text.h"
#include "mui_platform.h"

#include "vk_mobile.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MuiCtx MuiCtx;   /* opaque; src/internal/mui_internal.h */

/* Opaque widget/painter types referenced by constructors below and fully
 * defined further down (class table) and in mui_render_internal.h. */
typedef struct MuiWidgetClass MuiWidgetClass;
typedef struct MuiPaint MuiPaint;

/* --------------------------------------------------------------- config --- */

typedef struct MuiConfig {
    uint32_t max_nodes;        /* default 16384, fixed at init */
    uint32_t max_animations;   /* default 4096 */
    uint32_t max_gestures;     /* default 256 */
    uint32_t max_fonts;        /* default 32 */
    uint32_t max_images;       /* decoded image cache, default 256 */
    uint32_t style_pool_size;  /* default 4096 */
    uint32_t shape_cache_size; /* default 4096 runs */
    uint32_t atlas_page_size;  /* px, default 1024 */
    uint32_t text_pages;       /* default 8 */
    uint32_t emoji_pages;      /* default 2 */
    uint32_t icon_pages;       /* default 2 */
    uint32_t text_workers;     /* 0 = synchronous shaping (v1 default) */
    uint32_t geometry_budget;  /* bytes of UI verts/frame, default 1 MiB */
    uint8_t  render_damage;    /* MUI_RENDER_* (see below) */
    uint8_t  vsync_stats;      /* fold mui_stats into frame_stats scopes */
    uint16_t _pad;
    const MuiTheme *theme;     /* NULL = mui_theme_light(), copied */
} MuiConfig;

enum {
    MUI_RENDER_FULL = 0,   /* attach_clear every frame (default, tile-friendly) */
    MUI_RENDER_DAMAGE,     /* persistent target + dirty rects (opt-in, measured) */
    MUI_RENDER_KEEP        /* attach_keep: composite over passes already in the
                            * frame target (chart/background shader first) */
};

/* ------------------------------------------------------- lifecycle ------- */

/* Fatal on failure (house style): prints the reason and aborts. Never
 * returns NULL in a working build. */
MuiCtx *mui_create(Gpu *gpu, const MuiPlatform *platform, const MuiConfig *cfg);

/* Destroys all mui GPU objects and pools. Call BEFORE gpu_destroy. */
void mui_destroy(MuiCtx *ui);

/* Per-frame phases, in order (see DESIGN.md 12 for the full loop):
 *   mui_new_frame  drain platform events, route input, tick animations
 *   (app mutates the tree)
 *   mui_layout     measure+arrange -- no-op unless dirty
 *   mui_paint      paint list build -- no-op unless dirty
 *   mui_render     INSIDE frame_begin/frame_end -- uploads + UI pass
 *   mui_end_frame  rotate CPU frame ring, collect stats             */
void mui_new_frame(MuiCtx *ui, float dt);
void mui_layout(MuiCtx *ui);
void mui_paint(MuiCtx *ui);
void mui_render(MuiCtx *ui);
void mui_end_frame(MuiCtx *ui);

/* Platform lifecycle notifications (forwarded by the backends; exposed so
 * apps with custom loops can drive them). */
void mui_notify_suspend(MuiCtx *ui);
void mui_notify_resume(MuiCtx *ui);

const MuiStats *mui_stats(const MuiCtx *ui);

/* ---------------------------------------------------------------- tree --- */

/* The implicit root node (flex column, fills the window, receives insets). */
MuiId mui_root(MuiCtx *ui);

/* Generic node with an arbitrary class table (custom widgets). */
MuiId mui_node(MuiCtx *ui, MuiId parent, const struct MuiWidgetClass *cls);

/* Plain container: class "box", flex column by default via MuiLayout. */
MuiId mui_box(MuiCtx *ui, MuiId parent, const MuiLayout *layout);

void mui_remove(MuiCtx *ui, MuiId id);          /* subtree removal */
void mui_remove_all(MuiCtx *ui, MuiId parent);

void mui_set_layout(MuiCtx *ui, MuiId id, const MuiLayout *layout);
void mui_set_visible(MuiCtx *ui, MuiId id, bool visible);
void mui_set_flags(MuiCtx *ui, MuiId id, uint32_t flags_set, uint32_t flags_clr);
void mui_set_state(MuiCtx *ui, MuiId id, uint32_t set, uint32_t clr); /* MUI_STATE_* */

/* Manual invalidation for app-driven changes mui cannot see. */
void mui_invalidate(MuiCtx *ui, MuiId id, uint32_t dirty_mask); /* MuiDirty */

/* Tree queries. */
MuiId   mui_parent(MuiCtx *ui, MuiId id);
MuiId   mui_first_child(MuiCtx *ui, MuiId id);
MuiId   mui_next_sibling(MuiCtx *ui, MuiId id);
MuiBox  mui_box_of(MuiCtx *ui, MuiId id);        /* px, arranged coordinates */
uint32_t mui_child_count(MuiCtx *ui, MuiId id);

/* -------------------------------------------------- widget class table --- */

typedef bool (*MuiEventFn)(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data);
/* measure: returns the node's DESIRED size in out->min_w / out->min_h (dp).
 * NULL = default: hug children (flex/stack) or the node's own text/size. */
typedef void (*MuiMeasureFn)(MuiCtx *ui, MuiId id, MuiConstraints in,
                             void *data, MuiConstraints *out);
typedef void (*MuiPaintFn)(MuiCtx *ui, MuiId id, const MuiBox *box,
                           const MuiStyle *style, void *data, MuiPaint *paint);

struct MuiWidgetClass {
    const char  *name;          /* "button" -- style selector, debug */
    uint16_t     data_size;     /* bytes of widget data, arena-aligned */
    uint16_t     data_align;
    MuiMeasureFn measure;       /* NULL = default box measure */
    MuiEventFn   on_event;      /* NULL = bubble to parent */
    MuiPaintFn   on_paint;      /* NULL = paint from resolved style */
    uint32_t     default_flags; /* MUI_FLAG_* */
};

/* ------------------------------------------------------- constructors --- */

/* Text ------------------------------------------------------------------ */
MuiId mui_label(MuiCtx *ui, MuiId parent, const char *utf8);
MuiId mui_rich_text(MuiCtx *ui, MuiId parent, const char *utf8); /* runs phase 2 */

/* Controls --------------------------------------------------------------- */
MuiId mui_button(MuiCtx *ui, MuiId parent, const char *label);
MuiId mui_image(MuiCtx *ui, MuiId parent, MuiImage image);
MuiId mui_slider(MuiCtx *ui, MuiId parent, float *value, float min, float max);
MuiId mui_switch(MuiCtx *ui, MuiId parent, bool *value);
MuiId mui_checkbox(MuiCtx *ui, MuiId parent, bool *value, const char *label);
MuiId mui_radio(MuiCtx *ui, MuiId parent, uint32_t *group_value,
                uint32_t this_value, const char *label);
MuiId mui_progress(MuiCtx *ui, MuiId parent, float *value01);

/* Text editing ----------------------------------------------------------- */
/* buffer is app-owned (borrowed); committed text lands in buffer->data. */
MuiId mui_text_field(MuiCtx *ui, MuiId parent, MuiTextBuffer *buffer,
                     const char *placeholder);

/* Scrolling and lists ---------------------------------------------------- */
MuiId mui_scroll(MuiCtx *ui, MuiId parent, const MuiLayout *content_layout);
/* Virtualized vertical list: only visible rows exist. rows are app data;
 * on_row is invoked to (re)build a row when recycled. */
typedef void (*MuiRowFn)(MuiCtx *ui, MuiId row, uint32_t index, void *user);
MuiId mui_list(MuiCtx *ui, MuiId parent, uint32_t row_count, float row_h,
               MuiRowFn on_row, void *user);
MuiId mui_grid_view(MuiCtx *ui, MuiId parent, uint32_t cols,
                    uint32_t row_count, float cell_w, float cell_h,
                    MuiRowFn on_cell, void *user);

/* Structure -------------------------------------------------------------- */
MuiId mui_split(MuiCtx *ui, MuiId parent, MuiDir dir, float *ratio);
MuiId mui_tabs(MuiCtx *ui, MuiId parent);
void  mui_tab_add(MuiCtx *ui, MuiId tabs, const char *title, MuiId page);
void  mui_tab_select(MuiCtx *ui, MuiId tabs, uint32_t index);

/* Overlays --------------------------------------------------------------- */
/* Overlay nodes attach to the root's overlay layer (absolute + FLAG_OVERLAY). */
MuiId mui_overlay(MuiCtx *ui);
MuiId mui_popup(MuiCtx *ui, MuiId anchor, MuiRect anchor_rect_px);
MuiId mui_dialog(MuiCtx *ui, const char *title);      /* modal, dismiss on scrim */
void  mui_popup_close(MuiCtx *ui, MuiId popup);
MuiId mui_menu(MuiCtx *ui, MuiId anchor);
void  mui_menu_item(MuiCtx *ui, MuiId menu, const char *label, MuiHandlerFn on_pick, void *user);
MuiId mui_tooltip(MuiCtx *ui, MuiId target, const char *text);

/* Canvas ----------------------------------------------------------------- */
/* Callback runs during mui_paint; append primitives to `paint`. */
typedef void (*MuiCanvasFn)(MuiCtx *ui, MuiId id, const MuiBox *box,
                            const MuiStyle *style, void *user, MuiPaint *paint);
MuiId mui_canvas(MuiCtx *ui, MuiId parent, MuiCanvasFn fn, void *user);

/* Paint primitives available to canvas callbacks and custom on_paint ------ */
void mui_paint_push_clip(MuiPaint *p, MuiRect r, const float radii[4]);
void mui_paint_pop_clip(MuiPaint *p);
void mui_paint_push_clip_rect(MuiPaint *p, MuiRect r);
void mui_paint_pop_clip_rect(MuiPaint *p);
void mui_paint_rect(MuiPaint *p, MuiRect r, MuiColor c);
void mui_paint_rounded_rect(MuiPaint *p, MuiRect r, const float radius[4], MuiColor c);
void mui_paint_border(MuiPaint *p, MuiRect r, const float radius[4],
                      float width, MuiColor c);
void mui_paint_image(MuiPaint *p, MuiRect r, MuiImage image, MuiColor tint);
void mui_paint_line(MuiPaint *p, MuiVec2 a, MuiVec2 b, float width, MuiColor c);
void mui_paint_circle(MuiPaint *p, MuiVec2 center, float radius, MuiColor c);
void mui_paint_arc(MuiPaint *p, MuiRect r, float t01, float a0, float a1,
                   MuiColor c, float width);
void mui_paint_polyline(MuiPaint *p, const MuiVec2 *pts, uint32_t count,
                        float width, MuiColor c);
void mui_paint_area(MuiPaint *p, const MuiVec2 *pts, uint32_t count,
                    float baseline_y, MuiColor top_c, MuiColor bot_c);
float mui_paint_text(MuiCtx *ui, MuiPaint *p, MuiRect r, const char *utf8,
                     uint16_t font, float size_dp, uint16_t weight,
                     MuiColor color, uint8_t align);

/* Scroll helpers (scroll_content is the node returned by mui_scroll). */
void mui_scroll_get(MuiCtx *ui, MuiId scroll_content, float *out_x_px, float *out_y_px);
void mui_scroll_set(MuiCtx *ui, MuiId scroll_content, float x_px, float y_px);

/* ---------------------------------------------------------------- text --- */

/* Set/replace a label's text (copied into the string pool). */
void mui_set_text(MuiCtx *ui, MuiId id, const char *utf8);

/* Text-field content helpers (buffer is app-owned). */
void mui_text_buffer_clear(MuiTextBuffer *buf);

/* -------------------------------------------------------------- images --- */

/* Decoded and COPIED into a ctx-owned image; handle valid until release.
 * fmt must be FMT_RGBA8_UNORM (v1). */
MuiImage mui_image_from_bytes(MuiCtx *ui, uint32_t w, uint32_t h,
                              const void *rgba, const char *name);
/* Zero-copy AHardwareBuffer import (borrowed until mui_image_release). */
MuiImage mui_image_from_ahb(MuiCtx *ui, void *ahb, int acquire_fence_fd);
void     mui_image_release(MuiCtx *ui, MuiImage image);

/* ----------------------------------------------------------------- misc --- */

/* Prefers the theme's breakpoints; see mui_layout.h. */
/* (mui_size_class lives in mui_layout.h) */

/* Debug: dump the tree with boxes, styles and dirty bits. */
void mui_debug_dump(MuiCtx *ui);

#ifdef __cplusplus
}
#endif

#include "mui_kit.h"

#endif /* MUI_H */
