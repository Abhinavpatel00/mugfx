/* mui_style.c -- themes, default rule generation, the resolver.
 *
 * Resolution order (only when a node or its state changes -- never in the
 * paint loop):
 *   generated theme rules (base by class name, then state rules)
 *   -> app rules (mui_add_rules / theme.rules)
 *   -> the node's attached class strings
 *   -> the node's inline override
 * Zero fields in a rule mean "leave unchanged" (documented convention).
 * Resolved styles are deduplicated into a pool; nodes hold a u16 index.
 */
#include "internal/mui_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ------------------------------------------------------------ colors --- */

static MuiColor mix(MuiColor a, MuiColor b, float t) {
    return MUI_RGBA((int)(a.r + (b.r - a.r) * t),
                    (int)(a.g + (b.g - a.g) * t),
                    (int)(a.b + (b.b - a.b) * t),
                    (int)(a.a + (b.a - a.a) * t));
}

static MuiColor darken(MuiColor c, float t) {
    return mix(c, MUI_RGBA(0, 0, 0, c.a), t);
}

/* OKLab -> linear sRGB (Ottosson matrices) -> gamma-encoded u8. */
MuiColor mui_color_oklab(float L, float a, float b) {
    float l = L + 0.3963377774f * a + 0.2158037573f * b;
    float m = L - 0.1055613458f * a - 0.0638541728f * b;
    float s = L - 0.0894841775f * a - 1.2914855480f * b;
    l *= l * l; m *= m * m; s *= s * s;
    float ch[3] = {
        +4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s,
        -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s,
        -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s,
    };
    uint8_t out[3];
    for (int i = 0; i < 3; i++) {
        float c = ch[i];
        if (c < 0.0f) c = 0.0f;
        if (c > 1.0f) c = 1.0f;
        c = c <= 0.0031308f ? 12.92f * c : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
        out[i] = (uint8_t)(c * 255.0f + 0.5f);
    }
    return MUI_RGBA(out[0], out[1], out[2], 255);
}

static MuiColor alpha(MuiColor c, uint8_t a) {
    c.a = a;
    return c;
}

/* ------------------------------------------------------------ themes --- */

MuiTheme mui_theme_light(void) {
    MuiTheme t;
    memset(&t, 0, sizeof t);
    t.colors[MUI_T_BG]                = MUI_RGBA(247, 247, 249, 255);
    t.colors[MUI_T_SURFACE]           = MUI_RGBA(255, 255, 255, 255);
    t.colors[MUI_T_SURFACE_VARIANT]   = MUI_RGBA(236, 238, 242, 255);
    t.colors[MUI_T_ON_SURFACE]        = MUI_RGBA(26, 28, 30, 255);
    t.colors[MUI_T_ON_SURFACE_VARIANT] = MUI_RGBA(68, 71, 79, 255);
    t.colors[MUI_T_PRIMARY]           = MUI_RGBA(66, 99, 200, 255);
    t.colors[MUI_T_ON_PRIMARY]        = MUI_RGBA(255, 255, 255, 255);
    t.colors[MUI_T_PRIMARY_VARIANT]   = MUI_RGBA(48, 72, 160, 255);
    t.colors[MUI_T_SECONDARY]         = MUI_RGBA(100, 120, 140, 255);
    t.colors[MUI_T_ERROR]             = MUI_RGBA(200, 60, 60, 255);
    t.colors[MUI_T_ON_ERROR]          = MUI_RGBA(255, 255, 255, 255);
    t.colors[MUI_T_OUTLINE]           = MUI_RGBA(208, 211, 216, 255);
    t.colors[MUI_T_OUTLINE_SUBTLE]    = MUI_RGBA(232, 236, 244, 255);
    t.colors[MUI_T_SUCCESS]           = MUI_RGBA(16, 163, 74, 255);
    t.colors[MUI_T_WARNING]           = MUI_RGBA(217, 119, 6, 255);
    t.colors[MUI_T_INFO]              = MUI_RGBA(2, 132, 199, 255);
    t.colors[MUI_T_SCHEME_SEED]       = MUI_RGBA(66, 99, 200, 255);
    t.spacing[0] = 4;  t.spacing[1] = 8;  t.spacing[2] = 12;
    t.spacing[3] = 16; t.spacing[4] = 24; t.spacing[5] = 32;
    t.radius[0] = 4; t.radius[1] = 8; t.radius[2] = 16; t.radius[3] = MUI_INF;
    t.type_scale[0] = 12; t.type_scale[1] = 14; t.type_scale[2] = 16;
    t.type_scale[3] = 20; t.type_scale[4] = 24; t.type_scale[5] = 32;
    t.bp_medium = MUI_BP_MEDIUM;
    t.bp_expanded = MUI_BP_EXPANDED;
    t.duration_fast = 0.10f; t.duration_base = 0.20f; t.duration_slow = 0.35f;
    t.ease_default = MUI_EASE_OUT_CUBIC;
    return t;
}

MuiTheme mui_theme_dark(void) {
    MuiTheme t = mui_theme_light();
    t.colors[MUI_T_BG]                = MUI_RGBA(17, 19, 24, 255);
    t.colors[MUI_T_SURFACE]           = MUI_RGBA(27, 29, 34, 255);
    t.colors[MUI_T_SURFACE_VARIANT]   = MUI_RGBA(37, 39, 44, 255);
    t.colors[MUI_T_ON_SURFACE]        = MUI_RGBA(226, 226, 230, 255);
    t.colors[MUI_T_ON_SURFACE_VARIANT] = MUI_RGBA(166, 169, 178, 255);
    t.colors[MUI_T_PRIMARY]           = MUI_RGBA(138, 166, 255, 255);
    t.colors[MUI_T_ON_PRIMARY]        = MUI_RGBA(18, 26, 54, 255);
    t.colors[MUI_T_PRIMARY_VARIANT]   = MUI_RGBA(96, 124, 220, 255);
    t.colors[MUI_T_SECONDARY]         = MUI_RGBA(150, 168, 186, 255);
    t.colors[MUI_T_OUTLINE]           = MUI_RGBA(64, 67, 74, 255);
    t.colors[MUI_T_OUTLINE_SUBTLE]    = MUI_RGBA(32, 40, 52, 255);
    t.colors[MUI_T_SUCCESS]           = MUI_RGBA(34, 211, 138, 255);
    t.colors[MUI_T_WARNING]           = MUI_RGBA(245, 158, 11, 255);
    t.colors[MUI_T_INFO]              = MUI_RGBA(56, 189, 248, 255);
    t.colors[MUI_T_SCHEME_SEED]       = MUI_RGBA(138, 166, 255, 255);
    return t;
}

/* Material You-ish tonal palette: HSL ramp around the seed hue. */
MuiTheme mui_theme_from_palette(uint32_t seed_argb) {
    MuiTheme t = mui_theme_light();
    uint8_t sr = (uint8_t)(seed_argb >> 16), sg = (uint8_t)(seed_argb >> 8),
            sb = (uint8_t)seed_argb;
    float r = sr / 255.0f, g = sg / 255.0f, b = sb / 255.0f;
    float mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    float mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    float l = (mx + mn) * 0.5f;
    float h = 0, s = 0;
    if (mx != mn) {
        float d = mx - mn;
        s = l > 0.5f ? d / (2.0f - mx - mn) : d / (mx + mn);
        if (mx == r) h = (g - b) / d + (g < b ? 6.0f : 0.0f);
        else if (mx == g) h = (b - r) / d + 2.0f;
        else h = (r - g) / d + 4.0f;
        h /= 6.0f;
    }
    /* seed = primary at 55% lightness, surfaces pulled toward the hue */
    MuiColor prim;
    prim.r = sr; prim.g = sg; prim.b = sb; prim.a = 255;
    t.colors[MUI_T_PRIMARY] = prim;
    t.colors[MUI_T_SCHEME_SEED] = prim;
    t.colors[MUI_T_ON_PRIMARY] = l > 0.55f ? MUI_RGBA(255, 255, 255, 255)
                                           : MUI_RGBA(255, 255, 255, 255);
    MuiColor tint = mix(prim, MUI_RGBA(255, 255, 255, 255), 0.85f);
    MuiColor shade = mix(prim, MUI_RGBA(0, 0, 0, 255), 0.55f);
    t.colors[MUI_T_SURFACE] = tint;
    t.colors[MUI_T_BG] = mix(tint, MUI_RGBA(255, 255, 255, 255), 0.5f);
    t.colors[MUI_T_SURFACE_VARIANT] = mix(tint, shade, 0.10f);
    t.colors[MUI_T_OUTLINE] = mix(shade, tint, 0.70f);
    t.colors[MUI_T_ON_SURFACE] = mix(shade, MUI_RGBA(0, 0, 0, 255), 0.15f);
    (void)h; (void)s;
    return t;
}

/* ------------------------------------------------- default rules -------- */

/* Generated once per theme install; fields are resolved straight from the
 * theme token table, so dark mode / Material You swaps regenerate them. */
static void build_default_rules(MuiCtx *ui) {
    const MuiTheme *t = &ui->theme;
    uint32_t cap = 48;
    MuiStyleRule *r = calloc(cap, sizeof *r);
    if (!r) { fprintf(stderr, "mui: rules alloc\n"); abort(); }
    uint32_t n = 0;

#define RULE(klass_, smask_, snote_, body)                                     \
    do {                                                                       \
        r[n].klass = (klass_); r[n].state_mask = (smask_);                     \
        r[n].state_not = (snote_); r[n].specificity = (int16_t)(               \
            (klass_ ? 100 : 0) + __builtin_popcount(smask_) * 10);             \
        body;                                                                  \
        n++;                                                                   \
    } while (0)
#define BG(c)   r[n].style.bg = (c)
#define FG(c)   r[n].style.fg = (c)
#define BORDER(c, w) do { r[n].style.border_color = (c);                       \
                         r[n].style.border_width = (w); } while (0)
#define RAD(v)  do { r[n].style.radius[0] = r[n].style.radius[1] =             \
                     r[n].style.radius[2] = r[n].style.radius[3] = (v); } while (0)
#define SIZE(v) r[n].style.type.size = (v)

    /* base looks keyed by class name (constructors set no inline styles) */
    RULE(NULL, 0, 0, { FG(t->colors[MUI_T_ON_SURFACE]); SIZE(16); });
    RULE("root", 0, 0, { BG(t->colors[MUI_T_BG]); });
    RULE("label", 0, 0, { FG(t->colors[MUI_T_ON_SURFACE]); SIZE(16); });
    RULE("button", 0, 0, {
        BG(t->colors[MUI_T_PRIMARY]); FG(t->colors[MUI_T_ON_PRIMARY]);
        RAD(t->radius[1]); SIZE(15);
        r[n].style.type.align = MUI_TEXT_CENTER;
    });
    RULE("button", MUI_STATE_PRESSED, 0, { BG(darken(t->colors[MUI_T_PRIMARY], 0.18f)); });
    RULE("button", MUI_STATE_DISABLED, 0, { BG(alpha(t->colors[MUI_T_PRIMARY], 96)); });
    RULE("muted", 0, 0, { FG(t->colors[MUI_T_ON_SURFACE_VARIANT]); SIZE(13); });
    RULE("selected", 0, 0, {
        BG(alpha(t->colors[MUI_T_PRIMARY], 46));
        FG(t->colors[MUI_T_ON_SURFACE]);
    });
    RULE("appbar", 0, 0, { BG(t->colors[MUI_T_SURFACE]); });
    RULE("panel", 0, 0, { BG(t->colors[MUI_T_SURFACE]); RAD(t->radius[2]); });
    RULE("muted_bg", 0, 0, { BG(t->colors[MUI_T_SURFACE_VARIANT]); });
    RULE("slider", 0, 0, { FG(t->colors[MUI_T_PRIMARY]);
                           BG(t->colors[MUI_T_OUTLINE]); RAD(t->radius[3]); });
    RULE("progress", 0, 0, { FG(t->colors[MUI_T_PRIMARY]);
                             BG(t->colors[MUI_T_SURFACE_VARIANT]);
                             RAD(t->radius[3]); });
    RULE("switch", 0, 0, { BG(t->colors[MUI_T_OUTLINE]);
                           FG(t->colors[MUI_T_SURFACE]); RAD(t->radius[3]); });
    RULE("switch", MUI_STATE_CHECKED, 0, { BG(t->colors[MUI_T_PRIMARY]);
                                           FG(t->colors[MUI_T_ON_PRIMARY]); });
    RULE("checkbox", 0, 0, { BORDER(t->colors[MUI_T_OUTLINE], 2);
                             RAD(t->radius[0]);
                             FG(t->colors[MUI_T_PRIMARY]); });
    RULE("checkbox", MUI_STATE_CHECKED, 0, {
        BG(t->colors[MUI_T_PRIMARY]); BORDER(t->colors[MUI_T_PRIMARY], 2);
        FG(t->colors[MUI_T_ON_PRIMARY]);
    });
    RULE("radio", 0, 0, { BORDER(t->colors[MUI_T_OUTLINE], 2);
                          RAD(t->radius[3]);
                          FG(t->colors[MUI_T_PRIMARY]); });
    RULE("radio", MUI_STATE_CHECKED, 0, {
        BORDER(t->colors[MUI_T_PRIMARY], 2);
        FG(t->colors[MUI_T_PRIMARY]);
    });
    RULE("textfield", 0, 0, { BG(t->colors[MUI_T_SURFACE_VARIANT]);
                              BORDER(t->colors[MUI_T_OUTLINE], 1);
                              RAD(t->radius[1]);
                              FG(t->colors[MUI_T_ON_SURFACE]); SIZE(16); });
    RULE("textfield", MUI_STATE_FOCUSED, 0, {
        BORDER(t->colors[MUI_T_PRIMARY], 2);
    });
    RULE("row", 0, 0, { FG(t->colors[MUI_T_ON_SURFACE]); SIZE(15); });
    RULE("row", MUI_STATE_HOVER, 0, { BG(t->colors[MUI_T_SURFACE_VARIANT]); });
    RULE("row", MUI_STATE_PRESSED, 0, { BG(alpha(t->colors[MUI_T_PRIMARY], 36)); });
    RULE("tab", 0, 0, {
        FG(t->colors[MUI_T_ON_SURFACE_VARIANT]); SIZE(15); RAD(t->radius[1]);
        r[n].style.type.align = MUI_TEXT_CENTER;
    });
    RULE("tab", MUI_STATE_SELECTED, 0, {
        FG(t->colors[MUI_T_PRIMARY]);
        BORDER(t->colors[MUI_T_PRIMARY], 2);
    });
    RULE("dialog", 0, 0, { BG(t->colors[MUI_T_SURFACE]); RAD(t->radius[2]); });
    RULE("popup", 0, 0, { BG(t->colors[MUI_T_SURFACE]); RAD(t->radius[1]); });
    RULE("menu_item", 0, 0, { FG(t->colors[MUI_T_ON_SURFACE]); SIZE(15); });
    RULE("menu_item", MUI_STATE_HOVER, 0, { BG(t->colors[MUI_T_SURFACE_VARIANT]); });
    RULE("knob", 0, 0, { BG(t->colors[MUI_T_SURFACE_VARIANT]);
                         FG(t->colors[MUI_T_PRIMARY]); RAD(t->radius[3]); });
    RULE("status", 0, 0, { FG(t->colors[MUI_T_ON_SURFACE_VARIANT]); SIZE(12); });

#undef RULE
#undef BG
#undef FG
#undef BORDER
#undef RAD
#undef SIZE

    if (ui->gen_rules) free(ui->gen_rules);
    ui->gen_rules = r;
    ui->gen_rule_count = n;
}

void mui_set_theme(MuiCtx *ui, const MuiTheme *theme) {
    if (theme) ui->theme = *theme;    /* copy; theme.rules stays borrowed */
    build_default_rules(ui);
    /* every live node re-resolves */
    for (uint32_t s = 1; s < ui->cap; ++s) {
        if (!mui_slot_live(ui, s)) continue;
        ui->flags[s] |= MUI_FLAG_DIRTY_STYLE | MUI_FLAG_DIRTY_PAINT;
    }
    ui->dirty[0] = ui->live_count ? ui->live_count : 1;
    ui->dirty[2]++;
}

void mui_add_rules(MuiCtx *ui, const MuiStyleRule *rules, uint32_t count) {
    uint32_t old = ui->rule_count;
    ui->rules = realloc((void *)ui->rules, (old + count) * sizeof(MuiStyleRule));
    if (!ui->rules) { fprintf(stderr, "mui: rules realloc\n"); abort(); }
    memcpy((void *)ui->rules + old, rules, count * sizeof(MuiStyleRule));
    ui->rule_count = old + count;
    mui_set_theme(ui, NULL);          /* rebuild generated table, dirty all */
}

/* ---------------------------------------------------------- resolver --- */

/* Field-wise merge: nonzero src fields overwrite dst (documented). */
static void patch(MuiStyle *dst, const MuiStyle *src) {
    if (src->bg.a) dst->bg = src->bg;
    if (src->fg.a) dst->fg = src->fg;
    if (src->border_color.a) dst->border_color = src->border_color;
    if (src->shadow_color.a) dst->shadow_color = src->shadow_color;
    if (src->gradient.kind) dst->gradient = src->gradient;
    if (src->border_width) dst->border_width = src->border_width;
    for (int i = 0; i < 4; ++i) {
        if (src->radius[i]) dst->radius[i] = src->radius[i];
        if (src->padding[i]) dst->padding[i] = src->padding[i];
    }
    if (src->shadow_x) dst->shadow_x = src->shadow_x;
    if (src->shadow_y) dst->shadow_y = src->shadow_y;
    if (src->shadow_blur) dst->shadow_blur = src->shadow_blur;
    if (src->shadow_spread) dst->shadow_spread = src->shadow_spread;
    if (src->opacity) dst->opacity = src->opacity;
    if (src->gap) dst->gap = src->gap;
    if (src->type.font) dst->type.font = src->type.font;
    if (src->type.size) dst->type.size = src->type.size;
    if (src->type.line_height) dst->type.line_height = src->type.line_height;
    if (src->type.tracking) dst->type.tracking = src->type.tracking;
    if (src->type.weight) dst->type.weight = src->type.weight;
    if (src->type.align) dst->type.align = src->type.align;
    if (src->type.italic) dst->type.italic = src->type.italic;
    if (src->icon) dst->icon = src->icon;
    if (src->blur) dst->blur = src->blur;
    if (src->transition_mask) {
        dst->transition_mask = src->transition_mask;
        dst->transition_anim = src->transition_anim;
    }
}

static bool rule_matches(const MuiStyleRule *r, const MuiCtx *ui, uint32_t s) {
    uint32_t st = ui->state[s];
    if ((st & r->state_mask) != r->state_mask) return false;
    if (st & r->state_not) return false;
    if (!r->klass) return true;
    if (ui->cls[s] && strcmp(ui->cls[s]->name, r->klass) == 0) return true;
    if (ui->klass[s]) {
        const char *p = ui->klass[s];
        size_t len = strlen(r->klass);
        while (*p) {
            while (*p == ' ') p++;
            const char *e = p;
            while (*e && *e != ' ') e++;
            if ((size_t)(e - p) == len && strncmp(p, r->klass, len) == 0)
                return true;
            p = e;
        }
    }
    return false;
}

static uint32_t style_hash_find(MuiCtx *ui, const MuiStyle *st, bool insert) {
    uint32_t h = 2166136261u;
    const uint8_t *b = (const uint8_t *)st;
    for (size_t i = 0; i < sizeof *st; ++i) { h ^= b[i]; h *= 16777619u; }
    uint32_t mask = ui->style_hash_mask;
    uint32_t i = h & mask;
    for (;;) {
        uint16_t slot = ui->style_hash[i];
        if (!slot) {
            if (!insert || ui->style_count >= ui->cfg.style_pool_size) return 0;
            uint32_t idx = ui->style_count++;
            ui->style_pool[idx] = *st;
            ui->style_hash[i] = (uint16_t)(idx + 1);
            return idx + 1;           /* stored value: index+1 (0 = empty) */
        }
        if (memcmp(&ui->style_pool[slot - 1], st, sizeof *st) == 0)
            return slot;
        i = (i + 1) & mask;
    }
}

void mui_style_resolve(MuiCtx *ui) {
    if (!ui->dirty[0]) return;
    for (uint32_t i = 0; i < ui->order_count; ++i) {
        uint32_t s = ui->order[i].index;
        if (!(ui->flags[s] & MUI_FLAG_DIRTY_STYLE)) continue;

        MuiStyle st;
        memset(&st, 0, sizeof st);
        st.opacity = 1.0f;
        st.type.size = 16;
        st.type.weight = MUI_WEIGHT_NORMAL;
        st.type.align = MUI_TEXT_LEFT;

        for (uint32_t r = 0; r < ui->gen_rule_count; ++r)
            if (rule_matches(&ui->gen_rules[r], ui, s))
                patch(&st, &ui->gen_rules[r].style);
        for (uint32_t r = 0; r < ui->rule_count; ++r)
            if (rule_matches(&ui->rules[r], ui, s))
                patch(&st, &ui->rules[r].style);
        if (ui->theme.rules)
            for (uint32_t r = 0; r < ui->theme.rule_count; ++r)
                if (rule_matches(&ui->theme.rules[r], ui, s))
                    patch(&st, &ui->theme.rules[r].style);
        if (ui->flags[s] & MUI_FLAG_HAS_OVERRIDE)
            patch(&st, &ui->override_style[s]);

        uint16_t idx = (uint16_t)style_hash_find(ui, &st, true);
        uint16_t prev = ui->style_idx[s];
        if (prev != idx) {
            ui->style_idx[s] = idx;
            ui->flags[s] |= MUI_FLAG_DIRTY_PAINT;
            ui->dirty[2]++;
            /* implicit transition on state-driven changes (prev/idx are
             * 1-based hash slots; 0 = unset, nothing to animate from) */
            if (prev && prev != 0xFFFF && idx && ui->trans_mask[s])
                mui_anim_style_changed(ui, s, &ui->style_pool[prev - 1],
                                       &ui->style_pool[idx - 1]);
        }
        ui->flags[s] &= ~MUI_FLAG_DIRTY_STYLE;
    }
    ui->dirty[0] = 0;
}

void mui_style(MuiCtx *ui, MuiId id, const MuiStyle *override) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    ui->override_style[id.index] = *override;
    ui->flags[id.index] |= MUI_FLAG_HAS_OVERRIDE;
    mui_dirty(ui, id.index, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
}

void mui_class(MuiCtx *ui, MuiId id, const char *klass) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index]) return;
    ui->klass[id.index] = klass ? mui_str_intern(ui, klass, (uint32_t)strlen(klass))
                                : NULL;
    mui_dirty(ui, id.index, MUI_DIRTY_STYLE | MUI_DIRTY_PAINT);
}

const MuiStyle *mui_resolved_style(MuiCtx *ui, MuiId id) {
    if (!mui_slot_live(ui, id.index) || id.gen != ui->gen[id.index])
        return NULL;
    /* the pool entry already has the override merged at resolve time */
    uint16_t idx = ui->style_idx[id.index];
    if (idx && idx != 0xFFFF)
        return &ui->style_pool[idx - 1];
    return NULL;
}
