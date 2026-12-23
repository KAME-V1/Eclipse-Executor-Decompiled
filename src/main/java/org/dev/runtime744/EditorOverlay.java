package org.dev.runtime744;

import android.R;
import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.graphics.Insets;
import android.graphics.Rect;
import android.os.Build;
import android.os.SystemClock;
import android.util.Log;
import android.view.DisplayCutout;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.PointerIcon;
import android.view.SurfaceControl;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import android.widget.FrameLayout;
import android.widget.Toast;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Collections;

final class EditorOverlay extends FrameLayout {
    private static final int ACTION_BLUR = 1;
    private static final int ACTION_DETACH = 6;
    private static final int ACTION_RELEASE_KEYS = 5;
    private static final int ACTION_RUN = 2;
    private static final int BLUR_RADIUS_DP = 14;
    private static final int CANCEL = 3;
    private static final int DOWN = 0;
    private static final int FINGER = 0;
    private static final int FOCUS_KEYS = 1;
    private static final int FOCUS_NONE = 0;
    private static final int FOCUS_TEXT = 2;
    private static final int HOVER = 4;
    private static final int LEAVE = 5;
    private static final int MOUSE = 1;
    private static final int MOVE = 1;
    private static final long ORIENTATION_CHECK_MS = 250;
    private static final int STATE_FIELDS = 13;
    private static final int STYLUS = 2;
    private static final String TAG = "runtime747-editor-overlay";
    private static final int UP = 2;
    private static boolean hiddenApiUnlocked;
    private static String lastAttachFailure;
    private static boolean hiddenApiFailureLogged;
    private final Activity activity;
    private int blurActiveState;
    private int blurResolveTries;
    private boolean blurResolved;
    private boolean blurFailureLogged;
    private boolean tickFailureLogged;
    private boolean surfaceReady;
    private boolean blurAppliedLogged;
    private boolean blurApplyStartLogged;
    private int surfaceGeneration;
    private long surfaceFirstAttemptMs;
    private int surfaceCreateRetries;
    private boolean surfaceRetryPosted;
    private SurfaceHolder pendingHolder;
    private SurfaceHolder rendererHolder;
    private int pendingWidth;
    private int pendingHeight;
    private int blurSignature;
    private SurfaceView canvas;
    private boolean composing;
    private int copyRequest;
    private final Rect excluded;
    private int focus;
    private boolean focusLost;
    private boolean imeWasVisible;
    private long imeHiddenSinceMs;
    private long closedSinceMs;
    private int focusReclaims;
    private long focusReclaimWindowMs;
    private final InputProxy input;
    private final InputMethodManager keyboard;
    private long lastOrientationCheck;
    private final int[] location;
    private int oldHeight;
    private int oldVisible;
    private int oldWidth;
    private int pinnedWidth;
    private int pinnedHeight;
    private long lastBlurFetchMs;
    private int lastBlurOpenState = -1;
    private int pasteRequest;
    private int pointer;
    private boolean pointerHidden;
    private View previousFocus;
    private int previousSoftInput;
    private long renderer;
    private final int[] safe;
    private float sentCutoutLeft;
    private float sentCutoutTop;
    private final int[] sentSafe;
    private Method setBackgroundBlurRadius;
    private Method setBlurRegions;
    private boolean softInputChanged;
    private final int[] state;
    private boolean stopped;
    private final Runnable tick;
    private final Rect visible;

    static boolean isAttached(Activity activity) {
        try {
            if (activity == null) {
                return false;
            }
            View root = activity.findViewById(R.id.content);
            if (root == null && activity.getWindow() != null) {
                root = activity.getWindow().getDecorView();
            }
            View viewFindViewWithTag = root == null ? null : root.findViewWithTag(TAG);
            return (viewFindViewWithTag instanceof EditorOverlay)
                    && !((EditorOverlay) viewFindViewWithTag).stopped
                    && viewFindViewWithTag.getParent() != null;
        } catch (Throwable th) {
            return false;
        }
    }

    private static void attachFailure(String key, String message) {
        if (!key.equals(lastAttachFailure)) {
            lastAttachFailure = key;
            Bootstrap.event("editor_attach_result", false, message);
        }
    }

    static boolean attach(Activity activity) {
        String name = activity == null ? "null" : activity.getClass().getName();
        try {
            if (activity == null || activity.isFinishing() || activity.isDestroyed()) {
                attachFailure(name + "|activity-null-finishing-or-destroyed",
                        name + " reason=activity-null-finishing-or-destroyed");
                return false;
            }
            View viewFindViewById = activity.findViewById(R.id.content);
            if (!(viewFindViewById instanceof ViewGroup) || !viewFindViewById.isAttachedToWindow() || viewFindViewById.getWidth() <= 0 || viewFindViewById.getHeight() <= 0) {
                attachFailure(name + "|content-not-ready|"
                                + (viewFindViewById != null && viewFindViewById.isAttachedToWindow())
                                + "|" + (viewFindViewById == null ? -1 : viewFindViewById.getWidth())
                                + "|" + (viewFindViewById == null ? -1 : viewFindViewById.getHeight()),
                        name + " reason=content-not-ready attached="
                        + (viewFindViewById != null && viewFindViewById.isAttachedToWindow())
                        + " w=" + (viewFindViewById == null ? -1 : viewFindViewById.getWidth())
                        + " h=" + (viewFindViewById == null ? -1 : viewFindViewById.getHeight())
                        + " focus=" + activity.hasWindowFocus());
                return false;
            }
            View viewFindViewWithTag = viewFindViewById.findViewWithTag(TAG);
            if ((viewFindViewWithTag instanceof EditorOverlay) && ((EditorOverlay) viewFindViewWithTag).stopped) {
                if (viewFindViewWithTag.getParent() instanceof ViewGroup) {
                    ((ViewGroup) viewFindViewWithTag.getParent()).removeView(viewFindViewWithTag);
                }
            } else if (viewFindViewWithTag != null) {
                lastAttachFailure = null;
                Bootstrap.event("editor_attach_result", true,
                        name + " reason=already-attached focus=" + activity.hasWindowFocus());
                return true;
            }
            EditorOverlay editorOverlay = new EditorOverlay(activity);
            editorOverlay.setTag(TAG);
            ((ViewGroup) viewFindViewById).addView(editorOverlay, new FrameLayout.LayoutParams(-1, -1));
            editorOverlay.post(editorOverlay.tick);
            lastAttachFailure = null;
            Bootstrap.event("editor_attach_result", true,
                    name + " reason=attached focus=" + activity.hasWindowFocus()
                    + " w=" + viewFindViewById.getWidth()
                    + " h=" + viewFindViewById.getHeight());
            return true;
        } catch (Throwable th) {
            attachFailure(name + "|exception|" + th,
                    name + " reason=exception: " + th);
            return false;
        }
    }

    static void detach(Activity activity) {
        try {
            if (activity == null || activity.getWindow() == null
                    || activity.getWindow().getDecorView() == null) {
                return;
            }
            View viewFindViewWithTag = activity.getWindow().getDecorView().findViewWithTag(TAG);
            if (viewFindViewWithTag instanceof EditorOverlay) {
                EditorOverlay editorOverlay = (EditorOverlay) viewFindViewWithTag;
                Bootstrap.event("editor_detach_start", true,
                        activity.getClass().getName());
                editorOverlay.stop();
                if (editorOverlay.getParent() instanceof ViewGroup) {
                    ((ViewGroup) editorOverlay.getParent()).removeView(editorOverlay);
                }
                Bootstrap.event("editor_detach", true,
                        "detached " + activity.getClass().getName());
            }
        } catch (Throwable th) {
            Log.e("EclipseBootstrap", "editor_detach: failed, continuing: " + th);
        }
    }

    private EditorOverlay(Activity activity) {
        super(activity);
        int[] iArr = new int[13];
        this.state = iArr;
        this.location = new int[2];
        this.safe = new int[4];
        this.sentSafe = new int[]{-1, -1, -1, -1};
        this.sentCutoutLeft = -1.0f;
        this.sentCutoutTop = -1.0f;
        this.visible = new Rect();
        this.excluded = new Rect();
        this.pointer = -1;
        this.focus = 0;
        this.blurSignature = Integer.MIN_VALUE;
        this.blurActiveState = -1;
        this.tick = new Runnable() {
            @Override
            public void run() {
                if (EditorOverlay.this.stopped) {
                    return;
                }
              try {
                EditorOverlay.this.updateViewport();
                EditorOverlay.this.updateSafeArea();
                NativeBridge.editorState(EditorOverlay.this.state);
                if (EditorOverlay.this.copyRequest != EditorOverlay.this.state[8]) {
                    EditorOverlay editorOverlay = EditorOverlay.this;
                    editorOverlay.copyRequest = editorOverlay.state[8];
                    EditorOverlay.this.copy();
                }
                if (EditorOverlay.this.pasteRequest != EditorOverlay.this.state[7]) {
                    EditorOverlay editorOverlay2 = EditorOverlay.this;
                    editorOverlay2.pasteRequest = editorOverlay2.state[7];
                    EditorOverlay.this.paste();
                }
                EditorOverlay.this.updateFocus();
                EditorOverlay.this.updateGestureExclusion();
                EditorOverlay.this.updatePointerIcon();
                EditorOverlay.this.applyBlur();
                if (Bootstrap.wantsSensorLandscape()) {
                    long jUptimeMillis = SystemClock.uptimeMillis();
                    if (jUptimeMillis - EditorOverlay.this.lastOrientationCheck >= EditorOverlay.ORIENTATION_CHECK_MS) {
                        EditorOverlay.this.lastOrientationCheck = jUptimeMillis;
                        Bootstrap.syncDefaultOrientation(EditorOverlay.this.activity);
                    }
                }
              } catch (Throwable th) {
                if (!EditorOverlay.this.tickFailureLogged) {
                    EditorOverlay.this.tickFailureLogged = true;
                    Log.e("EclipseBootstrap", "editor_tick: failed, continuing: " + th);
                }
              } finally {
                if (!EditorOverlay.this.stopped) {
                    EditorOverlay.this.postDelayed(this, 16L);
                }
              }
            }
        };
        this.activity = activity;
        this.keyboard = (InputMethodManager) activity.getSystemService("input_method");
        SurfaceView surfaceView = new SurfaceView(activity);
        this.canvas = surfaceView;
        surfaceView.setZOrderOnTop(true);
        this.canvas.getHolder().setFormat(-3);
        this.canvas.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override
            public void surfaceCreated(SurfaceHolder surfaceHolder) {
            }

            @Override
            public void surfaceChanged(SurfaceHolder surfaceHolder, int i3, int i4, int i7) {
                try {
                    EditorOverlay overlay = EditorOverlay.this;
                    overlay.blurSignature = Integer.MIN_VALUE;
                    overlay.blurActiveState = -1;
                    if (!overlay.stopped && overlay.surfaceReady
                            && overlay.renderer != 0
                            && surfaceHolder == overlay.rendererHolder
                            && i4 > 0 && i7 > 0) {
                        if (i4 != overlay.oldWidth
                                || i7 != overlay.oldHeight) {
                            overlay.oldWidth = -1;
                            overlay.oldHeight = -1;
                            overlay.oldVisible = -1;
                        }
                        overlay.updateViewport();
                        Bootstrap.event("editor_surface_resized", true,
                                "w=" + i4 + " h=" + i7
                                        + " focus=" + overlay.focus);
                        return;
                    }
                    overlay.surfaceGeneration++;
                    overlay.surfaceReady = false;
                    overlay.blurAppliedLogged = false;
                    overlay.blurApplyStartLogged = false;
                    overlay.releaseRenderer();
                    if (overlay.stopped || i4 <= 0 || i7 <= 0) {
                        Bootstrap.event("editor_surface_changed_skip", true,
                                "stopped=" + overlay.stopped
                                        + " w=" + i4 + " h=" + i7);
                        return;
                    }
                    overlay.pendingHolder = surfaceHolder;
                    overlay.pendingWidth = i4;
                    overlay.pendingHeight = i7;
                    overlay.surfaceFirstAttemptMs =
                            SystemClock.elapsedRealtime();
                    overlay.surfaceCreateRetries = 0;
                    overlay.attemptSurfaceCreate(overlay.surfaceGeneration);
                } catch (Throwable th) {
                    EditorOverlay.this.surfaceReady = false;
                    Bootstrap.event("editor_surface_create_error", false,
                            "surfaceChanged: " + th);
                }
            }

            @Override
            public void surfaceDestroyed(SurfaceHolder surfaceHolder) {
                try {
                    EditorOverlay overlay = EditorOverlay.this;
                    overlay.surfaceGeneration++;
                    overlay.pendingHolder = null;
                    overlay.surfaceReady = false;
                    overlay.blurSignature = Integer.MIN_VALUE;
                    Bootstrap.event("editor_surface_destroy_start", true,
                            "renderer=" + overlay.renderer);
                    overlay.reportBlur(false);
                    overlay.releaseRenderer();
                    Bootstrap.event("editor_surface_destroyed", true,
                            "renderer released");
                } catch (Throwable th) {
                    Bootstrap.event("editor_surface_destroy_error", false,
                            "surfaceDestroyed: " + th);
                }
            }
        });
        addView(this.canvas, new FrameLayout.LayoutParams(-1, -1));
        InputProxy inputProxy = new InputProxy(activity);
        this.input = inputProxy;
        inputProxy.setFocusable(false);
        inputProxy.setFocusableInTouchMode(false);
        addView(inputProxy, new FrameLayout.LayoutParams(1, 1));
        NativeBridge.editorState(iArr);
        this.pasteRequest = iArr[7];
        this.copyRequest = iArr[8];
        this.lastOrientationCheck = SystemClock.uptimeMillis();
    }

    @Override
    protected void onLayout(boolean changed, int left, int top,
                            int right, int bottom) {
        int width = right - left;
        int height = bottom - top;
        if (width > 0 && height > 0) {
            boolean flip = this.pinnedWidth > 0
                    && (width > height) != (this.pinnedWidth > this.pinnedHeight);
            if (this.pinnedWidth <= 0 || flip || this.focus == 0
                    || (width >= this.pinnedWidth
                        && height >= this.pinnedHeight)) {
                this.pinnedWidth = width;
                this.pinnedHeight = height;
            }
        }
        int canvasWidth = this.pinnedWidth > 0 ? this.pinnedWidth : width;
        int canvasHeight = this.pinnedHeight > 0 ? this.pinnedHeight : height;
        if (this.canvas != null) {
            this.canvas.layout(0, 0, canvasWidth, canvasHeight);
        }
        if (this.input != null) {
            this.input.layout(0, 0, 1, 1);
        }
    }

    private void attemptSurfaceCreate(final int generation) {
        try {
            if (generation != this.surfaceGeneration || this.stopped
                    || this.pendingHolder == null) {
                return;
            }
            SurfaceHolder holder = this.pendingHolder;
            int width = this.pendingWidth;
            int height = this.pendingHeight;
            boolean surfaceValid = false;
            try {
                surfaceValid = holder.getSurface() != null
                        && holder.getSurface().isValid();
            } catch (Throwable th) {
            }
            boolean decorAttached = false;
            try {
                decorAttached = this.activity.getWindow() != null
                        && this.activity.getWindow().getDecorView() != null
                        && this.activity.getWindow().getDecorView()
                                .isAttachedToWindow();
            } catch (Throwable th) {
            }
            boolean focused = false;
            try {
                focused = this.activity.hasWindowFocus();
            } catch (Throwable th) {
            }
            long waited = SystemClock.elapsedRealtime()
                    - this.surfaceFirstAttemptMs;
            boolean activityGone = this.activity.isFinishing()
                    || this.activity.isDestroyed();
            if (activityGone) {
                Bootstrap.event("editor_surface_create_skip", true,
                        "activity finishing/destroyed gen=" + generation);
                return;
            }
            if (!this.canvas.isAttachedToWindow() || !decorAttached
                    || !surfaceValid
                    || (!focused && waited < 750L)) {
                if (waited >= 10000L && !surfaceValid
                        && this.surfaceCreateRetries == 0) {
                    Bootstrap.event("editor_surface_create_waiting", false,
                            "surface still invalid after " + waited
                                    + "ms gen=" + generation
                                    + "; polling");
                }
                if (this.surfaceCreateRetries == 0) {
                    Bootstrap.event("editor_surface_create_deferred", true,
                            "w=" + width + " h=" + height
                                    + " canvasAttached="
                                    + this.canvas.isAttachedToWindow()
                                    + " decorAttached=" + decorAttached
                                    + " surfaceValid=" + surfaceValid
                                    + " focus=" + focused
                                    + " gen=" + generation);
                }
                scheduleSurfaceRetry(generation);
                return;
            }
            this.pendingHolder = null;
            android.view.Surface surface = holder.getSurface();
            if (surface == null || !surface.isValid()) {
                this.pendingHolder = holder;
                scheduleSurfaceRetry(generation);
                return;
            }
            updateViewport();
            Bootstrap.event("editor_surface_create_start", true,
                    "w=" + width + " h=" + height + " focus=" + focused
                            + " waitedMs=" + waited + " gen=" + generation);
            this.renderer = NativeBridge.editorSurfaceCreate(surface);
            this.rendererHolder = this.renderer != 0 ? holder : null;
            this.surfaceReady = this.renderer != 0;
            Bootstrap.event("editor_surface_create_done", this.surfaceReady,
                    "ready=" + this.surfaceReady
                            + " handle=" + this.renderer
                            + " gen=" + generation);
            if (!this.surfaceReady && this.surfaceCreateRetries < 5
                    && !this.stopped) {
                this.surfaceCreateRetries++;
                this.pendingHolder = holder;
                this.surfaceFirstAttemptMs = SystemClock.elapsedRealtime();
                scheduleSurfaceRetry(generation);
            }
        } catch (Throwable th) {
            this.surfaceReady = false;
            Bootstrap.event("editor_surface_create_error", false,
                    "attemptSurfaceCreate gen=" + generation + ": " + th);
        }
    }

    private void scheduleSurfaceRetry(final int generation) {
        if (this.surfaceRetryPosted) {
            return;
        }
        this.surfaceRetryPosted = true;
        postDelayed(new Runnable() {
            @Override
            public void run() {
                EditorOverlay.this.surfaceRetryPosted = false;
                int current = EditorOverlay.this.surfaceGeneration;
                if (EditorOverlay.this.pendingHolder != null) {
                    EditorOverlay.this.attemptSurfaceCreate(current);
                }
            }
        }, 250L);
    }

    private void toast(String message) {
        try {
            Context app = this.activity.getApplicationContext();
            Toast.makeText(app != null ? app : this.activity, message, 0)
                    .show();
        } catch (Throwable th) {
        }
    }

    private boolean send(int i3, CharSequence charSequence, int i4) {
        if (this.stopped) {
            return false;
        }
        byte[] bArrEncode = charSequence == null ? null : EditorInput.encode(charSequence);
        if (charSequence != null && bArrEncode == null) {
            toast("Text limit: 1 MiB.");
            return false;
        }
        try {
            return NativeBridge.editorInput(i3, bArrEncode, i4);
        } catch (Throwable th) {
            return false;
        }
    }

    private void updateViewport() {
        int iMax;
        int width = this.pinnedWidth > 0 ? this.pinnedWidth : getWidth();
        int height = this.pinnedHeight > 0 ? this.pinnedHeight : getHeight();
        if (width <= 0 || height <= 0) {
            return;
        }
        if (this.focus != 0 && this.softInputChanged) {
            applyAdjustNothing();
        }
        int actualHeight = getHeight() > 0 ? getHeight() : height;
        if (Build.VERSION.SDK_INT >= 30 && getRootWindowInsets() != null) {
            iMax = actualHeight - getRootWindowInsets().getInsets(WindowInsets.Type.ime()).bottom;
        } else {
            getWindowVisibleDisplayFrame(this.visible);
            getLocationOnScreen(this.location);
            iMax = Math.max(1, Math.min(actualHeight, this.visible.bottom - this.location[1]));
        }
        boolean z = ((float) iMax) < ((float) actualHeight) * 0.85f;
        if (z) {
            this.imeHiddenSinceMs = 0L;
        } else if (this.focus == 2 && this.imeWasVisible) {
            long now = SystemClock.elapsedRealtime();
            if (this.imeHiddenSinceMs == 0L) {
                this.imeHiddenSinceMs = now;
            } else if (now - this.imeHiddenSinceMs >= 600L) {
                this.imeHiddenSinceMs = 0L;
                this.imeWasVisible = false;
                NativeBridge.editorAction(1);
                setFocusMode(1);
            }
        }
        if (z) {
            this.imeWasVisible = true;
        }
        if (width == this.oldWidth && height == this.oldHeight
                && height == this.oldVisible) {
            return;
        }
        this.oldWidth = width;
        this.oldHeight = height;
        this.oldVisible = height;
        float density = getResources().getDisplayMetrics().density;
        if (!Float.isFinite(density) || density <= 0.0f) {
            density = 1.0f;
        }
        NativeBridge.editorViewport(width, height, height, density);
    }

    private void updateSafeArea() {
        Arrays.fill(this.safe, 0);
        WindowInsets rootWindowInsets = Build.VERSION.SDK_INT >= 28 ? getRootWindowInsets() : null;
        if (rootWindowInsets != null) {
            Api28.cutout(rootWindowInsets, this.safe);
        }
        int[] iArr = this.safe;
        int i3 = iArr[0];
        int i4 = iArr[1];
        int i7 = iArr[2];
        if (rootWindowInsets != null && Build.VERSION.SDK_INT >= 29) {
            Api29.gestures(rootWindowInsets, this.safe);
        }
        View rootView = getRootView();
        getLocationInWindow(this.location);
        float f3 = getResources().getDisplayMetrics().density;
        int iMax = Math.max(0, i3 - this.location[0]);
        int iMax2 = Math.max(0, i7 - ((rootView.getWidth() - this.location[0]) - getWidth()));
        if (getWidth() > getHeight()) {
            iMax = Math.max(iMax, iMax2);
        }
        float f7 = f3 > 0.0f ? iMax / f3 : 0.0f;
        float fMax = f3 > 0.0f ? Math.max(0, i4 - this.location[1]) / f3 : 0.0f;
        if (f7 != this.sentCutoutLeft || fMax != this.sentCutoutTop) {
            this.sentCutoutLeft = f7;
            this.sentCutoutTop = fMax;
            NativeBridge.editorCutout(f7, fMax);
        }
        int[] iArr2 = this.safe;
        iArr2[0] = Math.max(0, iArr2[0] - this.location[0]);
        int[] iArr3 = this.safe;
        iArr3[1] = Math.max(0, iArr3[1] - this.location[1]);
        int[] iArr4 = this.safe;
        iArr4[2] = Math.max(0, iArr4[2] - ((rootView.getWidth() - this.location[0]) - getWidth()));
        int[] iArr5 = this.safe;
        iArr5[3] = Math.max(0, iArr5[3] - ((rootView.getHeight() - this.location[1]) - getHeight()));
        if (Arrays.equals(this.safe, this.sentSafe)) {
            return;
        }
        int[] iArr6 = this.safe;
        System.arraycopy(iArr6, 0, this.sentSafe, 0, iArr6.length);
        int[] iArr7 = this.safe;
        NativeBridge.editorSafeArea(iArr7[0], iArr7[1], iArr7[2], iArr7[3]);
    }

    private void updateGestureExclusion() {
        if (Build.VERSION.SDK_INT < 29) {
            return;
        }
        int[] iArr = this.state;
        boolean z = iArr[4] == 0 && iArr[11] > iArr[9] && iArr[12] > iArr[10];
        int i3 = z ? Math.max(0, Math.min(iArr[9], getWidth())) : 0;
        int i4 = z ? Math.max(0, Math.min(iArr[10], getHeight())) : 0;
        int i7 = z ? Math.max(i3, Math.min(iArr[11], getWidth())) : 0;
        int i10 = z ? Math.max(i4, Math.min(iArr[12], getHeight())) : 0;
        if (i7 <= i3 || i10 <= i4) {
            i3 = 0;
            i4 = 0;
            i7 = 0;
            i10 = 0;
        }
        if (this.excluded.left == i3 && this.excluded.top == i4 && this.excluded.right == i7 && this.excluded.bottom == i10) {
            return;
        }
        this.excluded.set(i3, i4, i7, i10);
        Api29.exclude(this, this.excluded);
    }

    private void updatePointerIcon() {
        boolean z = this.state[4] != 0;
        if (z == this.pointerHidden) {
            return;
        }
        try {
            setPointerIcon(z ? PointerIcon.getSystemIcon(this.activity, 0) : null);
            this.pointerHidden = z;
        } catch (Throwable th) {
        }
    }

    private void applyAdjustNothing() {
        try {
            if (this.activity.getWindow() == null) {
                return;
            }
            int mode = this.activity.getWindow().getAttributes().softInputMode;
            int want = (mode & ~0xF0) | 48;
            if (mode != want) {
                this.activity.getWindow().setSoftInputMode(want);
            }
        } catch (Throwable th) {
        }
    }

    private void restoreSoftInputMode() {
        if (this.softInputChanged) {
            this.softInputChanged = false;
            try {
                if (this.activity.getWindow() != null) {
                    this.activity.getWindow()
                            .setSoftInputMode(this.previousSoftInput);
                }
            } catch (Throwable th) {
            }
        }
    }

    private void setFocusMode(int i3) {
        InputMethodManager inputMethodManager;
        int i4 = this.focus;
        if (i3 == i4) {
            return;
        }
        this.focus = i3;
        this.composing = false;
        this.imeHiddenSinceMs = 0L;
        if (i3 != 2) {
            this.imeWasVisible = false;
        }
        if (i4 == 2 && i3 != 2) {
            hideKeyboard();
        }
        if (i3 == 0) {
            restoreSoftInputMode();
            this.input.setFocusable(false);
            this.input.setFocusableInTouchMode(false);
            if (this.input.hasFocus()) {
                this.input.clearFocus();
                View view = this.previousFocus;
                if (view != null && view.isAttachedToWindow()) {
                    this.previousFocus.requestFocus();
                }
            }
            this.previousFocus = null;
            try {
                NativeBridge.editorAction(1);
            } catch (Throwable th) {
            }
            try {
                NativeBridge.editorAction(5);
            } catch (Throwable th) {
            }
            return;
        }
        if (i4 == 0) {
            View currentFocus = this.activity.getCurrentFocus();
            InputProxy inputProxy = this.input;
            this.previousFocus = currentFocus != inputProxy ? currentFocus : null;
            inputProxy.setFocusableInTouchMode(true);
            this.input.setFocusable(true);
            if (!this.softInputChanged && this.activity.getWindow() != null) {
                this.previousSoftInput = this.activity.getWindow().getAttributes().softInputMode;
                this.softInputChanged = true;
            }
            applyAdjustNothing();
            this.focusReclaims = 0;
        }
        try {
            if (!this.input.hasFocus()) {
                this.input.requestFocus();
            }
        } catch (Throwable th) {
        }
        try {
            InputMethodManager inputMethodManager3 = this.keyboard;
            if (inputMethodManager3 != null) {
                inputMethodManager3.restartInput(this.input);
            }
            if (i3 == 2 && (inputMethodManager = this.keyboard) != null) {
                inputMethodManager.showSoftInput(this.input, 1);
            }
        } catch (Throwable th) {
        }
    }

    private void hideKeyboard() {
        try {
            if (this.keyboard != null && this.input.getWindowToken() != null) {
                this.keyboard.hideSoftInputFromWindow(
                        this.input.getWindowToken(), 0);
            }
        } catch (Throwable th) {
        }
    }

    private void updateFocus() {
        int[] iArr = this.state;
        int i3 = iArr[4] == 0 ? 0 : iArr[5] != 0 ? 2 : 1;
        if (i3 == 0 && this.focus != 0
                && (this.pendingHolder != null || !this.surfaceReady)) {
            long now = SystemClock.elapsedRealtime();
            if (this.closedSinceMs == 0L) {
                this.closedSinceMs = now;
            }
            if (now - this.closedSinceMs < 6000L) {
                return;
            }
        } else {
            this.closedSinceMs = 0L;
        }
        if (this.focusLost) {
            if (i3 == 1) {
                return;
            } else {
                this.focusLost = false;
            }
        }
        setFocusMode(i3);
    }

    private void paste() {
        CharSequence charSequenceCoerceToText = "";
        try {
            ClipboardManager clipboardManager = (ClipboardManager) this.activity.getSystemService("clipboard");
            ClipData primaryClip = clipboardManager == null ? null
                    : clipboardManager.getPrimaryClip();
            if (primaryClip != null && primaryClip.getItemCount() > 0) {
                CharSequence coerceToText =
                        primaryClip.getItemAt(0).coerceToText(this.activity);
                if (coerceToText != null) {
                    charSequenceCoerceToText = coerceToText;
                }
            }
        } catch (Throwable th) {
            toast("Clipboard unavailable.");
        }
        byte[] bArrEncode = EditorInput.encode(charSequenceCoerceToText);
        if (bArrEncode == null) {
            toast("Text limit: 1 MiB.");
            bArrEncode = new byte[0];
        }
        if (!this.stopped) {
            try {
                NativeBridge.editorInput(4, bArrEncode, 1);
            } catch (Throwable th) {
            }
        }
    }

    private void copy() {
        try {
            byte[] bArrEditorClipboard = NativeBridge.editorClipboard();
            if (bArrEditorClipboard != null
                    && bArrEditorClipboard.length > EditorInput.MAX_BYTES) {
                toast("Text limit: 1 MiB.");
                return;
            }
            ClipboardManager clipboardManager = (ClipboardManager) this.activity.getSystemService("clipboard");
            if (bArrEditorClipboard != null && clipboardManager != null) {
                clipboardManager.setPrimaryClip(ClipData.newPlainText("Script", new String(bArrEditorClipboard, StandardCharsets.UTF_8)));
            }
        } catch (Throwable th) {
            toast("Clipboard unavailable.");
        }
    }

    private static int source(MotionEvent motionEvent, int i3) {
        if (motionEvent == null || i3 < 0
                || i3 >= motionEvent.getPointerCount()) {
            return 0;
        }
        int toolType = motionEvent.getToolType(i3);
        if (toolType == 2 || toolType == 4) {
            return 2;
        }
        if (toolType == 3 || motionEvent.isFromSource(8194)) {
            return 1;
        }
        return 0;
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent motionEvent) {
        try {
            if (motionEvent == null || motionEvent.getPointerCount() == 0) {
                return false;
            }
            int actionMasked = motionEvent.getActionMasked();
            if (actionMasked == 0) {
                if (!NativeBridge.editorPointer(0, motionEvent.getX(),
                        motionEvent.getY(), source(motionEvent, 0))) {
                    return false;
                }
                this.pointer = motionEvent.getPointerId(0);
                if (this.composing) {
                    this.composing = false;
                    if (this.keyboard != null) {
                        this.keyboard.restartInput(this.input);
                    }
                }
                return true;
            }
            int i3 = this.pointer;
            if (i3 < 0) {
                return false;
            }
            int iFindPointerIndex = motionEvent.findPointerIndex(i3);
            if (actionMasked == 3 || iFindPointerIndex < 0) {
                NativeBridge.editorPointer(3, 0.0f, 0.0f, 0);
                this.pointer = -1;
            } else if (actionMasked == 2) {
                NativeBridge.editorPointer(1,
                        motionEvent.getX(iFindPointerIndex),
                        motionEvent.getY(iFindPointerIndex), 0);
            } else if (actionMasked == 1 || (actionMasked == 6
                    && motionEvent.getActionIndex() >= 0
                    && motionEvent.getActionIndex()
                            < motionEvent.getPointerCount()
                    && motionEvent.getPointerId(
                            motionEvent.getActionIndex()) == this.pointer)) {
                NativeBridge.editorPointer(2,
                        motionEvent.getX(iFindPointerIndex),
                        motionEvent.getY(iFindPointerIndex), 0);
                this.pointer = -1;
            }
            return true;
        } catch (Throwable th) {
            this.pointer = -1;
            return false;
        }
    }

    @Override
    public boolean dispatchHoverEvent(MotionEvent motionEvent) {
        try {
            if (motionEvent == null || motionEvent.getPointerCount() == 0
                    || source(motionEvent, 0) != 1) {
                return false;
            }
            return NativeBridge.editorPointer(
                    motionEvent.getActionMasked() == 10 ? 5 : 4,
                    motionEvent.getX(), motionEvent.getY(), 1);
        } catch (Throwable th) {
            return false;
        }
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent motionEvent) {
        try {
            if (motionEvent != null && motionEvent.getPointerCount() > 0
                    && motionEvent.getActionMasked() == 8
                    && NativeBridge.editorPointer(4, motionEvent.getX(),
                            motionEvent.getY(), 1)) {
                NativeBridge.editorScroll(motionEvent.getAxisValue(10),
                        motionEvent.getAxisValue(9));
                return true;
            }
        } catch (Throwable th) {
            return false;
        }
        return super.dispatchGenericMotionEvent(motionEvent);
    }

    @Override
    public void onWindowFocusChanged(boolean z) {
        try {
            super.onWindowFocusChanged(z);
            Log.i("EclipseBootstrap", "editor_window_focus: " + z);
            if (z && !this.stopped && this.pendingHolder != null) {
                attemptSurfaceCreate(this.surfaceGeneration);
            }
            if (z && !this.stopped && this.focus == 2) {
                postDelayed(new Runnable() {
                    @Override
                    public void run() {
                        EditorOverlay overlay = EditorOverlay.this;
                        if (!overlay.stopped && overlay.focus == 2
                                && overlay.input.isAttachedToWindow()) {
                            if (!overlay.input.hasFocus()) {
                                overlay.input.requestFocus();
                            }
                            if (overlay.keyboard != null) {
                                overlay.keyboard.restartInput(overlay.input);
                                overlay.keyboard.showSoftInput(overlay.input, 1);
                            }
                        }
                    }
                }, 150L);
            }
            if (z || this.stopped) {
                return;
            }
            NativeBridge.editorAction(5);
        } catch (Throwable th) {
            Log.e("EclipseBootstrap", "editor_window_focus: failed, continuing: " + th);
        }
    }

    private static void unlockHiddenApi() {
        if (hiddenApiUnlocked || Build.VERSION.SDK_INT < 28) {
            return;
        }
        try {
            Method declaredMethod = Class.class.getDeclaredMethod("forName", String.class);
            Method declaredMethod2 = Class.class.getDeclaredMethod("getDeclaredMethod", String.class, Class[].class);
            Class cls = (Class) declaredMethod.invoke(null, "dalvik.system.VMRuntime");
            ((Method) declaredMethod2.invoke(cls, "setHiddenApiExemptions", new Class[]{String[].class})).invoke(((Method) declaredMethod2.invoke(cls, "getRuntime", null)).invoke(null, new Object[0]), (Object) new String[]{"L"});
            hiddenApiUnlocked = true;
        } catch (Throwable th) {
            if (!hiddenApiFailureLogged) {
                hiddenApiFailureLogged = true;
                Log.w("EclipseBootstrap", "blur: hidden-api unlock failed, blur may be unavailable: " + th);
            }
        }
    }

    private void resolveBlur() {
        if (this.blurResolved) {
            return;
        }
        if (Build.VERSION.SDK_INT < 31) {
            this.blurResolved = true;
            Log.i("EclipseBootstrap", "blur: unavailable below API 31 (sdk=" + Build.VERSION.SDK_INT + "), continuing without blur");
            return;
        }
        unlockHiddenApi();
        try {
            this.setBlurRegions = SurfaceControl.Transaction.class.getMethod("setBlurRegions", SurfaceControl.class, float[][].class);
        } catch (Throwable th) {
        }
        try {
            this.setBackgroundBlurRadius = SurfaceControl.Transaction.class.getMethod("setBackgroundBlurRadius", SurfaceControl.class, Integer.TYPE);
        } catch (Throwable th2) {
        }
        if (this.setBlurRegions == null && this.setBackgroundBlurRadius == null) {
            int i3 = this.blurResolveTries + 1;
            this.blurResolveTries = i3;
            if (i3 < 40) {
                return;
            }
        }
        this.blurResolved = true;
        Log.i("EclipseBootstrap", "blur: sdk=" + Build.VERSION.SDK_INT + " regions=" + (this.setBlurRegions != null) + " background=" + (this.setBackgroundBlurRadius != null));
    }

    private static float[][] buildRegions(float[] fArr, int i3, int i4, int i7) {
        if (fArr == null || i4 <= 0 || i7 <= 0) {
            return new float[0][];
        }
        int length = Math.min(fArr.length / 5, 16);
        float[][] fArr2 = new float[length][];
        int i10 = 0;
        for (int i11 = 0; i11 < length; i11++) {
            int i12 = i11 * 5;
            float f3 = fArr[i12];
            float f7 = fArr[i12 + 1];
            float f10 = fArr[i12 + 2];
            float f11 = fArr[i12 + 3];
            float f12 = fArr[i12 + 4];
            if (!Float.isFinite(f3) || !Float.isFinite(f7) || !Float.isFinite(f10) || !Float.isFinite(f11)) {
                continue;
            }
            float fMax = Math.max(0.0f, Math.min(f3, i4));
            float fMax2 = Math.max(0.0f, Math.min(f7, i7));
            float fMax3 = Math.max(0.0f, Math.min(f10, i4));
            float fMax4 = Math.max(0.0f, Math.min(f11, i7));
            if (fMax3 - fMax < 1.0f || fMax4 - fMax2 < 1.0f) {
                continue;
            }
            float f13 = Float.isFinite(f12) ? Math.max(0.0f, Math.min(f12, Math.min(fMax3 - fMax, fMax4 - fMax2) * 0.5f)) : 0.0f;
            fArr2[i10++] = new float[]{i3, 1.0f, fMax, fMax2, fMax3, fMax4, f13, f13, f13, f13};
        }
        return i10 == length ? fArr2 : Arrays.copyOf(fArr2, i10);
    }

    private static int signature(float[] fArr, boolean z, int i3, int i4) {
        int length = (((i4 * 31) + (z ? 1 : 0)) * 31) + i3;
        if (fArr != null) {
            length = (length * 31) + fArr.length;
            int i5 = Math.min(fArr.length, 80);
            for (int i6 = 0; i6 < i5; i6++) {
                length = (length * 31) + Float.floatToIntBits(fArr[i6]);
            }
        }
        return length;
    }

    private void reportBlur(boolean z) {
        if ((z ? 1 : 0) == this.blurActiveState) {
            return;
        }
        this.blurActiveState = z ? 1 : 0;
        try {
            NativeBridge.editorBlurActive(z);
        } catch (Throwable th) {
            if (!this.blurFailureLogged) {
                this.blurFailureLogged = true;
                Log.w("EclipseBootstrap", "blur: editorBlurActive failed, continuing without blur state: " + th);
            }
        }
    }

    private void applyBlur() {
        SurfaceControl.Transaction transaction = null;
        boolean z = false;
        boolean z6 = false;
        boolean z7 = false;
        try {
            if (this.stopped || !this.surfaceReady) {
                this.blurSignature = Integer.MIN_VALUE;
                reportBlur(false);
                return;
            }
            resolveBlur();
            if (this.setBlurRegions == null && this.setBackgroundBlurRadius == null) {
                reportBlur(false);
                return;
            }
            SurfaceView surfaceView = this.canvas;
            if (surfaceView == null || !surfaceView.isAttachedToWindow()) {
                this.blurSignature = Integer.MIN_VALUE;
                reportBlur(false);
                return;
            }
            SurfaceControl surfaceControl = surfaceView.getSurfaceControl();
            if (surfaceControl == null || !surfaceControl.isValid()) {
                this.blurSignature = Integer.MIN_VALUE;
                reportBlur(false);
                return;
            }
            boolean z3 = this.state[4] != 0;
            long nowMs = SystemClock.elapsedRealtime();
            if (this.blurSignature != Integer.MIN_VALUE
                    && (z3 ? 1 : 0) == this.lastBlurOpenState
                    && nowMs - this.lastBlurFetchMs < 100L) {
                return;
            }
            this.lastBlurFetchMs = nowMs;
            this.lastBlurOpenState = z3 ? 1 : 0;
            float f3 = getResources().getDisplayMetrics().density;
            int iMax = Float.isFinite(f3) && f3 > 0.0f ? Math.max(1, Math.min(128, Math.round(f3 * 14.0f))) : 14;
            z6 = this.setBlurRegions != null;
            float[] fArrEditorBlurRects = z3 && z6
                    ? NativeBridge.editorBlurRects() : null;
            int iSignature = signature(fArrEditorBlurRects, z3, iMax, z6 ? 2 : 1);
            if (iSignature == this.blurSignature) {
                return;
            }
            if (!this.blurApplyStartLogged) {
                this.blurApplyStartLogged = true;
                Bootstrap.event("editor_blur_apply_start", true,
                        "regions=" + z6 + " radiusPx=" + iMax);
            }
            transaction = new SurfaceControl.Transaction();
            z7 = true;
            if (z6) {
                float[][] fArrBuildRegions = buildRegions(fArrEditorBlurRects, iMax, surfaceView.getWidth(), surfaceView.getHeight());
                this.setBlurRegions.invoke(transaction, surfaceControl, fArrBuildRegions);
                z = fArrBuildRegions.length > 0;
            } else {
                this.setBackgroundBlurRadius.invoke(transaction, surfaceControl, Integer.valueOf(z3 ? iMax : 0));
                z = z3;
            }
            transaction.apply();
            this.blurSignature = iSignature;
            if (z && !this.blurAppliedLogged) {
                this.blurAppliedLogged = true;
                Bootstrap.event("editor_blur_applied", true,
                        "regions=" + z6 + " radiusPx=" + iMax);
            }
        } catch (Throwable th) {
            boolean stale = false;
            try {
                SurfaceView sv = this.canvas;
                SurfaceControl sc = sv == null ? null : sv.getSurfaceControl();
                stale = sv == null || !sv.isAttachedToWindow()
                        || sc == null || !sc.isValid();
            } catch (Throwable ignored) {
                stale = true;
            }
            if (z7 && !stale && z6) {
                this.setBlurRegions = null;
            } else if (z7 && !stale && this.setBackgroundBlurRadius != null && this.setBlurRegions == null) {
                this.setBackgroundBlurRadius = null;
            }
            this.blurSignature = Integer.MIN_VALUE;
            if (!this.blurFailureLogged) {
                this.blurFailureLogged = true;
                Bootstrap.event("editor_blur_apply_failed", false,
                        "staleSurface=" + stale
                                + " continuing without blur: " + th);
            }
            z = false;
        } finally {
            if (transaction != null) {
                try {
                    transaction.close();
                } catch (Throwable th2) {
                }
            }
        }
        reportBlur(z);
    }

    private void clearBlur() {
        SurfaceControl.Transaction transaction = null;
        try {
            if (Build.VERSION.SDK_INT >= 31 && (this.setBlurRegions != null || this.setBackgroundBlurRadius != null)) {
                SurfaceView surfaceView = this.canvas;
                SurfaceControl surfaceControl = surfaceView == null
                        || !surfaceView.isAttachedToWindow()
                        ? null : surfaceView.getSurfaceControl();
                if (surfaceControl != null && surfaceControl.isValid()) {
                    transaction = new SurfaceControl.Transaction();
                    try {
                        Method method = this.setBackgroundBlurRadius;
                        if (method != null) {
                            method.invoke(transaction, surfaceControl, 0);
                        }
                    } catch (Throwable th) {
                        if (!this.blurFailureLogged) {
                            this.blurFailureLogged = true;
                            Bootstrap.event("editor_blur_clear_failed",
                                    false, "background radius: " + th);
                        }
                    }
                    try {
                        Method method2 = this.setBlurRegions;
                        if (method2 != null) {
                            method2.invoke(transaction, surfaceControl, new float[0][]);
                        }
                    } catch (Throwable th) {
                        if (!this.blurFailureLogged) {
                            this.blurFailureLogged = true;
                            Bootstrap.event("editor_blur_clear_failed",
                                    false, "regions: " + th);
                        }
                    }
                    transaction.apply();
                }
            }
        } catch (Throwable th) {
            if (!this.blurFailureLogged) {
                this.blurFailureLogged = true;
                Bootstrap.event("editor_blur_clear_failed", false,
                        "clear: " + th);
            }
        } finally {
            if (transaction != null) {
                try {
                    transaction.close();
                } catch (Throwable th2) {
                }
            }
        }
        this.blurSignature = Integer.MIN_VALUE;
        reportBlur(false);
    }

    private void stop() {
        if (this.stopped) {
            return;
        }
        this.stopped = true;
        this.surfaceGeneration++;
        this.pendingHolder = null;
        Bootstrap.event("editor_stop_start", true,
                "renderer=" + this.renderer);
        try {
            removeCallbacks(this.tick);
        } catch (Throwable th) {
            Log.e("EclipseBootstrap", "editor_stop: removeCallbacks failed: " + th);
        }
        try {
            clearBlur();
        } catch (Throwable th) {
            Log.e("EclipseBootstrap", "editor_stop: clearBlur failed: " + th);
        }
        releaseRenderer();
        try {
            if (this.pointerHidden) {
                this.pointerHidden = false;
                setPointerIcon(null);
            }
        } catch (Throwable th) {
        }
        try {
            NativeBridge.editorAction(6);
        } catch (Throwable th) {
        }
        try {
            setFocusMode(0);
        } catch (Throwable th) {
        }
        hideKeyboard();
        restoreSoftInputMode();
        this.previousFocus = null;
        try {
            if (Build.VERSION.SDK_INT >= 29) {
                this.excluded.setEmpty();
                Api29.exclude(this, this.excluded);
            }
        } catch (Throwable th) {
            Log.e("EclipseBootstrap", "editor_stop: failed, continuing: " + th);
        }
    }

    @Override
    protected void onDetachedFromWindow() {
        stop();
        super.onDetachedFromWindow();
    }

    private void releaseRenderer() {
        long j2 = this.renderer;
        this.renderer = 0L;
        this.rendererHolder = null;
        this.surfaceReady = false;
        if (j2 != 0) {
            try {
                NativeBridge.editorSurfaceDestroy(j2);
            } catch (Throwable th) {
                Log.e("EclipseBootstrap", "editor_surface: destroy call failed, continuing: " + th);
            }
        }
    }

    private static final class Api28 {
        private Api28() {
        }

        static void cutout(WindowInsets windowInsets, int[] iArr) {
            DisplayCutout displayCutout = windowInsets.getDisplayCutout();
            if (displayCutout == null) {
                return;
            }
            iArr[0] = displayCutout.getSafeInsetLeft();
            iArr[1] = displayCutout.getSafeInsetTop();
            iArr[2] = displayCutout.getSafeInsetRight();
            iArr[3] = displayCutout.getSafeInsetBottom();
        }
    }

    private static final class Api29 {
        private Api29() {
        }

        static void gestures(WindowInsets windowInsets, int[] iArr) {
            Insets insets = Build.VERSION.SDK_INT >= 30 ? windowInsets.getInsets(WindowInsets.Type.systemGestures()) : windowInsets.getSystemGestureInsets();
            if (insets == null) {
                return;
            }
            iArr[0] = Math.max(iArr[0], insets.left);
            iArr[1] = Math.max(iArr[1], insets.top);
            iArr[2] = Math.max(iArr[2], insets.right);
            iArr[3] = Math.max(iArr[3], insets.bottom);
        }

        static void exclude(View view, Rect rect) {
            view.setSystemGestureExclusionRects(rect.isEmpty() ? Collections.emptyList() : Collections.singletonList(new Rect(rect)));
        }
    }

    private final class InputProxy extends View {
        InputProxy(Context context) {
            super(context);
        }

        @Override
        public boolean onCheckIsTextEditor() {
            return EditorOverlay.this.focus == 2;
        }

        @Override
        public InputConnection onCreateInputConnection(EditorInfo editorInfo) {
            if (EditorOverlay.this.focus != 2) {
                return null;
            }
            editorInfo.inputType = 655361;
            editorInfo.imeOptions = 301989888;
            editorInfo.initialSelEnd = 0;
            editorInfo.initialSelStart = 0;
            return new BaseInputConnection(this, false) {
                @Override
                public boolean commitText(CharSequence charSequence, int i3) {
                    EditorOverlay.this.composing = false;
                    return EditorOverlay.this.send(2, charSequence, 1);
                }

                @Override
                public boolean setComposingText(CharSequence charSequence, int i3) {
                    EditorOverlay.this.composing = charSequence != null && charSequence.length() > 0;
                    return EditorOverlay.this.send(1, charSequence, 1);
                }

                @Override
                public boolean finishComposingText() {
                    EditorOverlay.this.composing = false;
                    return EditorOverlay.this.send(3, null, 1);
                }

                @Override
                public boolean deleteSurroundingText(int i3, int i4) {
                    return EditorOverlay.this.send(5, null, Math.max(0, Math.min(i3, 65536))) && EditorOverlay.this.send(6, null, Math.max(0, Math.min(i4, 65536)));
                }

                @Override
                public boolean sendKeyEvent(KeyEvent keyEvent) {
                    try {
                        return keyEvent != null && EditorOverlay.this.input
                                .dispatchKeyEvent(keyEvent);
                    } catch (Throwable th) {
                        return false;
                    }
                }
            };
        }

        @Override
        protected void onFocusChanged(boolean z, int i3, Rect rect) {
            try {
                onFocusChangedInner(z, i3, rect);
            } catch (Throwable th) {
            }
        }

        private void onFocusChangedInner(boolean z, int i3, Rect rect) {
            super.onFocusChanged(z, i3, rect);
            if (z || EditorOverlay.this.focus == 0) {
                return;
            }
            EditorOverlay overlay = EditorOverlay.this;
            if (overlay.focus == 2 && !overlay.stopped
                    && overlay.state[4] != 0 && overlay.state[5] != 0
                    && overlay.activity.hasWindowFocus()) {
                long now = SystemClock.elapsedRealtime();
                if (now - overlay.focusReclaimWindowMs > 3000L) {
                    overlay.focusReclaimWindowMs = now;
                    overlay.focusReclaims = 0;
                }
                if (overlay.focusReclaims < 3) {
                    overlay.focusReclaims++;
                    overlay.postDelayed(new Runnable() {
                        @Override
                        public void run() {
                            EditorOverlay o = EditorOverlay.this;
                            if (!o.stopped && o.focus == 2
                                    && o.input.isAttachedToWindow()
                                    && !o.input.hasFocus()) {
                                o.input.requestFocus();
                                if (o.keyboard != null) {
                                    o.keyboard.restartInput(o.input);
                                    o.keyboard.showSoftInput(o.input, 1);
                                }
                            }
                        }
                    }, 150L);
                    return;
                }
            }
            NativeBridge.editorAction(5);
            NativeBridge.editorAction(1);
            EditorOverlay.this.restoreSoftInputMode();
            EditorOverlay.this.focus = 0;
            EditorOverlay.this.focusLost = true;
            EditorOverlay.this.composing = false;
            EditorOverlay.this.previousFocus = null;
            setFocusable(false);
            setFocusableInTouchMode(false);
        }

        @Override
        public boolean onKeyPreIme(int i3, KeyEvent keyEvent) {
            try {
                if (i3 == 4 && EditorOverlay.this.focus == 2) {
                    if (keyEvent != null && keyEvent.getAction() == 1) {
                        try {
                            NativeBridge.editorAction(1);
                        } catch (Throwable th) {
                        }
                        EditorOverlay.this.setFocusMode(1);
                    }
                    return true;
                }
            } catch (Throwable th) {
                return true;
            }
            return super.onKeyPreIme(i3, keyEvent);
        }

        private int modifiers(int i3, KeyEvent keyEvent) {
            int i4 = (keyEvent.isCtrlPressed() ? 1 : 0) | (keyEvent.isShiftPressed() ? 2 : 0) | (keyEvent.isAltPressed() ? 4 : 0);
            if (keyEvent.getAction() == 1) {
                if (i3 == 113 || i3 == 114) {
                    i4 &= -2;
                }
                if (i3 == 59 || i3 == 60) {
                    i4 &= -3;
                }
                return (i3 == 57 || i3 == 58) ? i4 & (-5) : i4;
            }
            return i4;
        }

        private boolean printable(KeyEvent keyEvent, int i3) {
            int unicodeChar = keyEvent.getUnicodeChar();
            return (i3 & 1) == 0 && unicodeChar >= 32 && Character.isValidCodePoint(unicodeChar);
        }

        @Override
        public boolean onKeyDown(int i3, KeyEvent keyEvent) {
            try {
                return onKeyDownInner(i3, keyEvent);
            } catch (Throwable th) {
                return true;
            }
        }

        private boolean onKeyDownInner(int i3, KeyEvent keyEvent) {
            if (keyEvent == null) {
                return false;
            }
            int iModifiers = modifiers(i3, keyEvent);
            if (EditorInput.modifier(i3)) {
                NativeBridge.editorKey(-1, true, iModifiers);
                return true;
            }
            if ((iModifiers & 1) != 0 && (iModifiers & 4) == 0) {
                if (i3 == 66) {
                    NativeBridge.editorAction(2);
                    return true;
                }
                if (i3 == 29) {
                    return EditorOverlay.this.send(7, null, 1);
                }
                if (i3 == 54) {
                    return EditorOverlay.this.send(8, null, 1);
                }
                if (i3 == 53) {
                    return EditorOverlay.this.send(9, null, 1);
                }
                if (i3 == 31) {
                    return EditorOverlay.this.send(10, null, 1);
                }
                if (i3 == 52) {
                    return EditorOverlay.this.send(11, null, 1);
                }
                if (i3 == 50) {
                    EditorOverlay.this.paste();
                    return true;
                }
            }
            int iKeyDown = EditorInput.keyDown(i3, iModifiers);
            if (iKeyDown != -1) {
                NativeBridge.editorKey(iKeyDown, true, iModifiers);
            }
            if (iKeyDown != -1 && iKeyDown != 28) {
                return true;
            }
            if (!printable(keyEvent, iModifiers)) {
                return iKeyDown != -1;
            }
            EditorOverlay.this.send(2, new String(Character.toChars(keyEvent.getUnicodeChar())), 1);
            return true;
        }

        @Override
        public boolean onKeyUp(int i3, KeyEvent keyEvent) {
            try {
                return onKeyUpInner(i3, keyEvent);
            } catch (Throwable th) {
                return true;
            }
        }

        private boolean onKeyUpInner(int i3, KeyEvent keyEvent) {
            if (keyEvent == null) {
                return false;
            }
            int iModifiers = modifiers(i3, keyEvent);
            if (EditorInput.modifier(i3)) {
                NativeBridge.editorKey(-1, false, iModifiers);
                return true;
            }
            int iKey = EditorInput.key(i3);
            if (iKey != -1) {
                NativeBridge.editorKey(iKey, false, iModifiers);
            }
            return iKey != -1 || printable(keyEvent, iModifiers);
        }
    }
}
// recovered by kame_v1
