package org.dev.runtime744;

import android.content.Context;
import android.view.Surface;

public final class NativeBridge {
    static native byte[] asset(Context context, String str);

    static native boolean cancel(long j2);

    static native String[] configuration(Context context);

    static native boolean configureAssets(Context context);

    static native boolean configureWorkspace(String str, String str2);

    static native void crashTest();

    static native boolean crashTestAvailable();

    static native boolean editorAction(int i3);

    static native void editorBlurActive(boolean z);

    static native float[] editorBlurRects();

    static native byte[] editorClipboard();

    static native void editorCutout(float f3, float f7);

    static native boolean editorInput(int i3, byte[] bArr, int i4);

    static native void editorKey(int i3, boolean z, int i4);

    static native boolean editorPointer(int i3, float f3, float f7, int i4);

    static native void editorSafeArea(int i3, int i4, int i7, int i10);

    static native void editorScroll(float f3, float f7);

    static native void editorState(int[] iArr);

    static native long editorSurfaceCreate(Surface surface);

    static native void editorSurfaceDestroy(long j2);

    static native void editorViewport(int i3, int i4, int i7, float f3);

    static native boolean enableEditor();

    static native String installCrashHandler(Context context, String str);

    public static native String installEngine(boolean z);

    static native String jobState(String str);

    static native String lastSubmitError();

    public static native String pause();

    public static native String preflight();

    public static native String probeOwnedVm();

    static native byte[] scriptSource(String str);

    public static native String status(long j2);

    public static native long submit(byte[] bArr);

    static {
        System.loadLibrary("runtime744");
    }

    private NativeBridge() {
    }
}
