/* mui_anim.h -- springs, easings, implicit transitions, timelines.
 *
 * Animations are mutators with timing: they write style/layout fields and
 * set the same dirty bits the direct setters do. No separate scene graph.
 */
#ifndef MUI_ANIM_H
#define MUI_ANIM_H

#include "mui_types.h"

typedef uint16_t MuiAnimPreset;

/* Presets map onto mu_lib's mu_easing.h; springs are integrated in mui. */
enum {
    MUI_EASE_LINEAR = 0,
    MUI_EASE_OUT_CUBIC,
    MUI_EASE_IN_OUT_CUBIC,
    MUI_EASE_OUT_QUINT,
    MUI_EASE_OUT_BACK,
    MUI_SPRING_SOFT,
    MUI_SPRING_BOUNCY,
    MUI_SPRING_CRITICALLY_DAMPED,
    MUI_PRESET_COUNT
};

typedef enum MuiAnimProp {
    MUI_PROP_OPACITY = 0,
    MUI_PROP_BG_COLOR,        /* packed color in float bits */
    MUI_PROP_FG_COLOR,
    MUI_PROP_BORDER_COLOR,
    MUI_PROP_PADDING,         /* all four, uniform */
    MUI_PROP_RADIUS,
    MUI_PROP_GAP,
    MUI_PROP_WIDTH,
    MUI_PROP_HEIGHT,
    MUI_PROP_SCROLL_X,
    MUI_PROP_SCROLL_Y,
    MUI_PROP_COUNT
} MuiAnimProp;

typedef struct MuiAnimParams {
    MuiAnimPreset preset;     /* MUI_EASE_* / MUI_SPRING_* */
    float    duration;        /* seconds (easings; 0 = preset default) */
    float    stiffness;       /* springs, 0 = preset default */
    float    damping;
    float    delay;           /* seconds before start */
    uint16_t flags;
    uint16_t _pad;
} MuiAnimParams;

#define MUI_ANIM_DEFAULT ((MuiAnimParams){ .preset = MUI_SPRING_CRITICALLY_DAMPED })

/* One-shot explicit animation. Retargets any active anim on (node, prop)
 * from its current value and velocity -- interruptible by construction. */
void mui_animate(struct MuiCtx *ui, MuiId id, MuiAnimProp prop,
                 float to, const MuiAnimParams *params);

/* Stop one animation (prop) or all on a node (MUI_PROP_COUNT). Instantly
 * leaves the current value in place. */
void mui_anim_stop(struct MuiCtx *ui, MuiId id, MuiAnimProp prop);

/* Implicit animation: from now on, setter and style changes touching `mask`
 * (MUI_TRANSITION_*) tween instead of snapping. preset selects the curve. */
void mui_style_transition(struct MuiCtx *ui, MuiId id, uint16_t mask,
                          MuiAnimPreset preset);

/* ------------------------------------------------------------ timeline --- */

typedef struct MuiTimelineEntry {
    MuiId        node;
    uint16_t     prop;        /* MuiAnimProp */
    MuiAnimPreset preset;
    float        delay;       /* seconds from timeline start */
    float        duration;
    float        to;
} MuiTimelineEntry;

typedef uint16_t MuiTimelineId;
#define MUI_TIMELINE_NIL ((MuiTimelineId)0xFFFF)

/* Plays a group of entries as one interruptible unit. `entries` is copied.
 * Returns a handle for pause/seek/stop. */
MuiTimelineId mui_timeline_play(struct MuiCtx *ui,
                                const MuiTimelineEntry *entries, uint32_t count);
void mui_timeline_pause(struct MuiCtx *ui, MuiTimelineId id);
void mui_timeline_resume(struct MuiCtx *ui, MuiTimelineId id);
void mui_timeline_seek(struct MuiCtx *ui, MuiTimelineId id, float t);
void mui_timeline_stop(struct MuiCtx *ui, MuiTimelineId id);

/* Gesture-driven decay: scroll views call this internally on fling.
 * Exposed for custom widgets (canvas zoom momentum etc.). */
void mui_fling(struct MuiCtx *ui, MuiId id, MuiAnimProp prop,
               float velocity, float friction);

#endif /* MUI_ANIM_H */
