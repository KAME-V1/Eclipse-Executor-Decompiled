package org.dev.runtime744;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import java.nio.charset.StandardCharsets;

final class PlatformServices {
    private static volatile Context application;

    private PlatformServices() {
    }

    static void initialize(Context context) {
        if (context == null) {
            return;
        }
        try {
            Context app = context.getApplicationContext();
            application = app != null ? app : context;
        } catch (Throwable th) {
            application = context;
        }
    }

    static boolean setClipboard(byte[] bArr) {
        Context context = application;
        if (context == null || bArr == null
                || bArr.length > EditorInput.MAX_BYTES) {
            return false;
        }
        try {
            ClipboardManager clipboardManager = (ClipboardManager) context.getSystemService("clipboard");
            if (clipboardManager == null) {
                return false;
            }
            clipboardManager.setPrimaryClip(ClipData.newPlainText("Script", new String(bArr, StandardCharsets.UTF_8)));
            return true;
        } catch (Throwable e2) {
            return false;
        }
    }

    static byte[] getClipboard() {
        Context context = application;
        if (context == null) {
            return null;
        }
        try {
            ClipboardManager clipboardManager = (ClipboardManager) context.getSystemService("clipboard");
            if (clipboardManager == null) {
                return null;
            }
            ClipData primaryClip = clipboardManager.getPrimaryClip();
            if (primaryClip != null && primaryClip.getItemCount() != 0) {
                CharSequence charSequenceCoerceToText = primaryClip.getItemAt(0).coerceToText(context);
                if (charSequenceCoerceToText == null) {
                    return new byte[0];
                }
                return EditorInput.encode(charSequenceCoerceToText);
            }
            return new byte[0];
        } catch (Throwable e2) {
            return null;
        }
    }
}
