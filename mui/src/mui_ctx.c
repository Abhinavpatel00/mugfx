/* mui_ctx.c -- context lifecycle, frame phases, stats, string pool.
 *
 * Setup failures are fatal where they happen (house style): mui_create
 * prints and aborts; callers never test it.
 */
#include "internal/mui_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void die(const char *what) {
    fprintf(stderr, "mui: %s\n", what);
    abort();
}

/* One allocation helper: calloc'd arrays are the entire heap story after
 * create (plus vk_mobile pools and arena chunk commits). */
static void *zcalloc(size_t n, size_t sz) {
    void *p = calloc(n, sz);
    if (!p) die("out of memory");
    return p;
}

static void fill_defaults(MuiConfig *c) {
    if (!c->max_nodes) c->max_nodes = 16384;
    if (!c->max_animations) c->max_animations = 4096;
    if (!c->max_gestures) c->max_gestures = 256;
    if (!c->max_fonts) c->max_fonts = 32;
    if (!c->max_images) c->max_images = 256;
    if (!c->style_pool_size) c->style_pool_size = 4096;
    if (!c->shape_cache_size) c->shape_cache_size = 4096;
    if (!c->atlas_page_size) c->atlas_page_size = 1024;
    if (!c->text_pages) c->text_pages = 8;
    if (!c->emoji_pages) c->emoji_pages = 2;
    if (!c->icon_pages) c->icon_pages = 2;
    if (!c->geometry_budget) c->geometry_budget = 1u << 20;
}

static uint32_t next_pow2(uint32_t v) {
    v--;
    v |= v >> 1; v |= v >> 2; v |= v >> 4; v |= v >> 8; v |= v >> 16;
    return v + 1;
}

MuiCtx *mui_create(Gpu *gpu, const MuiPlatform *platform, const MuiConfig *cfg) {
    if (!gpu || !platform || !platform->poll) die("mui_create needs gpu + platform");
    MuiCtx *ui = zcalloc(1, sizeof *ui);
    ui->gpu = gpu;
    ui->plat = *platform;
    if (cfg) ui->cfg = *cfg;
    fill_defaults(&ui->cfg);
    ui->scale = 1.0f;
    ui->anim_free = 0xFFFFFFFFu;

    uint32_t cap = ui->cfg.max_nodes;
    ui->cap = cap;
    ui->gen            = zcalloc(cap, sizeof(uint32_t));
    ui->parent         = zcalloc(cap, sizeof(uint32_t));
    ui->first_child    = zcalloc(cap, sizeof(uint32_t));
    ui->next_sibling   = zcalloc(cap, sizeof(uint32_t));
    ui->prev_sibling   = zcalloc(cap, sizeof(uint32_t));
    ui->depth          = zcalloc(cap, sizeof(uint16_t));
    ui->child_count    = zcalloc(cap, sizeof(uint16_t));
    ui->flags          = zcalloc(cap, sizeof(uint32_t));
    ui->state          = zcalloc(cap, sizeof(uint32_t));
    ui->box_x          = zcalloc(cap, sizeof(float));
    ui->box_y          = zcalloc(cap, sizeof(float));
    ui->box_w          = zcalloc(cap, sizeof(float));
    ui->box_h          = zcalloc(cap, sizeof(float));
    ui->want_w         = zcalloc(cap, sizeof(float));
    ui->want_h         = zcalloc(cap, sizeof(float));
    ui->mc             = zcalloc(cap, sizeof(MuiConstraints));
    ui->style_idx      = zcalloc(cap, sizeof(uint16_t));
    ui->cls            = zcalloc(cap, sizeof(MuiWidgetClass *));
    ui->handler        = zcalloc(cap, sizeof(MuiHandlerSlot));
    ui->text_ptr       = zcalloc(cap, sizeof(char *));
    ui->text_len       = zcalloc(cap, sizeof(uint32_t));
    ui->text_gen       = zcalloc(cap, sizeof(uint32_t));
    ui->image_ref      = zcalloc(cap, sizeof(MuiId));
    ui->layout         = zcalloc(cap, sizeof(MuiLayout));
    ui->data_pool      = zcalloc((size_t)cap, MUI_DATA_STRIDE);
    ui->order          = zcalloc(cap, sizeof(MuiId));
    ui->klass          = zcalloc(cap, sizeof(const char *));
    ui->override_style = zcalloc(cap, sizeof(MuiStyle));
    ui->trans_mask     = zcalloc(cap, sizeof(uint16_t));
    ui->trans_anim     = zcalloc(cap, sizeof(uint16_t));
    ui->scroll_x       = zcalloc(cap, sizeof(float));
    ui->scroll_y       = zcalloc(cap, sizeof(float));

    ui->style_pool = zcalloc(ui->cfg.style_pool_size, sizeof(MuiStyle));
    ui->style_hash = zcalloc(next_pow2(ui->cfg.style_pool_size * 2),
                             sizeof(uint16_t));
    ui->style_hash_mask = next_pow2(ui->cfg.style_pool_size * 2) - 1;
    /* hash slot 0 is reserved: style_idx 0xFFFF = none, pool index 0 valid */
    memset(ui->style_hash, 0, (size_t)(ui->style_hash_mask + 1) * sizeof(uint16_t));

    ui->gestures = zcalloc(ui->cfg.max_gestures, sizeof(MuiGestureRec));
    ui->anim     = zcalloc(ui->cfg.max_animations, sizeof(MuiAnimRec));

    /* free list: slots 1..cap-1 chained through next_sibling (not yet in
     * any tree). gen stays even = free. */
    ui->free_head = 1;
    for (uint32_t i = 1; i + 1 < cap; ++i) {
        ui->gen[i] = 0;
        ui->next_sibling[i] = i + 1;
    }
    if (cap > 1) ui->next_sibling[cap - 1] = 0;

    if (!mu_frame_allocator_init(&ui->frame, 512u << 10)) die("frame arena");
    if (!mu_vm_arena_init(&ui->str_arena, 256u << 10, 64u << 10)) die("str arena");
    if (!mu_vm_arena_init(&ui->run_arena, 256u << 10, 64u << 10)) die("run arena");

    ui->theme = cfg && cfg->theme ? *cfg->theme : mui_theme_light();
    mui_set_theme(ui, NULL);
    if (ui->plat.scale) {
        float sc = ui->plat.scale(ui->plat.user);
        if (sc > 0.0f) ui->scale = sc;
    }
    if (ui->plat.insets) ui->insets = ui->plat.insets(ui->plat.user);

    /* text + render subsystems allocate lazily (first use), but font slot
     * tables live here so mui_font_add works immediately. */
    ui->text.fonts = zcalloc(ui->cfg.max_fonts, sizeof(MuiFontSlot));
    ui->text.glyph_keys = zcalloc(ui->cfg.shape_cache_size, sizeof(MuiGlyphKey));
    ui->text.glyph_locs = zcalloc(ui->cfg.shape_cache_size, sizeof(MuiGlyphLoc));
    ui->text.runs = zcalloc(ui->cfg.shape_cache_size, sizeof(MuiShapedRun));
    ui->text.lines = zcalloc(ui->cfg.shape_cache_size, sizeof(MuiLineBreak));

    if (ui->plat.time) ui->t_now = ui->plat.time(ui->plat.user);
    return ui;
}

void mui_destroy(MuiCtx *ui) {
    if (!ui) return;
    mui_render_shutdown(ui);
    mui_text_shutdown(ui);
    free(ui->text.fonts);
    free(ui->text.glyph_keys);
    free(ui->text.glyph_locs);
    free(ui->text.runs);
    free(ui->text.lines);
    free(ui->anim);
    free(ui->gestures);
    free(ui->style_hash);
    free(ui->style_pool);
    free(ui->scroll_y);
    free(ui->scroll_x);
    free(ui->trans_anim);
    free(ui->trans_mask);
    free(ui->override_style);
    free(ui->klass);
    free(ui->order);
    free(ui->data_pool);
    free(ui->layout);
    free(ui->image_ref);
    free(ui->text_gen);
    free(ui->text_len);
    free(ui->text_ptr);
    free(ui->handler);
    free(ui->cls);
    free(ui->style_idx);
    free(ui->mc);
    free(ui->want_h);
    free(ui->want_w);
    free(ui->box_h);
    free(ui->box_w);
    free(ui->box_y);
    free(ui->box_x);
    free(ui->state);
    free(ui->flags);
    free(ui->child_count);
    free(ui->depth);
    free(ui->prev_sibling);
    free(ui->next_sibling);
    free(ui->first_child);
    free(ui->parent);
    free(ui->gen);
    if (ui->rules) free((void *)ui->rules);
    free(ui->gen_rules);
    mu_vm_arena_destroy(&ui->run_arena);
    mu_vm_arena_destroy(&ui->str_arena);
    mu_frame_allocator_destroy(&ui->frame);
    if (ui->plat.shutdown) ui->plat.shutdown(ui->plat.user);
    free(ui);
}

/* ---------------------------------------------------------------- frame --- */

void mui_new_frame(MuiCtx *ui, float dt) {
    mu_frame_allocator_begin_frame(&ui->frame);
    ui->frame_index++;
    if (ui->plat.time) ui->t_now = ui->plat.time(ui->plat.user);
    if (dt < 1.0f / 240.0f) dt = 1.0f / 240.0f;
    if (dt > 0.10f) dt = 0.10f;

    mui_event_drain(ui);            /* input -> handlers -> dirty bits */
    mui_anim_tick(ui, dt);          /* animations -> fields -> dirty   */
    if (ui->dirty[3]) mui_order_rebuild(ui);
    mui_style_resolve(ui);          /* STYLE-dirty -> style pool       */
}

void mui_layout(MuiCtx *ui) {
    if (ui->dirty[3]) mui_order_rebuild(ui);
    mui_style_resolve(ui);
    if (ui->dirty[1]) {
        double t0 = now_s();
        MuiLayoutPass pass;
        memset(&pass, 0, sizeof pass);
        pass.scale = ui->scale;
        pass.insets = ui->insets;
        mui_layout_run(ui, &pass);
        ui->stats.ms_layout = (float)((now_s() - t0) * 1e3);
        ui->stats.layout_passes++;
        ui->stats.dirty_frames++;
        ui->layout_stats = pass;
        ui->dirty[1] = 0;
        ui->dirty[2]++;             /* boxes moved: repaint */
    }
}

void mui_paint(MuiCtx *ui) {
    mui_style_resolve(ui);
    if (!ui->dirty[2]) return;
    double t0 = now_s();
    mui_paint_build(ui);
    ui->stats.ms_paint = (float)((now_s() - t0) * 1e3);
    ui->stats.paint_builds++;
    ui->dirty[2] = 0;
}

void mui_render(MuiCtx *ui) {
    if (ui->suspended) return;
    double t0 = now_s();
    mui_render_pass(ui, ui->gpu);
    ui->stats.ms_record = (float)((now_s() - t0) * 1e3);
}

void mui_end_frame(MuiCtx *ui) {
    ui->stats.nodes = ui->live_count;
    ui->stats.anims_active = ui->anim_count;
    ui->stats.allocs_frame = 0;
}

void mui_notify_suspend(MuiCtx *ui) {
    ui->suspended = true;
    ui->anim_count = 0;             /* drop in-flight motion */
    memset(ui->pointers, 0, sizeof ui->pointers);
    ui->gesture_count = 0;
}

void mui_notify_resume(MuiCtx *ui) { ui->suspended = false; }

const MuiStats *mui_stats(const MuiCtx *ui) { return &ui->stats; }

/* ------------------------------------------------------------ strings --- */

const char *mui_str_intern(MuiCtx *ui, const char *utf8, uint32_t len) {
    char *p = mu_vm_arena_alloc(&ui->str_arena, len + 1, 1);
    memcpy(p, utf8, len);
    p[len] = '\0';
    return p;
}

/* ---------------------------------------------------------------- debug --- */

void mui_debug_dump(MuiCtx *ui) {
    printf("mui: %u nodes, order=%u dirty[s=%u l=%u p=%u o=%u]\n",
           ui->live_count, ui->order_count, ui->dirty[0], ui->dirty[1],
           ui->dirty[2], ui->dirty[3]);
    for (uint32_t i = 0; i < ui->order_count; ++i) {
        uint32_t s = ui->order[i].index;
        printf("  [%u] d=%u cls=%s box=(%.0f,%.0f %.0fx%.0f) flags=%x text=%.*s\n",
               s, ui->depth[s],
               ui->cls[s] ? ui->cls[s]->name : "-",
               ui->box_x[s], ui->box_y[s], ui->box_w[s], ui->box_h[s],
               ui->flags[s],
               ui->text_len[s], ui->text_ptr[s] ? ui->text_ptr[s] : "");
    }
}
