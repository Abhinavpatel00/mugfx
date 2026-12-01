/* mui_kit.h -- High-level instrument & dashboard composite widgets for mui.
 *
 * Included automatically by <mui/mui.h>. All widgets store compact state
 * inside MUI_DATA_STRIDE bytes, trigger zero per-frame heap allocations, and
 * invalidate only themselves when updated via *_set().
 */
#ifndef MUI_KIT_H
#define MUI_KIT_H

#include "mui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------- layout & surfaces --- */

typedef struct MuiCardDesc {
    float    pad_dp;
    float    gap_dp;
    float    radius_dp;
    float    border_w;
    MuiColor bg;           /* 0 = theme MUI_T_SURFACE */
    MuiColor border_color; /* 0 = theme MUI_T_OUTLINE */
    MuiColor shadow_color; /* 0 = auto subtle light-mode shadow */
    float    shadow_blur;
    float    shadow_y;
} MuiCardDesc;

MuiId mui_styled_label(MuiCtx *ui, MuiId parent, const char *utf8,
                       float size_dp, uint16_t weight, MuiColor fg, uint8_t align);

MuiId mui_card(MuiCtx *ui, MuiId parent, float pad_dp, float gap_dp, float radius_dp);
MuiId mui_card_ex(MuiCtx *ui, MuiId parent, const MuiCardDesc *desc);

MuiId mui_section_header(MuiCtx *ui, MuiId parent, const char *title, const char *badge);
MuiId mui_pill(MuiCtx *ui, MuiId parent, const char *text, MuiColor bg, MuiColor fg,
               MuiId *out_label);

/* ---------------------------------------------------------- vector icons --- */

typedef enum MuiIconKind {
    MUI_ICON_OVERVIEW = 0,
    MUI_ICON_POWER,
    MUI_ICON_THERMAL,
    MUI_ICON_MEMORY,
    MUI_ICON_DIAG,
    MUI_ICON_SUN,
    MUI_ICON_MOON,
    MUI_ICON_CHEVRON,
    MUI_ICON_ALERT,
    MUI_ICON_CHECK
} MuiIconKind;

MuiId mui_icon(MuiCtx *ui, MuiId parent, MuiIconKind kind,
               MuiColor color, MuiColor bg_hint);
void  mui_icon_set(MuiCtx *ui, MuiId id, MuiIconKind kind,
                   MuiColor color, MuiColor bg_hint);

/* ------------------------------------------------ live pulse & indicators --- */

MuiId mui_pulse_dot(MuiCtx *ui, MuiId parent, MuiColor color, float phase_rad);
void  mui_pulse_dot_set(MuiCtx *ui, MuiId id, MuiColor color, float phase_rad);

/* ----------------------------------------------------- gauges & meter bars --- */

MuiId mui_gauge(MuiCtx *ui, MuiId parent, float value01,
                const char *val, const char *sub, MuiColor arc_color);
void  mui_gauge_set(MuiCtx *ui, MuiId id, float value01,
                    const char *val, const char *sub, MuiColor arc_color);

MuiId mui_hbar(MuiCtx *ui, MuiId parent, float value01,
               MuiColor fill, MuiColor track);
void  mui_hbar_set(MuiCtx *ui, MuiId id, float value01, MuiColor fill);

typedef struct MuiSegSpec {
    float    frac;
    MuiColor color;
} MuiSegSpec;

MuiId mui_segmented_bar(MuiCtx *ui, MuiId parent, uint32_t count,
                        const MuiSegSpec *segs, MuiColor track);
void  mui_segmented_bar_set(MuiCtx *ui, MuiId id, uint32_t count,
                            const MuiSegSpec *segs);

/* ---------------------------------------------------- scrolling area chart --- */

typedef struct MuiChartDesc {
    const float *s0;
    const float *s1;
    uint32_t     count;
    float        y_min;
    float        y_max;
    MuiColor     c0;
    MuiColor     c1;
    MuiColor     grid;     /* 0 = theme MUI_T_OUTLINE_SUBTLE */
    MuiColor     text_dim; /* 0 = theme MUI_T_ON_SURFACE_VARIANT */
    MuiColor     dot_bg;   /* 0 = theme MUI_T_SURFACE */
    bool         dual;
    bool         smooth_s1;
    bool         fill_s0;
    bool         show_dot;
    const char  *y_top;
    const char  *y_mid;
    const char  *y_bot;
    const char  *x_left;
    const char  *x_right;
} MuiChartDesc;

MuiId mui_chart(MuiCtx *ui, MuiId parent, const MuiChartDesc *desc);
void  mui_chart_set(MuiCtx *ui, MuiId id, const MuiChartDesc *desc);

/* ----------------------------------------------------- vertical column bar --- */

typedef struct MuiBarGridItem {
    float    ratio01;
    MuiColor color;
    char     top[10];
    char     bot[8];
} MuiBarGridItem;

MuiId mui_bar_grid(MuiCtx *ui, MuiId parent, const MuiBarGridItem *items,
                   uint32_t count, MuiColor track, MuiColor label_color);
void  mui_bar_grid_set(MuiCtx *ui, MuiId id, const MuiBarGridItem *items,
                       uint32_t count);

#ifdef __cplusplus
}
#endif

#endif /* MUI_KIT_H */
