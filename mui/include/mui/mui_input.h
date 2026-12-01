/* mui_input.h -- events, focus, handlers. Events are produced only by the
 * router (never by the app); the platform backends feed it raw input.
 */
#ifndef MUI_INPUT_H
#define MUI_INPUT_H

#include "mui_types.h"

typedef enum MuiEventType {
    MUI_EVENT_POINTER_DOWN = 0,
    MUI_EVENT_POINTER_UP,
    MUI_EVENT_POINTER_MOVE,
    MUI_EVENT_POINTER_CANCEL,
    MUI_EVENT_HOVER_IN,
    MUI_EVENT_HOVER_OUT,
    MUI_EVENT_KEY_DOWN,
    MUI_EVENT_KEY_UP,
    MUI_EVENT_TEXT,           /* committed UTF-8 (IME commit / char) */
    MUI_EVENT_TEXT_EDITING,   /* IME pre-edit; commit-only backends never send it */
    MUI_EVENT_WHEEL,
    MUI_EVENT_PINCH,
    MUI_EVENT_ROTATE,
    MUI_EVENT_FLING,          /* synthesized: velocity at gesture release */
    MUI_EVENT_FOCUS_IN,
    MUI_EVENT_FOCUS_OUT,
    MUI_EVENT_ACTIVATE,       /* tap/click/enter on a control */
    MUI_EVENT_LONG_PRESS,     /* held past the long-press threshold */
    MUI_EVENT_VALUE_CHANGED,  /* value widget wrote through its pointer */
    MUI_EVENT_RESIZE,
    MUI_EVENT_SUSPEND,
    MUI_EVENT_RESUME,
    MUI_EVENT_QUIT
} MuiEventType;

typedef enum MuiDevice {
    MUI_DEVICE_TOUCH = 0,
    MUI_DEVICE_MOUSE,
    MUI_DEVICE_STYLUS,
    MUI_DEVICE_CONTROLLER
} MuiDevice;

typedef enum MuiKey {
    MUI_KEY_UNKNOWN = 0,
    MUI_KEY_TAB, MUI_KEY_ENTER, MUI_KEY_ESCAPE, MUI_KEY_BACKSPACE,
    MUI_KEY_DELETE, MUI_KEY_LEFT, MUI_KEY_RIGHT, MUI_KEY_UP, MUI_KEY_DOWN,
    MUI_KEY_HOME, MUI_KEY_END, MUI_KEY_PAGE_UP, MUI_KEY_PAGE_DOWN,
    MUI_KEY_A, MUI_KEY_C, MUI_KEY_V, MUI_KEY_X, MUI_KEY_Z,   /* + CTRL combo */
    MUI_KEY_SPACE, MUI_KEY_DPAD_CENTER,
    MUI_KEY_COUNT
} MuiKey;

typedef struct MuiPointer {
    uint32_t id;          /* multitouch pointer index */
    MuiVec2  pos;         /* px, window space */
    MuiVec2  delta;       /* px since previous move */
    MuiVec2  vel;         /* px/s */
    float    pressure;    /* 0..1 (stylus/touch where reported) */
    float    tilt_x, tilt_y;
    uint8_t  device;      /* MuiDevice */
    uint8_t  button;      /* 0 left/touch, 1 right, 2 middle */
    bool     down;
} MuiPointer;

/* Routing phase: capture runs root -> target's parent, bubble runs
 * target -> root. Overlay classes (dialog scrim) inspect MUI_PHASE_CAPTURE. */
enum {
    MUI_PHASE_CAPTURE = 0,
    MUI_PHASE_BUBBLE  = 1
};

typedef struct MuiEvent {
    uint16_t type;        /* MuiEventType */
    uint16_t _pad;
    MuiId    target;      /* routed node (valid in handler calls) */
    MuiId    related;     /* focus/blur counterpart, else NIL */
    uint8_t  phase;       /* MUI_PHASE_* (set by the router) */
    bool     handled;     /* a class returned true: propagation stopped */
    uint16_t _pad2;
    union {
        MuiPointer pointer;
        struct { MuiKey key; uint8_t mods; bool repeat; } key;
        struct { const char *utf8; uint32_t len; } text;      /* borrowed */
        struct { const char *utf8; uint32_t len;
                 int32_t caret, selection; } editing;         /* borrowed */
        struct { MuiVec2 delta; float zoom; } wheel;          /* px + pinch zoom */
        struct { MuiVec2 delta; float angular; float vel; } gesture;
        struct { uint32_t w, h; MuiInsets insets; float scale; } resize;
    };
} MuiEvent;

/* mods bits */
enum {
    MUI_MOD_SHIFT = 1u << 0,
    MUI_MOD_CTRL  = 1u << 1,
    MUI_MOD_ALT   = 1u << 2,
    MUI_MOD_SUPER = 1u << 3
};

/* One handler per node, runs last in dispatch. Return true = handled
 * (stops further app-level processing of this event, not routing). */
typedef bool (*MuiHandlerFn)(struct MuiCtx *ui, MuiId id,
                             const MuiEvent *ev, void *user);

void mui_set_handler(struct MuiCtx *ui, MuiId id, MuiHandlerFn fn, void *user);

/* Class-level event callbacks are fields of MuiWidgetClass (see mui.h). */

/* ------------------------------------------------------------- focus --- */

MuiId  mui_focus(struct MuiCtx *ui);
void   mui_set_focus(struct MuiCtx *ui, MuiId id);
void   mui_focus_next(struct MuiCtx *ui);   /* Tab */
void   mui_focus_prev(struct MuiCtx *ui);

/* Move the keyboard caret / show or hide the IME anchored to a rect in px.
 * Backends without an IME (desktop) no-op the show/hide. */
void mui_set_ime(struct MuiCtx *ui, bool visible, MuiRect caret_px);

/* ------------------------------------------------------------ clipboard --- */

/* Thin forwards over the platform seam; false when unavailable. */
bool mui_clipboard_get(struct MuiCtx *ui, char *buf, uint32_t cap);
bool mui_clipboard_set(struct MuiCtx *ui, const char *text);

/* --------------------------------------------------------- injections --- */

/* Test/accessibility entry: push a synthetic event through the normal
 * router (capture/bubble/gestures). Used by headless tests and, later, the
 * TalkBack bridge. */
void mui_inject(struct MuiCtx *ui, const MuiEvent *ev);

#endif /* MUI_INPUT_H */
