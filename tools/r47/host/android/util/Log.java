package android.util;

/**
 * 主机侧打桩。默认静音（保持旧驱动的输出干净）；要看生产日志的驱动自己把
 * {@link #ENABLED} 打开，日志走 stderr，不污染驱动自己的 stdout 读数。
 */
public final class Log {
    public static boolean ENABLED = false;

    private static int p(String lvl, String tag, String msg, Throwable t) {
        if (ENABLED) {
            System.err.println("[" + lvl + "/" + tag + "] " + msg);
            if (t != null) t.printStackTrace(System.err);
        }
        return 0;
    }

    public static int i(String tag, String msg) { return p("I", tag, msg, null); }
    public static int w(String tag, String msg) { return p("W", tag, msg, null); }
    public static int e(String tag, String msg) { return p("E", tag, msg, null); }
    public static int d(String tag, String msg) { return p("D", tag, msg, null); }
    public static int i(String tag, String msg, Throwable t) { return p("I", tag, msg, t); }
    public static int w(String tag, String msg, Throwable t) { return p("W", tag, msg, t); }
    public static int e(String tag, String msg, Throwable t) { return p("E", tag, msg, t); }

    private Log() {}
}
