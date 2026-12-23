package org.dev.runtime744;

import android.content.Context;
import android.media.MediaDrm;
import android.os.Build;
import android.provider.Settings;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.UUID;
import org.json.JSONException;
import org.json.JSONObject;

final class DeviceIdentity {
    private static final UUID WIDEVINE = new UUID(-1301668207276963122L, -6645017420763422227L);
    private static volatile String cached;
    private static volatile String cachedMaterial;

    private DeviceIdentity() {
    }

    private static String material(Context context, String[] strArr) {
        String str;
        String str2 = cachedMaterial;
        if (str2 != null) {
            return str2;
        }
        if (MediaDrm.isCryptoSchemeSupported(WIDEVINE)) {
            byte[] bArrWidevineId = widevineId();
            if (bArrWidevineId == null) {
                strArr[0] = "Widevine device identifier unavailable";
                return null;
            }
            str = "widevine:" + hex(bArrWidevineId);
        } else {
            if (context == null) {
                strArr[0] = "Application identity unavailable";
                return null;
            }
            String string = Settings.Secure.getString(context.getContentResolver(), "android_id");
            if (string == null || string.isEmpty()) {
                strArr[0] = "Android device identifier unavailable";
                return null;
            }
            str = "android-id:" + context.getPackageName() + ":" + string;
        }
        cachedMaterial = str;
        return str;
    }

    static byte[] reply(Context context) throws Exception {
        String str = cached;
        if (str != null) {
            return NativeUserInterface.response(0, str);
        }
        String[] strArr = new String[1];
        String strMaterial = material(context, strArr);
        if (strMaterial == null) {
            return NativeUserInterface.response(2, strArr[0]);
        }
        String strHex = hex(MessageDigest.getInstance("SHA-256").digest(strMaterial.getBytes(StandardCharsets.UTF_8)));
        cached = strHex;
        return NativeUserInterface.response(0, strHex);
    }

    static byte[] materialReply(Context context) {
        String[] strArr = new String[1];
        String strMaterial = material(context, strArr);
        if (strMaterial == null) {
            return NativeUserInterface.response(2, strArr[0]);
        }
        return NativeUserInterface.response(0, strMaterial);
    }

    static byte[] infoReply() {
        try {
            JSONObject jSONObject = new JSONObject();
            jSONObject.put("manufacturer", Build.MANUFACTURER);
            jSONObject.put("model", Build.MODEL);
            jSONObject.put("android", Build.VERSION.RELEASE);
            jSONObject.put("sdk", Build.VERSION.SDK_INT);
            jSONObject.put("security_patch", Build.VERSION.SECURITY_PATCH);
            return NativeUserInterface.response(0, jSONObject.toString());
        } catch (JSONException e2) {
            return NativeUserInterface.response(2, "Device info unavailable");
        }
    }

    private static byte[] widevineId() {
        MediaDrm mediaDrm = null;
        try {
            mediaDrm = new MediaDrm(WIDEVINE);
            byte[] propertyByteArray = mediaDrm.getPropertyByteArray("deviceUniqueId");
            if (propertyByteArray != null && propertyByteArray.length != 0) {
                return propertyByteArray;
            }
            return null;
        } catch (Exception e2) {
            return null;
        } finally {
            if (mediaDrm != null) {
                release(mediaDrm);
            }
        }
    }

    private static void release(MediaDrm mediaDrm) {
        if (Build.VERSION.SDK_INT < 28) {
            mediaDrm.release();
        } else {
            mediaDrm.release();
        }
    }

    private static String hex(byte[] bArr) {
        StringBuilder sb = new StringBuilder(bArr.length * 2);
        for (byte b : bArr) {
            sb.append(Character.forDigit((b & 255) >> 4, 16));
            sb.append(Character.forDigit(b & 15, 16));
        }
        return sb.toString();
    }
}
