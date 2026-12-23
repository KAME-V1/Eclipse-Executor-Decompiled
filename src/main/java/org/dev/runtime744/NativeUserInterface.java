package org.dev.runtime744;

import android.R;
import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.DialogInterface;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.Window;
import android.widget.EditText;
import java.nio.charset.StandardCharsets;
import java.util.Map;
import java.util.concurrent.Callable;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;

final class NativeUserInterface {
    private static volatile Activity activity;
    private static volatile Context application;
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final ConcurrentHashMap<Long, Request> requests = new ConcurrentHashMap<>();

    private static native void reply(long j2, byte[] bArr);

    private static final class Request {
        Dialog dialog;
        boolean survivePause;

        private Request() {
        }
    }

    private NativeUserInterface() {
    }

    static void resumed(Activity activity2) {
        if (activity2 == null) {
            return;
        }
        Activity activity3 = activity;
        if (activity3 != null && activity3 != activity2) {
            paused(activity3);
        }
        activity = activity2;
        try {
            application = activity2.getApplicationContext();
        } catch (Throwable th) {
        }
        try {
            DocumentFiles.resumed();
        } catch (Throwable th) {
        }
    }

    static void paused(Activity activity2) {
        if (activity != activity2) {
            return;
        }
        try {
            for (Map.Entry<Long, Request> entry : requests.entrySet()) {
                try {
                    Request value = entry.getValue();
                    if (!value.survivePause) {
                        finish(entry.getKey().longValue(), 2,
                                "Application left the foreground");
                    }
                    if (value.dialog != null) {
                        value.dialog.dismiss();
                    }
                } catch (Throwable th) {
                }
            }
        } finally {
            if (activity == activity2) {
                activity = null;
            }
        }
    }

    static byte[] response(int i3, String str) {
        byte[] bytes = str.getBytes(StandardCharsets.UTF_8);
        byte[] bArr = new byte[bytes.length + 1];
        bArr[0] = (byte) i3;
        System.arraycopy(bytes, 0, bArr, 1, bytes.length);
        return bArr;
    }

    static byte[] onMain(Callable<byte[]> callable) {
        try {
            if (Looper.myLooper() == Looper.getMainLooper()) {
                return callable.call();
            }
            FutureTask futureTask = new FutureTask(callable);
            if (!MAIN.post(futureTask)) {
                return response(2, "UI dispatcher is unavailable");
            }
            try {
                return (byte[]) futureTask.get(3L, TimeUnit.SECONDS);
            } finally {
                MAIN.removeCallbacks(futureTask);
                futureTask.cancel(false);
            }
        } catch (Throwable e2) {
            return response(2, "UI request failed: " + e2.getClass().getSimpleName());
        }
    }

    static byte[] command(final int operation, byte[] bArr, byte[] bArr2, final int flags, final long token) {
        if (operation == 27) {
            return onMain(new Callable<byte[]>() {
                @Override
                public byte[] call() throws Exception {
                    return DeviceIdentity.reply(NativeUserInterface.application);
                }
            });
        }
        if (operation == 28) {
            return onMain(new Callable<byte[]>() {
                @Override
                public byte[] call() throws Exception {
                    return DeviceIdentity.materialReply(NativeUserInterface.application);
                }
            });
        }
        if (operation == 29) {
            return DeviceIdentity.infoReply();
        }
        if (operation >= 30 && operation <= 34) {
            return hostCommand(operation, bArr);
        }
        if (operation >= 14) {
            return DocumentFiles.command(operation, bArr, bArr2, flags, token);
        }
        if (bArr == null || bArr2 == null || bArr.length > 1048576 || bArr2.length > 4096) {
            return response(2, "Invalid UI text");
        }
        final String first = new String(bArr, StandardCharsets.UTF_8);
        final String second = new String(bArr2, StandardCharsets.UTF_8);
        return onMain(new Callable<byte[]>() {
            @Override
            public byte[] call() {
                return NativeUserInterface.execute(operation, first, second, flags, token);
            }
        });
    }

    private static byte[] hostCommand(final int operation, final byte[] content) {
        if (content == null || content.length > 1048576) {
            return response(2, "Invalid UI text");
        }
        final String text = new String(content, StandardCharsets.UTF_8);
        if (operation == 34) {
            return consoleInput();
        }
        return onMain(new Callable<byte[]>() {
            @Override
            public byte[] call() {
                Activity current = activity;
                Context context = application != null ? application : current;
                if (context == null) {
                    return response(2, "Application has no foreground activity");
                }
                if (operation == 30) {
                    ClipboardManager clipboard = (ClipboardManager)
                            context.getSystemService(Context.CLIPBOARD_SERVICE);
                    if (clipboard == null) {
                        return response(2, "Clipboard unavailable");
                    }
                    clipboard.setPrimaryClip(ClipData.newPlainText("Script", text));
                    return response(0, "");
                }
                if (operation == 31) {
                    ClipboardManager clipboard = (ClipboardManager)
                            context.getSystemService(Context.CLIPBOARD_SERVICE);
                    if (clipboard == null || !clipboard.hasPrimaryClip()) {
                        return response(0, "");
                    }
                    ClipData clip = clipboard.getPrimaryClip();
                    if (clip == null || clip.getItemCount() == 0) {
                        return response(0, "");
                    }
                    CharSequence value = clip.getItemAt(0).coerceToText(context);
                    if (value != null && value.length() > 1048576) {
                        return response(2, "Clipboard text too large");
                    }
                    return response(0, value == null ? "" : value.toString());
                }
                if (operation == 33) {
                    boolean active = current != null && !current.isFinishing()
                            && !current.isDestroyed() && current.hasWindowFocus();
                    return response(0, active ? "1" : "0");
                }
                return injectInput(current, text);
            }
        });
    }

    private static byte[] injectInput(Activity current, String payload) {
        if (current == null || current.isFinishing() || current.isDestroyed()) {
            return response(2, "Application has no foreground activity");
        }
        String[] parts = payload.split("\n", -1);
        if (parts.length < 3) {
            return response(2, "Invalid input request");
        }
        String action = parts[0];
        double a;
        double b;
        try {
            a = Double.parseDouble(parts[1]);
            b = Double.parseDouble(parts[2]);
        } catch (NumberFormatException e) {
            return response(2, "Invalid input request");
        }
        if (!Double.isFinite(a) || !Double.isFinite(b)) {
            return response(2, "Invalid input request");
        }
        View decor = current.getWindow() != null
                ? current.getWindow().getDecorView() : null;
        if (decor == null) {
            return response(2, "Application has no foreground activity");
        }
        long now = SystemClock.uptimeMillis();
        if (action.startsWith("key")) {
            if (a < 0 || a > 1000) {
                return response(2, "Invalid input request");
            }
            int keyCode = (int) a;
            if (action.equals("keypress") || action.equals("keyclick")) {
                decor.dispatchKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_DOWN, keyCode, 0));
            }
            if (action.equals("keyrelease") || action.equals("keyclick")) {
                decor.dispatchKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_UP, keyCode, 0));
            }
            return response(0, "");
        }
        float x = (float) a;
        float y = (float) b;
        int motion = -1;
        if (action.equals("mouse1press") || action.equals("mouse2press")) {
            motion = MotionEvent.ACTION_DOWN;
        } else if (action.equals("mouse1release") || action.equals("mouse2release")) {
            motion = MotionEvent.ACTION_UP;
        } else if (action.equals("mousemoveabs") || action.equals("mousemoverel")) {
            motion = MotionEvent.ACTION_MOVE;
        } else if (action.equals("mousescroll")) {
            motion = MotionEvent.ACTION_SCROLL;
        } else if (action.equals("mouse1click") || action.equals("mouse2click")) {
            MotionEvent down = MotionEvent.obtain(now, now, MotionEvent.ACTION_DOWN, x, y, 0);
            try {
                decor.dispatchTouchEvent(down);
            } finally {
                down.recycle();
            }
            motion = MotionEvent.ACTION_UP;
        }
        if (motion < 0) {
            return response(2, "Unknown input action");
        }
        MotionEvent event = MotionEvent.obtain(now, now, motion, x, y, 0);
        try {
            decor.dispatchTouchEvent(event);
        } finally {
            event.recycle();
        }
        return response(0, "");
    }

    private static byte[] consoleInput() {
        final Activity current = activity;
        if (current == null || current.isFinishing() || current.isDestroyed()) {
            return response(2, "Application has no foreground activity");
        }
        final CountDownLatch latch = new CountDownLatch(1);
        final String[] result = new String[1];
        final boolean[] accepted = new boolean[1];
        final Dialog[] dialogRef = new Dialog[1];
        boolean posted = MAIN.post(new Runnable() {
            @Override
            public void run() {
                try {
                    if (current.isFinishing() || current.isDestroyed()) {
                        latch.countDown();
                        return;
                    }
                    final EditText input = new EditText(current);
                    input.setSingleLine(true);
                    AlertDialog dialog = new AlertDialog.Builder(current)
                            .setTitle("Console input")
                            .setView(input)
                            .setPositiveButton("OK",
                                    new DialogInterface.OnClickListener() {
                                @Override
                                public void onClick(DialogInterface dialog,
                                        int which) {
                                    result[0] = input.getText().toString();
                                    accepted[0] = true;
                                    latch.countDown();
                                }
                            })
                            .setNegativeButton("Cancel",
                                    new DialogInterface.OnClickListener() {
                                @Override
                                public void onClick(DialogInterface dialog,
                                        int which) {
                                    latch.countDown();
                                }
                            })
                            .setOnCancelListener(
                                    new DialogInterface.OnCancelListener() {
                                @Override
                                public void onCancel(DialogInterface dialog) {
                                    latch.countDown();
                                }
                            })
                            .setOnDismissListener(
                                    new DialogInterface.OnDismissListener() {
                                @Override
                                public void onDismiss(DialogInterface dialog) {
                                    latch.countDown();
                                }
                            })
                            .create();
                    dialogRef[0] = dialog;
                    dialog.show();
                } catch (Throwable th) {
                    latch.countDown();
                }
            }
        });
        if (!posted) {
            return response(2, "UI dispatcher is unavailable");
        }
        try {
            if (!latch.await(120, TimeUnit.SECONDS)) {
                MAIN.post(new Runnable() {
                    @Override
                    public void run() {
                        try {
                            if (dialogRef[0] != null) {
                                dialogRef[0].dismiss();
                            }
                        } catch (Throwable th) {
                        }
                    }
                });
                return response(2, "Console input timed out");
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return response(2, "Console input interrupted");
        }
        return accepted[0] ? response(0, result[0] == null ? "" : result[0])
                : response(2, "Console input cancelled");
    }

    static void cancel(final long token) {
        final Request request = requests.remove(Long.valueOf(token));
        if (request == null) {
            return;
        }
        MAIN.post(new Runnable() {
            @Override
            public void run() {
                try {
                    if (request.dialog != null) {
                        request.dialog.dismiss();
                    }
                } catch (Throwable th) {
                }
                try {
                    DocumentFiles.cancel(token);
                } catch (Throwable th) {
                }
            }
        });
    }

    static int focused() {
        byte[] bArrOnMain = onMain(new Callable<byte[]>() {
            @Override
            public byte[] call() {
                boolean z = NativeUserInterface.activity != null && NativeUserInterface.activity.hasWindowFocus();
                for (Request request : NativeUserInterface.requests.values()) {
                    Window window = request.dialog == null ? null
                            : request.dialog.getWindow();
                    z |= window != null && window.getDecorView() != null
                            && window.getDecorView().hasWindowFocus();
                }
                return NativeUserInterface.response(0, z ? "1" : "0");
            }
        });
        if (bArrOnMain.length == 2 && bArrOnMain[0] == 0) {
            return bArrOnMain[1] - 48;
        }
        return -1;
    }

    private static void finish(long j2, int i3, String str) {
        deliver(j2, response(i3, str));
    }

    private static void deliver(long j2, byte[] bArr) {
        if (requests.remove(Long.valueOf(j2)) != null) {
            try {
                reply(j2, bArr);
            } catch (Throwable th) {
            }
        }
    }

    private static boolean allocate(long j2, boolean z) {
        if (j2 > 0) {
            ConcurrentHashMap<Long, Request> concurrentHashMap = requests;
            if (concurrentHashMap.size() < 16) {
                Request request = new Request();
                request.survivePause = z;
                return concurrentHashMap.putIfAbsent(Long.valueOf(j2), request) == null;
            }
        }
        return false;
    }

    static Activity currentActivity() {
        return activity;
    }

    static boolean documentRequest(long j2) {
        return allocate(j2, true);
    }

    static void documentResult(final long token, final byte[] value) {
        MAIN.post(new Runnable() {
            @Override
            public void run() {
                NativeUserInterface.deliver(token, value);
            }
        });
    }

    private static byte[] execute(int i3, String str, String str2, int i4, long j2) {
        Activity activity2 = activity;
        if (activity2 == null || activity2.isFinishing() || activity2.isDestroyed()) {
            return response(2, "Application has no foreground activity");
        }
        return i3 == 11 ? message(str, str2, i4, j2) : response(2, "Unknown UI operation");
    }

    private static byte[] message(String str, String str2, int i3, final long token) {
        boolean z;
        final int kind = i3 & 15;
        if (kind > 6) {
            return response(2, "Unsupported messagebox button flags");
        }
        if (!allocate(token, false)) {
            return response(2, "Too many pending UI requests");
        }
        String[][] strArr = {new String[]{"OK"}, new String[]{"OK", "Cancel"}, new String[]{"Abort", "Retry", "Ignore"}, new String[]{"Yes", "No", "Cancel"}, new String[]{"Yes", "No"}, new String[]{"Retry", "Cancel"}, new String[]{"Cancel", "Try again", "Continue"}};
        int[][] iArr = {new int[]{1}, new int[]{1, 2}, new int[]{3, 4, 5}, new int[]{6, 7, 2}, new int[]{6, 7}, new int[]{4, 2}, new int[]{2, 10, 11}};
        Activity current = activity;
        if (current == null || current.isFinishing() || current.isDestroyed()) {
            requests.remove(Long.valueOf(token));
            return response(2, "Application has no foreground activity");
        }
        AlertDialog.Builder message = new AlertDialog.Builder(current).setTitle(str2).setMessage(str);
        int i7 = i3 & 240;
        if (i7 == 16 || i7 == 48) {
            message.setIcon(R.drawable.ic_dialog_alert);
        } else if (i7 == 64 || i7 == 32) {
            message.setIcon(R.drawable.ic_dialog_info);
        }
        message.setPositiveButton(strArr[kind][0], choice(token, iArr[kind][0]));
        String[] strArr2 = strArr[kind];
        if (strArr2.length >= 2) {
            message.setNegativeButton(strArr2[1], choice(token, iArr[kind][1]));
        }
        String[] strArr3 = strArr[kind];
        if (strArr3.length == 3) {
            message.setNeutralButton(strArr3[2], choice(token, iArr[kind][2]));
        }
        if (kind != 0 && kind != 1 && kind != 3 && kind != 5 && kind != 6) {
            z = false;
        } else {
            z = true;
        }
        message.setCancelable(z);
        message.setOnCancelListener(new DialogInterface.OnCancelListener() {
            @Override
            public void onCancel(DialogInterface dialogInterface) {
                NativeUserInterface.finish(token, 0, kind == 0 ? "1" : "2");
            }
        });
        AlertDialog alertDialogCreate = null;
        try {
            alertDialogCreate = message.create();
            Request request = requests.get(Long.valueOf(token));
            if (request == null) {
                return response(2, "UI request was cancelled");
            }
            request.dialog = alertDialogCreate;
            alertDialogCreate.setCanceledOnTouchOutside(false);
            alertDialogCreate.show();
        } catch (Throwable th) {
            requests.remove(Long.valueOf(token));
            try {
                if (alertDialogCreate != null) {
                    alertDialogCreate.dismiss();
                }
            } catch (Throwable ignored) {
            }
            return response(2, "Dialog unavailable");
        }
        int i10 = (i3 >> 8) & 3;
        int[] iArr2 = {-1, -2, -3};
        if (i10 < strArr[kind].length) {
            try {
                if (alertDialogCreate.getButton(iArr2[i10]) != null) {
                    alertDialogCreate.getButton(iArr2[i10]).requestFocus();
                }
            } catch (Throwable th) {
            }
        }
        return response(1, Long.toString(token));
    }

    private static DialogInterface.OnClickListener choice(final long token, final int id) {
        return new DialogInterface.OnClickListener() {
            @Override
            public void onClick(DialogInterface dialogInterface, int i4) {
                NativeUserInterface.finish(token, 0, Integer.toString(id));
            }
        };
    }
}
// decompilation: kame_v1
