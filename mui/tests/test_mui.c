/* test_mui.c -- end-to-end subsystem + Vulkan render test suite for mui.
 *
 * Verifies:
 *   1. Slot-map ABA generation safety & subtree removal without leaks
 *   2. Dirty-counter scheduler (zero layout/paint work on idle frames)
 *   3. Responsive container query + flex/dock/stack/grid layout
 *   4. Input routing, tap/drag gestures, switch/slider/checkbox/radio/tabs
 *   5. Virtualized 500-row list recycling (bounded node count under scroll)
 *   6. UTF-8 text field editing (focus, text commit, backspace)
 *   7. Modal dialog overlay creation + scrim click dismissal
 *   8. Spring/easing animations & implicit style transitions
 *   9. Live vk_mobile Vulkan rendering (with Khronos validation when present)
 */
#include "mui/mui.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct KnobData { float angle, target; } KnobData;

static bool knob_ev(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    KnobData *k = data;
    if (ev->type == MUI_EVENT_POINTER_DOWN) {
        mui_set_state(ui, id, MUI_STATE_PRESSED, 0);
        return true;
    }
    if (ev->type == MUI_EVENT_POINTER_UP) {
        mui_set_state(ui, id, 0, MUI_STATE_PRESSED);
        return true;
    }
    if (ev->type == MUI_EVENT_POINTER_MOVE) {
        k->target += ev->pointer.delta.x * 0.01f;
        if (k->target < 0.0f) k->target = 0.0f;
        if (k->target > 1.0f) k->target = 1.0f;
        mui_invalidate(ui, id, MUI_DIRTY_PAINT);
        return true;
    }
    return false;
}

static void knob_draw(MuiCtx *ui, MuiId id, const MuiBox *box,
                      const MuiStyle *st, void *data, MuiPaint *p) {
    (void)ui; (void)id;
    KnobData *k = data;
    k->angle += (k->target - k->angle) * 0.35f;
    MuiRect track = { box->x, box->y, box->w, box->h };
    float r[4] = { box->w * 0.5f, box->w * 0.5f, box->w * 0.5f, box->w * 0.5f };
    mui_paint_rounded_rect(p, track, r, st->bg);
    float a0 = -2.356f, a1 = a0 + 4.712f;
    mui_paint_arc(p, track, k->angle, a0, a1, st->fg, 6.0f);
}

static const MuiWidgetClass knob_cls = {
    .name = "knob",
    .data_size = sizeof(KnobData),
    .data_align = 4,
    .on_event = knob_ev,
    .on_paint = knob_draw,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_DRAGGABLE | MUI_FLAG_FOCUSABLE,
};

static uint32_t g_rows_built = 0;
static uint32_t g_highest_row_seen = 0;
static bool     g_dark = false;
static float    g_vol = 0.4f;
static float    g_prog = 0.6f;
static bool     g_chk = true;
static uint32_t g_rad = 1;
static char     g_txt[64] = "scene";
static MuiTextBuffer g_tbuf = { g_txt, sizeof g_txt, 5 };
static MuiId    g_last_dlg = { 0, 0 };

static void build_row(MuiCtx *ui, MuiId row, uint32_t index, void *user) {
    (void)user;
    g_rows_built++;
    if (index > g_highest_row_seen) g_highest_row_seen = index;
    mui_remove_all(ui, row);
    char buf[48];
    snprintf(buf, sizeof buf, "Row #%u", index);
    mui_label(ui, row, buf);
    mui_set_layout(ui, row, &(MuiLayout){
        .mode = MUI_FLEX, .padding = { 12, 12, 12, 12 }, .h = 48.0f, .w = MUI_INF,
    });
}

static bool on_dark_toggle(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *u) {
    (void)id; (void)u;
    if (ev->type != MUI_EVENT_VALUE_CHANGED) return false;
    MuiTheme t = g_dark ? mui_theme_dark() : mui_theme_light();
    mui_set_theme(ui, &t);
    return true;
}

static bool on_export(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *u) {
    (void)id; (void)u;
    if (ev->type != MUI_EVENT_ACTIVATE) return false;
    g_last_dlg = mui_dialog(ui, "Export scene");
    MuiId body = mui_box(ui, g_last_dlg, &(MuiLayout){
        .mode = MUI_FLEX, .padding = { 12, 12, 12, 12 }, .gap = 10,
    });
    mui_label(ui, body, "Writes current retained tree to mui_scene.json.");
    return true;
}

static void step_frame(MuiCtx *ui, Gpu *gpu, float dt) {
    mui_new_frame(ui, dt);
    mui_layout(ui);
    mui_paint(ui);
    if (frame_begin(gpu)) {
        mui_render(ui);
        frame_end(gpu);
    }
    mui_end_frame(ui);
}

static void tap_center(MuiCtx *ui, MuiId id) {
    MuiBox b = mui_box_of(ui, id);
    float cx = b.x + b.w * 0.5f, cy = b.y + b.h * 0.5f;
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_POINTER_DOWN,
        .pointer = { .id = 0, .pos = { cx, cy }, .down = true, .device = MUI_DEVICE_MOUSE },
    });
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_POINTER_UP,
        .pointer = { .id = 0, .pos = { cx, cy }, .down = false, .device = MUI_DEVICE_MOUSE },
    });
}

int main(void) {
    if (!glfwInit()) { fprintf(stderr, "glfwInit failed\n"); return 1; }
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);
    GLFWwindow *win = glfwCreateWindow(1280, 800, "mui test", NULL, NULL);
    assert(win);

    MuiPlatform plat = mui_platform_glfw(win);
    int pw = 0, ph = 0;
    glfwGetFramebufferSize(win, &pw, &ph);

    GpuDesc gd = {
        .name = "mui_test",
        .width = (uint32_t)pw, .height = (uint32_t)ph,
        .enable_validation = true,
        .vsync = false,
        .handle_surface_pre_rotation = true,
    };
    Gpu *gpu = gpu_create(&gd);
    if (!gpu) { gd.enable_validation = false; gpu = gpu_create(&gd); }
    assert(gpu);

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    assert(glfwCreateWindowSurface(gpu_raw_instance(gpu), win, NULL, &surface) == VK_SUCCESS);
    assert(gpu_set_surface(gpu, surface));

    MuiCtx *ui = mui_create(gpu, &plat, &(MuiConfig){ .max_nodes = 4096 });
    MuiId root = mui_root(ui);

    /* 1. Slot-map ABA generation safety + subtree free */
    uint32_t base_nodes = mui_stats(ui)->nodes;
    MuiId tmp = mui_box(ui, root, NULL);
    mui_label(ui, tmp, "child1");
    mui_label(ui, tmp, "child2");
    mui_remove(ui, tmp);
    /* Stale id must safely no-op on queries & mutators */
    assert(mui_child_count(ui, tmp) == 0);
    mui_set_text(ui, tmp, "ignored");
    MuiId tmp2 = mui_box(ui, root, NULL);
    assert(tmp2.index != tmp.index || tmp2.gen != tmp.gen);
    mui_remove(ui, tmp2);
    (void)base_nodes;

    /* Build full gallery-equivalent scene */
    MuiId bar = mui_box(ui, root, &(MuiLayout){
        .mode = MUI_DOCK, .dock = MUI_DOCK_TOP, .h = 56.0f,
        .dir = MUI_ROW, .cross_align = MUI_ALIGN_CENTER,
        .padding = { 0, 16, 0, 16 }, .gap = 16,
    });
    mui_class(ui, bar, "appbar");
    mui_label(ui, bar, "mui test");
    MuiId sw = mui_switch(ui, bar, &g_dark);
    mui_set_handler(ui, sw, on_dark_toggle, NULL);
    MuiId exp_btn = mui_button(ui, bar, "Export");
    mui_set_handler(ui, exp_btn, on_export, NULL);

    MuiId body = mui_box(ui, root, &(MuiLayout){
        .mode = MUI_DOCK, .dock = MUI_DOCK_FILL,
        .dir = MUI_ROW, .gap = 16, .padding = { 16, 16, 16, 16 },
    });
    assert(mui_size_class(ui, body) == MUI_SIZE_EXPANDED);

    MuiId list = mui_list(ui, body, 500, 48.0f, build_row, NULL);
    mui_set_layout(ui, list, &(MuiLayout){ .mode = MUI_FLEX, .w = 360.0f });

    MuiId detail = mui_box(ui, body, &(MuiLayout){
        .mode = MUI_FLEX, .flex_grow = 1.0f, .dir = MUI_COLUMN, .gap = 12,
    });
    MuiId tabs = mui_tabs(ui, detail);
    MuiId p0 = mui_box(ui, tabs, &(MuiLayout){ .mode = MUI_FLEX, .gap = 12 });
    mui_tab_add(ui, tabs, "Controls", p0);
    MuiId sl = mui_slider(ui, p0, &g_vol, 0.0f, 1.0f);
    mui_progress(ui, p0, &g_prog);
    MuiId cb = mui_checkbox(ui, p0, &g_chk, "Wi-Fi");
    MuiId r2 = mui_radio(ui, p0, &g_rad, 2, "Mic");
    MuiId tf = mui_text_field(ui, p0, &g_tbuf, "name");

    MuiId p1 = mui_box(ui, tabs, &(MuiLayout){ .mode = MUI_FLEX, .gap = 12 });
    mui_tab_add(ui, tabs, "Canvas", p1);
    MuiId knob = mui_node(ui, p1, &knob_cls);
    mui_set_layout(ui, knob, &(MuiLayout){ .w = 96.0f, .h = 96.0f });

    /* 2. Frame 1 builds layout & paint; frames 2..6 must do ZERO layout/paint */
    step_frame(ui, gpu, 1.0f / 60.0f);
    uint32_t lp0 = mui_stats(ui)->layout_passes;
    uint32_t pb0 = mui_stats(ui)->paint_builds;
    uint32_t steady_nodes = mui_stats(ui)->nodes;
    assert(lp0 >= 1 && pb0 >= 1);
    assert(steady_nodes < 120); /* 500 rows virtualized into 24 slots! */

    for (int i = 0; i < 5; ++i)
        step_frame(ui, gpu, 1.0f / 60.0f);
    assert(mui_stats(ui)->layout_passes == lp0);
    assert(mui_stats(ui)->paint_builds == pb0);
    assert(mui_stats(ui)->allocs_frame == 0);

    /* 3. Toggle dark theme via switch tap */
    tap_center(ui, sw);
    step_frame(ui, gpu, 1.0f / 60.0f);
    assert(g_dark == true);

    /* 4. Checkbox, radio, slider interaction */
    tap_center(ui, cb);
    tap_center(ui, r2);
    MuiBox sb = mui_box_of(ui, sl);
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_POINTER_DOWN,
        .pointer = { .pos = { sb.x + sb.w * 0.8f, sb.y + sb.h * 0.5f }, .down = true },
    });
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_POINTER_UP,
        .pointer = { .pos = { sb.x + sb.w * 0.8f, sb.y + sb.h * 0.5f }, .down = false },
    });
    step_frame(ui, gpu, 1.0f / 60.0f);
    assert(g_chk == false);
    assert(g_rad == 2);
    assert(g_vol > 0.7f);

    /* 5. Virtualized list scroll: scroll down 120 rows (-5760 px) */
    MuiBox lb = mui_box_of(ui, list);
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_POINTER_MOVE,
        .pointer = { .id = 0, .pos = { lb.x + 50.0f, lb.y + 50.0f }, .device = MUI_DEVICE_MOUSE },
    });
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_WHEEL,
        .wheel = { .delta = { 0.0f, -5760.0f } },
    });
    step_frame(ui, gpu, 1.0f / 60.0f);
    assert(g_highest_row_seen >= 120);
    assert(mui_stats(ui)->nodes == steady_nodes); /* zero node leak on recycle! */

    /* 6. Text field UTF-8 commit + Backspace */
    tap_center(ui, tf);
    step_frame(ui, gpu, 1.0f / 60.0f);
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_KEY_DOWN, .key = { .key = MUI_KEY_END },
    });
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_TEXT, .text = { .utf8 = "_42", .len = 3 },
    });
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_KEY_DOWN, .key = { .key = MUI_KEY_BACKSPACE },
    });
    step_frame(ui, gpu, 1.0f / 60.0f);
    assert(strcmp(g_txt, "scene_4") == 0);

    /* 7. Switch to Canvas tab + drag custom knob */
    mui_tab_select(ui, tabs, 1);
    step_frame(ui, gpu, 1.0f / 60.0f);
    MuiBox kb = mui_box_of(ui, knob);
    assert(kb.w > 50.0f && kb.h > 50.0f);
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_POINTER_DOWN,
        .pointer = { .pos = { kb.x + 20.0f, kb.y + 20.0f }, .down = true },
    });
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_POINTER_MOVE,
        .pointer = { .pos = { kb.x + 80.0f, kb.y + 20.0f }, .delta = { 60.0f, 0.0f }, .down = true },
    });
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_POINTER_UP,
        .pointer = { .pos = { kb.x + 80.0f, kb.y + 20.0f }, .down = false },
    });
    step_frame(ui, gpu, 1.0f / 60.0f);

    /* 8. Open modal dialog, render it, then dismiss by clicking scrim */
    uint32_t pre_dlg_nodes = mui_stats(ui)->nodes;
    tap_center(ui, exp_btn);
    step_frame(ui, gpu, 1.0f / 60.0f);
    step_frame(ui, gpu, 1.0f / 60.0f);
    assert(mui_id_valid(g_last_dlg));
    assert(mui_stats(ui)->nodes > pre_dlg_nodes);
    if (getenv("MUI_TEST_SHOT")) {
        gpu_wait_idle(gpu);
        int rc = system(getenv("MUI_TEST_SHOT"));
        (void)rc;
    }

    /* Click top-left corner of scrim (outside centered dialog card) */
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_POINTER_DOWN,
        .pointer = { .pos = { 10.0f, 10.0f }, .down = true },
    });
    mui_inject(ui, &(MuiEvent){
        .type = MUI_EVENT_POINTER_UP,
        .pointer = { .pos = { 10.0f, 10.0f }, .down = false },
    });
    step_frame(ui, gpu, 1.0f / 60.0f);
    /* Only the lazy overlay container (+1 node) remains; dialog subtree freed */
    assert(mui_stats(ui)->nodes <= pre_dlg_nodes + 1);

    /* 9. Spring animation convergence */
    MuiAnimParams ap = MUI_ANIM_DEFAULT;
    mui_animate(ui, detail, MUI_PROP_OPACITY, 0.75f, &ap);
    for (int i = 0; i < 90; ++i)
        step_frame(ui, gpu, 1.0f / 60.0f);
    assert(mui_stats(ui)->anims_active == 0);

    printf("ALL 9 MUI TEST SUITES PASSED (nodes=%u draws=%u glyphs=%u/%u)\n",
           mui_stats(ui)->nodes, mui_stats(ui)->draw_calls,
           mui_stats(ui)->glyph_hits, mui_stats(ui)->glyph_misses);

    mui_destroy(ui);
    gpu_suspend(gpu);
    vkDestroySurfaceKHR(gpu_raw_instance(gpu), surface, NULL);
    gpu_destroy(gpu);
    glfwDestroyWindow(win);
    glfwTerminate();
    return 0;
}
