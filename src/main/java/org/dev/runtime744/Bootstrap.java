package org.dev.runtime744;

import android.R;
import android.app.Activity;
import android.app.ActivityManager;
import android.app.Application;
import android.content.BroadcastReceiver;
import android.content.ContentUris;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.os.SystemClock;
import android.provider.MediaStore;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import android.view.View;
import android.view.ViewTreeObserver;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.util.Iterator;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import org.json.JSONObject;

public final class Bootstrap {
    private static final int MAX_CONCURRENT_SCRIPTS = 4;
    private static final long SCRIPT_TIMEOUT = 600000;
    private static final long WATCHDOG_MS = 2000L;
    private static final long WATCHDOG_IDLE_MS = 10000L;
    private static final long ATTACH_FOCUS_GRACE_MS = 4000L;
    private static final long ATTACH_RETRY_MS = 250L;
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final Runnable WATCHDOG = new Runnable() {
        @Override
        public void run() {
            watchdogTick();
        }
    };
    private static volatile boolean watchdogRunning;
    private static final AtomicBoolean initInProgress = new AtomicBoolean();
    private static final AtomicBoolean crashHandlerInProgress = new AtomicBoolean();
    private static volatile boolean gateRetryArmed;
    private static volatile boolean assetsConfigured;
    private static volatile boolean engineInstalled;
    private static volatile boolean engineAttempted;
    private static boolean assetsFailureLogged;
    private static boolean workspaceFailureLogged;
    private static boolean editorEnableFailureLogged;
    private static boolean editorEnableDeferredLogged;
    private static String lastWatchdogError;
    private static volatile boolean editorAttached;
    private static volatile Activity editorAttachedActivity;
    private static Activity attachEpochActivity;
    private static boolean attachListenersPending;
    private static View attachListenerRoot;
    private static ViewTreeObserver.OnGlobalLayoutListener attachLayoutListener;
    private static View.OnAttachStateChangeListener attachStateListener;
    private static String lastAttachStart;
    private static String lastGateBlocked;
    private static String lastMainMismatch;
    private static String lastAttachSkip;
    private static String lastStorageSkip;
    private static Activity attachFirstAttemptActivity;
    private static long attachFirstAttemptMs;
    private static boolean attachRetryPosted;
    private static String lastWatchdogState;
    private static long begin;
    private static JSONObject clientProfile;
    private static volatile Context context;
    private static volatile boolean crashHandlerReady;
    private static String crashHandlerDir;
    private static boolean uncaughtHandlerReady;
    private static final Object BREADCRUMB_LOCK = new Object();
    private static boolean breadcrumbInProgress;
    private static Uri downloadsCrashUri;
    private static long downloadsNextRetryMs;
    private static int editorActivityEpoch;
    private static volatile boolean editorReady;
    private static BroadcastReceiver executeReceiver;
    private static volatile boolean exitInProgress;
    private static BroadcastReceiver exitReceiver;
    private static volatile boolean exiting;
    private static volatile boolean gateOpened;
    private static boolean interactive;
    private static boolean lifecycleInstalled;
    private static boolean lifecycleCallbacksInstalled;
    private static boolean exitReceiverRegistered;
    private static boolean executeReceiverRegistered;
    private static String mainActivityName;
    private static String lastStorageState;
    private static volatile Activity resumedActivity;
    private static boolean sensorLandscape;
    private static volatile boolean storageReady;
    private static volatile boolean fallbackStorageReady;
    private static String fallbackStorageRoot;
    private static final AtomicBoolean started = new AtomicBoolean();
    private static volatile String run = "unknown";
    private static final AtomicInteger executing = new AtomicInteger();

    private static boolean trustedSender(BroadcastReceiver broadcastReceiver) {
        try {
            int sentFromUid;
            return Build.VERSION.SDK_INT < 34 || (sentFromUid = broadcastReceiver.getSentFromUid()) == -1 || sentFromUid == 0 || sentFromUid == 2000 || sentFromUid == 1000 || sentFromUid == Process.myUid();
        } catch (Throwable th) {
            return false;
        }
    }

    private Bootstrap() {
    }

    public static boolean documentResult(Activity activity, int i3, int i4, Intent intent) {
        try {
            event("activity_result", true, (activity == null ? "null" : activity.getClass().getName())
                    + " request=" + i3 + " result=" + i4);
            return DocumentFiles.activityResult(activity, i3, i4, intent);
        } catch (Throwable th) {
            event("activity_result_error", false, "request=" + i3 + ": " + th);
            return false;
        }
    }

    static synchronized String clientSetting(String str) {
        try {
            if (clientProfile == null) {
                byte[] bArrAsset = NativeBridge.asset(context, "client-profile.json");
                if (bArrAsset == null) {
                    throw new IllegalStateException("client profile unavailable");
                }
                clientProfile = new JSONObject(new String(bArrAsset, StandardCharsets.UTF_8));
            }
            return clientProfile.getString(str);
        } catch (Exception e2) {
            throw new IllegalStateException("Invalid client profile: " + str, e2);
        }
    }

    private static String quote(String str) {
        if (str == null) {
            return "null";
        }
        StringBuilder sb = new StringBuilder("\"");
        for (int i3 = 0; i3 < str.length(); i3++) {
            char cCharAt = str.charAt(i3);
            if (cCharAt == '\"' || cCharAt == '\\') {
                sb.append('\\').append(cCharAt);
            } else if (cCharAt < ' ') {
                String hexString = Integer.toHexString(cCharAt);
                sb.append("\\u");
                for (int length = hexString.length(); length < 4; length++) {
                    sb.append('0');
                }
                sb.append(hexString);
            } else {
                sb.append(cCharAt);
            }
        }
        return sb.append('\"').toString();
    }

    private static boolean hasStoragePermissionQuiet() {
        try {
            if (context == null) {
                return false;
            }
            return Build.VERSION.SDK_INT >= 30
                    ? Environment.isExternalStorageManager()
                    : context.checkSelfPermission(
                            "android.permission.WRITE_EXTERNAL_STORAGE") == 0;
        } catch (Throwable th) {
            return false;
        }
    }

    private static java.util.List<File> breadcrumbFiles() {
        java.util.List<File> files = new java.util.ArrayList<>();
        try {
            if (hasStoragePermissionQuiet()) {
                File root = eclipseRoot();
                if (root != null) files.add(new File(root, "crash.txt"));
            }
        } catch (Throwable th) {
        }
        try {
            if (context != null) {
                File ext = context.getExternalFilesDir(null);
                if (ext != null) files.add(new File(ext, "crash.txt"));
                files.add(new File(context.getFilesDir(), "crash.txt"));
            }
        } catch (Throwable th) {
        }
        java.util.List<File> deduped = new java.util.ArrayList<>();
        for (File file : files) {
            boolean seen = false;
            for (File kept : deduped) {
                if (kept.getAbsolutePath().equals(file.getAbsolutePath())) {
                    seen = true;
                    break;
                }
            }
            if (!seen) deduped.add(file);
        }
        return deduped;
    }

    private static byte[] privateCrashTail() {
        try {
            if (context == null) return null;
            File source = null;
            try {
                File ext = context.getExternalFilesDir(null);
                if (ext != null) source = new File(ext, "crash.txt");
            } catch (Throwable th) {
            }
            if (source == null || !source.isFile()) {
                source = new File(context.getFilesDir(), "crash.txt");
            }
            if (!source.isFile()) return null;
            long length = source.length();
            int cap = 65536;
            int want = (int) Math.min(length, cap);
            byte[] tail = new byte[want];
            FileInputStream in = new FileInputStream(source);
            try {
                long skip = length - want;
                while (skip > 0) {
                    long skipped = in.skip(skip);
                    if (skipped <= 0) break;
                    skip -= skipped;
                }
                int read = 0;
                while (read < want) {
                    int n = in.read(tail, read, want - read);
                    if (n <= 0) break;
                    read += n;
                }
                if (read < want) {
                    byte[] trimmed = new byte[read];
                    System.arraycopy(tail, 0, trimmed, 0, read);
                    tail = trimmed;
                }
            } finally {
                in.close();
            }
            if (length > cap) {
                for (int i = 0; i < tail.length; i++) {
                    if (tail[i] == '\n') {
                        byte[] trimmed = new byte[tail.length - i - 1];
                        System.arraycopy(tail, i + 1, trimmed, 0, trimmed.length);
                        return trimmed;
                    }
                }
            }
            return tail;
        } catch (Throwable th) {
            return null;
        }
    }

    private static void mirrorCrashToDownloads() {
        try {
            if (context == null) return;
            long now = SystemClock.elapsedRealtime();
            if (now < downloadsNextRetryMs) return;
            byte[] tail = privateCrashTail();
            if (tail == null || tail.length == 0) return;
            if (Build.VERSION.SDK_INT < 29) {
                File dir = Environment.getExternalStoragePublicDirectory(
                        Environment.DIRECTORY_DOWNLOADS);
                if (dir == null) return;
                if (!dir.isDirectory() && !dir.mkdirs()) return;
                FileOutputStream out = new FileOutputStream(
                        new File(dir, "Eclipse-crash.txt"), false);
                try {
                    out.write(tail);
                    out.flush();
                    out.getFD().sync();
                } finally {
                    out.close();
                }
                return;
            }
            android.content.ContentResolver resolver = context.getContentResolver();
            Uri uri = downloadsCrashUri;
            if (uri == null) {
                Cursor cursor = null;
                try {
                    cursor = resolver.query(
                            MediaStore.Downloads.EXTERNAL_CONTENT_URI,
                            new String[]{MediaStore.MediaColumns._ID},
                            MediaStore.MediaColumns.DISPLAY_NAME + "=? AND ("
                                    + MediaStore.MediaColumns.RELATIVE_PATH + "=? OR "
                                    + MediaStore.MediaColumns.RELATIVE_PATH + "=?)",
                            new String[]{"Eclipse-crash.txt",
                                    Environment.DIRECTORY_DOWNLOADS,
                                    Environment.DIRECTORY_DOWNLOADS + "/"},
                            null);
                    if (cursor != null && cursor.moveToFirst()) {
                        uri = ContentUris.withAppendedId(
                                MediaStore.Downloads.EXTERNAL_CONTENT_URI,
                                cursor.getLong(0));
                    }
                } finally {
                    if (cursor != null) cursor.close();
                }
            }
            if (uri == null) {
                ContentValues values = new ContentValues();
                values.put(MediaStore.MediaColumns.DISPLAY_NAME, "Eclipse-crash.txt");
                values.put(MediaStore.MediaColumns.MIME_TYPE, "text/plain");
                values.put(MediaStore.MediaColumns.RELATIVE_PATH,
                        Environment.DIRECTORY_DOWNLOADS);
                uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values);
                if (uri == null) {
                    downloadsNextRetryMs = now + 5000L;
                    return;
                }
            }
            ParcelFileDescriptor pfd = resolver.openFileDescriptor(uri, "wt");
            if (pfd == null) {
                downloadsCrashUri = null;
                downloadsNextRetryMs = now + 5000L;
                return;
            }
            FileOutputStream out =
                    new ParcelFileDescriptor.AutoCloseOutputStream(pfd);
            try {
                out.write(tail);
                out.flush();
                out.getFD().sync();
            } finally {
                out.close();
            }
            downloadsCrashUri = uri;
        } catch (Throwable th) {
            downloadsCrashUri = null;
            downloadsNextRetryMs = SystemClock.elapsedRealtime() + 5000L;
            try {
                Log.w("EclipseBootstrap",
                        "breadcrumb: Downloads mirror failed, continuing: " + th);
            } catch (Throwable ignored) {
            }
        }
    }

    private static void breadcrumb(String line) {
        byte[] bytes = (System.currentTimeMillis() / 1000L + " " + line + "\n")
                .getBytes(StandardCharsets.UTF_8);
        synchronized (BREADCRUMB_LOCK) {
            if (breadcrumbInProgress) {
                return;
            }
            breadcrumbInProgress = true;
            try {
            for (File file : breadcrumbFiles()) {
                try {
                    File parent = file.getParentFile();
                    if (parent != null && !parent.isDirectory()) parent.mkdirs();
                    FileOutputStream out = new FileOutputStream(file, true);
                    try {
                        out.write(bytes);
                        out.flush();
                        out.getFD().sync();
                    } finally {
                        out.close();
                    }
                    if (parent != null) {
                        try {
                            java.io.FileDescriptor dir = Os.open(
                                    parent.getAbsolutePath(),
                                    OsConstants.O_RDONLY, 0);
                            try {
                                Os.fsync(dir);
                            } finally {
                                Os.close(dir);
                            }
                        } catch (ErrnoException ignored) {
                        }
                    }
                } catch (Throwable th) {
                }
            }
            mirrorCrashToDownloads();
            } finally {
                breadcrumbInProgress = false;
            }
        }
    }

    private static synchronized void installUncaughtHandler() {
        if (uncaughtHandlerReady) return;
        uncaughtHandlerReady = true;
        final Thread.UncaughtExceptionHandler previous =
                Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler(new Thread.UncaughtExceptionHandler() {
            @Override
            public void uncaughtException(Thread thread, Throwable th) {
                try {
                    StringWriter sw = new StringWriter();
                    th.printStackTrace(new PrintWriter(sw));
                    breadcrumb("UNCAUGHT thread=" + thread.getName() + "\n" + sw);
                } catch (Throwable ignored) {
                }
                if (previous != null) previous.uncaughtException(thread, th);
            }
        });
    }

    private static void event(String str, boolean z, String str2, boolean z2) {
        try {
            breadcrumb(str + ": " + str2);
        } catch (Throwable th) {
        }
        try {
            if (z) {
                Log.i("EclipseBootstrap", str + ": " + str2);
            } else {
                Log.e("EclipseBootstrap", str + ": " + str2);
            }
        } catch (Throwable th) {
        }
    }

    private static boolean activityHasFocus(Activity activity) {
        try {
            return activity != null && activity.hasWindowFocus();
        } catch (Throwable th) {
            event("focus_check", false, "hasWindowFocus: " + th);
            return false;
        }
    }

    private static String stateSummary(Activity activity) {
        return "activity=" + (activity == null ? "null" : activity.getClass().getName())
                + " main=" + isMainActivity(activity)
                + " focus=" + activityHasFocus(activity)
                + " gate=" + gateOpened + " assets=" + assetsConfigured
                + " engine=" + engineInstalled + " engineAttempted=" + engineAttempted
                + " storage=" + storageReady
                + " editor=" + editorReady + " attached=" + editorAttached
                + " fallback=" + fallbackStorageReady
                + " permission=" + hasStoragePermission();
    }

    private static void logMainMismatch(Activity activity, String where) {
        if (activity == null || isMainActivity(activity)) {
            lastMainMismatch = null;
            return;
        }
        String actual = activity.getClass().getName();
        String expected = expectedMainActivity();
        String key = actual + "|" + expected;
        if (!key.equals(lastMainMismatch)) {
            lastMainMismatch = key;
            event("main_activity_mismatch", false, where + " actual=" + actual
                    + " expected=" + (expected.isEmpty() ? "<unavailable>" : expected));
        }
    }

    private static void logGateBlocked(String reason) {
        if (!reason.equals(lastGateBlocked)) {
            lastGateBlocked = reason;
            event("gate_blocked", false, reason + " assets=" + assetsConfigured
                    + " engine=" + engineInstalled + " engineAttempted=" + engineAttempted
                    + " armed=" + gateRetryArmed
                    + " context=" + (context != null));
        }
    }

    private static boolean assetsReady() {
        return assetsConfigured && context != null;
    }

    private static boolean tryOpenGate(String reason) {
        if (gateOpened) {
            return true;
        }
        if (!initInProgress.compareAndSet(false, true)) {
            return false;
        }
        try {
            return tryOpenGateInner(reason);
        } finally {
            initInProgress.set(false);
        }
    }

    private static boolean tryOpenGateInner(String reason) {
        if (gateOpened) {
            return true;
        }
        if (!gateRetryArmed) {
            logGateBlocked("not_armed:" + reason);
            return false;
        }
        if (context == null) {
            logGateBlocked("context_null:" + reason);
            return false;
        }
        if (!assetsConfigured) {
            String failure = null;
            try {
                assetsConfigured = NativeBridge.configureAssets(context);
                if (!assetsConfigured) {
                    failure = "configureAssets failed (" + reason + ")";
                }
            } catch (Throwable th) {
                assetsConfigured = false;
                failure = "configureAssets threw: " + th;
            }
            if (assetsConfigured) {
                assetsFailureLogged = false;
                event("assets", true, "private extracted content namespace (" + reason + ")");
            } else {
                if (!assetsFailureLogged) {
                    assetsFailureLogged = true;
                    event("assets", false, failure);
                }
                logGateBlocked("assets_failed");
                return false;
            }
        }
        if (!engineInstalled) {
            if (engineAttempted) {
                return false;
            }
            engineAttempted = true;
            event("engine_install_start", true,
                    "serialized native-library startup boundary (" + reason + ")");
            try {
                engineInstalled = nativeStep("engine_install", NativeBridge.installEngine(true));
            } catch (Throwable th) {
                engineInstalled = false;
                event("engine_install", false, "installEngine threw: " + th);
            }
            if (!engineInstalled) {
                event("engine_install_latched", false,
                        "engine unavailable this process; storage+editor continue without it");
                logGateBlocked("engine_failed_latched");
                return false;
            }
        }
        gateOpened = true;
        lastGateBlocked = null;
        event("gate_opened", true, reason + " " + stateSummary(resumedActivity));
        return true;
    }

    private static void triggerBootstrapSteps(Activity activity, String reason,
            boolean attemptGate) {
        try {
            if (!"watchdog".equals(reason)) {
                event("trigger", true, reason + " " + stateSummary(activity));
            }
            logMainMismatch(activity, reason);
            if (attemptGate && !gateOpened) {
                tryOpenGate(reason);
            }
            try {
                ensureStorageAndEditor(activity);
            } catch (Throwable th) {
                event("trigger_error", false, reason + " ensureStorageAndEditor: " + th);
            }
            try {
                ensureEditorAttached(activity);
            } catch (Throwable th) {
                event("trigger_error", false, reason + " ensureEditorAttached: " + th);
            }
        } catch (Throwable th) {
            event("trigger_error", false, reason + ": " + th);
        }
    }

    private static void startWatchdog(String reason) {
        synchronized (Bootstrap.class) {
            if (watchdogRunning) {
                return;
            }
            watchdogRunning = true;
        }
        event("watchdog_start", true, reason + " " + stateSummary(resumedActivity));
        MAIN.postDelayed(WATCHDOG, WATCHDOG_MS);
    }

    private static void stopWatchdog(String reason) {
        synchronized (Bootstrap.class) {
            if (!watchdogRunning) {
                return;
            }
            watchdogRunning = false;
        }
        MAIN.removeCallbacks(WATCHDOG);
        lastWatchdogState = null;
        event("watchdog_stop", true, reason);
    }

    private static void watchdogTick() {
        if (!watchdogRunning) {
            return;
        }
        try {
            Activity activity = resumedActivity;
            if (activity == null || activity.isFinishing() || activity.isDestroyed()) {
                stopWatchdog("no resumed activity");
                return;
            }
            boolean attachedNow = editorAttachedNow(activity);
            boolean idle = !storageReady && fallbackStorageReady
                    && editorReady && attachedNow;
            MAIN.postDelayed(WATCHDOG, idle ? WATCHDOG_IDLE_MS : WATCHDOG_MS);
            boolean done = storageReady && editorReady && attachedNow;
            String state = stateSummary(activity) + " done=" + done;
            if (!state.equals(lastWatchdogState)) {
                lastWatchdogState = state;
                event("watchdog", true, state);
            }
            lastWatchdogError = null;
            if (done) {
                stopWatchdog("storage+editor attached gate=" + gateOpened
                        + " engine=" + engineInstalled
                        + " engineAttempted=" + engineAttempted);
                return;
            }
            triggerBootstrapSteps(activity, "watchdog", false);
        } catch (Throwable th) {
            String error = "tick: " + th;
            if (!error.equals(lastWatchdogError)) {
                lastWatchdogError = error;
                event("watchdog_error", false, error);
            }
            if (watchdogRunning) {
                MAIN.removeCallbacks(WATCHDOG);
                MAIN.postDelayed(WATCHDOG, WATCHDOG_MS);
            }
        }
    }

    private static boolean editorAttachedNow(Activity activity) {
        if (activity == null) {
            return false;
        }
        boolean now = EditorOverlay.isAttached(activity);
        if (now && !(editorAttached && editorAttachedActivity == activity)) {
            editorAttached = true;
            editorAttachedActivity = activity;
            event("editor_attached_state", true,
                    "attached " + activity.getClass().getName());
        } else if (!now && editorAttached && editorAttachedActivity == activity) {
            editorAttached = false;
            editorAttachedActivity = null;
            event("editor_attached_state", false,
                    "detached " + activity.getClass().getName()
                            + "; watchdog will re-attach");
        }
        return now;
    }

    private static void removeAttachListeners() {
        View root = attachListenerRoot;
        ViewTreeObserver.OnGlobalLayoutListener layout = attachLayoutListener;
        View.OnAttachStateChangeListener state = attachStateListener;
        attachListenerRoot = null;
        attachLayoutListener = null;
        attachStateListener = null;
        attachListenersPending = false;
        if (root == null) {
            return;
        }
        try {
            if (layout != null && root.getViewTreeObserver().isAlive()) {
                root.getViewTreeObserver().removeOnGlobalLayoutListener(layout);
            }
        } catch (Throwable th) {
        }
        try {
            if (state != null) {
                root.removeOnAttachStateChangeListener(state);
            }
        } catch (Throwable th) {
        }
    }

    private static void clearEditorAttached(Activity activity, String reason) {
        if (activity == null) {
            return;
        }
        if (attachEpochActivity == null || attachEpochActivity == activity) {
            removeAttachListeners();
            lastAttachStart = null;
        }
        if (editorAttachedActivity == activity && (editorAttached || attachListenersPending)) {
            event("editor_attached_cleared", true,
                    reason + " " + activity.getClass().getName());
        }
        if (editorAttachedActivity == activity) {
            editorAttached = false;
            editorAttachedActivity = null;
        }
        if (attachEpochActivity == activity) {
            attachEpochActivity = null;
            attachListenersPending = false;
        }
        lastAttachSkip = null;
        lastStorageSkip = null;
        lastMainMismatch = null;
        if (attachFirstAttemptActivity == activity) {
            attachFirstAttemptActivity = null;
            attachFirstAttemptMs = 0L;
        }
    }

    static void event(String str, boolean z, String str2) {
        event(str, z, str2, false);
    }

    private static boolean nativeStep(String str, String str2) {
        boolean z = str2 != null && str2.startsWith("code=0; ");
        event(str, z, str2);
        return z;
    }

    private static void handleActivityPaused(Activity activity) {
        if (activity == null) {
            return;
        }
        event("activity_paused", true, stateSummary(activity));
        clearEditorAttached(activity, "paused");
        if (resumedActivity == activity) {
            resumedActivity = null;
            stopWatchdog("paused " + activity.getClass().getName());
        }
        try {
            NativeUserInterface.paused(activity);
        } catch (Throwable th) {
            event("pause_error", false, "NativeUserInterface.paused: " + th);
        }
        try {
            EditorOverlay.detach(activity);
        } catch (Throwable th) {
            event("pause_error", false, "EditorOverlay.detach: " + th);
        }
        if (exiting) {
            event("exit_lifecycle", true, activity.getClass().getName() + ":paused");
        }
    }

    private static void installExitControl() {
        if (lifecycleInstalled) {
            event("lifecycle", true, "already installed; skipping re-register");
            return;
        }
        Context context2 = context;
        if (context2 == null) {
            event("lifecycle", false, "context unavailable; will retry");
            return;
        }
        if (!lifecycleCallbacksInstalled && context2 instanceof Application) {
            ((Application) context2).registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
                @Override
                public void onActivityCreated(Activity activity, Bundle bundle) {
                    try {
                        Bootstrap.event("activity_created", true, activity.getClass().getName());
                    } catch (Throwable th) {
                        Bootstrap.event("create_error", false, activity.getClass().getName() + ": " + th);
                    }
                }

                @Override
                public void onActivityStarted(Activity activity) {
                    try {
                        Bootstrap.event("activity_started", true, activity.getClass().getName());
                    } catch (Throwable th) {
                        Bootstrap.event("start_error", false, activity.getClass().getName() + ": " + th);
                    }
                }

                @Override
                public void onActivityResumed(Activity activity) {
                    try {
                        Bootstrap.resumedActivity = activity;
                        Bootstrap.event("activity_resumed", true,
                                Bootstrap.stateSummary(activity));
                    } catch (Throwable th) {
                        Bootstrap.event("resume_error", false,
                                activity.getClass().getName() + ": " + th);
                    }
                    try {
                        NativeUserInterface.resumed(activity);
                        Bootstrap.event("native_ui_resumed", true, activity.getClass().getName());
                    } catch (Throwable th) {
                        Bootstrap.event("resume_error", false,
                                "NativeUserInterface.resumed: " + th);
                    }
                    Bootstrap.triggerBootstrapSteps(activity, "onActivityResumed", true);
                    Bootstrap.startWatchdog("onActivityResumed");
                }

                @Override
                public void onActivityPostResumed(Activity activity) {
                    try {
                        boolean recovered = activity != Bootstrap.resumedActivity;
                        Bootstrap.resumedActivity = activity;
                        Bootstrap.event("activity_post_resumed", true,
                                Bootstrap.stateSummary(activity)
                                        + " recovered=" + recovered);
                        Bootstrap.triggerBootstrapSteps(activity, "onActivityPostResumed", true);
                        Bootstrap.startWatchdog("onActivityPostResumed");
                    } catch (Throwable th) {
                        Bootstrap.event("post_resume_error", false,
                                activity.getClass().getName() + ": " + th);
                    }
                }

                @Override
                public void onActivitySaveInstanceState(Activity activity, Bundle bundle) {
                    try {
                        Bootstrap.event("activity_save_instance_state", true, activity.getClass().getName());
                    } catch (Throwable th) {
                        Bootstrap.event("save_instance_state_error", false,
                                activity.getClass().getName() + ": " + th);
                    }
                }

                @Override
                public void onActivityPaused(Activity activity) {
                    try {
                        Bootstrap.handleActivityPaused(activity);
                    } catch (Throwable th) {
                        Bootstrap.event("pause_error", false,
                                activity.getClass().getName() + ": " + th);
                    }
                }

                @Override
                public void onActivityStopped(Activity activity) {
                    Bootstrap.event("activity_stopped", true, activity.getClass().getName());
                    try {
                        DocumentFiles.stopped(activity);
                    } catch (Throwable th) {
                        Bootstrap.event("stop_error", false,
                                activity.getClass().getName() + ": " + th);
                    }
                    if (Bootstrap.exiting) {
                        Bootstrap.event("exit_lifecycle", true, String.valueOf(activity.getClass().getName()) + ":stopped");
                    }
                }

                @Override
                public void onActivityDestroyed(Activity activity) {
                    Bootstrap.event("activity_destroyed", true, activity.getClass().getName());
                    Bootstrap.clearEditorAttached(activity, "destroyed");
                    if (Bootstrap.resumedActivity == activity) {
                        Bootstrap.resumedActivity = null;
                        Bootstrap.stopWatchdog("destroyed " + activity.getClass().getName());
                    }
                    try {
                        NativeUserInterface.paused(activity);
                    } catch (Throwable th) {
                        Bootstrap.event("destroy_error", false,
                                "NativeUserInterface.paused: " + th);
                    }
                    try {
                        DocumentFiles.destroyed(activity);
                    } catch (Throwable th) {
                        Bootstrap.event("destroy_error", false,
                                "DocumentFiles.destroyed: " + th);
                    }
                    try {
                        EditorOverlay.detach(activity);
                    } catch (Throwable th) {
                        Bootstrap.event("destroy_error", false,
                                "EditorOverlay.detach: " + th);
                    }
                    if (Bootstrap.exiting) {
                        Bootstrap.event("exit_lifecycle", true, String.valueOf(activity.getClass().getName()) + ":destroyed");
                    }
                }
            });
            lifecycleCallbacksInstalled = true;
        }
        if (!exitReceiverRegistered) {
            BroadcastReceiver broadcastReceiver = new BroadcastReceiver() {
                @Override
                public void onReceive(Context context3, Intent intent) {
                    try {
                        if (intent == null) {
                            return;
                        }
                        String stringExtra = intent.getStringExtra("request");
                        String currentRun = Bootstrap.run;
                        if (!Bootstrap.trustedSender(this) || currentRun == null
                                || "unknown".equals(currentRun)
                                || !currentRun.equals(intent.getStringExtra("run"))
                                || stringExtra == null
                                || !stringExtra.matches("[0-9a-f]{32}")
                                || Bootstrap.exitInProgress) {
                            return;
                        }
                        Bootstrap.exitInProgress = true;
                        Bootstrap.exiting = true;
                        Bootstrap.event("exit_request", true, stringExtra);
                        String strPause = null;
                        try {
                            strPause = NativeBridge.pause();
                        } catch (Throwable th) {
                            Bootstrap.event("exit_pause", false, "pause threw: " + th);
                        }
                        if (strPause != null) {
                            Bootstrap.event("exit_pause", true, strPause);
                        }
                        MAIN.post(new Runnable() {
                            @Override
                            public void run() {
                                try {
                                    Context ctx = Bootstrap.context;
                                    Object systemService = ctx == null ? null
                                            : ctx.getSystemService("activity");
                                    if (!(systemService instanceof ActivityManager)) {
                                        Bootstrap.exitInProgress = false;
                                        Bootstrap.event("exit_complete", false,
                                                "ActivityManager unavailable");
                                        return;
                                    }
                                    final ActivityManager manager =
                                            (ActivityManager) systemService;
                                    Iterator<ActivityManager.AppTask> it =
                                            manager.getAppTasks().iterator();
                                    while (it.hasNext()) {
                                        try {
                                            it.next().finishAndRemoveTask();
                                        } catch (Throwable th) {
                                        }
                                    }
                                    Bootstrap.event("exit_dispatched", true,
                                            "application tasks requested to finish");
                                    MAIN.postDelayed(new Runnable() {
                                        int attempts;

                                        @Override
                                        public void run() {
                                            try {
                                                if (manager.getAppTasks().isEmpty()) {
                                                    Bootstrap.exitInProgress = false;
                                                    String status = null;
                                                    try {
                                                        status = NativeBridge.status(0L);
                                                    } catch (Throwable th) {
                                                    }
                                                    Bootstrap.event("exit_complete",
                                                            true, status, true);
                                                    return;
                                                }
                                            } catch (Throwable th) {
                                            }
                                            int i3 = this.attempts + 1;
                                            this.attempts = i3;
                                            if (i3 >= 100) {
                                                Bootstrap.exitInProgress = false;
                                                Bootstrap.event("exit_complete", false,
                                                        "application tasks did not finish");
                                            } else {
                                                MAIN.postDelayed(this, 100L);
                                            }
                                        }
                                    }, 100L);
                                } catch (Throwable th) {
                                    Bootstrap.exitInProgress = false;
                                    Bootstrap.event("exit_complete", false,
                                            "exit dispatch failed: " + th);
                                }
                            }
                        });
                    } catch (Throwable th) {
                        Bootstrap.event("exit_error", false, "onReceive: " + th);
                    }
                }
            };
            context2.registerReceiver(broadcastReceiver,
                    new IntentFilter("org.dev.runtime744.EXIT_APPLICATION"),
                    Build.VERSION.SDK_INT >= 33 ? 2 : 0);
            exitReceiver = broadcastReceiver;
            exitReceiverRegistered = true;
        }
        if (!executeReceiverRegistered) {
            BroadcastReceiver broadcastReceiver2 = new BroadcastReceiver() {
                @Override
                public void onReceive(Context context3, Intent intent) {
                    try {
                        if (intent == null) {
                            return;
                        }
                        String currentRun = Bootstrap.run;
                        if (!Bootstrap.trustedSender(this) || currentRun == null
                                || "unknown".equals(currentRun)
                                || !currentRun.equals(intent.getStringExtra("run"))
                                || Bootstrap.exiting) {
                            return;
                        }
                        if (intent.getBooleanExtra("list", false)) {
                            String status = null;
                            try {
                                status = NativeBridge.status(0L);
                            } catch (Throwable th) {
                            }
                            Bootstrap.event("execute_list", status != null, status, true);
                            return;
                        }
                        long longExtra = intent.getLongExtra("cancel", 0L);
                        if (longExtra > 0) {
                            boolean cancelled = false;
                            try {
                                cancelled = NativeBridge.cancel(longExtra);
                            } catch (Throwable th) {
                            }
                            Bootstrap.event("execute_cancel", cancelled,
                                    Long.toString(longExtra));
                            return;
                        }
                        final String name = intent.getStringExtra("script");
                        if (name == null || !name.matches("[A-Za-z0-9_.-]{1,64}")) {
                            Bootstrap.event("execute", false, "script name rejected");
                            return;
                        }
                        if (Bootstrap.executing.incrementAndGet() > 4) {
                            Bootstrap.executing.decrementAndGet();
                            Bootstrap.event("execute", false,
                                    "too many scripts are already running");
                            return;
                        }
                        try {
                            new Thread(new Runnable() {
                                @Override
                                public void run() {
                                    try {
                                        Bootstrap.executeFile(name);
                                    } catch (Throwable th) {
                                        Bootstrap.event("execute", false,
                                                "executeFile threw: " + th);
                                    } finally {
                                        Bootstrap.executing.decrementAndGet();
                                    }
                                }
                            }, "runtime744-execute").start();
                        } catch (Throwable th) {
                            Bootstrap.executing.decrementAndGet();
                            Bootstrap.event("execute", false,
                                    "execute thread failed: " + th);
                        }
                    } catch (Throwable th) {
                        Bootstrap.event("execute_error", false, "onReceive: " + th);
                    }
                }
            };
            context2.registerReceiver(broadcastReceiver2,
                    new IntentFilter("org.dev.runtime744.EXECUTE_SCRIPT"),
                    Build.VERSION.SDK_INT < 33 ? 0 : 2);
            executeReceiver = broadcastReceiver2;
            executeReceiverRegistered = true;
        }
        lifecycleInstalled = lifecycleCallbacksInstalled
                && exitReceiverRegistered && executeReceiverRegistered;
    }

    private static String expectedMainActivity() {
        String name = mainActivityName;
        if (name == null) {
            try {
                name = clientSetting("main_activity");
            } catch (Throwable th) {
                name = "";
                event("main_activity", false, "client profile unavailable: " + th);
            }
            mainActivityName = name;
        }
        return name;
    }

    private static boolean isMainActivity(Activity activity) {
        if (activity == null) {
            return false;
        }
        String name = expectedMainActivity();
        return !name.isEmpty() && activity.getClass().getName().equals(name);
    }

    private static boolean attachWindowStable(Activity activity) {
        try {
            long now = SystemClock.elapsedRealtime();
            if (attachFirstAttemptActivity != activity) {
                attachFirstAttemptActivity = activity;
                attachFirstAttemptMs = now;
            }
            boolean decorAttached = false;
            try {
                decorAttached = activity.getWindow() != null
                        && activity.getWindow().getDecorView() != null
                        && activity.getWindow().getDecorView()
                                .isAttachedToWindow();
            } catch (Throwable th) {
            }
            boolean focused = activityHasFocus(activity);
            long waited = now - attachFirstAttemptMs;
            if (decorAttached && (focused || waited >= ATTACH_FOCUS_GRACE_MS)) {
                if (!focused) {
                    event("editor_attach_gate", true,
                            "focus grace expired after " + waited
                                    + "ms; attaching without window focus "
                                    + activity.getClass().getName());
                }
                return true;
            }
            String skip = "window_unstable decorAttached=" + decorAttached
                    + " focus=" + focused + " waitedMs=" + waited;
            if (!skip.equals(lastAttachSkip)) {
                lastAttachSkip = skip;
                event("editor_attach_deferred", true, skip + " "
                        + activity.getClass().getName());
            }
            scheduleAttachRetry(activity);
            return false;
        } catch (Throwable th) {
            event("editor_attach_gate_error", false, "gate: " + th);
            return true;
        }
    }

    private static void scheduleAttachRetry(final Activity activity) {
        if (attachRetryPosted) {
            return;
        }
        attachRetryPosted = true;
        MAIN.postDelayed(new Runnable() {
            @Override
            public void run() {
                attachRetryPosted = false;
                try {
                    Activity target = activity == resumedActivity
                            ? activity : resumedActivity;
                    if (target != null && !target.isFinishing()
                            && !target.isDestroyed()) {
                        ensureEditorAttached(target);
                    }
                } catch (Throwable th) {
                    event("editor_attach_error", false, "retry: " + th);
                }
            }
        }, ATTACH_RETRY_MS);
    }

    private static boolean attachEditor(Activity activity) {
        if (activity == null) {
            return false;
        }
        if (editorAttachedNow(activity)) {
            return true;
        }
        if (!editorReady) {
            if (!"editor_not_ready".equals(lastAttachSkip)) {
                lastAttachSkip = "editor_not_ready";
                event("editor_attach_skip", true, "editor_not_ready "
                        + activity.getClass().getName());
            }
            return false;
        }
        if (!isMainActivity(activity)) {
            logMainMismatch(activity, "attachEditor");
            return false;
        }
        if (!attachWindowStable(activity)) {
            return false;
        }
        try {
            String startKey = activity.getClass().getName();
            if (!startKey.equals(lastAttachStart)) {
                lastAttachStart = startKey;
                event("editor_attach_start", true, startKey
                        + " focus=" + activityHasFocus(activity));
            }
            boolean attached = EditorOverlay.attach(activity);
            editorAttached = attached;
            editorAttachedActivity = attached ? activity : null;
            if (attached) {
                lastAttachStart = null;
                lastAttachSkip = null;
                attachFirstAttemptActivity = null;
                attachFirstAttemptMs = 0L;
                event("editor_attach", true,
                        activity.getClass().getName() + " attached=true"
                                + " focus=" + activityHasFocus(activity));
            } else {
                String skip = "attach_failed:" + activity.getClass().getName();
                if (!skip.equals(lastAttachSkip)) {
                    lastAttachSkip = skip;
                    event("editor_attach", false,
                            activity.getClass().getName() + " attached=false"
                                    + " focus=" + activityHasFocus(activity));
                }
            }
            return attached;
        } catch (Throwable th) {
            editorAttached = false;
            editorAttachedActivity = null;
            String skip = "attach_threw:" + activity.getClass().getName();
            if (!skip.equals(lastAttachSkip)) {
                lastAttachSkip = skip;
                event("editor_attach", false, activity.getClass().getName() + ": " + th);
            }
            return false;
        }
    }

    static boolean wantsSensorLandscape() {
        return sensorLandscape && editorReady;
    }

    static void syncDefaultOrientation(Activity activity) {
        try {
            if (activity == null || activity.isFinishing()
                    || activity.isDestroyed() || !sensorLandscape
                    || !editorReady || !isMainActivity(activity)) {
                return;
            }
            int requestedOrientation = activity.getRequestedOrientation();
            if (requestedOrientation == 2 || requestedOrientation == -1) {
                activity.setRequestedOrientation(6);
            }
        } catch (Throwable th) {
            event("orientation_error", false, "syncDefaultOrientation: " + th);
        }
    }

    private static void ensureEditorAttached(final Activity activity) {
        try {
            ensureEditorAttachedInner(activity);
        } catch (Throwable th) {
            event("editor_attach_error", false,
                    (activity == null ? "null" : activity.getClass().getName()) + ": " + th);
        }
    }

    private static void ensureEditorAttachedInner(final Activity activity) {
        if (editorAttachedNow(activity)) {
            return;
        }
        String skip = null;
        if (activity == null) {
            skip = "activity_null";
        } else if (activity != resumedActivity) {
            skip = "not_resumed:" + activity.getClass().getName();
        } else if (activity.isFinishing() || activity.isDestroyed()) {
            skip = "finishing_or_destroyed:" + activity.getClass().getName();
        } else if (!editorReady) {
            skip = "editor_not_ready";
        } else if (!isMainActivity(activity)) {
            logMainMismatch(activity, "ensureEditorAttached");
            skip = "not_main:" + activity.getClass().getName();
        }
        if (skip != null) {
            if (!skip.equals(lastAttachSkip)) {
                lastAttachSkip = skip;
                event("editor_attach_skip", true, skip + " " + stateSummary(activity));
            }
            return;
        }
        if (activity != attachEpochActivity) {
            editorActivityEpoch++;
            attachEpochActivity = activity;
            removeAttachListeners();
        }
        final int epoch = editorActivityEpoch;
        syncDefaultOrientation(activity);
        if (attachEditor(activity)) {
            removeAttachListeners();
            return;
        }
        if (attachListenersPending) {
            return;
        }
        final View root = activity.findViewById(R.id.content);
        if (root == null) {
            if (!"content_root_null".equals(lastAttachSkip)) {
                lastAttachSkip = "content_root_null";
                event("editor_attach_skip", true, "content_root_null "
                        + activity.getClass().getName());
            }
            return;
        }
        final View.OnAttachStateChangeListener[] attachRef =
                new View.OnAttachStateChangeListener[1];
        final ViewTreeObserver.OnGlobalLayoutListener layoutListener =
                new ViewTreeObserver.OnGlobalLayoutListener() {
            @Override
            public void onGlobalLayout() {
                try {
                    boolean z = epoch == Bootstrap.editorActivityEpoch
                            && activity == Bootstrap.resumedActivity
                            && !activity.isFinishing() && !activity.isDestroyed();
                    if (!z || Bootstrap.attachEditor(activity)) {
                        if (z) {
                            Bootstrap.syncDefaultOrientation(activity);
                        }
                        Bootstrap.removeAttachListeners();
                    }
                } catch (Throwable th) {
                    Bootstrap.event("editor_attach_error", false,
                            "onGlobalLayout: " + th);
                }
            }
        };
        attachRef[0] = new View.OnAttachStateChangeListener() {
            @Override
            public void onViewAttachedToWindow(View view) {
                try {
                    boolean z = epoch == Bootstrap.editorActivityEpoch
                            && activity == Bootstrap.resumedActivity
                            && !activity.isFinishing() && !activity.isDestroyed();
                    if (!z || Bootstrap.attachEditor(activity)) {
                        if (z) {
                            Bootstrap.syncDefaultOrientation(activity);
                        }
                        Bootstrap.removeAttachListeners();
                    }
                } catch (Throwable th) {
                    Bootstrap.event("editor_attach_error", false,
                            "onViewAttachedToWindow: " + th);
                }
            }

            @Override
            public void onViewDetachedFromWindow(View view) {
                Bootstrap.removeAttachListeners();
            }
        };
        try {
            root.getViewTreeObserver().addOnGlobalLayoutListener(layoutListener);
            root.addOnAttachStateChangeListener(attachRef[0]);
        } catch (Throwable th) {
            try {
                if (root.getViewTreeObserver().isAlive()) {
                    root.getViewTreeObserver()
                            .removeOnGlobalLayoutListener(layoutListener);
                }
            } catch (Throwable ignored) {
            }
            event("editor_attach_error", false,
                    "listener registration: " + th);
            return;
        }
        attachListenerRoot = root;
        attachLayoutListener = layoutListener;
        attachStateListener = attachRef[0];
        attachListenersPending = true;
    }

    private static void executeFile(String str) {
        byte[] bArrScriptSource = NativeBridge.scriptSource(str);
        if (bArrScriptSource == null || bArrScriptSource.length == 0) {
            event("execute", false, "cannot read " + str + " from the script directory");
            return;
        }
        long jSubmit = NativeBridge.submit(bArrScriptSource);
        event("execute_submitted", jSubmit > 0, "{\"script\":" + quote(str) + ",\"ticket\":" + jSubmit + "}", true);
        if (jSubmit <= 0) {
            event("execute", false, "submit rejected: " + NativeBridge.lastSubmitError());
            return;
        }
        long jElapsedRealtime = SystemClock.elapsedRealtime() + SCRIPT_TIMEOUT;
        String str2 = "";
        while (SystemClock.elapsedRealtime() < jElapsedRealtime && !exiting) {
            String strStatus = NativeBridge.status(jSubmit);
            String strJobState = strStatus == null ? null
                    : NativeBridge.jobState(strStatus);
            if (strJobState == null || strJobState.length() == 0) {
                event("execute", false, "invalid status record");
                return;
            }
            if (!strJobState.equals(str2)) {
                event("execute_state", true, strStatus, true);
                str2 = strJobState;
            }
            if (strJobState.equals("completed") || strJobState.equals("native_error") || strJobState.equals("cancelled") || strJobState.equals("heap_closed") || strJobState.equals("failed")) {
                event("execute", strJobState.equals("completed"), strStatus, true);
                return;
            }
            SystemClock.sleep(100L);
        }
        event("execute", false, "script did not finish within its window");
    }

    private static File eclipseRoot() {
        File externalStorageDirectory = Environment.getExternalStorageDirectory();
        if (externalStorageDirectory == null) {
            return null;
        }
        return new File(externalStorageDirectory, "Eclipse");
    }

    private static File legacyRoot() {
        Context context2 = context;
        File filesDir = context2 == null ? null : context2.getFilesDir();
        if (filesDir == null) {
            return null;
        }
        return new File(filesDir, "runtime744");
    }

    private static boolean hasStoragePermission() {
        try {
            if (context == null) {
                return false;
            }
            return Build.VERSION.SDK_INT >= 30 ? Environment.isExternalStorageManager() : context.checkSelfPermission("android.permission.WRITE_EXTERNAL_STORAGE") == 0;
        } catch (Throwable th) {
            event("storage_permission_error", false, "hasStoragePermission: " + th);
            return false;
        }
    }

    private static void migrateLegacyCrashes(File file, File file2) {
        if (file == null || file2 == null || !file.isDirectory()) {
            return;
        }
        if (file2.exists() || file2.mkdirs()) {
            File[] fileArrListFiles = file.listFiles();
            if (fileArrListFiles == null) {
                return;
            }
            int migrated = 0;
            for (File file3 : fileArrListFiles) {
                if (migrated >= 64) {
                    break;
                }
                if (file3.isFile()) {
                    migrated++;
                    File file4 = new File(file2, file3.getName());
                    if (!file4.exists() && !file3.renameTo(file4)) {
                        try (FileInputStream fileInputStream = new FileInputStream(file3);
                             FileOutputStream fileOutputStream = new FileOutputStream(file4)) {
                            byte[] bArr = new byte[16384];
                            int i3;
                            while ((i3 = fileInputStream.read(bArr)) > 0) {
                                fileOutputStream.write(bArr, 0, i3);
                            }
                            file3.delete();
                        } catch (Exception e2) {
                            file4.delete();
                        }
                    }
                }
            }
        }
    }

    private static void installCrashHandler() {
        if (context == null
                || !crashHandlerInProgress.compareAndSet(false, true)) {
            return;
        }
        try {
            installCrashHandlerInner();
        } catch (Throwable th) {
            event("crash_handler", false, "installCrashHandler: " + th);
        } finally {
            crashHandlerInProgress.set(false);
        }
    }

    private static void installCrashHandlerInner() {
        File fileEclipseRoot;
        if (hasStoragePermission() && (fileEclipseRoot = eclipseRoot()) != null) {
            File file = new File(fileEclipseRoot, "Crashes");
            if (file.isDirectory() || file.mkdirs()) {
                if (crashHandlerReady && file.getAbsolutePath().equals(crashHandlerDir)) {
                    return;
                }
                File externalFilesDir = context.getExternalFilesDir(null);
                if (externalFilesDir != null) {
                    migrateLegacyCrashes(new File(externalFilesDir, "crashes"), file);
                }
                nativeStep("crash_handler", NativeBridge.installCrashHandler(context, file.getAbsolutePath()));
                crashHandlerReady = true;
                crashHandlerDir = file.getAbsolutePath();
                return;
            }
        }
        if (crashHandlerReady) {
            return;
        }
        File externalFilesDir2 = context.getExternalFilesDir(null);
        if (externalFilesDir2 == null) {
            event("crash_handler", false, "external files directory unavailable");
        } else {
            File fallback = new File(externalFilesDir2, "crashes");
            nativeStep("crash_handler", NativeBridge.installCrashHandler(context, fallback.getAbsolutePath()));
            crashHandlerReady = true;
            crashHandlerDir = fallback.getAbsolutePath();
        }
    }

    private static File fallbackRoot() {
        try {
            if (context == null) {
                return null;
            }
            File ext = context.getExternalFilesDir(null);
            if (ext != null) {
                return new File(ext, "Eclipse");
            }
            File files = context.getFilesDir();
            return files == null ? null : new File(files, "Eclipse");
        } catch (Throwable th) {
            return null;
        }
    }

    private static int migrateFallbackTree(File from, File to, int[] budget) {
        return migrateFallbackTree(from, to, budget, 0);
    }

    private static int migrateFallbackTree(File from, File to, int[] budget,
            int depth) {
        int copied = 0;
        try {
            if (from == null || to == null || budget[0] <= 0 || depth > 8
                    || !from.isDirectory()) {
                return 0;
            }
            if (!to.isDirectory() && !to.mkdirs()) {
                return 0;
            }
            File[] children = from.listFiles();
            if (children == null) {
                return 0;
            }
            for (File child : children) {
                if (budget[0] <= 0) {
                    break;
                }
                File dest = new File(to, child.getName());
                if (child.isDirectory()) {
                    budget[0]--;
                    copied += migrateFallbackTree(child, dest, budget,
                            depth + 1);
                } else if (child.isFile() && !dest.exists()) {
                    long size = child.length();
                    if (size > budget[1]) {
                        continue;
                    }
                    budget[0]--;
                    budget[1] -= (int) Math.min(size, Integer.MAX_VALUE);
                    try (FileInputStream in = new FileInputStream(child);
                         FileOutputStream out = new FileOutputStream(dest)) {
                        byte[] buf = new byte[16384];
                        int n;
                        while ((n = in.read(buf)) > 0) {
                            out.write(buf, 0, n);
                        }
                        copied++;
                    } catch (Throwable th) {
                        dest.delete();
                    }
                }
            }
        } catch (Throwable th) {
        }
        return copied;
    }

    private static void migrateFallbackToExternal(File externalRoot) {
        try {
            File fallback = fallbackRoot();
            if (fallback == null || externalRoot == null
                    || fallback.getAbsolutePath().equals(
                            externalRoot.getAbsolutePath())) {
                return;
            }
            int copied = 0;
            int[] budget = {256, 8388608};
            for (String dir : new String[]{"Internals", "Scripts",
                    "Autoexecute", "Workspace"}) {
                copied += migrateFallbackTree(new File(fallback, dir),
                        new File(externalRoot, dir), budget);
            }
            if (copied > 0) {
                event("storage_migrate", true, copied
                        + " file(s) copied fallback -> "
                        + externalRoot.getAbsolutePath());
            }
        } catch (Throwable th) {
            event("storage_migrate", false, "migrate: " + th);
        }
    }

    private static boolean configureRoot(File root, boolean external) {
        if (root == null) {
            return false;
        }
        File legacy = legacyRoot();
        boolean logWorkspace = !workspaceFailureLogged;
        if (logWorkspace) {
            event("workspace_configure_start", true,
                    root.getAbsolutePath() + " external=" + external
                            + " permission=" + hasStoragePermission());
        }
        boolean ok;
        try {
            ok = NativeBridge.configureWorkspace(root.getAbsolutePath(),
                    legacy == null ? "" : legacy.getAbsolutePath());
        } catch (Throwable th) {
            if (logWorkspace) {
                workspaceFailureLogged = true;
                event("workspace", false, "configureWorkspace threw: " + th);
            }
            return false;
        }
        if (ok) {
            workspaceFailureLogged = false;
            event("workspace", true, root.getAbsolutePath()
                    + (external ? "" : " (app-private fallback)"));
        } else if (logWorkspace) {
            workspaceFailureLogged = true;
            event("workspace", false, root.getAbsolutePath()
                    + " external=" + external);
        }
        return ok;
    }

    private static boolean configureFallbackStorage() {
        if (fallbackStorageReady) {
            return true;
        }
        File fallback = fallbackRoot();
        if (fallback == null) {
            logStorageState("fallback_unavailable");
            return false;
        }
        if (!configureRoot(fallback, false)) {
            logStorageState("fallback_configure_failed");
            return false;
        }
        fallbackStorageReady = true;
        fallbackStorageRoot = fallback.getAbsolutePath();
        installCrashHandler();
        logStorageState("fallback_ready_no_permission");
        return true;
    }

    private static boolean configureEclipseStorage() {
        if (storageReady) {
            return true;
        }
        if (!initInProgress.compareAndSet(false, true)) {
            return false;
        }
        try {
            return configureEclipseStorageInner();
        } finally {
            initInProgress.set(false);
        }
    }

    private static boolean configureEclipseStorageInner() {
        if (storageReady) {
            return true;
        }
        try {
            if (!hasStoragePermission()) {
                configureFallbackStorage();
                return false;
            }
            File externalRoot = eclipseRoot();
            if (externalRoot == null) {
                configureFallbackStorage();
                logStorageState("external_root_unavailable");
                return false;
            }
            File crashes = new File(externalRoot, "Crashes");
            if (!crashes.exists()) {
                crashes.mkdirs();
            }
            File externalFilesDir = context == null ? null
                    : context.getExternalFilesDir(null);
            if (externalFilesDir != null) {
                migrateLegacyCrashes(
                        new File(externalFilesDir, "crashes"), crashes);
            }
            migrateFallbackToExternal(externalRoot);
            if (!configureRoot(externalRoot, true)) {
                configureFallbackStorage();
                logStorageState("configure_failed_fallback_live");
                return false;
            }
            storageReady = true;
            installCrashHandler();
            breadcrumb("storage_ready editor_next");
            logStorageState("ready");
            return true;
        } catch (Throwable th) {
            if (!workspaceFailureLogged) {
                workspaceFailureLogged = true;
                event("workspace", false,
                        "configureEclipseStorage threw: " + th);
            }
            try {
                configureFallbackStorage();
            } catch (Throwable ignored) {
            }
            return false;
        }
    }

    private static void logStorageState(String state) {
        if (!state.equals(lastStorageState)) {
            lastStorageState = state;
            event("storage_state", !"configure_failed".equals(state), state
                    + " gate=" + gateOpened + " editor=" + editorReady);
        }
    }

    private static void enableAndAttachEditor(Activity activity) {
        if (!initInProgress.compareAndSet(false, true)) {
            return;
        }
        try {
            enableAndAttachEditorInner(activity);
        } finally {
            initInProgress.set(false);
        }
    }

    private static void enableAndAttachEditorInner(Activity activity) {
        Activity target0 = activity == null ? resumedActivity : activity;
        if (target0 == null) {
            if (!editorEnableDeferredLogged) {
                editorEnableDeferredLogged = true;
                event("editor_enable_deferred", true, "no resumed activity; watchdog/resume will retry");
            }
            return;
        }
        editorEnableDeferredLogged = false;
        if (!editorReady) {
            boolean logEnable = !editorEnableFailureLogged;
            if (logEnable) {
                event("editor_enable_start", true, target0.getClass().getName()
                        + " storage=" + storageReady + " engine=" + engineInstalled);
            }
            String failure = null;
            try {
                editorReady = NativeBridge.enableEditor();
                if (!editorReady) {
                    failure = "enableEditor returned false";
                }
            } catch (Throwable th) {
                editorReady = false;
                failure = "enableEditor threw: " + th;
            }
            if (editorReady) {
                editorEnableFailureLogged = false;
                event("editor_ready", true, "native ImGui editor storage=" + storageReady
                        + " engine=" + engineInstalled);
            } else if (logEnable) {
                editorEnableFailureLogged = true;
                event("editor_ready", false, failure + " storage=" + storageReady
                        + " engine=" + engineInstalled + "; watchdog retries silently");
            }
        }
        if (editorReady) {
            final Activity target = activity == null ? resumedActivity : activity;
            if (target != null && editorAttachedNow(target)) {
                return;
            }
            if (target != null) {
                MAIN.post(new Runnable() {
                    @Override
                    public void run() {
                        try {
                            Bootstrap.ensureEditorAttached(target);
                        } catch (Throwable th) {
                            Bootstrap.event("editor_attach_error", false, "posted attach: " + th);
                        }
                    }
                });
            }
        }
    }

    private static void ensureStorageAndEditor(Activity activity) {
        if (!assetsReady()) {
            String skip = "assets=" + assetsConfigured
                    + " engine=" + engineInstalled
                    + " engineAttempted=" + engineAttempted
                    + " context=" + (context != null);
            if (!skip.equals(lastStorageSkip)) {
                lastStorageSkip = skip;
                event("storage_editor_skip", true, skip);
            }
            return;
        }
        lastStorageSkip = null;
        try {
            configureEclipseStorage();
            if (initInProgress.get()) {
                return;
            }
            enableAndAttachEditor(activity);
        } catch (Throwable th) {
            event("storage_editor_error", false,
                    (activity == null ? "null" : activity.getClass().getName()) + ": " + th);
        }
    }

    public static void afterRobloxLoad(Context context2) throws IOException {
        if (!started.compareAndSet(false, true)) {
            event("bootstrap_reentry", true, "already started " + stateSummary(resumedActivity));
            if (context2 instanceof Activity) {
                resumedActivity = (Activity) context2;
                triggerBootstrapSteps(resumedActivity, "bootstrap_reentry", true);
                startWatchdog("bootstrap_reentry");
            }
            return;
        }
        {
            begin = SystemClock.elapsedRealtime();
            if (context2 == null) {
                started.set(false);
                event("bootstrap_error", false, "application context unavailable");
                return;
            }
            Context applicationContext = null;
            try {
                applicationContext = context2.getApplicationContext();
            } catch (Throwable th) {
            }
            context = applicationContext != null ? applicationContext : context2;
            installUncaughtHandler();
            breadcrumb("bootstrap_start permission=" + hasStoragePermission());
            try {
                PlatformServices.initialize(context);
            } catch (Throwable th) {
                event("bootstrap_error", false, "PlatformServices.initialize: " + th);
            }
            if (context2 instanceof Activity) {
                resumedActivity = (Activity) context2;
            }
            try {
                installExitControl();
                event("lifecycle", true, "installed");
            } catch (Throwable th) {
                event("bootstrap_error", false, "installExitControl: " + th);
            }
            String[] strArrConfiguration;
            try {
                strArrConfiguration = NativeBridge.configuration(context);
            } catch (Throwable th) {
                started.set(false);
                event("bootstrap_error", false, "configuration threw: " + th);
                return;
            }
            if (strArrConfiguration == null || strArrConfiguration.length != 4
                    || strArrConfiguration[0] == null
                    || strArrConfiguration[1] == null
                    || strArrConfiguration[2] == null
                    || strArrConfiguration[3] == null) {
                started.set(false);
                event("bootstrap_error", false, "invalid or unavailable configuration");
                return;
            }
            try {
                byte[] configBytes = NativeBridge.asset(context, "config.json");
                if (configBytes == null) {
                    started.set(false);
                    event("bootstrap_error", false, "config asset unavailable");
                    return;
                }
                JSONObject jSONObject = new JSONObject(new String(configBytes, StandardCharsets.UTF_8));
                interactive = jSONObject.optBoolean("interactive", false);
                sensorLandscape = "sensor-landscape".equals(jSONObject.optString("game_orientation", "sensor-landscape"));
                run = strArrConfiguration[0];
                String str = strArrConfiguration[1];
                event("bootstrap", true, str);
                if (!strArrConfiguration[2].equals("1") || str.equals("disabled")) {
                    event("probe_blocked", false, "runtime gate is closed; no native probe or hook installed");
                    logGateBlocked("mode_disabled_or_unconfirmed");
                    return;
                }
                installCrashHandler();
                event("preflight_start", true, "after Roblox System.loadLibrary");
                String preflightResult = null;
                try {
                    preflightResult = NativeBridge.preflight();
                } catch (Throwable th) {
                    event("preflight", false, "preflight threw: " + th);
                }
                if (preflightResult != null) {
                    nativeStep("preflight", preflightResult);
                }
                if (str.equals("preflight")) {
                    event("complete", true, str);
                    return;
                }
                event("owned_vm_start", true, "isolated VM lifecycle");
                String ownedResult = null;
                try {
                    ownedResult = NativeBridge.probeOwnedVm();
                } catch (Throwable th) {
                    event("owned_vm", false, "probeOwnedVm threw: " + th);
                }
                if (ownedResult != null) {
                    nativeStep("owned_vm", ownedResult);
                }
                if (str.equals("owned")) {
                    event("complete", true, str);
                    return;
                }
                if (!str.equals("engine") || !strArrConfiguration[3].equals("1")) {
                    event("bootstrap_error", false, "engine mode requires explicit emulator confirmation");
                    logGateBlocked("engine_mode_unconfirmed");
                    return;
                }
                if (!interactive) {
                    event("bootstrap_error", false, "engine mode requires the development executor");
                    logGateBlocked("not_interactive");
                    return;
                }
                configureEclipseStorage();
                gateRetryArmed = true;
                event("gate_retry_armed", true, stateSummary(resumedActivity));
                tryOpenGate("afterRobloxLoad");
                if (resumedActivity != null) {
                    triggerBootstrapSteps(resumedActivity, "afterRobloxLoad", true);
                    startWatchdog("afterRobloxLoad");
                } else {
                    event("trigger_waiting_resume", true,
                            "no resumed activity yet; resume/postResume will trigger immediately, watchdog then retries every "
                                    + WATCHDOG_MS + "ms " + stateSummary(null));
                }
                String strStart = null;
                try {
                    strStart = ControlServer.start(context, run);
                } catch (Throwable th) {
                    event("control_ready", false, "control server threw: " + th);
                }
                event("control_ready", strStart != null, strStart == null ? "control server unavailable" : "{\"ready\":true}", true);
                event("bootstrap_state", true, "gate=" + gateOpened
                        + " assets=" + assetsConfigured + " engine=" + engineInstalled
                        + " engineAttempted=" + engineAttempted
                        + " storage=" + storageReady
                        + " fallback=" + fallbackStorageReady
                        + " editor=" + editorReady
                        + " permission=" + hasStoragePermission());
            } catch (Exception e2) {
                event("bootstrap_error", false, "bootstrap failed: " + e2);
            } catch (Throwable th) {
                event("bootstrap_error", false, "bootstrap failed: " + th);
            }
        }
    }}
// decompiled by kame_v1
