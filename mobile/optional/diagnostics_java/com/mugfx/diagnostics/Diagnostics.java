package com.mugfx.diagnostics;

import android.app.Activity;
import android.app.Dialog;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.net.Uri;
import android.os.Environment;
import android.provider.MediaStore;
import android.text.method.ScrollingMovementMethod;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * Optional mugfx diagnostic failure window.
 *
 * This class lives in its own package so every app built with
 * android_apk.sh --diagnostics can load the same helper by name. It is a
 * separate Dialog window because NativeActivity draws into a SurfaceView and
 * ordinary child views can end up behind that surface.
 *
 * The native side calls showFailure(activity, title, detail, log). The window
 * offers Share logs (ACTION_SEND text), Save (MediaStore Downloads) and Close.
 * Share intentionally sends text, not a file URI, so no FileProvider is needed.
 */
public final class Diagnostics {
    private static Dialog   sDialog;
    private static Activity sActivity;
    private static boolean  sSaved;

    private Diagnostics() {}

    public static void showFailure(final Activity activity, final String title,
                                   final String detail, final String log) {
        if (activity == null) return;
        sActivity = activity;
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                try {
                    dismissNow();
                    buildUi(activity, title, detail, log);
                    if (!sSaved) {
                        sSaved = true;
                        saveToDownloads(activity, log);
                    }
                } catch (Throwable t) {
                    Toast.makeText(activity, "mugfx diagnostics UI failed: " + t,
                                   Toast.LENGTH_LONG).show();
                }
            }
        });
    }

    public static void dismiss() {
        final Dialog dialog = sDialog;
        final Activity activity = sActivity;
        if (dialog == null) return;
        if (activity != null) {
            activity.runOnUiThread(new Runnable() {
                @Override public void run() {
                    dialog.dismiss();
                    if (sDialog == dialog) sDialog = null;
                }
            });
        } else {
            dialog.dismiss();
            sDialog = null;
        }
    }

    private static void dismissNow() {
        Dialog dialog = sDialog;
        sDialog = null;
        if (dialog != null) {
            dialog.dismiss();
        }
    }

    private static int dp(Activity activity, int value) {
        return (int)(value * activity.getResources().getDisplayMetrics().density + 0.5f);
    }

    private static void buildUi(Activity activity, String title, String detail, String log) {
        FrameLayout root = new FrameLayout(activity);
        root.setBackgroundColor(Color.rgb(12, 14, 20));

        LinearLayout panel = new LinearLayout(activity);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setPadding(dp(activity, 20), dp(activity, 16), dp(activity, 20), dp(activity, 16));

        TextView heading = new TextView(activity);
        heading.setText(title == null ? "App failed to start" : title);
        heading.setTextColor(Color.rgb(255, 220, 150));
        heading.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        heading.setTypeface(Typeface.DEFAULT_BOLD);
        panel.addView(heading, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        TextView sub = new TextView(activity);
        sub.setText(detail == null ? "" : detail);
        sub.setTextColor(Color.rgb(255, 120, 120));
        sub.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        sub.setPadding(0, dp(activity, 6), 0, dp(activity, 10));
        panel.addView(sub, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        TextView body = new TextView(activity);
        body.setText(log == null ? "(no log)" : log);
        body.setTextColor(Color.rgb(220, 225, 235));
        body.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        body.setTypeface(Typeface.MONOSPACE);
        body.setMovementMethod(new ScrollingMovementMethod());
        body.setTextIsSelectable(true);
        body.setPadding(dp(activity, 8), dp(activity, 8), dp(activity, 8), dp(activity, 8));

        ScrollView scroll = new ScrollView(activity);
        scroll.setFillViewport(true);
        scroll.addView(body, new ScrollView.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        panel.addView(scroll, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1.0f));

        LinearLayout buttons = new LinearLayout(activity);
        buttons.setOrientation(LinearLayout.HORIZONTAL);
        buttons.setGravity(Gravity.END);

        Button share = new Button(activity);
        share.setText("Share logs");
        share.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View view) {
                shareLogs(activity, log);
            }
        });
        buttons.addView(share, new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        Button save = new Button(activity);
        save.setText("Save");
        save.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View view) {
                saveToDownloads(activity, log);
            }
        });
        buttons.addView(save, new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        Button close = new Button(activity);
        close.setText("Close");
        close.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View view) {
                dismiss();
            }
        });
        buttons.addView(close, new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        panel.addView(buttons, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        root.addView(panel, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        Dialog dialog = new Dialog(activity, android.R.style.Theme_DeviceDefault_Dialog_NoActionBar);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dialog.setContentView(root);
        dialog.setCancelable(true);
        dialog.show();
        Window window = dialog.getWindow();
        if (window != null) {
            window.setLayout(ViewGroup.LayoutParams.MATCH_PARENT,
                             ViewGroup.LayoutParams.MATCH_PARENT);
            window.setBackgroundDrawable(new ColorDrawable(Color.rgb(12, 14, 20)));
        }
        sDialog = dialog;
    }

    private static void shareLogs(Activity activity, String log) {
        try {
            Intent send = new Intent(Intent.ACTION_SEND);
            send.setType("text/plain");
            send.putExtra(Intent.EXTRA_SUBJECT, "mugfx diagnostics");
            send.putExtra(Intent.EXTRA_TEXT, log == null ? "(no log)" : log);
            activity.startActivity(Intent.createChooser(send, "Share mugfx logs"));
        } catch (Throwable t) {
            Toast.makeText(activity, "Share failed: " + t, Toast.LENGTH_LONG).show();
        }
    }

    private static void saveToDownloads(Activity activity, String log) {
        OutputStream out = null;
        try {
            String name = "mugfx-diagnostics-"
                    + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date())
                    + ".txt";
            ContentValues values = new ContentValues();
            values.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
            values.put(MediaStore.MediaColumns.MIME_TYPE, "text/plain");
            values.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS);

            ContentResolver resolver = activity.getContentResolver();
            Uri uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values);
            if (uri == null) throw new RuntimeException("MediaStore insert returned null");
            out = resolver.openOutputStream(uri);
            if (out == null) throw new RuntimeException("openOutputStream returned null");
            out.write((log == null ? "(no log)" : log).getBytes(StandardCharsets.UTF_8));
            out.flush();
            Toast.makeText(activity, "Log saved to Downloads/" + name, Toast.LENGTH_LONG).show();
        } catch (Throwable t) {
            Toast.makeText(activity, "Save failed: " + t, Toast.LENGTH_LONG).show();
        } finally {
            if (out != null) {
                try { out.close(); } catch (Throwable ignored) {}
            }
        }
    }
}
