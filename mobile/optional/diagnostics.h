#ifndef MUGFX_DIAGNOSTICS_H
#define MUGFX_DIAGNOSTICS_H

// Optional Android diagnostics: a startup log in the app's private files
// directory plus a Java failure window that can share or save that log.
//
// This is deliberately opt-in. Build an app with the android_apk.sh
// --diagnostics flag so normal release APKs stay unchanged. When enabled, the
// reusable AndroidApp lifecycle writes checkpoints automatically and opens the
// failure window when Vulkan, the surface, the frame graph, an asset or a
// shader cannot be set up.
//
// The failure window has Share / Save / Close actions. Share uses ACTION_SEND
// text so it needs no FileProvider. Save writes through MediaStore Downloads.
//
// The C module is app-side code, not part of the default vk_mobile archive.

#ifdef __ANDROID__

#include <stdbool.h>

struct android_app;

#ifdef __cplusplus
extern "C" {
#endif

// Start a fresh log. Call once from android_main before app_start().
// app_name is written into the header and used in the failure window title.
// Safe to call again after a process-level restart.
void mugfx_diag_start(struct android_app *app, const char *app_name);

// Flush and close the log. Call from android_main before returning.
void mugfx_diag_stop(void);

// Append one checkpoint / error line to logcat and the log file. These are safe
// from any native thread. mugfx_diag_error also stores the message returned by
// mugfx_diag_last_error().
void mugfx_diag_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void mugfx_diag_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

const char *mugfx_diag_last_error(void);
const char *mugfx_diag_log_path(void);

// Open the Java failure window above the NativeActivity surface. Returns false
// when the Java helper is unavailable or a JNI call failed. The window is
// separate from the native fallback screen, so closing it returns the player to
// the fallback screen's Retry / Exit controls.
bool mugfx_diag_show_failure(struct android_app *app, const char *title, const char *detail);

// Dismiss the Java failure window if it is currently visible.
void mugfx_diag_dismiss(void);

#if defined(MUGFX_DIAGNOSTICS)
#define MUGFX_DLOG(...) mugfx_diag_log(__VA_ARGS__)
#define MUGFX_DERR(...) mugfx_diag_error(__VA_ARGS__)
#else
#define MUGFX_DLOG(...) ((void)0)
#define MUGFX_DERR(...) ((void)0)
#endif

#ifdef __cplusplus
}
#endif

#endif // __ANDROID__
#endif // MUGFX_DIAGNOSTICS_H
