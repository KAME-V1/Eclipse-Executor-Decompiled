package org.dev.runtime744;

import android.graphics.Bitmap;
import android.graphics.BitmapFactory;

final class ImageDecoder {
    private ImageDecoder() {
    }

    static int[] decode(byte[] bArr) {
        if (bArr == null || bArr.length == 0 || bArr.length > 16777216) {
            return null;
        }
        BitmapFactory.Options options = new BitmapFactory.Options();
        options.inJustDecodeBounds = true;
        BitmapFactory.decodeByteArray(bArr, 0, bArr.length, options);
        int i3 = options.outWidth;
        int i4 = options.outHeight;
        if (i3 <= 0 || i4 <= 0 || i3 > 4096 || i4 > 4096 || i3 * i4 > 4194304) {
            return null;
        }
        options.inJustDecodeBounds = false;
        options.inPreferredConfig = Bitmap.Config.ARGB_8888;
        options.inScaled = false;
        Bitmap bitmapDecodeByteArray = BitmapFactory.decodeByteArray(bArr, 0, bArr.length, options);
        if (bitmapDecodeByteArray == null) {
            return null;
        }
        try {
            if (bitmapDecodeByteArray.getWidth() == i3 && bitmapDecodeByteArray.getHeight() == i4) {
                int[] iArr = new int[(i3 * i4) + 2];
                iArr[0] = i3;
                iArr[1] = i4;
                bitmapDecodeByteArray.getPixels(iArr, 2, i3, 0, 0, i3, i4);
                return iArr;
            }
            return null;
        } finally {
            bitmapDecodeByteArray.recycle();
        }
    }
}
