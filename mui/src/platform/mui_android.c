/* mui_android.c -- Android NativeActivity platform backend (Option B: no
 * SDL3, no app dex, hasCode=false packaging preserved).
 *
 * The event loop is the standard vk_mobile NativeActivity loop, factored
 * behind the MuiPlatform seam:
 *   APP_CMD_INIT_WINDOW        -> MUI_EVENT_RESIZE (surface appears)
 *   APP_CMD_TERM_WINDOW        -> MUI_EVENT_SUSPEND (gpu_suspend + destroy)
 *   APP_CMD_CONFIG_CHANGED /
 *     WINDOW_REDRAW_NEEDED     -> MUI_EVENT_RESIZE (gpu_resize)
 *   AInputEvent touch/key      -> normalized MuiEvent
 *
 * Known v1 limits (DESIGN.md 0.3): IME text arrives as committed key-event
 * unicode (no inline composition); clipboard and insets go through raw JNI
 * into framework classes (no app dex required). ANativeActivity_showSoftInput
 * raises the keyboard for focused text fields.
 */
#ifdef __ANDROID__

#include <android_native_app_glue.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/configuration.h>
#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan_android.h>

#include <jni.h>
#include <stdio.h>
#include <time.h>

#include "mui/mui_input.h"
#include "mui/mui_platform.h"

#include <string.h>

#define QCAP 256

typedef struct AndroidState {
    struct android_app *app;
    MuiEvent q[QCAP];
    uint32_t head, tail;
    float scale;
    uint32_t w, h;
    MuiInsets insets;
    uint8_t insets_resync;
    bool suspended;
    JavaVM *vm;
} AndroidState;

/* ------------------------------------------------------------ queueing --- */

static void push(AndroidState *s, MuiEvent ev) {
    uint32_t next = (s->head + 1) % QCAP;
    if (next == s->tail) return;
    s->q[s->head] = ev;
    s->head = next;
}

static MuiEvent base(AndroidState *s, MuiEventType type) {
    MuiEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = (uint16_t)type;
    (void)s;
    return ev;
}

static void push_resize(AndroidState *s) {
    MuiEvent ev = base(s, MUI_EVENT_RESIZE);
    ev.resize.w = s->w;
    ev.resize.h = s->h;
    ev.resize.scale = s->scale;
    ev.resize.insets = s->insets;
    push(s, ev);
}

static uint32_t utf8_enc(uint32_t cp, char buf[4]) {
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

/* ----------------------------------------------------------- lifecycle --- */

static void jni_insets(AndroidState *s);

static void handle_cmd(struct android_app *app, int32_t cmd) {
    AndroidState *s = app->userData;
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        if (!app->window) break;
        s->w = (uint32_t)ANativeWindow_getWidth(app->window);
        s->h = (uint32_t)ANativeWindow_getHeight(app->window);
        s->suspended = false;
        s->insets_resync = 20;
        jni_insets(s);
        push_resize(s);
        break;
    case APP_CMD_TERM_WINDOW:
        s->suspended = true;
        push(s, base(s, MUI_EVENT_SUSPEND));
        break;
    case APP_CMD_CONFIG_CHANGED:
    case APP_CMD_WINDOW_REDRAW_NEEDED:
        if (app->window) {
            s->w = (uint32_t)ANativeWindow_getWidth(app->window);
            s->h = (uint32_t)ANativeWindow_getHeight(app->window);
            s->insets_resync = 20;
            jni_insets(s);
            push_resize(s);
        }
        break;
    case APP_CMD_GAINED_FOCUS:
        s->insets_resync = 20;
        push(s, base(s, MUI_EVENT_RESUME));
        break;
    case APP_CMD_LOST_FOCUS:
    default:
        break;
    }
}

/* --------------------------------------------------------------- input --- */

static MuiKey map_keycode(int32_t code) {
    switch (code) {
    case AKEYCODE_TAB: return MUI_KEY_TAB;
    case AKEYCODE_ENTER:
    case AKEYCODE_NUMPAD_ENTER: return MUI_KEY_ENTER;
    case AKEYCODE_BACK: return MUI_KEY_ESCAPE;
    case AKEYCODE_DEL: return MUI_KEY_BACKSPACE;
    case AKEYCODE_FORWARD_DEL: return MUI_KEY_DELETE;
    case AKEYCODE_DPAD_LEFT: return MUI_KEY_LEFT;
    case AKEYCODE_DPAD_RIGHT: return MUI_KEY_RIGHT;
    case AKEYCODE_DPAD_UP: return MUI_KEY_UP;
    case AKEYCODE_DPAD_DOWN: return MUI_KEY_DOWN;
    case AKEYCODE_MOVE_HOME: return MUI_KEY_HOME;
    case AKEYCODE_MOVE_END: return MUI_KEY_END;
    case AKEYCODE_PAGE_UP: return MUI_KEY_PAGE_UP;
    case AKEYCODE_PAGE_DOWN: return MUI_KEY_PAGE_DOWN;
    case AKEYCODE_SPACE: return MUI_KEY_SPACE;
    default: return MUI_KEY_UNKNOWN;
    }
}

/* The NDK key-event API carries no unicode code point (AKeyEvent_getUnicodeChar
 * does not exist there -- that is the Java KeyEvent method). ASCII input is
 * derived from the keycode instead; IME commits stay a v2 JNI item. */
static int32_t ascii_of(int32_t code) {
    if (code >= AKEYCODE_A && code <= AKEYCODE_Z) return 'a' + (code - AKEYCODE_A);
    if (code >= AKEYCODE_0 && code <= AKEYCODE_9) return '0' + (code - AKEYCODE_0);
    switch (code) {
    case AKEYCODE_SPACE:  return ' ';
    case AKEYCODE_PERIOD: return '.';
    case AKEYCODE_COMMA:  return ',';
    case AKEYCODE_MINUS:  return '-';
    case AKEYCODE_SLASH:  return '/';
    case AKEYCODE_GRAVE:  return '`';
    case AKEYCODE_APOSTROPHE: return '\'';
    default: return 0;
    }
}

static int32_t handle_key(AndroidState *s, AInputEvent *ev) {
    int32_t action = AKeyEvent_getAction(ev);
    if (action != AKEY_EVENT_ACTION_DOWN && action != AKEY_EVENT_ACTION_UP)
        return 0;

    int32_t code = AKeyEvent_getKeyCode(ev);
    if (code == AKEYCODE_VOLUME_UP || code == AKEYCODE_VOLUME_DOWN ||
        code == AKEYCODE_VOLUME_MUTE || code == AKEYCODE_POWER ||
        code == AKEYCODE_CAMERA || code == AKEYCODE_HEADSETHOOK)
        return 0;

    MuiKey mk = map_keycode(code);
    int32_t ch = (mk == MUI_KEY_UNKNOWN) ? ascii_of(code) : 0;
    if (mk == MUI_KEY_UNKNOWN && ch == 0) return 0;
    if (code == AKEYCODE_BACK) return 0;

    MuiEvent out = base(s, action == AKEY_EVENT_ACTION_DOWN
                               ? MUI_EVENT_KEY_DOWN : MUI_EVENT_KEY_UP);
    out.key.key = mk;
    out.key.repeat = (AKeyEvent_getFlags(ev) & AKEY_EVENT_FLAG_LONG_PRESS) != 0;
    push(s, out);

    /* Printable keys become TEXT events (commit-only path, DESIGN 0.3). */
    if (action == AKEY_EVENT_ACTION_DOWN && out.key.key == MUI_KEY_UNKNOWN) {
        if (ch > 31 && ch != 127) {
            static _Thread_local char buf[QCAP][4];
            static _Thread_local uint32_t slot;
            char *dst = buf[slot++ % QCAP];
            MuiEvent txt = base(s, MUI_EVENT_TEXT);
            txt.text.utf8 = dst;
            txt.text.len = utf8_enc((uint32_t)ch, dst);
            push(s, txt);
        }
    }
    return 1;
}

static int32_t handle_motion(AndroidState *s, AInputEvent *ev) {
    int32_t action = AMotionEvent_getAction(ev) & AMOTION_EVENT_ACTION_MASK;
    uint32_t count = AMotionEvent_getPointerCount(ev);
    uint32_t idx = (AMotionEvent_getAction(ev) &
                    AMOTION_EVENT_ACTION_POINTER_INDEX_MASK)
                   >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;

    MuiEventType type;
    uint32_t use = idx;
    switch (action) {
    case AMOTION_EVENT_ACTION_DOWN:
    case AMOTION_EVENT_ACTION_POINTER_DOWN: type = MUI_EVENT_POINTER_DOWN; break;
    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_POINTER_UP:   type = MUI_EVENT_POINTER_UP;   break;
    case AMOTION_EVENT_ACTION_CANCEL:       type = MUI_EVENT_POINTER_CANCEL; break;
    case AMOTION_EVENT_ACTION_MOVE:         type = MUI_EVENT_POINTER_MOVE; use = 0; break;
    default: return 1;
    }

    /* MOVE: one event per pointer so multitouch drags stay independent */
    uint32_t first = type == MUI_EVENT_POINTER_MOVE ? 0 : use;
    uint32_t last  = type == MUI_EVENT_POINTER_MOVE ? count : use + 1;
    for (uint32_t i = first; i < last && i < count; ++i) {
        MuiEvent out = base(s, type);
        out.pointer.id = AMotionEvent_getPointerId(ev, i);
        out.pointer.pos.x = AMotionEvent_getX(ev, i);
        out.pointer.pos.y = AMotionEvent_getY(ev, i);
        out.pointer.pressure = AMotionEvent_getPressure(ev, i);
        int32_t tool = AMotionEvent_getToolType(ev, i);
        out.pointer.device = tool == AMOTION_EVENT_TOOL_TYPE_STYLUS
                                 ? MUI_DEVICE_STYLUS
                                 : tool == AMOTION_EVENT_TOOL_TYPE_MOUSE
                                       ? MUI_DEVICE_MOUSE
                                       : MUI_DEVICE_TOUCH;
        out.pointer.down = type == MUI_EVENT_POINTER_DOWN ||
                           type == MUI_EVENT_POINTER_MOVE;
        push(s, out);
    }
    return 1;
}

static int32_t handle_input(struct android_app *app, AInputEvent *ev) {
    AndroidState *s = app->userData;
    int32_t type = AInputEvent_getType(ev);
    if (type == AINPUT_EVENT_TYPE_KEY) return handle_key(s, ev);
    if (type == AINPUT_EVENT_TYPE_MOTION) return handle_motion(s, ev);
    return 0;
}

/* ----------------------------------------------------------------- JNI --- */

static JNIEnv *jni(AndroidState *s) {
    JNIEnv *env = NULL;
    JavaVM *vm = s->vm;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) == JNI_OK)
        return env;
    if ((*vm)->AttachCurrentThread(vm, &env, NULL) == JNI_OK)
        return env;
    return NULL;                    /* logged once by the caller of callers */
}

static void jni_insets(AndroidState *s) {
    JNIEnv *env = jni(s);
    if (!env) return;
    if ((*env)->PushLocalFrame(env, 16) != JNI_OK) return;
    jobject activity = s->app->activity->clazz;

    jclass cls = (*env)->GetObjectClass(env, activity);
    jmethodID get_window = (*env)->GetMethodID(env, cls, "getWindow",
                                               "()Landroid/view/Window;");
    if (!get_window) { (*env)->ExceptionClear(env); (*env)->PopLocalFrame(env, NULL); return; }
    jobject window = (*env)->CallObjectMethod(env, activity, get_window);

    jclass wcls = (*env)->GetObjectClass(env, window);
    jmethodID get_decor = (*env)->GetMethodID(env, wcls, "getDecorView",
                                              "()Landroid/view/View;");
    jobject decor = (*env)->CallObjectMethod(env, window, get_decor);

    jclass vcls = (*env)->GetObjectClass(env, decor);
    jmethodID get_rwi = (*env)->GetMethodID(env, vcls, "getRootWindowInsets",
                                            "()Landroid/view/WindowInsets;");
    jobject insets_obj = (*env)->CallObjectMethod(env, decor, get_rwi);
    if (!insets_obj) { (*env)->ExceptionClear(env); (*env)->PopLocalFrame(env, NULL); return; }

    jclass icls = (*env)->FindClass(env, "android/view/WindowInsets");
    /* The inset-type constants are static methods on WindowInsets$Type, not on
     * WindowInsets. A failed GetStaticMethodID aborts the whole process when
     * an exception is pending, so every lookup is checked and cleared. */
    jclass tcls = (*env)->FindClass(env, "android/view/WindowInsets$Type");
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    jmethodID type_cut = tcls ? (*env)->GetStaticMethodID(env, tcls, "displayCutout", "()I") : NULL;
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    jmethodID type_nav = tcls ? (*env)->GetStaticMethodID(env, tcls, "navigationBars", "()I") : NULL;
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    jmethodID type_status = tcls ? (*env)->GetStaticMethodID(env, tcls, "statusBars", "()I") : NULL;
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (!icls || !tcls || !type_cut || !type_nav || !type_status) {
        (*env)->PopLocalFrame(env, NULL);
        return;
    }
    int types = (*env)->CallStaticIntMethod(env, tcls, type_cut) |
                (*env)->CallStaticIntMethod(env, tcls, type_nav) |
                (*env)->CallStaticIntMethod(env, tcls, type_status);

    jmethodID get_insets = (*env)->GetMethodID(env, icls, "getInsets", "(I)Landroid/graphics/Insets;");
    if (!get_insets) { (*env)->ExceptionClear(env); (*env)->PopLocalFrame(env, NULL); return; }
    jobject in = (*env)->CallObjectMethod(env, insets_obj, get_insets, types);
    if (!in) { (*env)->ExceptionClear(env); (*env)->PopLocalFrame(env, NULL); return; }

    jclass insets_cls = (*env)->GetObjectClass(env, in);
    jfieldID f_l = (*env)->GetFieldID(env, insets_cls, "left", "I");
    jfieldID f_t = (*env)->GetFieldID(env, insets_cls, "top", "I");
    jfieldID f_r = (*env)->GetFieldID(env, insets_cls, "right", "I");
    jfieldID f_b = (*env)->GetFieldID(env, insets_cls, "bottom", "I");
    if (f_l && f_t && f_r && f_b) {
        s->insets.left   = (float)(*env)->GetIntField(env, in, f_l);
        s->insets.top    = (float)(*env)->GetIntField(env, in, f_t);
        s->insets.right  = (float)(*env)->GetIntField(env, in, f_r);
        s->insets.bottom = (float)(*env)->GetIntField(env, in, f_b);
    }
    (*env)->ExceptionClear(env);
    (*env)->PopLocalFrame(env, NULL);
}

static bool jni_clip_set(AndroidState *s, const char *text) {
    JNIEnv *env = jni(s);
    if (!env) return false;
    jobject activity = s->app->activity->clazz;
    jclass cls = (*env)->GetObjectClass(env, activity);
    jmethodID get_service = (*env)->GetMethodID(env, cls, "getSystemService",
                                                "(Ljava/lang/String;)Ljava/lang/Object;");
    if (!get_service) { (*env)->ExceptionClear(env); return false; }
    jstring name = (*env)->NewStringUTF(env, "clipboard");
    jobject cm = (*env)->CallObjectMethod(env, activity, get_service, name);
    if (!cm) { (*env)->ExceptionClear(env); return false; }

    jclass cmcls = (*env)->GetObjectClass(env, cm);
    jmethodID set_text = (*env)->GetMethodID(env, cmcls, "setText",
                                             "(Ljava/lang/CharSequence;)V");
    if (!set_text) { (*env)->ExceptionClear(env); return false; }
    jstring jtext = (*env)->NewStringUTF(env, text);
    (*env)->CallVoidMethod(env, cm, set_text, jtext);
    (*env)->DeleteLocalRef(env, jtext);
    (*env)->DeleteLocalRef(env, name);
    bool ok = (*env)->ExceptionCheck(env) == 0;
    (*env)->ExceptionClear(env);
    return ok;
}

static bool jni_clip_get(AndroidState *s, char *buf, uint32_t cap) {
    JNIEnv *env = jni(s);
    if (!env || cap == 0) return false;
    jobject activity = s->app->activity->clazz;
    jclass cls = (*env)->GetObjectClass(env, activity);
    jmethodID get_service = (*env)->GetMethodID(env, cls, "getSystemService",
                                                "(Ljava/lang/String;)Ljava/lang/Object;");
    if (!get_service) { (*env)->ExceptionClear(env); return false; }
    jstring name = (*env)->NewStringUTF(env, "clipboard");
    jobject cm = (*env)->CallObjectMethod(env, activity, get_service, name);
    if (!cm) { (*env)->ExceptionClear(env); return false; }

    jclass cmcls = (*env)->GetObjectClass(env, cm);
    jmethodID get_text = (*env)->GetMethodID(env, cmcls, "getText",
                                             "()Ljava/lang/CharSequence;");
    if (!get_text) { (*env)->ExceptionClear(env); return false; }
    jobject text = (*env)->CallObjectMethod(env, cm, get_text);
    if (!text) { (*env)->ExceptionClear(env); return false; }   /* empty clip */

    jclass scls = (*env)->FindClass(env, "java/lang/String");
    jmethodID to_str = (*env)->GetMethodID(env, scls, "toString",
                                           "()Ljava/lang/String;");
    jstring jstr = (*env)->CallObjectMethod(env, text, to_str);
    const char *chars = (*env)->GetStringUTFChars(env, jstr, NULL);
    strncpy(buf, chars, cap - 1);
    buf[cap - 1] = '\0';
    (*env)->ReleaseStringUTFChars(env, jstr, chars);
    (*env)->ExceptionClear(env);
    return true;
}

/* ------------------------------------------------------------- seam ----- */

static uint32_t p_poll(void *user, MuiEvent *out, uint32_t cap) {
    AndroidState *s = user;
    struct android_app *app = s->app;

    /* Non-blocking drain of the looper (visualizer loop, timeout = 0).
     * Frame pacing and the -1 idle timeout belong to the app's android_main. */
    int events;
    struct android_poll_source *src;
    while (ALooper_pollOnce(0, NULL, &events, (void **)&src) >= 0) {
        if (src) src->process(app, src);
        if (app->destroyRequested) {
            MuiEvent ev = base(s, MUI_EVENT_QUIT);
            push(s, ev);
            break;
        }
    }

    if (app->window && !s->suspended) {
        uint32_t ww = (uint32_t)ANativeWindow_getWidth(app->window);
        uint32_t wh = (uint32_t)ANativeWindow_getHeight(app->window);
        bool size_changed = ww > 0 && wh > 0 && (ww != s->w || wh != s->h);
        if (size_changed) {
            s->w = ww;
            s->h = wh;
            s->insets_resync = 20;
        }
        bool insets_changed = false;
        if (size_changed || s->insets_resync > 0) {
            MuiInsets prev = s->insets;
            jni_insets(s);
            insets_changed = memcmp(&prev, &s->insets, sizeof prev) != 0;
            if (s->insets_resync > 0) s->insets_resync--;
        }
        if (size_changed || insets_changed) push_resize(s);
    }

    uint32_t n = 0;
    while (n < cap && s->tail != s->head) {
        out[n++] = s->q[s->tail];
        s->tail = (s->tail + 1) % QCAP;
    }
    return n;
}

static VkSurfaceKHR p_surface(void *user, VkInstance inst) {
    AndroidState *s = user;
    struct android_app *app = s->app;
    if (!app->window) return VK_NULL_HANDLE;

    VkAndroidSurfaceCreateInfoKHR info = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = app->window,
    };
    VkSurfaceKHR surf = VK_NULL_HANDLE;
    if (vkCreateAndroidSurfaceKHR(inst, &info, NULL, &surf) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    jni_insets(s);
    return surf;
}

static void p_size(void *user, uint32_t *w, uint32_t *h) {
    AndroidState *s = user;
    *w = s->w;
    *h = s->h;
}

static float p_scale(void *user) { return ((AndroidState *)user)->scale; }

static MuiInsets p_insets(void *user) { return ((AndroidState *)user)->insets; }

static void p_text_input(void *user, bool visible, MuiRect caret) {
    AndroidState *s = user;
    (void)caret;                    /* candidate anchoring = v2 (DESIGN 17.2) */
    ANativeActivity *act = s->app->activity;
    if (visible)
        ANativeActivity_showSoftInput(act, ANATIVEACTIVITY_SHOW_SOFT_INPUT_FORCED);
    else
        ANativeActivity_hideSoftInput(act, ANATIVEACTIVITY_HIDE_SOFT_INPUT_NOT_ALWAYS);
}

static bool p_clip_get(void *user, char *buf, uint32_t cap) {
    return jni_clip_get(user, buf, cap);
}

static bool p_clip_set(void *user, const char *text) {
    return jni_clip_set(user, text);
}

static double p_time(void *user) {
    (void)user;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void p_shutdown(void *user) {
    (void)user;                     /* app owns android_app + window */
}

static const char *p_data_dir(void *user) {
    AndroidState *s = user;
    if (!s || !s->app || !s->app->activity) return NULL;
    return s->app->activity->internalDataPath;
}

static bool p_haptic(void *user, int kind) {
    AndroidState *s = user;
    if (!s || !s->app || !s->app->activity || !s->app->activity->clazz) return false;
    JNIEnv *env = jni(s);
    if (!env || (*env)->PushLocalFrame(env, 8) != JNI_OK) return false;
    bool ok = false;
    jobject act = s->app->activity->clazz;
    jclass act_cls = (*env)->GetObjectClass(env, act);
    jmethodID get_win = act_cls ? (*env)->GetMethodID(env, act_cls, "getWindow", "()Landroid/view/Window;") : NULL;
    jobject win = get_win ? (*env)->CallObjectMethod(env, act, get_win) : NULL;
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); win = NULL; }
    jclass win_cls = win ? (*env)->GetObjectClass(env, win) : NULL;
    jmethodID get_dec = win_cls ? (*env)->GetMethodID(env, win_cls, "getDecorView", "()Landroid/view/View;") : NULL;
    jobject dec = get_dec ? (*env)->CallObjectMethod(env, win, get_dec) : NULL;
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); dec = NULL; }
    if (dec) {
        jclass vcls = (*env)->GetObjectClass(env, dec);
        jmethodID perf = vcls ? (*env)->GetMethodID(env, vcls, "performHapticFeedback", "(I)Z") : NULL;
        /* HapticFeedbackConstants: CLOCK_TICK=4 (subtle), VIRTUAL_KEY=1 (confirm) */
        if (perf) ok = (*env)->CallBooleanMethod(env, dec, perf, kind ? 1 : 4) == JNI_TRUE;
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); ok = false; }
    }
    (*env)->PopLocalFrame(env, NULL);
    return ok;
}

static bool p_open_settings(void *user, const char *action, const char *pkg) {
    AndroidState *s = user;
    if (!s || !s->app || !s->app->activity || !s->app->activity->clazz || !action) return false;
    JNIEnv *env = jni(s);
    if (!env || (*env)->PushLocalFrame(env, 12) != JNI_OK) return false;
    bool ok = false;
    jobject act = s->app->activity->clazz;
    jclass act_cls = (*env)->GetObjectClass(env, act);
    jclass intent_cls = (*env)->FindClass(env, "android/content/Intent");
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); intent_cls = NULL; }
    jmethodID init = intent_cls ? (*env)->GetMethodID(env, intent_cls, "<init>", "(Ljava/lang/String;)V") : NULL;
    jstring jact = (*env)->NewStringUTF(env, action);
    jobject intent = (init && jact) ? (*env)->NewObject(env, intent_cls, init, jact) : NULL;
    if (intent) {
        jmethodID add_fl = (*env)->GetMethodID(env, intent_cls, "addFlags", "(I)Landroid/content/Intent;");
        if (add_fl) (*env)->CallObjectMethod(env, intent, add_fl, 0x10000000);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        if (pkg && pkg[0]) {
            char uri[160];
            snprintf(uri, sizeof uri, "package:%s", pkg);
            jclass uri_cls = (*env)->FindClass(env, "android/net/Uri");
            if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); uri_cls = NULL; }
            jmethodID parse = uri_cls ? (*env)->GetStaticMethodID(env, uri_cls, "parse", "(Ljava/lang/String;)Landroid/net/Uri;") : NULL;
            jstring juri = (*env)->NewStringUTF(env, uri);
            jobject uobj = (parse && juri) ? (*env)->CallStaticObjectMethod(env, uri_cls, parse, juri) : NULL;
            if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); uobj = NULL; }
            jmethodID set_d = (*env)->GetMethodID(env, intent_cls, "setData", "(Landroid/net/Uri;)Landroid/content/Intent;");
            if (uobj && set_d) (*env)->CallObjectMethod(env, intent, set_d, uobj);
            if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        }
        jmethodID start = act_cls ? (*env)->GetMethodID(env, act_cls, "startActivity", "(Landroid/content/Intent;)V") : NULL;
        if (start) {
            (*env)->CallVoidMethod(env, act, start, intent);
            ok = (*env)->ExceptionCheck(env) == 0;
            if (!ok) (*env)->ExceptionClear(env);
        }
    }
    (*env)->PopLocalFrame(env, NULL);
    return ok;
}

MuiPlatform mui_platform_android(struct android_app *app) {
    static AndroidState s;
    memset(&s, 0, sizeof s);
    s.app = app;
    s.vm = app->activity->vm;

    /* density (dp -> px scale): mdpi = 160 dpi */
    float dpi = (float)AConfiguration_getDensity(app->config);
    s.scale = dpi > 0 ? dpi / 160.0f : 1.0f;
    if (app->window) {
        s.w = (uint32_t)ANativeWindow_getWidth(app->window);
        s.h = (uint32_t)ANativeWindow_getHeight(app->window);
    }

    app->userData = &s;
    app->onAppCmd = handle_cmd;
    app->onInputEvent = handle_input;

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

#else
typedef int mui_android_nonempty_tu;
#endif /* __ANDROID__ */
