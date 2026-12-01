/* gallery.c -- mui example: a tablet-first gallery exercising the whole
 * toolkit: retained tree, responsive two-pane layout, style themes (dark
 * mode), value widgets, virtualized list, tabs, dialog overlay, custom
 * canvas widget, animations, and the vk_mobile render path.
 *
 * Desktop build (see ../../Makefile):
 *   make -C ../../.. TARGET=ui-gallery        (link line in mui/Makefile)
 *
 * The android_main variant is identical from mui_create() down; only
 * surface acquisition and the poll loop differ (DESIGN.md 12 / 17.1).
 */
#include <mui/mui.h>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------ app state --- */

static bool   g_dark = false;
static float  g_volume = 0.6f;
static float  g_progress = 0.35f;
static bool   g_wifi = true;
static uint32_t g_radio = 1;
static int    g_picked = 0;
static uint32_t g_row_count = 500;

/* text field storage: app-owned, fixed capacity (borrowed by mui) */
static char         g_name[64] = "scene";
static MuiTextBuffer g_name_buf = { g_name, sizeof g_name, 5 };

static const char *kTitles[] = {
    "Retained tree", "Layout engine", "Style resolver", "Animation springs",
    "Glyph atlases", "Batch recorder", "Platform seam", "Slot map IDs",
};

/* ------------------------------------------------------------- widgets --- */

/* Custom widget: a rotary knob driven by drag gestures (DESIGN 5.3). */
typedef struct KnobData { float angle, target; } KnobData;

static bool knob_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    KnobData *k = data;
    if (ev->type == MUI_EVENT_POINTER_DOWN) {
        mui_set_state(ui, id, MUI_STATE_PRESSED, 0);
        return true;
    }
    if (ev->type == MUI_EVENT_POINTER_UP) {
        mui_set_state(ui, id, 0, MUI_STATE_PRESSED);
        return true;
    }
    if (ev->type == MUI_EVENT_POINTER_MOVE && mui_id_valid(id)) {
        k->target += ev->pointer.delta.x * 0.01f;
        if (k->target < 0.0f) k->target = 0.0f;
        if (k->target > 1.0f) k->target = 1.0f;
        mui_invalidate(ui, id, MUI_DIRTY_PAINT);
        return true;
    }
    return false;
}

static void knob_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                       const MuiStyle *st, void *data, MuiPaint *p) {
    (void)ui; (void)id;
    KnobData *k = data;
    k->angle += (k->target - k->angle) * 0.2f;

    MuiRect track = { box->x, box->y, box->w, box->h };
    float r[4] = { box->w * 0.5f, box->w * 0.5f, box->w * 0.5f, box->w * 0.5f };
    mui_paint_rounded_rect(p, track, r, st->bg);
    float a0 = -2.356f, a1 = a0 + k->angle * 4.712f;   /* 270 deg sweep */
    mui_paint_arc(p, track, k->angle, a0, a1, st->fg, 6.0f);
}

static const MuiWidgetClass knob_class = {
    .name = "knob",
    .data_size = sizeof(KnobData),
    .data_align = 4,
    .on_event = knob_event,
    .on_paint = knob_paint,
    .default_flags = MUI_FLAG_HIT | MUI_FLAG_DRAGGABLE | MUI_FLAG_FOCUSABLE |
                     MUI_FLAG_HIGHLIGHT,
};

/* --------------------------------------------------------------- build --- */

static void on_row(MuiCtx *ui, MuiId row, uint32_t index, void *user) {
    (void)user;
    mui_remove_all(ui, row);
    char buf[64];
    snprintf(buf, sizeof buf, "%u. %s", index,
             kTitles[index % (sizeof kTitles / sizeof kTitles[0])]);
    MuiId label = mui_label(ui, row, buf);
    if ((int)index == g_picked)
        mui_class(ui, label, "selected");
    mui_set_layout(ui, row, &(MuiLayout){ .mode = MUI_FLEX,
                                          .padding = { 12, 12, 12, 12 },
                                          .h = 48.0f, .w = MUI_INF });
}

static bool on_row_click(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *user) {
    (void)ui; (void)id; (void)user;
    if (ev->type != MUI_EVENT_ACTIVATE) return false;
    return true;
}

static bool on_dark(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *user) {
    (void)id; (void)user;
    if (ev->type != MUI_EVENT_VALUE_CHANGED) return false;
    MuiTheme t = g_dark ? mui_theme_dark() : mui_theme_light();
    mui_set_theme(ui, &t);          /* copied into the ctx */
    return true;
}

static bool on_open_dialog(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *user) {
    (void)id; (void)user;
    if (ev->type != MUI_EVENT_ACTIVATE) return false;
    MuiId dlg = mui_dialog(ui, "Export scene");
    MuiId body = mui_box(ui, dlg, &(MuiLayout){ .mode = MUI_FLEX,
                                                .padding = { 16, 16, 16, 16 },
                                                .gap = 12 });
    mui_label(ui, body, "Writes the current layout to mui_scene.json.");
    MuiId row = mui_box(ui, body, &(MuiLayout){ .mode = MUI_FLEX,
                                                .dir = MUI_ROW,
                                                .main_align = MUI_ALIGN_END,
                                                .gap = 8 });
    mui_button(ui, row, "Cancel");
    mui_button(ui, row, "Export");
    return true;
}

static void build(MuiCtx *ui) {
    MuiId root = mui_root(ui);

    /* --- top app bar (dock top) --- */
    MuiId bar = mui_box(ui, root, &(MuiLayout){
        .mode = MUI_DOCK, .dock = MUI_DOCK_TOP, .h = 56.0f,
        .dir = MUI_ROW, .cross_align = MUI_ALIGN_CENTER,
        .padding = { 0, 16, 0, 16 }, .gap = 16,
    });
    mui_class(ui, bar, "appbar");
    mui_label(ui, bar, "mui gallery");
    MuiId dark_sw = mui_switch(ui, bar, &g_dark);
    mui_set_handler(ui, dark_sw, on_dark, NULL);
    mui_label(ui, bar, "dark");
    MuiId export_btn = mui_button(ui, bar, "Export");
    mui_set_handler(ui, export_btn, on_open_dialog, NULL);

    /* --- body: responsive master/detail --- */
    MuiId body = mui_box(ui, root, &(MuiLayout){
        .mode = MUI_DOCK, .dock = MUI_DOCK_FILL,
        .dir = MUI_ROW, .gap = 16, .padding = { 16, 16, 16, 16 },
    });

    bool wide = mui_size_class(ui, body) == MUI_SIZE_EXPANDED;

    MuiId list = mui_list(ui, body, g_row_count, 48.0f, on_row, NULL);
    mui_set_layout(ui, list, &(MuiLayout){
        .mode = MUI_FLEX, .w = wide ? 360.0f : MUI_INF,
        .flex_shrink = wide ? 0.0f : 1.0f, .flex_grow = 0.0f,
        .min_w = wide ? 280.0f : 0.0f,
    });
    mui_set_handler(ui, list, on_row_click, NULL);

    if (wide) {
        MuiId detail = mui_box(ui, body, &(MuiLayout){
            .mode = MUI_FLEX, .flex_grow = 1.0f, .dir = MUI_COLUMN, .gap = 12,
        });
        char title[64];
        snprintf(title, sizeof title, "%s",
                 kTitles[g_picked % (sizeof kTitles / sizeof kTitles[0])]);
        mui_label(ui, detail, title);
        mui_class(ui, mui_label(ui, detail, "Detail pane — two-pane layout "
                                            "at MUI_SIZE_EXPANDED."), "muted");

        MuiId tabs = mui_tabs(ui, detail);
        mui_set_layout(ui, tabs, &(MuiLayout){ .mode = MUI_FLEX,
                                               .flex_grow = 1.0f });

        /* page 0: controls */
        MuiId p0 = mui_box(ui, tabs, &(MuiLayout){ .mode = MUI_FLEX,
                                                    .gap = 12 });
        mui_tab_add(ui, tabs, "Controls", p0);
        mui_slider(ui, p0, &g_volume, 0.0f, 1.0f);
        mui_progress(ui, p0, &g_progress);
        mui_checkbox(ui, p0, &g_wifi, "Wi-Fi");
        mui_radio(ui, p0, &g_radio, 1, "Synth");
        mui_radio(ui, p0, &g_radio, 2, "Mic");
        MuiId tf = mui_text_field(ui, p0, &g_name_buf, "name…");
        (void)tf;

        /* page 1: canvas + knob */
        MuiId p1 = mui_box(ui, tabs, &(MuiLayout){ .mode = MUI_FLEX, .gap = 12 });
        mui_tab_add(ui, tabs, "Canvas", p1);
        MuiId knob = mui_node(ui, p1, &knob_class);
        mui_set_layout(ui, knob, &(MuiLayout){ .w = 96.0f, .h = 96.0f });
        mui_label(ui, p1, "custom widget: knob_class");
    }

    /* --- bottom status strip --- */
    MuiId status = mui_box(ui, root, &(MuiLayout){
        .mode = MUI_DOCK, .dock = MUI_DOCK_BOTTOM, .h = 28.0f,
        .dir = MUI_ROW, .cross_align = MUI_ALIGN_CENTER,
        .padding = { 0, 16, 0, 16 }, .gap = 8,
    });
    mui_class(ui, status, "muted");
    mui_label(ui, status, "vk_mobile · C17 · no SDL3");
}

/* ---------------------------------------------------------------- main --- */

int main(void) {
    if (!glfwInit()) { fprintf(stderr, "glfwInit failed\n"); return 1; }
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    GLFWwindow *win = glfwCreateWindow(1280, 800, "mui gallery", NULL, NULL);
    if (!win) { fprintf(stderr, "window failed\n"); return 1; }

    MuiPlatform plat = mui_platform_glfw(win);

    int pw = 0, ph = 0;
    glfwGetFramebufferSize(win, &pw, &ph);
    GpuDesc gdesc = {
        .name = "gallery",
        .width = (uint32_t)pw, .height = (uint32_t)ph,
        .enable_validation = true,
        .vsync = true,
        .handle_surface_pre_rotation = true,
    };
    Gpu *gpu = gpu_create(&gdesc);
    if (!gpu) {
        gdesc.enable_validation = false;
        gpu = gpu_create(&gdesc);
    }
    if (!gpu) { fprintf(stderr, "gpu_create failed\n"); return 1; }

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (glfwCreateWindowSurface(gpu_raw_instance(gpu), win, NULL, &surface)
        != VK_SUCCESS) {
        fprintf(stderr, "surface failed: %s\n", gpu_error(gpu));
        return 1;
    }
    if (!gpu_set_surface(gpu, surface)) {
        fprintf(stderr, "gpu_set_surface failed: %s\n", gpu_error(gpu));
        return 1;
    }

    MuiCtx *ui = mui_create(gpu, &plat, &(MuiConfig){
        .max_nodes = 8192,
        .render_damage = MUI_RENDER_FULL,
    });
    build(ui);

    double last = glfwGetTime();
    double stat_t = last;
    uint32_t frames = 0;

    while (!glfwWindowShouldClose(win)) {
        double now = glfwGetTime();
        float dt = (float)(now - last);
        last = now;
        if (dt < 1.0f / 240.0f) dt = 1.0f / 240.0f;
        if (dt > 0.10f) dt = 0.10f;

        mui_new_frame(ui, dt);      /* events -> gestures -> animations */
        mui_layout(ui);             /* no-op unless dirty              */
        mui_paint(ui);              /* no-op unless dirty              */

        if (frame_begin(gpu)) {
            mui_render(ui);         /* one cleared UI pass             */
            frame_end(gpu);
        }
        mui_end_frame(ui);

        if (now - stat_t >= 2.0) {
            const MuiStats *st = mui_stats(ui);
            FrameStats fs = frame_stats(gpu);
            printf("%.1f fps  nodes=%u draws=%u layout=%u(%.2fms) "
                   "paint=%u(%.2fms) glyph %u/%u allocs=%u\n",
                   frames / (now - stat_t), st->nodes, fs.draw_calls,
                   st->layout_passes, st->ms_layout, st->paint_builds,
                   st->ms_paint, st->glyph_hits, st->glyph_misses,
                   st->allocs_frame);
            frames = 0;
            stat_t = now;
        }
        frames++;
    }

    mui_destroy(ui);
    gpu_suspend(gpu);
    vkDestroySurfaceKHR(gpu_raw_instance(gpu), surface, NULL);
    gpu_destroy(gpu);
    glfwDestroyWindow(win);
    glfwTerminate();
    return 0;
}
