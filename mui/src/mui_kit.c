/* mui_kit.c -- Modular surfaces, vector icons, telemetry gauges/charts, and
 * portable platform helpers for mui.
 */
#include "internal/mui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static MuiColor with_alpha(MuiColor c, uint8_t a) {
    c.a = a;
    return c;
}

static bool color_zero(MuiColor c) {
    return c.r == 0 && c.g == 0 && c.b == 0 && c.a == 0;
}

static bool live_id(const MuiCtx *ui, MuiId id) {
    return ui && mui_slot_live(ui, id.index) && id.gen == ui->gen[id.index];
}

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    if (!src) { dst[0] = '\0'; return; }
    snprintf(dst, cap, "%s", src);
}

/* ----------------------------------------------------- platform wrappers --- */

const char *mui_platform_data_dir(const MuiPlatform *plat) {
    return (plat && plat->data_dir) ? plat->data_dir(plat->user) : NULL;
}

bool mui_platform_haptic(const MuiPlatform *plat, int kind) {
    return (plat && plat->haptic) ? plat->haptic(plat->user, kind) : false;
}

bool mui_platform_open_settings(const MuiPlatform *plat, const char *action, const char *pkg) {
    return (plat && plat->open_settings) ? plat->open_settings(plat->user, action, pkg) : false;
}

static bool file_exists(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    fclose(fp);
    return true;
}

void mui_load_system_fonts(MuiCtx *ui, uint16_t *out_mono) {
    if (!ui) return;
    static const char *const kSans[] = {
        "/system/fonts/Roboto-Regular.ttf",
        "/system/fonts/RobotoFlex-Regular.ttf",
        "/system/fonts/SourceSansPro-Regular.ttf",
        "/system/fonts/DroidSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
    };
    for (size_t i = 0; i < sizeof kSans / sizeof kSans[0]; ++i) {
        if (!file_exists(kSans[i])) continue;
        MuiFontId id = mui_font_add_file(ui, kSans[i]);
        if (id) { mui_font_set_default(ui, id); break; }
    }

    static const char *const kBold[] = {
        "/system/fonts/Roboto-Bold.ttf",
        "/system/fonts/SourceSansPro-Bold.ttf",
        "/system/fonts/DroidSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    };
    for (size_t i = 0; i < sizeof kBold / sizeof kBold[0]; ++i) {
        if (!file_exists(kBold[i])) continue;
        MuiFontId id = mui_font_add_file(ui, kBold[i]);
        if (id) { mui_font_set_bold(ui, id); break; }
    }

    if (out_mono) {
        *out_mono = MUI_FONT_NONE;
        static const char *const kMono[] = {
            "/system/fonts/DroidSansMono.ttf",
            "/system/fonts/CutiveMono.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
            "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        };
        for (size_t i = 0; i < sizeof kMono / sizeof kMono[0]; ++i) {
            if (!file_exists(kMono[i])) continue;
            *out_mono = mui_font_add_file(ui, kMono[i]);
            break;
        }
    }
}

bool mui_pipeline_cache_load(const char *dir, const char *filename,
                             void **out_buf, size_t *out_sz) {
    if (out_buf) *out_buf = NULL;
    if (out_sz) *out_sz = 0;
    if (!dir || !dir[0] || !filename || !out_buf || !out_sz) return false;
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, filename);
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    bool ok = false;
    if (fseek(f, 0, SEEK_END) == 0) {
        long sz = ftell(f);
        if (sz > 0 && sz <= (4L << 20) && fseek(f, 0, SEEK_SET) == 0) {
            void *buf = malloc((size_t)sz);
            if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) {
                *out_buf = buf;
                *out_sz = (size_t)sz;
                ok = true;
            } else {
                free(buf);
            }
        }
    }
    fclose(f);
    return ok;
}

bool mui_pipeline_cache_save(const char *dir, const char *filename, Gpu *gpu) {
    if (!dir || !dir[0] || !filename || !gpu) return false;
    size_t sz = gpu_save_pipeline_cache(gpu, NULL, 0);
    if (!sz || sz > (4u << 20)) return false;
    void *buf = malloc(sz);
    if (!buf) return false;
    bool saved = false;
    size_t written = gpu_save_pipeline_cache(gpu, buf, sz);
    if (written > 0) {
        char p[512], tmp[528];
        snprintf(p, sizeof p, "%s/%s", dir, filename);
        snprintf(tmp, sizeof tmp, "%s.tmp", p);
        FILE *f = fopen(tmp, "wb");
        if (f) {
            bool ok = fwrite(buf, 1, written, f) == written;
            if (fclose(f) == 0 && ok) {
                if (rename(tmp, p) == 0) saved = true;
            } else {
                remove(tmp);
            }
        }
    }
    free(buf);
    return saved;
}

/* ----------------------------------------------------- layout & surfaces --- */

MuiId mui_styled_label(MuiCtx *ui, MuiId parent, const char *utf8,
                       float size_dp, uint16_t weight, MuiColor fg, uint8_t align) {
    MuiId id = mui_label(ui, parent, utf8 ? utf8 : "");
    MuiStyle st = {0};
    st.fg = fg;
    st.type.size = size_dp;
    st.type.weight = weight;
    st.type.align = align;
    mui_style(ui, id, &st);
    return id;
}

MuiId mui_card_ex(MuiCtx *ui, MuiId parent, const MuiCardDesc *desc) {
    MuiCardDesc d = desc ? *desc : (MuiCardDesc){ .pad_dp = 16.0f, .gap_dp = 8.0f, .radius_dp = 12.0f, .border_w = 1.0f };
    if (d.radius_dp <= 0.0f) d.radius_dp = ui->theme.radius[2];
    MuiId id = mui_box(ui, parent, &(MuiLayout){
        .mode = MUI_FLEX,
        .dir  = MUI_COLUMN,
        .w    = MUI_INF,
        .padding = { d.pad_dp, d.pad_dp, d.pad_dp, d.pad_dp },
        .gap  = d.gap_dp,
    });
    MuiStyle st = {0};
    st.bg = !color_zero(d.bg) ? d.bg : ui->theme.colors[MUI_T_SURFACE];
    st.border_color = !color_zero(d.border_color) ? d.border_color : ui->theme.colors[MUI_T_OUTLINE];
    st.border_width = d.border_w;
    st.radius[0] = st.radius[1] = st.radius[2] = st.radius[3] = d.radius_dp;

    MuiColor bg = ui->theme.colors[MUI_T_BG];
    bool light_bg = ((int)bg.r + (int)bg.g + (int)bg.b) > 384;
    if (!color_zero(d.shadow_color)) {
        st.shadow_color = d.shadow_color;
        st.shadow_blur  = d.shadow_blur;
        st.shadow_y     = d.shadow_y;
    } else if (light_bg) {
        st.shadow_color = MUI_RGBA(15, 23, 42, 16);
        st.shadow_blur  = 12.0f;
        st.shadow_y     = 3.0f;
    }
    mui_style(ui, id, &st);
    return id;
}

MuiId mui_card(MuiCtx *ui, MuiId parent, float pad_dp, float gap_dp, float radius_dp) {
    MuiCardDesc d = {
        .pad_dp    = pad_dp,
        .gap_dp    = gap_dp,
        .radius_dp = radius_dp,
        .border_w  = 1.0f,
    };
    return mui_card_ex(ui, parent, &d);
}

MuiId mui_section_header(MuiCtx *ui, MuiId parent, const char *title, const char *badge) {
    MuiId row = mui_box(ui, parent, &(MuiLayout){
        .mode = MUI_FLEX, .dir = MUI_ROW, .w = MUI_INF,
        .main_align = MUI_ALIGN_SPACE_BETWEEN, .cross_align = MUI_ALIGN_CENTER,
        .padding = { 8.0f, 4.0f, 4.0f, 4.0f },
    });
    mui_styled_label(ui, row, title, 11.0f, MUI_WEIGHT_BOLD,
                     ui->theme.colors[MUI_T_ON_SURFACE_VARIANT], MUI_TEXT_LEFT);
    if (badge && badge[0]) {
        mui_styled_label(ui, row, badge, 10.5f, MUI_WEIGHT_MEDIUM,
                         ui->theme.colors[MUI_T_ON_SURFACE_VARIANT], MUI_TEXT_RIGHT);
    }
    return row;
}

MuiId mui_pill(MuiCtx *ui, MuiId parent, const char *text, MuiColor bg, MuiColor fg,
               MuiId *out_label) {
    MuiId box = mui_box(ui, parent, &(MuiLayout){
        .mode = MUI_FLEX, .dir = MUI_ROW, .cross_align = MUI_ALIGN_CENTER,
        .padding = { 5.0f, 10.0f, 5.0f, 10.0f },
    });
    MuiStyle ps = {0};
    ps.bg = bg;
    ps.radius[0] = ps.radius[1] = ps.radius[2] = ps.radius[3] = 999.0f;
    mui_style(ui, box, &ps);
    MuiId lbl = mui_styled_label(ui, box, text, 11.0f, MUI_WEIGHT_BOLD, fg, MUI_TEXT_CENTER);
    if (out_label) *out_label = lbl;
    return box;
}

/* ---------------------------------------------------------- vector icons --- */

typedef struct MuiIconData {
    MuiColor color;
    MuiColor bg_hint;
    uint8_t  kind;
    uint8_t  _pad[3];
} MuiIconData;

_Static_assert(sizeof(MuiIconData) <= MUI_DATA_STRIDE, "MuiIconData exceeds MUI_DATA_STRIDE");

static void icon_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                       const MuiStyle *st, void *data, MuiPaint *p) {
    (void)id; (void)st;
    const MuiIconData *d = data;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    float cx = box->x + box->w * 0.5f;
    float cy = box->y + box->h * 0.5f;
    float sz = box->w < box->h ? box->w : box->h;
    float s  = sz * 0.34f;
    float lw = 1.7f * sc;
    MuiColor col = d->color;

    switch ((MuiIconKind)d->kind) {
    case MUI_ICON_OVERVIEW: {
        float g = s * 0.24f;
        float b = (s * 1.7f - g) * 0.5f;
        float r[4] = { 2.0f * sc, 2.0f * sc, 2.0f * sc, 2.0f * sc };
        for (int ry = 0; ry < 2; ++ry) {
            for (int rx = 0; rx < 2; ++rx) {
                float px = cx - s * 0.85f + (float)rx * (b + g);
                float py = cy - s * 0.85f + (float)ry * (b + g);
                mui_paint_border(p, (MuiRect){ px, py, b, b }, r, lw * 0.9f, col);
            }
        }
        break;
    }
    case MUI_ICON_POWER: {
        MuiVec2 bolt[4] = {
            { cx + s * 0.16f, cy - s * 0.95f },
            { cx - s * 0.52f, cy + s * 0.08f },
            { cx + s * 0.04f, cy + s * 0.08f },
            { cx - s * 0.16f, cy + s * 0.95f },
        };
        mui_paint_polyline(p, bolt, 4, lw * 1.1f, col);
        mui_paint_line(p, (MuiVec2){ cx + s * 0.04f, cy + s * 0.08f },
                       (MuiVec2){ cx + s * 0.52f, cy - s * 0.08f }, lw * 0.95f, col);
        mui_paint_line(p, (MuiVec2){ cx + s * 0.52f, cy - s * 0.08f },
                       (MuiVec2){ cx - s * 0.16f, cy + s * 0.95f }, lw, col);
        break;
    }
    case MUI_ICON_THERMAL: {
        float bw = s * 0.34f;
        float r[4] = { bw, bw, bw, bw };
        mui_paint_border(p, (MuiRect){ cx - bw, cy - s * 0.92f, bw * 2.0f, s * 1.32f },
                         r, lw * 0.9f, col);
        mui_paint_circle(p, (MuiVec2){ cx, cy + s * 0.52f }, s * 0.42f, col);
        mui_paint_line(p, (MuiVec2){ cx, cy - s * 0.35f },
                       (MuiVec2){ cx, cy + s * 0.35f }, lw, col);
        break;
    }
    case MUI_ICON_MEMORY: {
        for (int i = -1; i <= 1; ++i) {
            float yy = cy + (float)i * s * 0.56f;
            float hh = s * 0.32f;
            float r[4] = { 2.0f * sc, 2.0f * sc, 2.0f * sc, 2.0f * sc };
            MuiRect mr = { cx - s * 0.85f, yy - hh * 0.5f, s * 1.70f, hh };
            mui_paint_border(p, mr, r, lw * 0.85f, col);
        }
        break;
    }
    case MUI_ICON_DIAG: {
        MuiVec2 wave[6] = {
            { cx - s * 0.95f, cy },
            { cx - s * 0.45f, cy },
            { cx - s * 0.18f, cy - s * 0.72f },
            { cx + s * 0.18f, cy + s * 0.72f },
            { cx + s * 0.45f, cy },
            { cx + s * 0.95f, cy },
        };
        mui_paint_polyline(p, wave, 6, lw, col);
        break;
    }
    case MUI_ICON_SUN: {
        mui_paint_circle(p, (MuiVec2){ cx, cy }, s * 0.44f, col);
        for (int i = 0; i < 8; ++i) {
            float ang = (float)i * (3.14159265f * 0.25f);
            float r0 = s * 0.68f, r1 = s * 0.95f;
            mui_paint_line(p,
                (MuiVec2){ cx + cosf(ang) * r0, cy + sinf(ang) * r0 },
                (MuiVec2){ cx + cosf(ang) * r1, cy + sinf(ang) * r1 },
                lw * 0.85f, col);
        }
        break;
    }
    case MUI_ICON_MOON: {
        MuiColor cutout = !color_zero(d->bg_hint) ? d->bg_hint
                                                  : ui->theme.colors[MUI_T_SURFACE_VARIANT];
        mui_paint_circle(p, (MuiVec2){ cx, cy }, s * 0.72f, col);
        mui_paint_circle(p, (MuiVec2){ cx + s * 0.34f, cy - s * 0.28f }, s * 0.60f, cutout);
        break;
    }
    case MUI_ICON_CHEVRON: {
        MuiVec2 chv[3] = {
            { cx - s * 0.25f, cy - s * 0.55f },
            { cx + s * 0.32f, cy },
            { cx - s * 0.25f, cy + s * 0.55f },
        };
        mui_paint_polyline(p, chv, 3, lw, col);
        break;
    }
    case MUI_ICON_ALERT: {
        mui_paint_circle(p, (MuiVec2){ cx, cy }, s * 0.82f, with_alpha(col, 36));
        mui_paint_line(p, (MuiVec2){ cx, cy - s * 0.40f },
                       (MuiVec2){ cx, cy + s * 0.12f }, lw, col);
        mui_paint_circle(p, (MuiVec2){ cx, cy + s * 0.44f }, 1.3f * sc, col);
        break;
    }
    case MUI_ICON_CHECK: {
        mui_paint_circle(p, (MuiVec2){ cx, cy }, s * 0.82f, with_alpha(col, 32));
        MuiVec2 ck[3] = {
            { cx - s * 0.42f, cy + s * 0.04f },
            { cx - s * 0.10f, cy + s * 0.36f },
            { cx + s * 0.46f, cy - s * 0.32f },
        };
        mui_paint_polyline(p, ck, 3, lw, col);
        break;
    }
    }
}

static const MuiWidgetClass icon_class = {
    .name          = "mui_icon",
    .data_size     = sizeof(MuiIconData),
    .data_align    = 4,
    .on_paint      = icon_paint,
    .default_flags = 0,
};

MuiId mui_icon(MuiCtx *ui, MuiId parent, MuiIconKind kind,
               MuiColor color, MuiColor bg_hint) {
    MuiId id = mui_node(ui, parent, &icon_class);
    mui_icon_set(ui, id, kind, color, bg_hint);
    return id;
}

void mui_icon_set(MuiCtx *ui, MuiId id, MuiIconKind kind,
                  MuiColor color, MuiColor bg_hint) {
    if (!live_id(ui, id)) return;
    MuiIconData *d = mui_data(ui, id.index);
    if (d->kind == (uint8_t)kind &&
        memcmp(&d->color, &color, sizeof color) == 0 &&
        memcmp(&d->bg_hint, &bg_hint, sizeof bg_hint) == 0)
        return;
    d->kind = (uint8_t)kind;
    d->color = color;
    d->bg_hint = bg_hint;
    mui_invalidate(ui, id, MUI_DIRTY_PAINT);
}

/* ----------------------------------------------------------- pulse dot --- */

typedef struct MuiPulseDotData {
    MuiColor color;
    float    phase;
} MuiPulseDotData;

_Static_assert(sizeof(MuiPulseDotData) <= MUI_DATA_STRIDE, "MuiPulseDotData exceeds MUI_DATA_STRIDE");

static void pulse_dot_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                            const MuiStyle *st, void *data, MuiPaint *p) {
    (void)id; (void)st;
    const MuiPulseDotData *d = data;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    float cx = box->x + box->w * 0.5f;
    float cy = box->y + box->h * 0.5f;
    float pulse = 0.5f + 0.5f * sinf(d->phase);
    mui_paint_circle(p, (MuiVec2){ cx, cy }, (4.5f + 2.5f * pulse) * sc,
                     with_alpha(d->color, (uint8_t)(48 - 28 * pulse)));
    mui_paint_circle(p, (MuiVec2){ cx, cy }, 3.2f * sc, d->color);
}

static const MuiWidgetClass pulse_dot_class = {
    .name          = "mui_pulse_dot",
    .data_size     = sizeof(MuiPulseDotData),
    .data_align    = 4,
    .on_paint      = pulse_dot_paint,
    .default_flags = 0,
};

MuiId mui_pulse_dot(MuiCtx *ui, MuiId parent, MuiColor color, float phase_rad) {
    MuiId id = mui_node(ui, parent, &pulse_dot_class);
    mui_pulse_dot_set(ui, id, color, phase_rad);
    return id;
}

void mui_pulse_dot_set(MuiCtx *ui, MuiId id, MuiColor color, float phase_rad) {
    if (!live_id(ui, id)) return;
    MuiPulseDotData *d = mui_data(ui, id.index);
    if (d->phase == phase_rad && memcmp(&d->color, &color, sizeof color) == 0) return;
    d->color = color;
    d->phase = phase_rad;
    mui_invalidate(ui, id, MUI_DIRTY_PAINT);
}

/* --------------------------------------------------------- radial gauge --- */

typedef struct MuiGaugeData {
    float    value01;
    MuiColor arc_color;
    MuiColor track_color;
    MuiColor text_color;
    char     val[16];
    char     sub[20];
} MuiGaugeData;

_Static_assert(sizeof(MuiGaugeData) <= MUI_DATA_STRIDE, "MuiGaugeData exceeds MUI_DATA_STRIDE");

static void gauge_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                        const MuiStyle *st, void *data, MuiPaint *p) {
    (void)id; (void)st;
    const MuiGaugeData *d = data;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    float sz = box->w < box->h ? box->w : box->h;
    float cx = box->x + box->w * 0.5f;
    float cy = box->y + sz * 0.48f;
    float rad = sz * 0.84f;
    MuiRect arc_r = { cx - rad * 0.5f, cy - rad * 0.5f, rad, rad };
    float thick = 6.5f * sc;
    float a0 = 140.0f * (3.14159265f / 180.0f);
    float a1 = 400.0f * (3.14159265f / 180.0f);

    MuiColor trk = !color_zero(d->track_color) ? d->track_color
                                               : ui->theme.colors[MUI_T_SURFACE_VARIANT];
    MuiColor txc = !color_zero(d->text_color) ? d->text_color
                                              : ui->theme.colors[MUI_T_ON_SURFACE];

    mui_paint_arc(p, arc_r, 1.0f, a0, a1, trk, thick);
    if (d->value01 > 0.01f)
        mui_paint_arc(p, arc_r, clamp01(d->value01), a0, a1, d->arc_color, thick);

    float txt_sz = (sz / sc) * 0.24f;
    if (txt_sz < 13.0f) txt_sz = 13.0f;
    if (txt_sz > 22.0f) txt_sz = 22.0f;
    mui_paint_text(ui, p, (MuiRect){ box->x, cy - txt_sz * 0.72f * sc, box->w, txt_sz * 1.4f * sc },
                   d->val, 0, txt_sz, MUI_WEIGHT_BOLD, txc, MUI_TEXT_CENTER);
    mui_paint_text(ui, p, (MuiRect){ box->x, cy + rad * 0.30f, box->w, 16.0f * sc },
                   d->sub, 0, 11.0f, MUI_WEIGHT_BOLD, d->arc_color, MUI_TEXT_CENTER);
}

static const MuiWidgetClass gauge_class = {
    .name          = "mui_gauge",
    .data_size     = sizeof(MuiGaugeData),
    .data_align    = 4,
    .on_paint      = gauge_paint,
    .default_flags = 0,
};

MuiId mui_gauge(MuiCtx *ui, MuiId parent, float value01,
                const char *val, const char *sub, MuiColor arc_color) {
    MuiId id = mui_node(ui, parent, &gauge_class);
    mui_gauge_set(ui, id, value01, val, sub, arc_color);
    return id;
}

void mui_gauge_set(MuiCtx *ui, MuiId id, float value01,
                   const char *val, const char *sub, MuiColor arc_color) {
    if (!live_id(ui, id)) return;
    MuiGaugeData *d = mui_data(ui, id.index);
    float v = clamp01(value01);
    const char *nv = val ? val : "--";
    const char *ns = sub ? sub : "";
    if (fabsf(d->value01 - v) < 0.0005f &&
        memcmp(&d->arc_color, &arc_color, sizeof arc_color) == 0 &&
        strcmp(d->val, nv) == 0 && strcmp(d->sub, ns) == 0)
        return;
    d->value01 = v;
    d->arc_color = arc_color;
    copy_str(d->val, sizeof d->val, nv);
    copy_str(d->sub, sizeof d->sub, ns);
    mui_invalidate(ui, id, MUI_DIRTY_PAINT);
}

/* ------------------------------------------------------- horizontal bar --- */

typedef struct MuiHBarData {
    float    value01;
    MuiColor fill;
    MuiColor track;
} MuiHBarData;

_Static_assert(sizeof(MuiHBarData) <= MUI_DATA_STRIDE, "MuiHBarData exceeds MUI_DATA_STRIDE");

static void hbar_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                       const MuiStyle *st, void *data, MuiPaint *p) {
    (void)id; (void)st;
    const MuiHBarData *d = data;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    float bh = 7.0f * sc;
    float by = box->y + (box->h - bh) * 0.5f;
    float rad[4] = { bh * 0.5f, bh * 0.5f, bh * 0.5f, bh * 0.5f };
    MuiColor trk = !color_zero(d->track) ? d->track : ui->theme.colors[MUI_T_SURFACE_VARIANT];
    mui_paint_rounded_rect(p, (MuiRect){ box->x, by, box->w, bh }, rad, trk);
    float v = clamp01(d->value01);
    if (v > 0.008f) {
        float fw = box->w * v;
        if (fw < bh) fw = bh;
        mui_paint_rounded_rect(p, (MuiRect){ box->x, by, fw, bh }, rad, d->fill);
    }
}

static const MuiWidgetClass hbar_class = {
    .name          = "mui_hbar",
    .data_size     = sizeof(MuiHBarData),
    .data_align    = 4,
    .on_paint      = hbar_paint,
    .default_flags = 0,
};

MuiId mui_hbar(MuiCtx *ui, MuiId parent, float value01, MuiColor fill, MuiColor track) {
    MuiId id = mui_node(ui, parent, &hbar_class);
    MuiHBarData *d = mui_data(ui, id.index);
    d->value01 = clamp01(value01);
    d->fill = fill;
    d->track = track;
    return id;
}

void mui_hbar_set(MuiCtx *ui, MuiId id, float value01, MuiColor fill) {
    if (!live_id(ui, id)) return;
    MuiHBarData *d = mui_data(ui, id.index);
    float v = clamp01(value01);
    if (fabsf(d->value01 - v) < 0.0005f &&
        memcmp(&d->fill, &fill, sizeof fill) == 0)
        return;
    d->value01 = v;
    d->fill = fill;
    mui_invalidate(ui, id, MUI_DIRTY_PAINT);
}

/* ------------------------------------------------ stacked segmented bar --- */

typedef struct MuiSegBarData {
    uint8_t  count;
    uint8_t  _pad[3];
    MuiColor track;
    float    frac[7];
    MuiColor col[7];
} MuiSegBarData;

_Static_assert(sizeof(MuiSegBarData) <= MUI_DATA_STRIDE, "MuiSegBarData exceeds MUI_DATA_STRIDE");

static void segbar_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                         const MuiStyle *st, void *data, MuiPaint *p) {
    (void)id; (void)st;
    const MuiSegBarData *d = data;
    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    float bh = 12.0f * sc;
    float by = box->y + (box->h - bh) * 0.5f;
    float rad[4] = { bh * 0.5f, bh * 0.5f, bh * 0.5f, bh * 0.5f };
    MuiRect track_r = { box->x, by, box->w, bh };
    MuiColor trk = !color_zero(d->track) ? d->track : ui->theme.colors[MUI_T_SURFACE_VARIANT];
    mui_paint_rounded_rect(p, track_r, rad, trk);

    mui_paint_push_clip(p, track_r, rad);
    float x = box->x;
    for (uint8_t i = 0; i < d->count && i < 7; ++i) {
        float w = clamp01(d->frac[i]) * box->w;
        if (w > 1.0f) {
            mui_paint_rect(p, (MuiRect){ x, by, w, bh }, d->col[i]);
            x += w;
        }
    }
    mui_paint_pop_clip(p);
}

static const MuiWidgetClass segbar_class = {
    .name          = "mui_segmented_bar",
    .data_size     = sizeof(MuiSegBarData),
    .data_align    = 4,
    .on_paint      = segbar_paint,
    .default_flags = 0,
};

MuiId mui_segmented_bar(MuiCtx *ui, MuiId parent, uint32_t count,
                        const MuiSegSpec *segs, MuiColor track) {
    MuiId id = mui_node(ui, parent, &segbar_class);
    MuiSegBarData *d = mui_data(ui, id.index);
    d->track = track;
    mui_segmented_bar_set(ui, id, count, segs);
    return id;
}

void mui_segmented_bar_set(MuiCtx *ui, MuiId id, uint32_t count, const MuiSegSpec *segs) {
    if (!live_id(ui, id)) return;
    MuiSegBarData *d = mui_data(ui, id.index);
    uint8_t n = (uint8_t)(count > 7u ? 7u : count);
    bool changed = (d->count != n);
    d->count = n;
    for (uint8_t i = 0; i < n; ++i) {
        float f = segs ? clamp01(segs[i].frac) : 0.0f;
        MuiColor c = segs ? segs[i].color : (MuiColor){0};
        if (fabsf(d->frac[i] - f) >= 0.0005f || memcmp(&d->col[i], &c, sizeof c) != 0)
            changed = true;
        d->frac[i] = f;
        d->col[i] = c;
    }
    if (changed) mui_invalidate(ui, id, MUI_DIRTY_PAINT);
}

/* ------------------------------------------------- scrolling area chart --- */

#define MUI_CHART_MAX_PTS 256

typedef struct MuiChartState {
    const float *s0;
    const float *s1;
    uint32_t     count;
    float        y_min;
    float        y_max;
    MuiColor     c0;
    MuiColor     c1;
    MuiColor     grid;
    MuiColor     text_dim;
    MuiColor     dot_bg;
    uint8_t      dual;
    uint8_t      smooth_s1;
    uint8_t      fill_s0;
    uint8_t      show_dot;
    char         y_top[8];
    char         y_mid[8];
    char         y_bot[8];
    char         x_left[8];
    char         x_right[8];
} MuiChartState;

_Static_assert(sizeof(MuiChartState) <= MUI_DATA_STRIDE, "MuiChartState exceeds MUI_DATA_STRIDE");

static void chart_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                        const MuiStyle *st, void *data, MuiPaint *p) {
    (void)id; (void)st;
    const MuiChartState *d = data;
    if (!d->s0 || d->count < 2u) return;

    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    float pad_l = 34.0f * sc;
    float pad_r = 8.0f * sc;
    float pad_t = 8.0f * sc;
    float pad_b = 18.0f * sc;
    MuiRect plot = {
        box->x + pad_l, box->y + pad_t,
        box->w - pad_l - pad_r, box->h - pad_t - pad_b
    };
    if (plot.w < 20.0f || plot.h < 20.0f) return;

    MuiColor grid = !color_zero(d->grid) ? d->grid : ui->theme.colors[MUI_T_OUTLINE_SUBTLE];
    MuiColor tdim = !color_zero(d->text_dim) ? d->text_dim : ui->theme.colors[MUI_T_ON_SURFACE_VARIANT];
    MuiColor dbg  = !color_zero(d->dot_bg) ? d->dot_bg : ui->theme.colors[MUI_T_SURFACE];

    for (int g = 0; g <= 2; ++g) {
        float gy = plot.y + plot.h * ((float)g * 0.5f);
        mui_paint_line(p, (MuiVec2){ plot.x, gy }, (MuiVec2){ plot.x + plot.w, gy },
                       1.0f * sc, grid);
    }

    uint32_t n = d->count > MUI_CHART_MAX_PTS ? MUI_CHART_MAX_PTS : d->count;
    float span = d->y_max - d->y_min;
    if (span <= 1e-6f) span = 1.0f;

    MuiVec2 pts0[MUI_CHART_MAX_PTS];
    MuiVec2 pts1[MUI_CHART_MAX_PTS];
    for (uint32_t i = 0; i < n; ++i) {
        float nx = (float)i / (float)(n - 1u);
        float ny0 = clamp01((d->s0[i] - d->y_min) / span);
        pts0[i] = (MuiVec2){ plot.x + nx * plot.w, plot.y + (1.0f - ny0) * plot.h };
        if (d->dual && d->s1) {
            float ny1 = clamp01((d->s1[i] - d->y_min) / span);
            pts1[i] = (MuiVec2){ plot.x + nx * plot.w, plot.y + (1.0f - ny1) * plot.h };
        }
    }

    float base_y = plot.y + plot.h;
    if (d->fill_s0)
        mui_paint_area(p, pts0, n, base_y, with_alpha(d->c0, 68), with_alpha(d->c0, 4));

    if (d->dual && d->s1) {
        if (d->smooth_s1) {
            MuiVec2 sm[MUI_CHART_MAX_PTS];
            for (uint32_t i = 0; i < n; ++i) {
                sm[i].x = pts1[i].x;
                float y0 = pts1[i > 0 ? i - 1u : 0].y;
                float y1 = pts1[i].y;
                float y2 = pts1[i + 1u < n ? i + 1u : n - 1u].y;
                sm[i].y = 0.25f * y0 + 0.50f * y1 + 0.25f * y2;
            }
            mui_paint_polyline(p, sm, n, 1.5f * sc, with_alpha(d->c1, 175));
        } else {
            mui_paint_polyline(p, pts1, n, 1.5f * sc, with_alpha(d->c1, 175));
        }
    }
    mui_paint_polyline(p, pts0, n, 2.2f * sc, d->c0);

    if (d->show_dot) {
        MuiVec2 last = pts0[n - 1u];
        mui_paint_circle(p, last, 6.0f * sc, with_alpha(d->c0, 56));
        mui_paint_circle(p, last, 3.2f * sc, d->c0);
        mui_paint_circle(p, last, 1.3f * sc, dbg);
    }

    mui_paint_text(ui, p, (MuiRect){ box->x, plot.y - 6.0f * sc, pad_l - 6.0f * sc, 14.0f * sc },
                   d->y_top, 0, 10.0f, MUI_WEIGHT_MEDIUM, tdim, MUI_TEXT_RIGHT);
    mui_paint_text(ui, p, (MuiRect){ box->x, plot.y + plot.h * 0.5f - 7.0f * sc, pad_l - 6.0f * sc, 14.0f * sc },
                   d->y_mid, 0, 10.0f, MUI_WEIGHT_MEDIUM, tdim, MUI_TEXT_RIGHT);
    mui_paint_text(ui, p, (MuiRect){ box->x, base_y - 7.0f * sc, pad_l - 6.0f * sc, 14.0f * sc },
                   d->y_bot, 0, 10.0f, MUI_WEIGHT_MEDIUM, tdim, MUI_TEXT_RIGHT);
    mui_paint_text(ui, p, (MuiRect){ plot.x, base_y + 4.0f * sc, 60.0f * sc, 14.0f * sc },
                   d->x_left, 0, 10.0f, MUI_WEIGHT_MEDIUM, tdim, MUI_TEXT_LEFT);
    mui_paint_text(ui, p, (MuiRect){ plot.x + plot.w - 48.0f * sc, base_y + 4.0f * sc, 48.0f * sc, 14.0f * sc },
                   d->x_right, 0, 10.0f, MUI_WEIGHT_BOLD, d->c0, MUI_TEXT_RIGHT);
}

static const MuiWidgetClass chart_class = {
    .name          = "mui_chart",
    .data_size     = sizeof(MuiChartState),
    .data_align    = 8,
    .on_paint      = chart_paint,
    .default_flags = 0,
};

MuiId mui_chart(MuiCtx *ui, MuiId parent, const MuiChartDesc *desc) {
    MuiId id = mui_node(ui, parent, &chart_class);
    if (desc) mui_chart_set(ui, id, desc);
    return id;
}

void mui_chart_set(MuiCtx *ui, MuiId id, const MuiChartDesc *desc) {
    if (!live_id(ui, id) || !desc) return;
    MuiChartState *d = mui_data(ui, id.index);
    d->s0 = desc->s0;
    d->s1 = desc->s1;
    d->count = desc->count;
    d->y_min = desc->y_min;
    d->y_max = desc->y_max;
    d->c0 = desc->c0;
    d->c1 = desc->c1;
    d->grid = desc->grid;
    d->text_dim = desc->text_dim;
    d->dot_bg = desc->dot_bg;
    d->dual = desc->dual ? 1 : 0;
    d->smooth_s1 = desc->smooth_s1 ? 1 : 0;
    d->fill_s0 = desc->fill_s0 ? 1 : 0;
    d->show_dot = desc->show_dot ? 1 : 0;
    copy_str(d->y_top, sizeof d->y_top, desc->y_top);
    copy_str(d->y_mid, sizeof d->y_mid, desc->y_mid);
    copy_str(d->y_bot, sizeof d->y_bot, desc->y_bot);
    copy_str(d->x_left, sizeof d->x_left, desc->x_left);
    copy_str(d->x_right, sizeof d->x_right, desc->x_right);
    mui_invalidate(ui, id, MUI_DIRTY_PAINT);
}

/* -------------------------------------------------- vertical column grid --- */

typedef struct MuiBarGridState {
    const MuiBarGridItem *items;
    uint32_t              count;
    MuiColor              track;
    MuiColor              label_color;
} MuiBarGridState;

_Static_assert(sizeof(MuiBarGridState) <= MUI_DATA_STRIDE, "MuiBarGridState exceeds MUI_DATA_STRIDE");

static void bar_grid_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                           const MuiStyle *st, void *data, MuiPaint *p) {
    (void)id; (void)st;
    const MuiBarGridState *d = data;
    if (!d->items || !d->count) return;

    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    uint32_t n = d->count;
    MuiColor trk = !color_zero(d->track) ? d->track : ui->theme.colors[MUI_T_SURFACE_VARIANT];
    MuiColor lbl = !color_zero(d->label_color) ? d->label_color : ui->theme.colors[MUI_T_ON_SURFACE_VARIANT];

    float gap = 8.0f * sc;
    float col_w = (box->w - gap * (float)(n - 1u)) / (float)n;
    float lbl_h = 16.0f * sc;
    float top_h = 16.0f * sc;
    float bar_y = box->y + top_h + 2.0f * sc;
    float bar_h = box->h - top_h - lbl_h - 6.0f * sc;
    if (bar_h < 20.0f * sc) bar_h = 20.0f * sc;

    for (uint32_t i = 0; i < n; ++i) {
        const MuiBarGridItem *it = &d->items[i];
        float x = box->x + (float)i * (col_w + gap);
        float ratio = clamp01(it->ratio01);
        float bw = col_w < 24.0f * sc ? col_w : 24.0f * sc;
        float bx = x + (col_w - bw) * 0.5f;
        float r[4] = { 5.0f * sc, 5.0f * sc, 5.0f * sc, 5.0f * sc };
        mui_paint_rounded_rect(p, (MuiRect){ bx, bar_y, bw, bar_h }, r, trk);

        float fh = bar_h * ratio;
        if (fh < 5.0f * sc && ratio > 0.01f) fh = 5.0f * sc;
        if (fh > 0.5f)
            mui_paint_rounded_rect(p, (MuiRect){ bx, bar_y + bar_h - fh, bw, fh }, r, it->color);

        mui_paint_text(ui, p, (MuiRect){ x, box->y, col_w, top_h },
                       it->top, 0, 10.5f, MUI_WEIGHT_MEDIUM, lbl, MUI_TEXT_CENTER);
        mui_paint_text(ui, p, (MuiRect){ x, bar_y + bar_h + 4.0f * sc, col_w, lbl_h },
                       it->bot, 0, 10.5f, MUI_WEIGHT_BOLD, lbl, MUI_TEXT_CENTER);
    }
}

static const MuiWidgetClass bar_grid_class = {
    .name          = "mui_bar_grid",
    .data_size     = sizeof(MuiBarGridState),
    .data_align    = 8,
    .on_paint      = bar_grid_paint,
    .default_flags = 0,
};

MuiId mui_bar_grid(MuiCtx *ui, MuiId parent, const MuiBarGridItem *items,
                   uint32_t count, MuiColor track, MuiColor label_color) {
    MuiId id = mui_node(ui, parent, &bar_grid_class);
    MuiBarGridState *d = mui_data(ui, id.index);
    d->track = track;
    d->label_color = label_color;
    mui_bar_grid_set(ui, id, items, count);
    return id;
}

void mui_bar_grid_set(MuiCtx *ui, MuiId id, const MuiBarGridItem *items, uint32_t count) {
    if (!live_id(ui, id)) return;
    MuiBarGridState *d = mui_data(ui, id.index);
    d->items = items;
    d->count = count;
    mui_invalidate(ui, id, MUI_DIRTY_PAINT);
}
