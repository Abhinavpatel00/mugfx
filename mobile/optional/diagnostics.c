#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "diagnostics.h"

#ifdef __ANDROID__

#include <android/log.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#define DIAG_TAG          "mugfx_diag"
#define DIAG_LOG_CAP      4096
#define DIAG_ERR_CAP      1024
#define DIAG_PAYLOAD_CAP  (256u * 1024u)
#define DIAG_JAVA_CLASS   "com.mugfx.diagnostics.Diagnostics"

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE           *g_file;
static char            g_path[PATH_MAX];
static char            g_last_error[DIAG_ERR_CAP];
static char            g_app_name[64] = "mugfx";
static double          g_start_ms;
static struct android_app *g_native;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static char level_char(int prio) {
    switch (prio) {
    case ANDROID_LOG_ERROR: return 'E';
    case ANDROID_LOG_WARN:  return 'W';
    case ANDROID_LOG_DEBUG: return 'D';
    default:                return 'I';
    }
}

static void log_line(int prio, const char *msg) {
    __android_log_print(prio, DIAG_TAG, "%s", msg);

    pthread_mutex_lock(&g_lock);
    if (g_file) {
        fprintf(g_file, "[%9.1f] %c %s\n", now_ms() - g_start_ms, level_char(prio), msg);
        fflush(g_file);
    }
    pthread_mutex_unlock(&g_lock);
}

void mugfx_diag_log(const char *fmt, ...) {
    char    msg[DIAG_LOG_CAP];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    log_line(ANDROID_LOG_INFO, msg);
}

void mugfx_diag_error(const char *fmt, ...) {
    char    msg[DIAG_ERR_CAP];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    pthread_mutex_lock(&g_lock);
    snprintf(g_last_error, sizeof g_last_error, "%s", msg);
    pthread_mutex_unlock(&g_lock);

    log_line(ANDROID_LOG_ERROR, msg);
}

const char *mugfx_diag_last_error(void) {
    return g_last_error[0] ? g_last_error : "unknown startup error";
}

const char *mugfx_diag_log_path(void) {
    return g_path;
}

static void log_prop(const char *name) {
    char value[PROP_VALUE_MAX];
    int  n = __system_property_get(name, value);
    mugfx_diag_log("%s=%s", name, n > 0 ? value : "(unset)");
}

void mugfx_diag_start(struct android_app *app, const char *app_name) {
    if (!app || !app->activity)
        return;

    pthread_mutex_lock(&g_lock);
    if (g_file) {
        fclose(g_file);
        g_file = NULL;
    }
    g_last_error[0] = '\0';
    g_path[0]       = '\0';
    g_native        = app;
    snprintf(g_app_name, sizeof g_app_name, "%s", app_name && *app_name ? app_name : "mugfx");
    g_start_ms = now_ms();
    pthread_mutex_unlock(&g_lock);

    const char *internal = app->activity->internalDataPath;
    if (internal && internal[0]) {
        snprintf(g_path, sizeof g_path, "%s/mugfx-diagnostics.log", internal);
        g_file = fopen(g_path, "w");
    }
    if (!g_file) {
        const char *external = app->activity->externalDataPath;
        if (external && external[0]) {
            snprintf(g_path, sizeof g_path, "%s/mugfx-diagnostics.log", external);
            g_file = fopen(g_path, "w");
        }
    }
    if (!g_file)
        g_path[0] = '\0';

    mugfx_diag_log("=== mugfx diagnostics ===");
    mugfx_diag_log("app=%s", g_app_name);
    mugfx_diag_log("build=%s %s", __DATE__, __TIME__);
    mugfx_diag_log("pid=%d sdk=%d", (int)getpid(), (int)app->activity->sdkVersion);
    mugfx_diag_log("log=%s", g_path[0] ? g_path : "(file unavailable)");
    mugfx_diag_log("internalDataPath=%s", internal ? internal : "(null)");
    mugfx_diag_log("externalDataPath=%s",
                   app->activity->externalDataPath ? app->activity->externalDataPath : "(null)");
    mugfx_diag_log("assets=%p", (void *)app->activity->assetManager);

    log_prop("ro.product.manufacturer");
    log_prop("ro.product.model");
    log_prop("ro.product.device");
    log_prop("ro.product.cpu.abi");
    log_prop("ro.product.cpu.abilist");
    log_prop("ro.build.version.release");
    log_prop("ro.build.version.sdk");
    log_prop("ro.build.version.security_patch");
    log_prop("ro.build.fingerprint");
    log_prop("ro.build.type");
    log_prop("ro.hardware");
    log_prop("ro.board.platform");

    if (app->window) {
        mugfx_diag_log("window=%p size=%dx%d", (void *)app->window,
                       ANativeWindow_getWidth(app->window), ANativeWindow_getHeight(app->window));
    } else {
        mugfx_diag_log("window=(null)");
    }
}

void mugfx_diag_stop(void) {
    mugfx_diag_log("=== diagnostics end ===");
    pthread_mutex_lock(&g_lock);
    if (g_file) {
        fclose(g_file);
        g_file = NULL;
    }
    g_native = NULL;
    pthread_mutex_unlock(&g_lock);
}

static char *ascii_dup(const char *s) {
    if (!s)
        s = "";
    size_t n   = strlen(s);
    char  *out = (char *)malloc(n + 1);
    if (!out)
        return NULL;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        out[i] = (c == '\n' || c == '\t' || (c >= 32 && c < 127)) ? (char)c : '?';
    }
    out[n] = '\0';
    return out;
}

static char *read_log(void) {
    pthread_mutex_lock(&g_lock);
    if (g_file)
        fflush(g_file);
    pthread_mutex_unlock(&g_lock);

    if (!g_path[0])
        return NULL;

    FILE *f = fopen(g_path, "rb");
    if (!f)
        return NULL;

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }

    size_t cap  = (size_t)sz;
    size_t skip = 0;
    if (cap > DIAG_PAYLOAD_CAP) {
        skip = cap - DIAG_PAYLOAD_CAP;
        cap  = DIAG_PAYLOAD_CAP;
    }
    if (fseek(f, (long)skip, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }

    char *buf = (char *)malloc(cap + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1, cap, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

static JNIEnv *attach_env(struct android_app *app, bool *attached) {
    *attached = false;
    if (!app || !app->activity || !app->activity->vm)
        return NULL;

    JavaVM *vm = app->activity->vm;
    JNIEnv *env = NULL;
    jint get = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
    if (get == JNI_EDETACHED) {
        if ((*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK)
            return NULL;
        *attached = true;
    } else if (get != JNI_OK) {
        return NULL;
    }
    return env;
}

static jclass load_diag_class(JNIEnv *env, struct android_app *app) {
    if (!app || !app->activity || !app->activity->clazz)
        return NULL;

    jobject activity       = app->activity->clazz;
    jclass  activity_class = (*env)->GetObjectClass(env, activity);
    if (!activity_class)
        return NULL;

    jmethodID get_loader = (*env)->GetMethodID(env, activity_class, "getClassLoader",
                                               "()Ljava/lang/ClassLoader;");
    if (!get_loader) {
        (*env)->DeleteLocalRef(env, activity_class);
        return NULL;
    }

    jobject loader = (*env)->CallObjectMethod(env, activity, get_loader);
    if (!loader || (*env)->ExceptionCheck(env)) {
        (*env)->DeleteLocalRef(env, activity_class);
        return NULL;
    }

    jclass loader_class = (*env)->GetObjectClass(env, loader);
    jmethodID load_class = loader_class
        ? (*env)->GetMethodID(env, loader_class, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;")
        : NULL;
    jstring class_name = load_class ? (*env)->NewStringUTF(env, DIAG_JAVA_CLASS) : NULL;
    jclass diag_class = (class_name && load_class)
        ? (jclass)(*env)->CallObjectMethod(env, loader, load_class, class_name)
        : NULL;

    if (class_name) (*env)->DeleteLocalRef(env, class_name);
    if (loader_class) (*env)->DeleteLocalRef(env, (jobject)loader_class);
    if (loader) (*env)->DeleteLocalRef(env, loader);
    (*env)->DeleteLocalRef(env, activity_class);
    return diag_class;
}

static bool call_show_failure(struct android_app *app, const char *title,
                              const char *detail, const char *log) {
    bool attached = false;
    JNIEnv *env = attach_env(app, &attached);
    if (!env)
        return false;

    bool ok = false;
    jclass diag_class = NULL;
    jstring jtitle = NULL, jdetail = NULL, jlog = NULL;
    char *safe_title  = ascii_dup(title);
    char *safe_detail = ascii_dup(detail);
    char *safe_log    = ascii_dup(log);

    if (!safe_title || !safe_detail || !safe_log)
        goto done;

    diag_class = load_diag_class(env, app);
    if (!diag_class || (*env)->ExceptionCheck(env))
        goto done;

    jmethodID show = (*env)->GetStaticMethodID(
        env, diag_class, "showFailure",
        "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    if (!show)
        goto done;

    jtitle  = (*env)->NewStringUTF(env, safe_title);
    jdetail = (*env)->NewStringUTF(env, safe_detail);
    jlog    = (*env)->NewStringUTF(env, safe_log);
    if (!jtitle || !jdetail || !jlog)
        goto done;

    (*env)->CallStaticVoidMethod(env, diag_class, show, app->activity->clazz,
                                 jtitle, jdetail, jlog);
    if ((*env)->ExceptionCheck(env))
        goto done;

    ok = true;

done:
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    }
    if (jlog) (*env)->DeleteLocalRef(env, jlog);
    if (jdetail) (*env)->DeleteLocalRef(env, jdetail);
    if (jtitle) (*env)->DeleteLocalRef(env, jtitle);
    if (diag_class) (*env)->DeleteLocalRef(env, (jobject)diag_class);
    free(safe_title);
    free(safe_detail);
    free(safe_log);
    if (attached) {
        JavaVM *vm = app->activity->vm;
        (*vm)->DetachCurrentThread(vm);
    }
    return ok;
}

bool mugfx_diag_show_failure(struct android_app *app, const char *title, const char *detail) {
    if (!app || !app->activity)
        return false;

    const char *t = title && *title ? title : g_app_name;
    const char *d = detail && *detail ? detail : mugfx_diag_last_error();
    mugfx_diag_error("startup failure: %s: %s", t, d);

    char *log = read_log();
    bool ok = call_show_failure(app, t, d, log ? log : "(diagnostics log unavailable)");
    free(log);
    if (!ok)
        mugfx_diag_error("could not show the Java diagnostic window (helper class unavailable)");
    return ok;
}

void mugfx_diag_dismiss(void) {
    if (!g_native)
        return;

    bool attached = false;
    JNIEnv *env = attach_env(g_native, &attached);
    if (!env)
        return;

    jclass diag_class = load_diag_class(env, g_native);
    if (diag_class && !(*env)->ExceptionCheck(env)) {
        jmethodID dismiss = (*env)->GetStaticMethodID(env, diag_class, "dismiss", "()V");
        if (dismiss) {
            (*env)->CallStaticVoidMethod(env, diag_class, dismiss);
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionDescribe(env);
                (*env)->ExceptionClear(env);
            }
        }
    }
    if (diag_class) (*env)->DeleteLocalRef(env, (jobject)diag_class);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    }
    if (attached) {
        JavaVM *vm = g_native->activity->vm;
        (*vm)->DetachCurrentThread(vm);
    }
}

#endif // __ANDROID__
