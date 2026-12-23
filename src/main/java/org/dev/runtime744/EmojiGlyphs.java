package org.dev.runtime744;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Typeface;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

final class EmojiGlyphs {
    private static final int HEADER_BYTES = 24;
    private static final float MAX_EM = 256.0f;
    private static final int MAX_SIDE = 1024;
    private static final String VARIATION_EMOJI = "️";
    private static ByteBuffer buffer;
    private static final Paint paint;

    static {
        Paint paint2 = new Paint(1);
        paint = paint2;
        paint2.setTypeface(Typeface.DEFAULT);
        paint2.setColor(-1);
    }

    private EmojiGlyphs() {
    }

    static float advancePerEm() {
        try {
            Paint paint2 = paint;
            synchronized (paint2) {
                if (!paint2.hasGlyph("😀")) {
                    return 0.0f;
                }
                paint2.setTextSize(MAX_EM);
                float advance = paint2.measureText("😀") / MAX_EM;
                return Float.isFinite(advance) && advance > 0.0f ? advance : 0.0f;
            }
        } catch (Throwable th) {
            return 0.0f;
        }
    }

    static ByteBuffer draw(int i3, float f3) {
        ByteBuffer byteBufferRender;
        try {
            synchronized (paint) {
                byteBufferRender = render(i3, f3);
            }
            return byteBufferRender;
        } catch (Throwable th) {
            return null;
        }
    }

    private static String presentation(int i3) {
        if (!Character.isValidCodePoint(i3)) {
            return null;
        }
        String str = new String(Character.toChars(i3));
        String str2 = String.valueOf(str) + VARIATION_EMOJI;
        Paint paint2 = paint;
        if (paint2.hasGlyph(str2)) {
            return str2;
        }
        if (paint2.hasGlyph(str)) {
            return str;
        }
        return null;
    }

    private static ByteBuffer render(int i3, float f3) {
        String strPresentation;
        if (!Float.isFinite(f3) || f3 <= 0.0f || (strPresentation = presentation(i3)) == null) {
            return null;
        }
        Paint paint2 = paint;
        paint2.setTextSize(Math.min(f3, MAX_EM));
        Paint.FontMetrics fontMetrics = paint2.getFontMetrics();
        float fMeasureText = paint2.measureText(strPresentation);
        int iCeil = ((int) Math.ceil(paint2.getTextSize() * 0.25f)) + 2;
        int i4 = iCeil * 2;
        int iCeil2 = ((int) Math.ceil(Math.max(fMeasureText, paint2.getTextSize()))) + i4;
        int iCeil3 = ((int) Math.ceil(fontMetrics.bottom - fontMetrics.top)) + i4;
        if (iCeil2 <= 0 || iCeil3 <= 0 || iCeil2 > MAX_SIDE || iCeil3 > MAX_SIDE) {
            return null;
        }
        int iCeil4 = ((int) Math.ceil(-fontMetrics.top)) + iCeil;
        Bitmap bitmapCreateBitmap = Bitmap.createBitmap(iCeil2, iCeil3, Bitmap.Config.ARGB_8888);
        try {
            new Canvas(bitmapCreateBitmap).drawText(strPresentation, iCeil, iCeil4, paint2);
            int rowBytes = bitmapCreateBitmap.getRowBytes();
            int i7 = (rowBytes * iCeil3) + HEADER_BYTES;
            ByteBuffer byteBuffer = buffer;
            if (byteBuffer == null || byteBuffer.capacity() < i7) {
                buffer = ByteBuffer.allocateDirect(i7).order(ByteOrder.nativeOrder());
            }
            buffer.clear();
            buffer.putInt(iCeil2).putInt(iCeil3).putInt(rowBytes).putInt(-iCeil).putInt(-iCeil4).putFloat(fMeasureText);
            bitmapCreateBitmap.copyPixelsToBuffer(buffer.slice());
            return buffer;
        } finally {
            bitmapCreateBitmap.recycle();
        }
    }
}
