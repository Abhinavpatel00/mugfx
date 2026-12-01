/* mui_glfw.c -- desktop platform backend (X11 / Wayland / Win32 via GLFW).
 *
 * Produces MuiEvent values with px coordinates in window space (no dp
 * conversion here -- the layout engine owns scaling). The VkSurfaceKHR
 * comes from glfwCreateWindowSurface against gpu_raw_instance(); the app
 * hands it to gpu_set_surface(), because vk_mobile does not own the window.
 *
 * The window is owned by the app; shutdown() is a no-op by design.
 */
/* mui_platform.h first: it pulls in vulkan_core.h, which is what makes
 * glfw3.h declare glfwCreateWindowSurface (guarded on VK_VERSION_1_0). */
#include "mui/mui_platform.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include "mui/mui_input.h"

#include <stdlib.h>
#include <string.h>

#define QCAP 256

typedef struct GlfwState {
    GLFWwindow *win;
    MuiEvent    q[QCAP];
    uint32_t    head, tail;
    float       scale;
    bool        has_surface;
} GlfwState;

/* ------------------------------------------------------------ queueing --- */

static void push(GlfwState *s, MuiEvent ev) {
    uint32_t next = (s->head + 1) % QCAP;
    if (next == s->tail) return;          /* drop on overflow, never block */
    s->q[s->head] = ev;
    s->head = next;
}

static MuiEvent base(GlfwState *s, MuiEventType type) {
    MuiEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = (uint16_t)type;
    (void)s;
    return ev;
}

/* Encode a Unicode code point as UTF-8 into buf (must hold 5 bytes). */
static uint32_t utf8_enc(uint32_t cp, char buf[5]) {
    if (cp < 0x80) { buf[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        buf[0] = (char)(0xC0 | (cp >> 6));
        buf[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        buf[0] = (char)(0xE0 | (cp >> 12));
        buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    buf[0] = (char)(0xF0 | (cp >> 18));
    buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* ------------------------------------------------------------ callbacks --- */

static void cb_fb(GLFWwindow *w, int pw, int ph) {
    GlfwState *s = glfwGetWindowUserPointer(w);
    MuiEvent ev = base(s, MUI_EVENT_RESIZE);
    ev.resize.w = (uint32_t)pw;
    ev.resize.h = (uint32_t)ph;
    ev.resize.scale = s->scale;
    memset(&ev.resize.insets, 0, sizeof ev.resize.insets);
    push(s, ev);
}

static void cb_scale(GLFWwindow *w, float sx, float sy) {
    GlfwState *s = glfwGetWindowUserPointer(w);
    (void)sy;
    s->scale = sx;
    MuiEvent ev = base(s, MUI_EVENT_RESIZE);
    int pw = 0, ph = 0;
    glfwGetFramebufferSize(w, &pw, &ph);
    ev.resize.w = (uint32_t)pw;
    ev.resize.h = (uint32_t)ph;
    ev.resize.scale = s->scale;
    push(s, ev);
}

static void cb_cursor(GLFWwindow *w, double x, double y) {
    GlfwState *s = glfwGetWindowUserPointer(w);
    MuiEvent ev = base(s, MUI_EVENT_POINTER_MOVE);
    ev.pointer.id = 0;
    ev.pointer.device = MUI_DEVICE_MOUSE;
    ev.pointer.pos.x = (float)x;
    ev.pointer.pos.y = (float)y;
    push(s, ev);
}

static void cb_button(GLFWwindow *w, int button, int action, int mods) {
    GlfwState *s = glfwGetWindowUserPointer(w);
    (void)mods;
    double x = 0, y = 0;
    glfwGetCursorPos(w, &x, &y);
    MuiEvent ev = base(s, action == GLFW_PRESS ? MUI_EVENT_POINTER_DOWN
                                               : MUI_EVENT_POINTER_UP);
    ev.pointer.id = 0;
    ev.pointer.device = MUI_DEVICE_MOUSE;
    ev.pointer.button = (uint8_t)(button == GLFW_MOUSE_BUTTON_RIGHT ? 1 :
                                  button == GLFW_MOUSE_BUTTON_MIDDLE ? 2 : 0);
    ev.pointer.down = action == GLFW_PRESS;
    ev.pointer.pos.x = (float)x;
    ev.pointer.pos.y = (float)y;
    push(s, ev);
}

static void cb_scroll(GLFWwindow *w, double dx, double dy) {
    GlfwState *s = glfwGetWindowUserPointer(w);
    MuiEvent ev = base(s, MUI_EVENT_WHEEL);
    ev.wheel.delta.x = (float)dx * 40.0f;
    ev.wheel.delta.y = (float)dy * 40.0f;
    push(s, ev);
}

static MuiKey map_key(int key) {
    switch (key) {
    case GLFW_KEY_TAB: return MUI_KEY_TAB;
    case GLFW_KEY_ENTER: return MUI_KEY_ENTER;
    case GLFW_KEY_ESCAPE: return MUI_KEY_ESCAPE;
    case GLFW_KEY_BACKSPACE: return MUI_KEY_BACKSPACE;
    case GLFW_KEY_DELETE: return MUI_KEY_DELETE;
    case GLFW_KEY_LEFT: return MUI_KEY_LEFT;
    case GLFW_KEY_RIGHT: return MUI_KEY_RIGHT;
    case GLFW_KEY_UP: return MUI_KEY_UP;
    case GLFW_KEY_DOWN: return MUI_KEY_DOWN;
    case GLFW_KEY_HOME: return MUI_KEY_HOME;
    case GLFW_KEY_END: return MUI_KEY_END;
    case GLFW_KEY_PAGE_UP: return MUI_KEY_PAGE_UP;
    case GLFW_KEY_PAGE_DOWN: return MUI_KEY_PAGE_DOWN;
    case GLFW_KEY_SPACE: return MUI_KEY_SPACE;
    default: return MUI_KEY_UNKNOWN;
    }
}

static void cb_key(GLFWwindow *w, int key, int scancode, int action, int mods) {
    GlfwState *s = glfwGetWindowUserPointer(w);
    (void)scancode;
    if (key == GLFW_KEY_UNKNOWN) return;
    MuiEvent ev = base(s, action == GLFW_PRESS ? MUI_EVENT_KEY_DOWN :
                        action == GLFW_RELEASE ? MUI_EVENT_KEY_UP :
                        MUI_EVENT_KEY_DOWN);
    ev.key.key = map_key(key);
    ev.key.mods = (uint8_t)(((mods & GLFW_MOD_SHIFT) ? MUI_MOD_SHIFT : 0) |
                            ((mods & GLFW_MOD_CONTROL) ? MUI_MOD_CTRL : 0) |
                            ((mods & GLFW_MOD_ALT) ? MUI_MOD_ALT : 0) |
                            ((mods & GLFW_MOD_SUPER) ? MUI_MOD_SUPER : 0));
    ev.key.repeat = action == GLFW_REPEAT;
    push(s, ev);
}

/* UTF-8 text events carry inline storage: the router copies them into the
 * event ring during mui_event_push, so this queue slot may be reused. */
static void cb_char(GLFWwindow *w, unsigned int cp) {
    GlfwState *s = glfwGetWindowUserPointer(w);
    if (cp < 32 || cp == 127) return;
    MuiEvent ev = base(s, MUI_EVENT_TEXT);
    static _Thread_local char buf[QCAP][8];
    static _Thread_local uint32_t slot;
    char *dst = buf[slot++ % QCAP];
    ev.text.utf8 = dst;
    ev.text.len = utf8_enc(cp, dst);
    push(s, ev);
}

static void cb_close(GLFWwindow *w) {
    GlfwState *s = glfwGetWindowUserPointer(w);
    push(s, base(s, MUI_EVENT_QUIT));
}

static void cb_focus(GLFWwindow *w, int focused) {
    GlfwState *s = glfwGetWindowUserPointer(w);
    if (!focused) {
        /* synthesize pointer-up so held buttons do not stick */
        double x = 0, y = 0;
        glfwGetCursorPos(w, &x, &y);
        MuiEvent ev = base(s, MUI_EVENT_POINTER_UP);
        ev.pointer.device = MUI_DEVICE_MOUSE;
        ev.pointer.pos.x = (float)x;
        ev.pointer.pos.y = (float)y;
        push(s, ev);
    }
}

/* ------------------------------------------------------------- seam ----- */

static uint32_t p_poll(void *user, MuiEvent *out, uint32_t cap) {
    GlfwState *s = user;
    glfwPollEvents();
    uint32_t n = 0;
    while (n < cap && s->tail != s->head) {
        out[n++] = s->q[s->tail];
        s->tail = (s->tail + 1) % QCAP;
    }
    return n;
}

static VkSurfaceKHR p_surface(void *user, VkInstance inst) {
    GlfwState *s = user;
    VkSurfaceKHR surf = VK_NULL_HANDLE;
    if (glfwCreateWindowSurface(inst, s->win, NULL, &surf) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    s->has_surface = true;
    return surf;
}

static void p_size(void *user, uint32_t *w, uint32_t *h) {
    GlfwState *s = user;
    int pw = 0, ph = 0;
    glfwGetFramebufferSize(s->win, &pw, &ph);
    *w = (uint32_t)pw;
    *h = (uint32_t)ph;
}

static float p_scale(void *user) { return ((GlfwState *)user)->scale; }

static MuiInsets p_insets(void *user) {
    (void)user;
    MuiInsets z = {0, 0, 0, 0};
    return z;                       /* desktop has no cutouts */
}

static void p_text_input(void *user, bool visible, MuiRect caret) {
    (void)user; (void)visible; (void)caret;
    /* Desktop: IME shows per system policy; no software keyboard to raise. */
}

static bool p_clip_get(void *user, char *buf, uint32_t cap) {
    GlfwState *s = user;
    const char *text = glfwGetClipboardString(s->win);
    if (!text || cap == 0) return false;
    strncpy(buf, text, cap - 1);
    buf[cap - 1] = '\0';
    return true;
}

static bool p_clip_set(void *user, const char *text) {
    GlfwState *s = user;
    glfwSetClipboardString(s->win, text);
    return true;
}

static double p_time(void *user) {
    (void)user;
    return glfwGetTime();
}

static void p_shutdown(void *user) {
    /* The app owns the window; nothing to release here. */
    (void)user;
}

static const char *p_data_dir(void *user) {
    (void)user;
    return getenv("HOME");
}

static bool p_haptic(void *user, int kind) {
    (void)user; (void)kind;
    return false;
}

static bool p_open_settings(void *user, const char *action, const char *pkg) {
    (void)user; (void)action; (void)pkg;
    return false;
}

MuiPlatform mui_platform_glfw(GLFWwindow *window) {
    static GlfwState s;
    memset(&s, 0, sizeof s);
    s.win = window;
    s.scale = 1.0f;

    float sx = 1.0f, sy = 1.0f;
    glfwGetWindowContentScale(window, &sx, &sy);
    s.scale = sx;

    glfwSetWindowUserPointer(window, &s);
    glfwSetFramebufferSizeCallback(window, cb_fb);
    glfwSetWindowContentScaleCallback(window, cb_scale);
    glfwSetCursorPosCallback(window, cb_cursor);
    glfwSetMouseButtonCallback(window, cb_button);
    glfwSetScrollCallback(window, cb_scroll);
    glfwSetKeyCallback(window, cb_key);
    glfwSetCharCallback(window, cb_char);
    glfwSetWindowCloseCallback(window, cb_close);
    glfwSetWindowFocusCallback(window, cb_focus);

    /* one synthetic resize so the first frame has a size */
    MuiEvent ev = base(&s, MUI_EVENT_RESIZE);
    int pw = 0, ph = 0;
    glfwGetFramebufferSize(window, &pw, &ph);
    ev.resize.w = (uint32_t)pw;
    ev.resize.h = (uint32_t)ph;
    ev.resize.scale = s.scale;
    push(&s, ev);

    return (MuiPlatform){
        .user = &s,
        .poll = p_poll,
        .surface = p_surface,
        .drawable_size = p_size,
        .scale = p_scale,
        .insets = p_insets,
        .text_input = p_text_input,
        .clipboard_get = p_clip_get,
        .clipboard_set = p_clip_set,
        .time = p_time,
        .shutdown = p_shutdown,
        .data_dir = p_data_dir,
        .haptic = p_haptic,
        .open_settings = p_open_settings,
    };
}
