/* mui_style.h -- CSS-shaped styles as plain C structs. No runtime parser.
 *
 * Three layers, merged only when a node or its state changes:
 *   theme rules (static const tables, selector = class + state mask)
 *   -> per-node classes ("card danger") -> inline overrides.
 * Resolved styles are deduplicated into a pool; nodes hold a u16 index.
 */
#ifndef MUI_STYLE_H
#define MUI_STYLE_H

#include "mui_types.h"
#include "mui_layout.h"

/* ---------------------------------------------------------- typography --- */

typedef enum MuiWeight {
    MUI_WEIGHT_NORMAL = 400,
    MUI_WEIGHT_MEDIUM = 500,
    MUI_WEIGHT_BOLD = 700
} MuiWeight;

typedef enum MuiTextAlign {
    MUI_TEXT_LEFT = 0,
    MUI_TEXT_CENTER,
    MUI_TEXT_RIGHT
} MuiTextAlign;

typedef struct MuiFontStyle {
    uint16_t font;        /* MuiFontId, 0 = default chain */
    float    size;        /* dp */
    float    line_height; /* multiplier, 0 = font default */
    float    tracking;    /* letter spacing, px em fraction */
    uint16_t weight;      /* MuiWeight, also selects variable-font wght axis */
    uint8_t  align;       /* MuiTextAlign */
    uint8_t  italic;
} MuiFontStyle;

/* ------------------------------------------------------------ gradients --- */

typedef enum MuiGradientKind {
    MUI_GRAD_NONE = 0,
    MUI_GRAD_LINEAR          /* radial = phase 2 */
} MuiGradientKind;

#define MUI_MAX_GRAD_STOPS 4

typedef struct MuiGradient {
    uint8_t  kind;              /* MuiGradientKind */
    uint8_t  stop_count;
    uint16_t _pad;
    float    angle;             /* degrees, 0 = left->right */
    MuiColor stop_color[MUI_MAX_GRAD_STOPS];
    float    stop_pos[MUI_MAX_GRAD_STOPS];   /* 0..1 */
} MuiGradient;

/* -------------------------------------------------------------- style --- */

/* Animatable fields (also the transition-mask bits):
 * COLOR (bg/fg/border), OPACITY, PADDING, RADIUS, GAP. */
enum {
    MUI_TRANSITION_COLOR   = 1u << 0,
    MUI_TRANSITION_OPACITY = 1u << 1,
    MUI_TRANSITION_PADDING = 1u << 2,
    MUI_TRANSITION_RADIUS  = 1u << 3,
    MUI_TRANSITION_GAP     = 1u << 4,
    MUI_TRANSITION_ALL     = 0x1Fu
};

typedef struct MuiStyle {
    MuiColor     bg, fg, border_color, shadow_color;
    MuiGradient  gradient;
    float        border_width;
    float        radius[4];            /* tl, tr, br, bl */
    float        shadow_x, shadow_y, shadow_blur, shadow_spread;
    float        opacity;              /* 0..1, animatable */
    float        padding[4];           /* animatable */
    float        gap;                  /* animatable */
    MuiFontStyle type;
    uint16_t     icon;                 /* icon token, 0 = none */
    float        blur;                 /* backdrop blur dp, 0 = off (phase 2) */
    uint16_t     transition_mask;      /* MUI_TRANSITION_* */
    uint16_t     transition_anim;      /* MuiAnimPreset id */
} MuiStyle;

/* ------------------------------------------------------------ states --- */

/* Selector state mask for rules: or of (1u << MUI_STATE_*). MUI_STATE_ALL
 * matches any state including none. */
#define MUI_STATE_ANY 0xFFFFu

typedef struct MuiStyleRule {
    const char *klass;        /* class name or NULL = any */
    uint32_t    state_mask;   /* required state bits */
    uint32_t    state_not;    /* forbidden state bits */
    MuiStyle    style;        /* fields to patch (memset 0 = don't touch) */
    int16_t     specificity;  /* explicit bump; default = popcount(state) */
    uint16_t    _pad;
} MuiStyleRule;

/* ---------------------------------------------------------------- theme --- */

typedef enum MuiToken {
    MUI_T_BG = 0,
    MUI_T_SURFACE,
    MUI_T_SURFACE_VARIANT,
    MUI_T_ON_SURFACE,
    MUI_T_ON_SURFACE_VARIANT,
    MUI_T_PRIMARY,
    MUI_T_ON_PRIMARY,
    MUI_T_PRIMARY_VARIANT,
    MUI_T_SECONDARY,
    MUI_T_ERROR,
    MUI_T_ON_ERROR,
    MUI_T_OUTLINE,
    MUI_T_OUTLINE_SUBTLE,
    MUI_T_SUCCESS,
    MUI_T_WARNING,
    MUI_T_INFO,
    MUI_T_SCHEME_SEED,       /* Material You seed echo */
    MUI_T_COUNT
} MuiToken;

typedef struct MuiTheme {
    MuiColor colors[MUI_T_COUNT];
    float    spacing[6];        /* 4 dp scale: xs sm md lg xl xxl */
    float    radius[4];         /* sm md lg full(=MUI_INF) */
    float    type_scale[6];     /* caption..display */
    float    bp_medium, bp_expanded;   /* breakpoints, dp */
    float    duration_fast, duration_base, duration_slow; /* ms */
    uint16_t ease_default;      /* MuiAnimPreset */
    uint16_t rule_count;
    const MuiStyleRule *rules;  /* borrowed, typically static const */
} MuiTheme;

/* Built-in themes (copied by mui_set_theme; static lifetime not required). */
MuiTheme mui_theme_light(void);
MuiTheme mui_theme_dark(void);

/* Material You-ish tonal palette from a seed (approximation: HSL tonal
 * ramp, documented as such). Fills a theme value; caller may tweak it. */
MuiTheme mui_theme_from_palette(uint32_t seed_argb);

void mui_set_theme(struct MuiCtx *ui, const MuiTheme *theme);

/* ------------------------------------------------------- node styling --- */

/* Inline override: zero-init first, set only the fields you want. */
void mui_style(struct MuiCtx *ui, MuiId id, const MuiStyle *override);

/* Attach a style class (space-separated names allowed). Re-resolves. */
void mui_class(struct MuiCtx *ui, MuiId id, const char *klass);

/* Register extra rules for this ctx (copied; typically static const). */
void mui_add_rules(struct MuiCtx *ui, const MuiStyleRule *rules, uint32_t count);

/* Resolved style of a arranged node (valid pointer until next style pass). */
const MuiStyle *mui_resolved_style(struct MuiCtx *ui, MuiId id);

#endif /* MUI_STYLE_H */
