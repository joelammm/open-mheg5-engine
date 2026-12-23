package com.joe.dtv.core.log;

import android.util.Log;

/**
 * Minimal standalone logging wrapper for the open-source MHEG-5 / DSM-CC module.
 */
public final class DtvLog {
    private static final String PREFIX = "MHEG5/";

    private DtvLog() {
    }

    public static void v(String tag, String msg) {
        Log.v(PREFIX + tag, msg);
    }

    public static void d(String tag, String msg) {
        Log.d(PREFIX + tag, msg);
    }

    public static void i(String tag, String msg) {
        Log.i(PREFIX + tag, msg);
    }

    public static void w(String tag, String msg) {
        Log.w(PREFIX + tag, msg);
    }

    public static void e(String tag, String msg) {
        Log.e(PREFIX + tag, msg);
    }

    public static void e(String tag, String msg, Throwable t) {
        Log.e(PREFIX + tag, msg, t);
    }
}
