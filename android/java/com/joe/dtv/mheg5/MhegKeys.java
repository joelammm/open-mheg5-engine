package com.joe.dtv.mheg5;

import android.view.KeyEvent;

/**
 * MhegKeys — MHEG-5 UserInput 鍵碼（v2.9.11）
 * <p>
 * ETSI ES 202 184 表 11.8 權威定義（與 native 端 mheg5_render.h 之
 * M5KEY_* 常數同步）。Android KeyEvent → MHEG 鍵碼映射在此集中處理。
 */
public final class MhegKeys {

    // ---- ETSI 鍵碼（與 mheg5_render.h M5KEY_* 一致） ----
    public static final int UP = 1;
    public static final int DOWN = 2;
    public static final int LEFT = 3;
    public static final int RIGHT = 4;
    public static final int KEY_0 = 5;
    public static final int KEY_1 = 6;
    public static final int KEY_2 = 7;
    public static final int KEY_3 = 8;
    public static final int KEY_4 = 9;
    public static final int KEY_5 = 10;
    public static final int KEY_6 = 11;
    public static final int KEY_7 = 12;
    public static final int KEY_8 = 13;
    public static final int KEY_9 = 14;
    public static final int SELECT = 15;
    public static final int CANCEL = 16;
    public static final int HELP = 17;
    public static final int RED = 100;
    public static final int GREEN = 101;
    public static final int YELLOW = 102;
    public static final int BLUE = 103;
    public static final int TEXT = 104;
    /** DTVKit MHEG5_KEY_INFO / ETSI ES 202 184 Table 11.8 */
    public static final int INFO = 105;
    public static final int STOP = 120;
    public static final int PLAY = 121;
    public static final int PAUSE = 122;
    public static final int EPG = 300;

    private MhegKeys() {
    }

    /**
     * Android KeyEvent → MHEG ETSI 鍵碼；0 = 不屬 MHEG（上層自行處理）。
     * 完整對齊 DTVKit MHEG5 25.12.0 mheg5_keypress.h（E_MHEG5_KEY）及 ETSI ES 202 184：
     * 涵蓋五向、數字 0-9（含 NUMPAD）、SELECT、CANCEL、HELP、四色鍵、TEXT、INFO、EPG、媒體鍵。
     */
    public static int fromKeyCode(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_DPAD_UP: return UP;
            case KeyEvent.KEYCODE_DPAD_DOWN: return DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT: return LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return RIGHT;
            case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_NUMPAD_ENTER: return SELECT;
            case KeyEvent.KEYCODE_BACK:
            case KeyEvent.KEYCODE_ESCAPE: return CANCEL;
            case KeyEvent.KEYCODE_HELP: return HELP;
            case KeyEvent.KEYCODE_0:
            case KeyEvent.KEYCODE_NUMPAD_0: return KEY_0;
            case KeyEvent.KEYCODE_1:
            case KeyEvent.KEYCODE_NUMPAD_1: return KEY_1;
            case KeyEvent.KEYCODE_2:
            case KeyEvent.KEYCODE_NUMPAD_2: return KEY_2;
            case KeyEvent.KEYCODE_3:
            case KeyEvent.KEYCODE_NUMPAD_3: return KEY_3;
            case KeyEvent.KEYCODE_4:
            case KeyEvent.KEYCODE_NUMPAD_4: return KEY_4;
            case KeyEvent.KEYCODE_5:
            case KeyEvent.KEYCODE_NUMPAD_5: return KEY_5;
            case KeyEvent.KEYCODE_6:
            case KeyEvent.KEYCODE_NUMPAD_6: return KEY_6;
            case KeyEvent.KEYCODE_7:
            case KeyEvent.KEYCODE_NUMPAD_7: return KEY_7;
            case KeyEvent.KEYCODE_8:
            case KeyEvent.KEYCODE_NUMPAD_8: return KEY_8;
            case KeyEvent.KEYCODE_9:
            case KeyEvent.KEYCODE_NUMPAD_9: return KEY_9;
            case KeyEvent.KEYCODE_PROG_RED: return RED;
            case KeyEvent.KEYCODE_PROG_GREEN: return GREEN;
            case KeyEvent.KEYCODE_PROG_YELLOW: return YELLOW;
            case KeyEvent.KEYCODE_PROG_BLUE: return BLUE;
            case KeyEvent.KEYCODE_TV_TELETEXT: return TEXT;
            case KeyEvent.KEYCODE_INFO: return INFO;
            case KeyEvent.KEYCODE_MEDIA_STOP: return STOP;
            case KeyEvent.KEYCODE_MEDIA_PLAY: return PLAY;
            case KeyEvent.KEYCODE_MEDIA_PAUSE: return PAUSE;
            case KeyEvent.KEYCODE_GUIDE: return EPG;
            default: return 0;
        }
    }
}
