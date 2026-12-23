package org.dev.runtime744;

import java.nio.charset.StandardCharsets;

final class EditorInput {
    static final int BACK = 29;
    static final int CTRL = 1;
    static final int MAX_BYTES = 1048576;
    static final int NONE = -1;
    static final int SLASH = 28;

    private EditorInput() {
    }

    static byte[] encode(CharSequence charSequence) {
        if (charSequence == null || charSequence.length() > MAX_BYTES) {
            return null;
        }
        byte[] bytes = charSequence.toString().getBytes(StandardCharsets.UTF_8);
        if (bytes.length <= MAX_BYTES) {
            return bytes;
        }
        return null;
    }

    static int key(int i3) {
        switch (i3) {
            case 4:
                return BACK;
            case 8:
                return 24;
            case 9:
                return 25;
            case 19:
                return 2;
            case 20:
                return 3;
            case 21:
                return 0;
            case 22:
                return 1;
            case BACK :
                return 13;
            case 31:
                return 14;
            case 34:
                return 23;
            case 46:
                return 22;
            case 48:
                return 20;
            case 50:
                return 15;
            case 51:
                return 21;
            case 52:
                return 16;
            case 53:
                return 17;
            case 54:
                return 18;
            case 61:
                return 9;
            case 66:
            case 160:
                return 8;
            case 67:
                return 11;
            case 68:
                return 26;
            case 76:
                return SLASH;
            case 92:
                return 6;
            case 93:
                return 7;
            case 111:
                return 12;
            case 112:
                return 10;
            case 122:
                return 4;
            case 123:
                return 5;
            case 124:
                return 19;
            case 135:
                return 27;
            default:
                return NONE;
        }
    }

    static int keyDown(int i3, int i4) {
        int iKey = key(i3);
        return ((iKey < 13 || iKey > 18) && (iKey < 20 || iKey > 26)) ? (iKey != SLASH || i4 == 0) ? iKey : NONE : (i4 & 1) != 0 ? iKey : NONE;
    }

    static boolean modifier(int i3) {
        return i3 == 113 || i3 == 114 || i3 == 59 || i3 == 60 || i3 == 57 || i3 == 58;
    }
}
