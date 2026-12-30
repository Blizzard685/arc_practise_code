package com.arcpractice;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.lang.reflect.Field;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Arcaea 练习面板（进程内 Android UI）。
 *
 * 为什么不用引擎自己的 UI：引擎静态链接、符号全 strip，
 * 把控件画进游戏自己的菜单要逐个反汇编出内部函数并按 ABI 调用（周级且不确定）。
 * 这里是**同进程内的浮层**，可以直接读 APK 资产、直接写曲包目录、直接跟模块对话。
 *
 * 由 libarc_helper.so 在 JNI_OnLoad 里调用 {@link #start()} 启动；
 * 该 .so 不存在时本类不会被加载，游戏行为不受影响。
 */
public final class PracticeUi {

    private static final String TAG = "ArcPracticeUi";
    private static volatile boolean sInstalled = false;

    /**
     * 面板设置的**会话记忆**（A6 ①：需求方要求"记住上次的切片/倍率/难度设置"）。
     *
     * 生命周期 = 本进程。存"滑条读数"而不是"算出来的值"：
     *   · `mode` 决定读数口径是时间还是物件序号；
     *   · **两种口径各存一份读数**（`time*` / `count*`）—— 之前共用一份，
     *     换口径时读数含义变了只能丢弃；现在切回来还是原来的区间；
     *   · `slot` 只在用户**手动按过难度按钮**后才是"用户意图"
     *     （否则应当跟随游戏里当前选中的难度 —— 默认跟随更符合直觉）。
     */
    private static final class Session {
        static String mode = "t";
        /** 按时间切片的读数（毫秒）。两种口径各存一份，切回来还是原来的区间。 */
        static int timeStart = 0;
        static int timeEnd = 0;
        /** 按物量切片的读数（物件序号，1 起）。 */
        static int countStart = 0;
        static int countEnd = 0;
        static double speed = 1.0;
        // B1 已达成（2026-10-04）：生成后引擎会重新解析曲库，新谱**不用重启**就能在
        // 选曲界面看到 ⇒ 这个"过渡方案"默认关掉（默认开会把 B1 的效果直接遮住：
        // 生成完立刻重启，根本看不出"不重启已经生效"）。需要时仍可手动打开。
        static boolean autoRestart = false;
        /** 用户是否手动指定过难度（没指定过就跟随游戏当前选中）。 */
        static boolean slotPinned = false;
        static int slot = 2;
    }

    /** 面板里选中的参数。 */
    private static final class State {
        String songId = "";
        int slot = 2;
        String mode = "t";
        int startMs = 0;
        int endMs = 0;
        /** 全曲长度（毫秒），按时间切片的滑条上限。 */
        int chartMaxMs = 1000;
        /** 物件总数，按物量切片的滑条上限。 */
        int noteCount = 0;
        /** 生成成功后自动重启游戏（过渡：引擎只在启动时解析曲库）。 */
        boolean autoRestart = false;
        double speed = 1.0;
        /** 变速方式：固定"保持音调"（Signalsmith）；直接变速已按需求方要求从面板撤下。 */
        int stretchMode = AudioTools.STRETCH_KEEP_PITCH;
    }

    private PracticeUi() {}

    /**
     * 游戏当前选中的曲子/难度（形如 "arcahv|2"），由 libarc_helper.so 提供：
     * 引擎每次要谱面路径时都会经过我们的钩子，顺手记下来。
     * .so 里没有这个符号（老版本）时返回 null，面板就退回下拉自选。
     */
    private static native String nativeCurrentSelection();

    /** 生成完新谱后让模块热重载曲库（不重启游戏就能在曲库里看到）。 */
    private static native boolean nativeReloadCharts();

    /** 练习面板上的 autoplay 开关（运行期生效）。 */
    private static native boolean nativeSetAutoplay(boolean enabled);

    private static native boolean nativeGetAutoplay();

    /** 当前选中的是不是自制谱（自制谱禁止用练习功能，防未定义状态）。 */
    private static native boolean nativeSelectionIsCustom();

    /**
     * 删除**游戏里当前光标选中的那首**（需求方口径：与「添加练习曲」同一套用法）。
     * 返回 `<OK|FAILED>\t<剩余曲目数>\t<那首曲子 id>\t<说明>`。
     * 官谱会被模块结构性拒绝（只认导入快照里的曲目），并说明原因。
     */
    private static native String nativeDeleteSelectedSong();

    /**
     * 当前选中曲目的**一次性**查询（确认框与"能不能删"的判断都用它）：
     * `<可删?0|1>\t<id>\t<标题>\t<来源官谱id>\t<包文件名>`；没选中返回空串。
     * 1 = 面板生成的练习谱（set==generated AND id 形态命中）；源曲/第三方自封包也是 0
     * ——判据唯一落点在 native（`IsDeletablePractice`，与删除底层同尺），这里只展示。
     *
     * ⚠️ 面板原来分两次问（先拿 id、再判断是不是自制曲），两次之间引擎可能已经换过
     * 当前选中（选曲界面会预加载/试听，模块的"当前选中"会被改写）⇒ 拿 A 的 id、
     * 用 B 的判定 ⇒ **我们生成的 cyaegha 练习谱被当成官谱拒绝**（真机实测）。
     * 现在只问一次，两者无法分叉。
     */
    private static native String nativeSelectedSongInfo();

    /**
     * 列出可以删除的自制谱。返回一行一首、`\t` 分隔：
     * `<song_id>\t<source_id>\t<set>\t<title>\t<源包路径或空>`。
     * 官谱不会出现在里面（列表只由模块导入的 `<root>/charts` 包构成）。
     * 第 5 段为空表示那是"旧包留下的孤儿缓存"，删它曲目数不会变。
     */
    private static native String nativeListCustomSongs();

    /**
     * 删除一首自制谱。返回 `<OK|FAILED>\t<剩余曲目数>\t<说明>`。
     * 传官谱 id 会被模块结构性拒绝（id 不在导入快照里）。
     */
    private static native String nativeDeleteSong(String songId);

    /**
     * ★ A1「一键删除全部练习谱」的**预览**：只问"会删到哪些"，一个字也不写。
     *
     * <p>返回 `<OK|FAILED>\t<N>\t<跳过数>\t<预览块>`：
     * <ul>
     *   <li>`N` = 模块判据命中的练习谱数。判据与逐条删除**是同一个函数**
     *       （native `IsDeletablePractice`），所以这里的数字与真登记的范围不会分叉
     *       ——面板不参与判断，只展示（纪律 N1）。</li>
     *   <li>`跳过数` = 其中缺源包信息、登记不了的条数（重启一次就补得回来）。</li>
     *   <li>`预览块` = 前 10 条，每行 `<标题>\t<id>`，行间 `\n`。</li>
     * </ul>
     *
     * <p>⚠️ 解析必须用 `split("\t", 4)`：段数是与 native 约定的合同（`AssetVirtualizer.cpp`
     * 里同一处写明了 4 段）。现有两条删除 JNI 已经是 3 段/4 段两种形状，别再凭印象加第 5 种
     * （上一轮踩过：段数与解析不一致时，用户看到的是"删除失败"但其实登记成功了）。
     */
    private static native String nativePreviewDeleteAllPractice();

    /**
     * ★ A1「一键删除全部练习谱」的**登记**：把命中的练习谱整批写进待删清单。
     *
     * <p>返回 `<OK|FAILED>\t<登记数>\t<跳过数>\t<剩余数>\t<说明>`。
     * ⚠️ 解析必须用 `split("\t", 5)`（同上，段数是合同）。
     *
     * <p>`剩余数` 与 `nativeDeleteSong` 第 2 段同一个含义（模块导入快照里的曲目总数）。
     * 登记阶段**还没删任何文件**，所以这个数字不会因为登记而变小 —— 要到重启才少。
     */
    private static native String nativeDeleteAllPracticeSongs();

    private static String[] currentSelection() {
        try {
            String value = nativeCurrentSelection();
            if (value == null || !value.contains("|")) return null;
            return value.split("\\|", 2);
        } catch (Throwable ignored) {
            return null;
        }
    }

    public static void start() {
        Thread t = new Thread(() -> {
            for (int i = 0; i < 240 && !sInstalled; i++) {
                final Activity activity = currentActivity();
                if (activity != null) {
                    activity.runOnUiThread(() -> install(activity));
                    if (sInstalled) return;
                }
                try {
                    Thread.sleep(250);
                } catch (InterruptedException e) {
                    return;
                }
            }
        }, "arc-practice-ui");
        t.setDaemon(true);
        t.start();
    }

    private static Activity currentActivity() {
        try {
            Class<?> at = Class.forName("android.app.ActivityThread");
            Object thread = at.getMethod("currentActivityThread").invoke(null);
            if (thread == null) return null;
            Field field = at.getDeclaredField("mActivities");
            field.setAccessible(true);
            Object value = field.get(thread);
            if (!(value instanceof Map)) return null;
            for (Object record : ((Map<?, ?>) value).values()) {
                if (record == null) continue;
                Field af = record.getClass().getDeclaredField("activity");
                af.setAccessible(true);
                Object candidate = af.get(record);
                if (candidate instanceof Activity) return (Activity) candidate;
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    private static void install(Activity activity) {
        if (sInstalled) return;
        try {
            ViewGroup content = activity.findViewById(android.R.id.content);
            if (content == null) return;
            FrameLayout host = new FrameLayout(activity);
            host.setClipChildren(false);
            content.addView(host, new ViewGroup.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

            // ★ 悬浮按钮**默认隐藏**（需求方 2026-10-06 口径）。
            //   为什么：练习功能正在搬进游戏"设定"对话框里我们新加的 Practice 页签，
            //   搬完之后这个悬浮按钮就是多余的（而且会一直浮在游戏画面上）。
            //   **保留实现、默认不显示**，配置里打开即可恢复：
            //     config.json → "PracticeUi": { "show_floating_button": true }
            //   ⚠️ 键不存在 ⇒ 视为 false（默认隐藏）。模块只在启动时读 config.json，
            //      但这里每次 install 都读一次，所以改完配置**重启应用**即生效。
            //   ⚠️ 只读不写：config.json 目前有两个写者（native ConfigManager::Save 与
            //      本文件的 persistAutoplay），再引入第三个写者会打架。
            if (!isFloatingButtonEnabled(activity)) {
                sInstalled = true;   // 仍标记"已安装"，保持语义一致（以后可由页签开关再打开）
                android.util.Log.i("arcpractice",
                        "练习悬浮按钮已按配置隐藏（PracticeUi.show_floating_button=false）");
                return;
            }

            Button button = pill(activity, "练习");
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                    dp(activity, 132), dp(activity, 56));
            lp.gravity = Gravity.TOP | Gravity.START;
            lp.leftMargin = dp(activity, 24);
            lp.topMargin = dp(activity, 84);
            host.addView(button, lp);
            makeDraggable(button);
            button.setOnClickListener(v -> showPanel(activity, host));
            sInstalled = true;
        } catch (Throwable ignored) {
        }
    }

    /**
     * 读 config.json 里的 {@code PracticeUi.show_floating_button}（**只读，默认 false**）。
     *
     * <p>键不存在、文件不存在、解析失败、任何异常 —— 一律返回 false（默认隐藏）。
     * 这样"默认隐藏"这条口径不依赖任何外部状态，出错也是往安全方向倒。
     */
    private static boolean isFloatingButtonEnabled(Activity activity) {
        try {
            File root = activity.getExternalFilesDir(null);
            if (root == null) return false;
            File cfg = new File(new File(root, "ArcHelper"), "config.json");
            if (!cfg.isFile()) return false;
            JSONObject obj = new JSONObject(readText(cfg));
            JSONObject section = obj.optJSONObject("PracticeUi");
            if (section == null) return false;
            return section.optBoolean("show_floating_button", false);
        } catch (Throwable e) {
            android.util.Log.w("arcpractice", "读 PracticeUi.show_floating_button 失败（按隐藏处理）：" + e);
            return false;
        }
    }

    // ------------------------------------------------------------ 外观

    private static Button pill(Context c, String text) {
        Button b = new Button(c);
        b.setText(text);
        b.setTextSize(16f);
        b.setTextColor(Color.WHITE);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setAllCaps(false);
        b.setPadding(0, 0, 0, 0);
        b.setBackground(roundRect(c, 0xE63A2F63, 0xFFB9A7E8, 10, 2));
        return b;
    }

    private static GradientDrawable roundRect(Context c, int fill, int stroke, int radius,
                                              int strokeWidth) {
        GradientDrawable bg = new GradientDrawable();
        bg.setShape(GradientDrawable.RECTANGLE);
        bg.setCornerRadius(dp(c, radius));
        bg.setColor(fill);
        if (strokeWidth > 0) bg.setStroke(dp(c, strokeWidth), stroke);
        return bg;
    }

    private static TextView label(Context c, String text, float size, int color, boolean bold) {
        TextView t = new TextView(c);
        t.setText(text);
        t.setTextColor(color);
        t.setTextSize(size);
        if (bold) t.setTypeface(Typeface.DEFAULT_BOLD);
        return t;
    }

    // ------------------------------------------------------------ A6 面板打磨用的小工具

    /** "当前选中"那两行（换难度时也要跟着刷新）。 */
    private static String selectionText(String songId, int slot, int rating) {
        return "当前选中：" + songId + "  " + PracticeGenerator.DIFF_LETTERS[
                Math.max(0, Math.min(4, slot))] + "  定数 " + rating
                + "（生成物一律记为 PST，定数照搬）"
                + "\n选歌后若这行没跟着变，先在选曲界面按一次 START";
    }

    /** 倍率 0.50~1.00 ↔ 滑条 0~50。 */
    private static int rateToProgress(double speed) {
        return Math.max(0, Math.min(50, (int) Math.round(speed * 100 - 50)));
    }

    /**
     * 删除**游戏里当前光标选中的那首**（需求方口径：与「添加练习曲」同一套用法）。
     *
     * 判定与显示都来自**同一次** `nativeSelectedSongInfo()`：id、标题、"能不能删"
     * 一次问完，避免"拿 A 的 id、用 B 的判定"（那正是"我们的练习谱被当成官谱"的原因）。
     * 真正的把关仍在模块侧（可删集合 = 模块自己的导入快照，官谱不在里面）。
     */
    private static void deleteCurrentSelection(Activity activity) {
        final SongInfo info = selectedSongInfo();
        if (info == null) {
            new AlertDialog.Builder(activity).setTitle("删除练习谱面")
                    .setMessage("还没识别到当前选中的曲子。\n\n"
                            + "先在选曲界面把光标停到要删的练习谱面上"
                            + "（就是我们生成的、曲包「" + PracticeGenerator.PRACTICE_PACK_NAME
                            + "」里的那些），"
                            + "再回来点这个按钮。\n\n"
                            + "如果「当前选中」那一行没跟着变，先在选曲界面按一次 START 再回来。")
                    .setPositiveButton("好", null).show();
            return;
        }
        if (!info.deletable) {
            // 官谱（或模块没导入的曲目）：一律不动，并把当前到底认到哪首写清楚，
            // 免得用户以为是"按钮坏了"。
            new AlertDialog.Builder(activity).setTitle("这条不是我们能删的")
                    .setMessage("模块当前认到的曲目是：\n\n" + info.label()
                            + "\n\n它不是我们生成的练习谱面，所以拒绝删除"
                            + "（官方曲目与资产一律不动）。\n\n"
                            + "请把光标停到「" + PracticeGenerator.PRACTICE_PACK_NAME
                            + "」曲包里那些我们生成的谱面上"
                            + "（标题形如 Cyaegha_FTR_n_1-120_1.00），再回来点。")
                    .setPositiveButton("好", null).show();
            return;
        }
        final String shown = info.label();
        new AlertDialog.Builder(activity)
                .setTitle("确认删除当前选中的谱面")
                .setMessage("要删掉这一条吗？\n\n" + shown
                        + "\n\n【为什么不是立刻删】游戏正在用着它加载过的资源，"
                        + "当场删会把游戏弄崩。所以这里是登记删除："
                        + "重启游戏时、曲库建立之前才真正删掉。\n\n"
                        + "登记之后按提示重启游戏即可；官方谱面不受影响。")
                .setNegativeButton("不删", null)
                .setPositiveButton("登记删除", (d, w) -> doDeleteSelected(activity, shown))
                .show();
    }

    /** 模块给出的"当前选中"一次性结果。 */
    private static final class SongInfo {
        boolean deletable;
        String id = "";
        String title = "";
        String sourceId = "";
        String packageName = "";

        String label() {
            if (!title.isEmpty()) {
                return title + "\n" + id
                        + (sourceId.isEmpty() ? "" : "（源曲 " + sourceId + "）")
                        + (packageName.isEmpty() ? "" : "\n包 " + packageName);
            }
            return id;
        }
    }

    /** 问一次模块；没选中/模块不支持时返回 null。 */
    private static SongInfo selectedSongInfo() {
        final String raw;
        try {
            raw = nativeSelectedSongInfo();
        } catch (Throwable e) {
            android.util.Log.w("arcpractice", "nativeSelectedSongInfo 不可用：" + e);
            return null;
        }
        if (raw == null || raw.trim().isEmpty()) return null;
        final String[] f = raw.split("\t", -1);
        if (f.length < 2 || f[1].isEmpty()) return null;
        final SongInfo info = new SongInfo();
        info.deletable = f.length > 0 && "1".equals(f[0]);
        info.id = f[1];
        if (f.length > 2) info.title = f[2];
        if (f.length > 3) info.sourceId = f[3];
        if (f.length > 4) info.packageName = f[4];
        return info;
    }

    private static int slotOf(String raw) {
        try {
            return Integer.parseInt(raw);
        } catch (Exception e) {
            return 2;
        }
    }

    /** 真正删除"当前选中"并如实回报。 */
    private static void doDeleteSelected(Activity activity, String shown) {
        new Thread(() -> {
            String reply;
            try {
                reply = nativeDeleteSelectedSong();
            } catch (Throwable e) {
                android.util.Log.e("arcpractice", "删除当前选中失败", e);
                reply = "FAILED\t?\t" + shown + "\t" + PracticeBridge.why(e);
            }
            final String r = reply == null
                    ? "FAILED\t?\t" + shown + "\t模块没有返回结果" : reply;
            activity.runOnUiThread(() -> showDeleteReply(activity, r, shown));
        }, "arc-practice-del").start();
    }

    /**
     * 统一的删除结果弹框：`<OK|FAILED>\t<剩余数>\t<曲目>\t<说明>`。
     *
     * ⚠️ 删除是**两段式**（真机实测踩出来的）：游戏跑着的时候删文件会被引擎
     * 已持有的引用撞上（删掉正在试听的 base.ogg ⇒ `AudioProvider_error` ⇒
     * 未捕获 ⇒ SIGABRT）。所以面板只**登记**，真正删除在下次启动、曲库建立之前执行。
     */
    private static void showDeleteReply(Activity activity, String r, String fallbackShown) {
        final String[] f = r.split("\t", 4);
        final boolean ok = f.length > 0 && "OK".equals(f[0]);
        final String remain = f.length > 1 ? f[1] : "?";
        final String what = f.length > 2 && !f[2].isEmpty() && !"<未识别>".equals(f[2])
                ? f[2] : fallbackShown;
        final String note = f.length > 3 ? f[3] : "";
        new AlertDialog.Builder(activity)
                .setTitle(ok ? "已登记删除（重启后生效）" : "删除失败")
                .setMessage((ok ? "已登记：" : "没能删除：") + what
                        + (note.isEmpty() ? "" : "\n\n" + note)
                        + "\n\n" + (ok
                        ? "点「现在重启」，重启后这首就不见了。"
                        : "文件没有被动过。"))
                .setPositiveButton(ok ? "现在重启" : "好",
                        ok ? (d, w) -> restartGame(activity) : null)
                .setNegativeButton(ok ? "稍后重启" : null, null)
                .show();
    }

    /**
     * ★ A1「一键删除全部练习谱」：先问模块"会删到哪些"，确认之后整批登记。
     *
     * <p>安全边界与逐条删除完全同一套：判据只在 native 一处（`IsDeletablePractice`），
     * 面板只把数字显示出来、不参与判断；**只登记、不当场删**（真删在下次启动、曲库建立
     * 之前 —— 实测：运行期删掉游戏正在用的资源会 SIGABRT）；官方曲目与我们导入的源曲包
     * 一律不动。
     */
    private static void deleteAllPractice(final Activity activity) {
        // 预览放后台线程：它读模块的导入快照，第一次还可能触发"删除前核对"（逐首推导路径）。
        new Thread(() -> {
            final String raw;
            try {
                raw = nativePreviewDeleteAllPractice();
            } catch (Throwable e) {
                android.util.Log.e("arcpractice", "批量预览失败", e);
                showDialog(activity, "没能问到清单",
                        "没能问到清单：" + PracticeBridge.why(e)
                                + "\n\n文件没有被动过。");
                return;
            }
            showDeleteAllConfirm(activity, raw);
        }, "arc-practice-preview-all").start();
    }

    /**
     * 解析预览回复（4 段，合同见 {@link #nativePreviewDeleteAllPractice}），落到三种框：
     * 失败态如实、N=0 只是提示、N&gt;0 才给"登记删除"这个可选项。
     */
    private static void showDeleteAllConfirm(Activity activity, String raw) {
        if (raw == null || raw.trim().isEmpty()) {
            showDialog(activity, "没能问到清单",
                    "没能问到清单：模块没有返回结果。\n\n文件没有被动过。");
            return;
        }
        final String[] f = raw.split("\t", 4);
        final boolean ok = f.length > 0 && "OK".equals(f[0]);
        final int n = ok ? parseIntOr(f.length > 1 ? f[1] : "", -1) : -1;
        if (!ok || n < 0) {
            // 失败或数字读不出来：把模块给的原因显示出来，不猜、不美化。
            // （模块给的原因本来就是中文说明；万一这个字段是空的，也不能把整段
            //   制表符协议原文甩到屏幕上 —— 完整原文一律进日志。）
            android.util.Log.e("arcpractice", "批量预览结果读不出：" + raw);
            final String reason = f.length > 1 ? f[1] : "模块给出的说明是空的";
            showDialog(activity, "没能问到清单", "没能问到清单：" + reason + "\n\n文件没有被动过。");
            return;
        }
        if (n == 0) {
            showDialog(activity, "删除全部练习谱面",
                    "当前没有可删除的练习谱面（模块认到 0 首）。\n\n"
                            + "只有我们自己生成的练习谱面在这个范围里（曲包「"
                            + PracticeGenerator.PRACTICE_PACK_NAME + "」，"
                            + "标题形如 Cyaegha_FTR_n_1-120_1.00）。\n\n"
                            + "官方曲目与源曲包一律不动，这次也没有动过任何文件。");
            return;
        }
        final int skipped = Math.max(0, parseIntOr(f.length > 2 ? f[2] : "", 0));
        // 预览块行协议：每行 `<标题>\t<id>`，行间 `\n`（native 只给前 10 条）。
        final String block = f.length > 3 ? f[3] : "";
        final String[] rows = block.isEmpty() ? new String[0] : block.split("\n");

        final StringBuilder msg = new StringBuilder();
        msg.append("模块认到的练习谱面：").append(n).append(" 首");
        if (skipped > 0) {
            msg.append("\n\n其中 ").append(skipped)
                    .append(" 首缺源包信息，这次登记不了（重启一次游戏后再删）。");
        }
        if (rows.length > 0) {
            msg.append("\n\n列出前 ").append(rows.length).append(" 条：\n");
            for (final String row : rows) {
                final String[] col = row.split("\t", 2);
                msg.append("· ").append(col[0]);
                if (col.length > 1 && !col[1].isEmpty()) msg.append("  (").append(col[1]).append(")");
                msg.append("\n");
            }
            if (n > rows.length) {
                msg.append("……另有 ").append(n - rows.length).append(" 首没有列出。");
            }
        }
        msg.append("\n\n这里是登记，不是当场删：游戏正在用这些文件，")
                .append("当场删会把游戏弄崩。\n")
                .append("真正删除在下次启动、曲库建立之前执行。\n\n")
                .append("官方曲目与我们导入的源曲包一律不动。\n")
                .append("登记后按提示重启游戏即可生效。");
        runDialog(activity, "批量删除确认框", () -> new AlertDialog.Builder(activity)
                .setTitle("删除全部练习谱面")
                .setMessage(msg.toString())
                .setNegativeButton("不删", null)
                .setPositiveButton("登记删除", (d, w) -> doDeleteAll(activity))
                .show());
    }

    /** 真正整批登记，并如实回报（后台线程跑，结果回主线程弹框）。 */
    private static void doDeleteAll(final Activity activity) {
        new Thread(() -> {
            final String raw;
            try {
                raw = nativeDeleteAllPracticeSongs();
            } catch (Throwable e) {
                android.util.Log.e("arcpractice", "批量登记失败", e);
                showDialog(activity, "没能登记",
                        "没能登记：" + PracticeBridge.why(e)
                                + "\n\n一条也没写，文件没有被动过。");
                return;
            }
            showDeleteAllReply(activity, raw);
        }, "arc-practice-del-all").start();
    }

    /**
     * 登记结果框：`<OK|FAILED>\t<登记数>\t<跳过数>\t<剩余数>\t<说明>`（5 段，合同见
     * {@link #nativeDeleteAllPracticeSongs}）。
     *
     * <p>失败态一律写"文件没有被动过"——这句话在登记阶段永远成立（两段式删除），
     * 所以可以放心硬写；超 512 上限被整批拒绝也走这条线，模块会把具体数字放在原因里。
     */
    private static void showDeleteAllReply(Activity activity, String raw) {
        if (raw == null || raw.trim().isEmpty()) {
            android.util.Log.e("arcpractice", "批量登记失败：模块没有返回结果");
            showDialog(activity, "没能登记",
                    "没能登记：模块没有返回结果。\n\n一条也没写，文件没有被动过。");
            return;
        }
        final String[] f = raw.split("\t", 5);
        final boolean ok = f.length > 0 && "OK".equals(f[0]);
        if (!ok) {
            final String reason = f.length > 1 ? f[1] : "模块给出的失败说明是空的";
            android.util.Log.e("arcpractice", "批量登记失败：" + raw);
            showDialog(activity, "没能登记",
                    "没能登记：" + reason
                            + "\n\n一条也没写，文件没有被动过。");
            return;
        }
        final String registered = f.length > 1 ? f[1] : "";
        final String skipped = f.length > 2 ? f[2] : "0";
        final String remain = f.length > 3 && !f[3].isEmpty() ? f[3] : "?";
        final String note = f.length > 4 ? f[4] : "";
        final int reg = parseIntOr(registered, -1);
        if (reg < 0) {
            // 模块说成功了但登记数读不出来：不能替它编一个数字，也不能假装删好了。
            android.util.Log.e("arcpractice", "批量登记结果无法解析（登记数读不出）：" + raw);
            showDialog(activity, "没能确认结果",
                    "模块说登记成功，但登记数读不出来。\n\n"
                            + "再试一次批量删除，或重启游戏后再试。");
            return;
        }
        if (reg == 0) {
            // N=0 或全缺信息：模块一个字也没写（幂等，也不是失败），所以没有"重启生效"可言。
            showDialog(activity, "没有写任何记录",
                    (note.isEmpty() ? "没有可登记的练习谱面。" : note) + "\n\n文件没有被动过。");
            return;
        }
        final StringBuilder msg = new StringBuilder();
        msg.append("已登记 ").append(registered).append(" 首练习谱面。\n");
        if (parseIntOr(skipped, 0) > 0) {
            msg.append("跳过 ").append(skipped).append(" 首（缺源包信息，重启一次游戏后再删）。\n");
        }
        msg.append("\n模块曲库里现在仍有 ").append(remain)
                .append(" 首自制曲 —— 登记不会让这个数马上变小，")
                .append("真正删除在下次启动、曲库建立之前执行。");
        if (!note.isEmpty()) msg.append("\n\n").append(note);
        msg.append("\n\n点「现在重启」，重启后这些谱面就不见了。官方谱面不受影响。");
        runDialog(activity, "批量登记结果框", () -> new AlertDialog.Builder(activity)
                .setTitle("已登记删除（重启后生效）")
                .setMessage(msg.toString())
                .setNegativeButton("稍后重启", null)
                .setPositiveButton("现在重启", (d, w) -> restartGame(activity))
                .show());
    }

    /** 数字读不出来时不猜：由调用方给默认值，再据此决定怎么如实显示。 */
    private static int parseIntOr(String raw, int fallback) {
        try {
            return Integer.parseInt(raw.trim());
        } catch (Throwable e) {
            return fallback;
        }
    }

    /** 只有一个「好」按钮的框：失败态与提示态用（这些情况没有可选项）。 */
    private static void showDialog(Activity activity, String title, String message) {
        runDialog(activity, title, () -> new AlertDialog.Builder(activity)
                .setTitle(title)
                .setMessage(message)
                .setPositiveButton("好", null)
                .show());
    }

    /**
     * ★ 主线程弹框的唯一入口：Runnable **整体**包在 try 里。
     *
     * <p>为什么要这一层：`.show()` 在 Activity 已经失效时抛 `BadTokenException`，
     * 而过去各处 `runOnUiThread` 的 try 只包住"投递"，异常落在主线程 ⇒ 直接闪退
     * （上一轮真机复盘里的 P1 缺陷）。批量删除这条线一律走这里。
     */
    private static void runDialog(Activity activity, String stage, Runnable body) {
        activity.runOnUiThread(() -> {
            try {
                body.run();
            } catch (Throwable e) {
                android.util.Log.e("arcpractice", "弹框失败（已兜住，不闪退）：" + stage, e);
            }
        });
    }

    /**
     * 逐条挑着删（次要入口：选中的那首不好找时用）。
     *
     * 安全边界（C1 精神：官方资产一律不动）：
     *   · 列表与删除都走模块的**导入快照** —— 那份数据只由 `<root>/charts` 下
     *     我们自己的包构成，官谱 id 根本不在里面 ⇒ **官谱结构性删不掉**；
     *   · 界面还会显式标出"每一条都是我们自己生成的"，并且需要二次确认。
     */
    private static void showManageDialog(Activity activity) {
        final String raw;
        try {
            raw = nativeListCustomSongs();
        } catch (Throwable e) {
            // 原来这个 catch **只弹框不写日志**，而框里现在不再印异常原文 ⇒ 补一条留痕。
            android.util.Log.e("arcpractice", "管理列表读取失败", e);
            new AlertDialog.Builder(activity).setTitle("管理生成的谱面")
                    .setMessage(PracticeBridge.why(e))
                    .setPositiveButton("好", null).show();
            return;
        }
        if (raw == null || raw.trim().isEmpty()) {
            new AlertDialog.Builder(activity).setTitle("管理生成的谱面")
                    .setMessage("目前没有可删除的自制谱（曲库是干净的）。")
                    .setPositiveButton("好", null).show();
            return;
        }

        final ArrayList<String> ids = new ArrayList<>();
        final ArrayList<String> labels = new ArrayList<>();
        int importedCount = 0;
        for (String line : raw.split("\n")) {
            if (line.trim().isEmpty()) continue;
            String[] f = line.split("\t", -1);
            if (f.length < 4) continue;
            final String id = f[0];
            final String source = f[1];
            final String set = f[2];
            final String title = f[3];
            // 第 5 段是源包路径；空 = 孤儿缓存（包早被移出 charts/，缓存还在）
            final boolean orphan = f.length < 5 || f[4].trim().isEmpty();
            // "我们自己生成的" 判定（两道都过才收）：
            //   ① 元数据里带 source_id（老包没有 ⇒ 退回包的 id，导入器会自动填）
            //   ② 名字符合生成器自己的命名：<源曲id>_<难度>_<方式>_<起>-<止>_<速度×100>
            // 第二条是关键 —— 它把"我们自己切的/变速的"与"导入的第三方包"分开，
            // 而官谱根本不在这份列表里（模块只列它自己导入的曲目）。
            final boolean generated = !source.isEmpty() && looksGenerated(source);
            if (!generated) {
                importedCount++;
                continue;
            }
            ids.add(id);
            final String base = title.isEmpty() ? id : title + "\n" + id;
            labels.add(orphan ? base + "\n（旧缓存，删它曲目数不变）" : base);
        }

        if (ids.isEmpty()) {
            new AlertDialog.Builder(activity).setTitle("管理生成的谱面")
                    .setMessage("没有我们生成的谱面。\n（导入的第三方包 " + importedCount
                            + " 首不在删除范围内。）")
                    .setPositiveButton("好", null).show();
            return;
        }

        final String[] items = labels.toArray(new String[0]);
        new AlertDialog.Builder(activity)
                .setTitle("点一首删除（共 " + ids.size() + " 首生成物）")
                .setItems(items, (d, which) -> confirmDelete(activity, ids.get(which),
                        items[which]))
                .setNegativeButton("取消", null)
                .setMessage("这里只会列出我们自己生成的练习谱面；官谱不在列表里，也删不掉。"
                        + (importedCount > 0 ? "\n（另有 " + importedCount
                        + " 首导入的第三方包，不在删除范围内。）" : ""))
                .show();
    }

    /**
     * 生成器自己的命名：`<源曲id>_<难度字母>_<t|n>_<起>-<止>_<速度×100>`。
     *
     * 从**后往前**切 5 段（源曲 id 自己可能含 `_`，所以不能从头切）：
     * 例 `cyaegha_FTR_n_1-120_090`。用来把"我们切/变速出来的"与
     * "导入的第三方包"分开；官谱不在可删列表里，判定不到它就是安全侧。
     *
     * 包可见（不是 private）：离线验证脚本 `tools/LooksGeneratedVerify.java`
     * 直接调它跑真实包名 —— 过滤条件太宽/太窄都会在真机上表现为"删错"或"列不出来"，
     * 必须有离线用例兜着。
     */
    static boolean looksGenerated(String sourceId) {
        final String[] p = sourceId.split("_");
        if (p.length < 5) return false;
        final int n = p.length;
        final String speed = p[n - 1];
        final String range = p[n - 2];
        final String mode = p[n - 3];
        final String diff = p[n - 4];
        if (!speed.matches("\\d{2,3}")) return false;          // 速度×100
        if (!range.matches("\\d+-\\d+")) return false;         // 起-止
        if (!"t".equals(mode) && !"n".equals(mode)) return false;
        for (String letter : PracticeGenerator.DIFF_LETTERS) {
            if (letter.equals(diff)) return true;
        }
        return false;
    }

    /** 二次确认 + 真删 + 如实回报结果（列表入口用）。 */
    private static void confirmDelete(Activity activity, String songId, String label) {
        final String shown = label.replace('\n', ' ');
        new AlertDialog.Builder(activity)
                .setTitle("确认删除")
                .setMessage("要删掉这一条生成物吗？\n\n" + shown
                        + "\n\n删除后需要重新生成才能再练；官谱不受影响。")
                .setNegativeButton("不删", null)
                .setPositiveButton("删掉", (d, w) -> doDelete(activity, songId, shown))
                .show();
    }

    /** 按 id 删除（列表入口）。 */
    private static void doDelete(Activity activity, String songId, String shown) {
        new Thread(() -> {
            String reply;
            try {
                reply = nativeDeleteSong(songId);
            } catch (Throwable e) {
                android.util.Log.e("arcpractice", "删除失败：song=" + songId, e);
                reply = "FAILED\t?\t" + shown + "\t" + PracticeBridge.why(e);
            }
            final String r = reply == null
                    ? "FAILED\t?\t" + shown + "\t模块没有返回结果" : reply;
            activity.runOnUiThread(() -> showDeleteReply(activity, r, shown));
        }, "arc-practice-del").start();
    }

    /**
     * A6 ②：把生成结果排成**分行可读**的一段文字，并在失败时给出**可操作**的提示。
     * 用纯文本 + 换行 + 分隔线（不引入 HTML），保证在任何 Android 版本上排版一致。
     */
    private static String formatResult(PracticeGenerator.Result r, boolean reloaded) {
        StringBuilder sb = new StringBuilder();
        sb.append("曲目　").append(r.title).append('\n');
        sb.append("区间　").append(r.spanText).append('\n');
        sb.append("倍率　").append(String.format(Locale.ROOT, "%.2f×", r.speed))
                .append("　（").append(r.stretchText).append("）\n");
        // ★ 2026-10-20 需求方拍板：屏幕上**只留物件数**，判定块那一行（和它下面那段
        //   "差额来自计数口径"的解释）撤掉。两个数照旧全量进日志 ——
        //   `PracticeGenerator.java:1268` 的 `生成完成：` 里带着 `densityText(...)`。
        final String objLine = PracticeGenerator.objectCountText(r.srcObjCounts, r.outObjCounts);
        if (objLine != null) {
            sb.append(objLine).append('\n');
        }
        sb.append("产物　").append(new File(r.zipPath).getName())
                .append(String.format(Locale.ROOT, "（%.1f MB）", r.zipBytes / 1048576.0))
                .append('\n');
        sb.append("────────────\n");
        if (reloaded) {
            // B1 已达成（2026-10-04 真机验证）：模块热重载之后会请**引擎**重新解析一次
            // 曲库，所以不用重启、也不用自动重启，回选曲界面切一次难度就能看到新谱。
            sb.append("模块侧已热重载，并已请引擎重新解析曲库。\n")
                    .append("回选曲界面切一次难度（或进出一次曲包）即可看到这条新谱，")
                    .append("不用重启游戏。新谱在「" + PracticeGenerator.PRACTICE_PACK_NAME
                            + "」曲包里。\n");
        } else {
            sb.append("热重载没生效：引擎这次没能重新解析曲库，需重启游戏才能在「")
                    .append(PracticeGenerator.PRACTICE_PACK_NAME)
                    .append("」曲包里看到（下面可开自动重启）。");
        }
        return sb.toString();
    }

    /** A6 ②：失败时给可操作提示，而不是把异常原文丢给人。 */
    private static String formatFailure(Throwable e, String songId, int slot,
                                        String mode, int start, int end, double speed) {
        // ★ 2026-10-20 需求方拍板「分类人话 + 兜底一句」：`原因` 这一行不再印异常原文
        //   （以前是 `java.io.FileNotFoundException: …`，类名和私有存储路径全上了屏）。
        //   原文一个字没丢 —— 调用方那句 `Log.e("arcpractice", "生成失败：…", e)` 里带完整栈。
        final String reason = PracticeBridge.why(e);
        StringBuilder sb = new StringBuilder();
        sb.append("生成失败\n────────────\n");
        sb.append("曲目　").append(songId).append("  ")
                .append(PracticeGenerator.DIFF_LETTERS[Math.max(0, Math.min(4, slot))]).append('\n');
        sb.append("区间　").append(start).append(" ~ ").append(end)
                .append("（").append("n".equals(mode) ? "物件序号" : "毫秒").append("）\n");
        sb.append("倍率　").append(String.format(Locale.ROOT, "%.2f×", speed)).append('\n');
        sb.append("原因　").append(reason).append('\n');
        sb.append("────────────\n");
        sb.append("可以这样试：\n");
        if (e instanceof OutOfMemoryError) {
            sb.append("· 区间太长导致内存不够：把区间缩短（例如先切 30 秒）再生成。\n");
        }
        if (e instanceof java.io.FileNotFoundException) {
            sb.append("· 找不到源文件：确认这首歌在游戏里能正常播放，再回来生成。\n");
        }
        sb.append("· 换一首官方曲目、或把倍率调回 1.00× 再试一次（排除源谱面本身的问题）。\n");
        return sb.toString();
    }

    private static void makeDraggable(View view) {
        final float[] down = new float[2];        view.setOnTouchListener((v, e) -> {
            ViewGroup.LayoutParams raw = v.getLayoutParams();
            if (!(raw instanceof FrameLayout.LayoutParams)) return false;
            FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) raw;
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    down[0] = e.getRawX() - lp.leftMargin;
                    down[1] = e.getRawY() - lp.topMargin;
                    return false;
                case MotionEvent.ACTION_MOVE:
                    if (Math.abs(e.getRawX() - lp.leftMargin - down[0]) > 8
                            || Math.abs(e.getRawY() - lp.topMargin - down[1]) > 8) {
                        lp.leftMargin = (int) (e.getRawX() - down[0]);
                        lp.topMargin = (int) (e.getRawY() - down[1]);
                        v.setLayoutParams(lp);
                        return true;
                    }
                    return false;
                default:
                    return false;
            }
        });
    }

    // ------------------------------------------------------------ 面板

    private static void showPanel(Activity activity, FrameLayout host) {
        View existing = host.findViewWithTag("arc-practice-panel");
        if (existing != null) {
            host.removeView(existing);
            return;
        }
        // 需求方口径（2026-10-01）：不要曲目/难度选择框 —— 直接用游戏里当前选中的那首，
        // 生成物一律写 PST 槽位、定数照搬原难度（这样不论原谱是 FTR 还是 BYD 都显示得出来，
        // 曲包界面不一定有 BYD 页签），靠标题里的难度字母区分来源。
        final String[] selection = currentSelection();
        if (selection == null) {
            Toast.makeText(activity,
                    "请先在选曲界面把光标停到要练的曲子上（选好难度），再点「练习」",
                    Toast.LENGTH_LONG).show();
            return;
        }
        final State state = new State();
        state.songId = selection[0];
        try {
            state.slot = Integer.parseInt(selection[1]);
        } catch (Exception ignored) {
            state.slot = 2;
        }
        if (state.slot < 0 || state.slot >= PracticeGenerator.DIFF_LETTERS.length) state.slot = 2;
        // A6 ①：用户手动按过难度就以他的为准，否则跟随游戏里当前选中的难度
        if (Session.slotPinned) state.slot = Session.slot;
        state.mode = Session.mode;
        state.speed = Session.speed;
        state.autoRestart = Session.autoRestart;

        final String diffLetter = PracticeGenerator.DIFF_LETTERS[state.slot];
        final int sourceRating = PracticeGenerator.sourceRating(activity, state.songId, state.slot);
        final int chartMaxMs = chartLength(activity, state.songId, state.slot);

        LinearLayout panel = new LinearLayout(activity);
        panel.setTag("arc-practice-panel");
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setPadding(dp(activity, 22), dp(activity, 16), dp(activity, 22), dp(activity, 16));
        panel.setBackground(roundRect(activity, 0xF21B1436, 0xFFB9A7E8, 14, 2));

        TextView title = label(activity, "练习设置", 21f, Color.WHITE, true);
        title.setPadding(dp(activity, 2), dp(activity, 4), dp(activity, 2), dp(activity, 6));
        panel.addView(title);
        TextView sub = label(activity,
                selectionText(state.songId, state.slot, sourceRating),
                13f, 0xFFCBBFE8, false);        sub.setPadding(0, dp(activity, 2), 0, dp(activity, 10));
        panel.addView(sub);

        // 自制谱禁止用练习功能：谱面套谱面会出现未定义状态（需求方指定）
        final boolean customSelection = selectionIsCustom();
        if (customSelection) {
            TextView warn = label(activity, "⚠ 当前选中的是自制谱，练习功能已禁用"
                    + "（自制谱再切片会出现未定义状态）。请选一首官方曲目。",
                    13f, 0xFFFF7B7B, true);
            warn.setPadding(0, 0, 0, dp(activity, 10));
            panel.addView(warn);
        }

        // 生成后自动重启（过渡方案：引擎只在启动时解析曲库，见 计划B-需要反汇编.md B1）
        final Button restartButton = pill(activity, restartText(state.autoRestart));
        panel.addView(restartButton, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(activity, 46)));
        restartButton.setOnClickListener(v -> {
            state.autoRestart = !state.autoRestart;
            Session.autoRestart = state.autoRestart;
            restartButton.setText(restartText(state.autoRestart));
        });

        // 难度（需求方：不要歌曲/难度下拉，但 BYD 这类必须能指定 ⇒ 只留一个循环按钮）
        final Button diffButton = pill(activity, "难度：" + PracticeGenerator.DIFF_LETTERS[
                Math.max(0, Math.min(4, state.slot))] + "（点一下换）");
        panel.addView(diffButton, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(activity, 48)));

        // 切片方式
        final Button modeButton = pill(activity,
                "n".equals(state.mode) ? "按物量切片" : "按时间切片");
        panel.addView(modeButton, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(activity, 52)));

        // 起点 / 终点
        final TextView startLabel = label(activity, "起点", 14f, Color.WHITE, false);
        panel.addView(startLabel);
        SeekBar startBar = new SeekBar(activity);
        panel.addView(startBar);
        final TextView endLabel = label(activity, "终点", 14f, Color.WHITE, false);
        panel.addView(endLabel);
        SeekBar endBar = new SeekBar(activity);
        panel.addView(endBar);
        final TextView range = label(activity, "", 12f, 0xFFCBBFE8, false);
        panel.addView(range);
        final int[] maxHolder = new int[]{Math.max(1000, chartMaxMs)};
        state.chartMaxMs = maxHolder[0];
        state.noteCount = PracticeGenerator.countNotes(activity, state.songId, state.slot);

        // ⚠️ 必须先挂监听再 refresh（本轮修的真 bug）：
        // 反过来的话，refresh 里的 setProgress 会在"监听还没挂"时被跳过，
        // 之后任何一次程序性 setProgress 又会触发 onProgressChanged 把读数写回 state，
        // 于是"按物量"模式下滑条一被程序改动就退回时间文案。
        // 现在 refresh 是**唯一**写文案的地方，且文案完全由 state.mode 决定：
        // 只要 state.mode == "n"，滑条上显示的就一定是"第 N 个物件"。
        final Runnable refresh = () -> {
            final boolean byCount = "n".equals(state.mode);
            if (byCount) {
                final int total = Math.max(2, state.noteCount);
                int s = Session.countStart > 0 ? Session.countStart : 1;
                int e = Session.countEnd > 0 ? Session.countEnd : total;
                s = Math.max(1, Math.min(total, s));
                e = Math.max(s + 1, Math.min(total, e));
                startBar.setMax(total);
                endBar.setMax(total);
                startBar.setProgress(s);
                endBar.setProgress(e);
                state.startMs = s;
                state.endMs = e;
                startLabel.setText("第 " + s + " 个物件（共 " + total + "）");
                endLabel.setText("第 " + e + " 个物件");
                range.setText("按物量切片：滑条读数是物件序号，不是时间（共 " + total + " 个物件）");
            } else {
                final int maxMs = Math.max(1000, state.chartMaxMs);
                int s = Session.timeStart > 0 ? Session.timeStart : 0;
                int e = Session.timeEnd > 0 ? Session.timeEnd : maxMs;
                s = Math.max(0, Math.min(maxMs, s));
                e = Math.max(s + 1, Math.min(maxMs, e));
                startBar.setMax(maxMs);
                endBar.setMax(maxMs);
                startBar.setProgress(s);
                endBar.setProgress(e);
                state.startMs = s;
                state.endMs = e;
                startLabel.setText("起点 " + mmss(s));
                endLabel.setText(String.format(Locale.ROOT, "终点 %s", mmss(e)));
                range.setText(String.format(Locale.ROOT,
                        "按时间切片：全曲长度 %s（滑条按它铺开）", mmss(maxMs)));
            }
        };

        startBar.setOnSeekBarChangeListener(progress(p -> {
            if ("n".equals(state.mode)) Session.countStart = p; else Session.timeStart = p;
            state.startMs = p;
            refresh.run();
        }));
        endBar.setOnSeekBarChangeListener(progress(p -> {
            if ("n".equals(state.mode)) Session.countEnd = p; else Session.timeEnd = p;
            state.endMs = p;
            refresh.run();
        }));

        modeButton.setOnClickListener(v -> {
            state.mode = "t".equals(state.mode) ? "n" : "t";
            Session.mode = state.mode;
            modeButton.setText("n".equals(state.mode) ? "按物量切片" : "按时间切片");
            // 两种口径的读数各存一份（Session.count* / time*），切回来还是原来的区间
            refresh.run();
        });

        // 难度按钮的刷新逻辑放在这里：它要用到上面那些滑条/标签（Java 要求先声明后捕获）
        diffButton.setOnClickListener(v -> {
            state.slot = (state.slot + 1) % PracticeGenerator.DIFF_LETTERS.length;
            // A6 ①：手动按过就钉住，下次开面板仍用这个难度（不再被"当前选中"覆盖）
            Session.slotPinned = true;
            Session.slot = state.slot;
            diffButton.setText("难度：" + PracticeGenerator.DIFF_LETTERS[state.slot]
                    + "（点一下换）");
            // 换难度 ⇒ 定数/全曲长度/物件总数都变了，必须一起刷新，
            // 否则滑条上限还是旧难度的（切到 BYD 后区间会不对）。
            final int rating = PracticeGenerator.sourceRating(activity, state.songId, state.slot);
            final int newMax = chartLength(activity, state.songId, state.slot);
            sub.setText(selectionText(state.songId, state.slot, rating));
            maxHolder[0] = Math.max(1000, newMax);
            state.chartMaxMs = maxHolder[0];
            state.noteCount = PracticeGenerator.countNotes(activity, state.songId, state.slot);
            refresh.run();
        });

        // 首次渲染：按会话记忆恢复（没调过就是"全曲"）
        modeButton.setText("n".equals(state.mode) ? "按物量切片" : "按时间切片");
        refresh.run();

        // autoplay 开关（需求方要求放进面板）
        final Button autoplayButton = pill(activity, autoplayText());
        panel.addView(autoplayButton, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(activity, 48)));
        autoplayButton.setOnClickListener(v -> {
            final boolean next = !autoplayOn();
            try {
                nativeSetAutoplay(next);
            } catch (Throwable e) {
                // 原来这个 catch 也只弹框不写日志 ⇒ 先补留痕，再撤异常原文。
                android.util.Log.e("arcpractice", "autoplay 开关切换失败", e);
                new AlertDialog.Builder(activity).setTitle("autoplay")
                        .setMessage("切换失败：" + PracticeBridge.why(e))
                        .setPositiveButton("好", null).show();
                return;
            }
            // 全局 + 持久：写回 config.json 的 Autoplay.enabled，下次启动仍然是这个值
            final String note = persistAutoplay(activity, next);
            autoplayButton.setText(autoplayText());
            if (note != null) {
                new AlertDialog.Builder(activity).setTitle("autoplay")
                        .setMessage((next ? "已开启全局 autoplay（所有曲子都自动打）"
                                : "已关闭全局 autoplay（恢复自己打）")
                                + "\n\n判定补丁只在启动时按这个开关应用，所以"
                                + "完全生效需要重启游戏一次（本次会话已即时生效的部分："
                                + "自动打/判定改写）。\n\n" + note)
                        .setPositiveButton("好", null).show();
            }
        });

        // 变速方式固定为"保持音调（Signalsmith）"：需求方实测这条对，
        // "直接变速"（降调）暂时从面板撤掉（代码仍留作 native 库不可用时的退路）。

        // 倍率
        final TextView rateLabel = label(activity, String.format(Locale.ROOT,
                "倍率 %.2f×", state.speed), 14f, Color.WHITE, false);
        panel.addView(rateLabel);
        SeekBar rateBar = new SeekBar(activity);
        rateBar.setMax(50);
        rateBar.setProgress(rateToProgress(state.speed));   // A6 ①：恢复上次倍率
        panel.addView(rateBar);

        rateBar.setOnSeekBarChangeListener(progress(p -> {
            state.speed = (p + 50) / 100.0;
            Session.speed = state.speed;
            rateLabel.setText(String.format(Locale.ROOT, "倍率 %.2f×", state.speed));
        }));

        // 删除**当前选中的**谱面（需求方口径：与「添加练习曲」同一套用法 ——
        // 在选曲界面把光标停到要删的谱面上，回来点一下就删；官谱会被拒绝）。
        // ⚠️ 官谱删不到是**结构性**的：可删列表与删除都走模块自己的导入快照，
        // 官谱 id 根本不在那份数据里（不靠界面自觉）。
        final Button manageButton = pill(activity, "删除当前选中的练习谱面（重启后生效）");
        panel.addView(manageButton, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(activity, 50)));
        manageButton.setOnClickListener(v -> deleteCurrentSelection(activity));

        // 重启按钮（需求方要求：除了"生成后自动重启"开关，再给一个手动重启）
        final Button restartNowButton = pill(activity, "重启游戏（让曲库变化生效）");
        panel.addView(restartNowButton, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(activity, 48)));
        restartNowButton.setOnClickListener(v -> new AlertDialog.Builder(activity)
                .setTitle("重启游戏")
                .setMessage("曲库与曲包列表由引擎在启动时构建一次"
                        + "（所以删除/生成之后要重启才彻底生效）。\n\n"
                        + "现在重启吗？")
                .setNegativeButton("先不重启", null)
                .setPositiveButton("重启", (d2, w2) -> restartGame(activity))
                .show());

        LinearLayout buttons = new LinearLayout(activity);        buttons.setOrientation(LinearLayout.HORIZONTAL);
        buttons.setGravity(Gravity.END);
        Button cancel = pill(activity, "取消");
        Button apply = pill(activity, "生成");
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                dp(activity, 150), dp(activity, 54));
        blp.leftMargin = dp(activity, 12);
        buttons.addView(cancel, blp);
        buttons.addView(apply, blp);
        panel.addView(buttons);

        cancel.setOnClickListener(v -> host.removeView(host.findViewWithTag("arc-practice-panel")));
        apply.setOnClickListener(v -> {
            if (customSelection) {
                new AlertDialog.Builder(activity).setTitle("练习谱面")
                        .setMessage("当前选中的是自制谱，不能再用练习功能切片"
                                + "（会出现未定义状态）。请回选曲界面选一首官方曲目。")
                        .setPositiveButton("好", null).show();
                return;
            }
            apply.setEnabled(false);
            apply.setText("生成中…");
            // 两种切片口径都用滑条读数（按物量时读数是物件序号）。
            // 这里曾把物量模式的终点写死成 120，导致"我要全物量却只切了 120 个键"。
            final int startValue = state.startMs;
            final int endValue = state.endMs;
            new Thread(() -> {
                String text;
                boolean okFlag = false;
                try {
                    PracticeGenerator.Result r = PracticeGenerator.generate(activity,
                            state.songId, state.slot, state.mode, startValue, endValue,
                            state.speed, state.stretchMode);
                    // 热重载：不重启游戏就能在曲库里看到新谱面。实测引擎侧不重读资产
                    // （只在启动时解析曲库，见 计划B-需要反汇编.md B1），所以这里如实说明。
                    boolean reloaded;
                    try {
                        reloaded = nativeReloadCharts();
                    } catch (Throwable e) {
                        reloaded = false;
                    }
                    text = formatResult(r, reloaded);
                    okFlag = true;
                } catch (Throwable e) {
                    // 失败必须留痕：日志 + 界面（此前只弹框不写 log，事后无从查起）
                    android.util.Log.e("arcpractice", "生成失败：song=" + state.songId
                            + " slot=" + state.slot + " mode=" + state.mode
                            + " start=" + startValue + " end=" + endValue
                            + " speed=" + state.speed, e);
                    text = formatFailure(e, state.songId, state.slot, state.mode,
                            startValue, endValue, state.speed);
                }
                final boolean ok = okFlag;
                final String msg = text;
                activity.runOnUiThread(() -> {
                    apply.setEnabled(true);
                    apply.setText("生成");
                    new AlertDialog.Builder(activity)
                            .setTitle("练习谱面")
                            .setMessage(msg + (state.autoRestart && ok
                                    ? "\n\n（按「好」后自动重启游戏一次 —— 引擎只在启动时读曲库，"
                                      + "重启后新谱才可见；不想自动重启可在面板关掉这个开关）"
                                    : ""))
                            .setPositiveButton("好", null)
                            .show();
                    if (state.autoRestart && ok) {
                        // 留时间看完信息再重启
                        apply.postDelayed(() -> restartGame(activity), 2500);
                    }
                });
            }, "arc-practice-gen").start();
        });

        // A6 ③：面板内容比屏幕高时不能让按钮点不到 —— 套一层 ScrollView 限高。
        ScrollView scroller = new ScrollView(activity);
        scroller.setTag("arc-practice-panel");
        scroller.addView(panel, new ScrollView.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        final int screenH = activity.getResources().getDisplayMetrics().heightPixels;
        final int screenW = activity.getResources().getDisplayMetrics().widthPixels;
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                Math.min(dp(activity, 680), screenW - dp(activity, 24)),
                Math.min(dp(activity, 760), screenH - dp(activity, 120)));
        lp.gravity = Gravity.CENTER;
        // 拖动把手 = 外层 ScrollView（拖标题那行或面板空白处都能挪；滑条/按钮上的手势照旧归它们）
        makeDraggable(scroller);
        host.addView(scroller, lp);
    }
    private interface OnProgress {
        void onProgress(int progress);
    }

    /** autoplay 当前状态（模块不可用时按关闭显示）。 */
    private static boolean selectionIsCustom() {
        try {
            return nativeSelectionIsCustom();
        } catch (Throwable e) {
            android.util.Log.w("arcpractice", "nativeSelectionIsCustom 不可用：" + e);
            return false;
        }
    }

    private static String restartText(boolean on) {
        return "生成后自动重启游戏：" + (on ? "开（点一次就完事）" : "关（不需要重启）");
    }

    /** 让本应用重新启动（launcher intent + 结束自身进程）。过渡方案，见计划 B1。 */
    private static void restartGame(Activity activity) {
        try {
            android.content.Intent intent = activity.getPackageManager()
                    .getLaunchIntentForPackage(activity.getPackageName());
            if (intent != null) {
                intent.addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK
                        | android.content.Intent.FLAG_ACTIVITY_CLEAR_TASK);
                activity.startActivity(intent);
            }
        } catch (Throwable e) {
            android.util.Log.w("arcpractice", "自动重启失败：" + e);
        }
        android.util.Log.i("arcpractice", "自动重启游戏（新谱面已落盘）");
        android.os.Process.killProcess(android.os.Process.myPid());
    }

    private static boolean autoplayOn() {
        try {
            return nativeGetAutoplay();
        } catch (Throwable ignored) {
            return false;
        }
    }

    private static String autoplayText() {
        return "AUTOPLAY：" + (autoplayOn() ? "开（自动打）" : "关（自己打）") + "（全局）";
    }

    /**
     * 把开关写进模块的 config.json（`Autoplay.enabled`），这样它对所有曲子、所有会话都生效。
     * 模块只在启动时读配置，所以本方法负责持久化，本次运行期由 native 开关即时生效。
     * @return 出错时返回说明文字，成功返回 null
     */    private static String persistAutoplay(Activity activity, boolean enabled) {
        try {
            File root = activity.getExternalFilesDir(null);
            File cfg = new File(new File(root, "ArcHelper"), "config.json");
            if (!cfg.isFile()) return "模块配置文件还不存在，本次只对当前会话生效";
            String text = readText(cfg);
            JSONObject obj = new JSONObject(text);
            JSONObject section = obj.optJSONObject("Autoplay");
            if (section == null) {
                section = new JSONObject();
                obj.put("Autoplay", section);
            }
            section.put("enabled", enabled);
            writeText(cfg, obj.toString(2));
            return null;
        } catch (Throwable e) {
            // 日志里留原文（含类名与完整栈），界面上只说"没写进去"这件事 ——
            // 这条本来就是"不影响本次使用"的提示，不该拿异常原文吓人。
            android.util.Log.w("arcpractice", "写 config.json 失败", e);
            return "模块配置文件没能写入，本次只对当前会话生效";
        }
    }

    private static String readText(File file) throws java.io.IOException {
        byte[] buf = new byte[(int) file.length()];
        try (java.io.FileInputStream in = new java.io.FileInputStream(file)) {
            int off = 0;
            while (off < buf.length) {
                int n = in.read(buf, off, buf.length - off);
                if (n <= 0) break;
                off += n;
            }
        }
        return new String(buf, "UTF-8");
    }

    private static void writeText(File file, String text) throws java.io.IOException {
        try (java.io.FileOutputStream out = new java.io.FileOutputStream(file)) {
            out.write(text.getBytes("UTF-8"));
        }
    }

    private static SeekBar.OnSeekBarChangeListener progress(OnProgress cb) {
        return new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar s, int p, boolean fromUser) {
                cb.onProgress(p);
            }

            @Override
            public void onStartTrackingTouch(SeekBar s) {
            }

            @Override
            public void onStopTrackingTouch(SeekBar s) {
            }
        };
    }

    private static String mmss(int ms) {
        return String.format(Locale.ROOT, "%d:%06.3f", ms / 60000, (ms % 60000) / 1000.0);
    }

    /** 谱面长度 = 最后一个物件的结束时刻（只解析文本，很快）。 */
    private static int chartLength(Context ctx, String songId, int slot) {
        try {
            String aff = new String(AudioTools.readAsset(ctx, "songs/" + songId + "/" + slot + ".aff"),
                    "UTF-8");
            double[] factor = new double[1];
            List<int[]> tl = new ArrayList<>();
            List<Double> bpms = new ArrayList<>();
            List<PracticeGenerator.Note> notes =
                    PracticeGenerator.buildInventory(aff, factor, tl, bpms);
            int max = 0;
            for (PracticeGenerator.Note n : notes) max = Math.max(max, n.end);
            return max;
        } catch (Exception e) {
            return 60000;
        }
    }

    private static int dp(Context c, int value) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value,
                c.getResources().getDisplayMetrics());
    }

    // ------------------------------------------------------------ 给 PracticeBridge 的开放入口
    //
    // 为什么用 `XxxPublic` 这种名字而不是直接把原方法改成 public：
    //   这几个方法原本是 `private`，是"面板专用"的；原生页签要复用的是**同一份实现**
    //   （否则两边口径会漂），所以只加一层薄薄的转发，**不改原方法的可见性与行为**。
    //   这样"删掉原生页"或"删掉悬浮面板"时，另一边的代码不受影响。

    /** 应用上下文：给 PracticeBridge 用（面板自己用 Activity）。 */
    private static volatile Context sAppContext;

    static Context appContext() {
        if (sAppContext != null) return sAppContext;
        try {
            final Activity a = currentActivity();
            if (a != null) {
                sAppContext = a.getApplicationContext();
                return sAppContext;
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    /**
     * 当前 Activity（给 {@link PracticeBridge} 弹对话框用）。
     *
     * <p>为什么需要它：{@link #appContext()} 返回的是 **Application context**，而
     * {@code Activity} 上下文才能挂 {@code AlertDialog}（真机实测：
     * {@code FAILED 拿不到 Activity} —— 生成结果弹框与删除确认框都弹不出来）。
     * 这里复用面板自己那份"反射 mActivities"的实现（面板就是这么找到 Activity 的），
     * **不改原方法的可见性**。
     */
    static Activity currentActivityPublic() {
        return currentActivity();
    }

    /** 供 {@link PracticeBridge} 复用的"当前选中"读取（与面板同一份实现）。 */
    static String[] currentSelectionPublic() {
        return currentSelection();
    }

    /** 供 {@link PracticeBridge} 复用：是否自制谱（与面板同一份实现）。 */
    static boolean selectionIsCustomPublic() {
        return selectionIsCustom();
    }

    /** 供 {@link PracticeBridge} 复用：全曲长度（与面板同一份实现，失败兜底 60000）。 */
    static int chartLengthPublic(Context ctx, String songId, int slot) {
        return chartLength(ctx, songId, slot);
    }

    /**
     * 供 {@link PracticeBridge} 复用：**登记删除当前选中的练习谱面**（与面板同一份实现）。
     *
     * <p>语义与面板完全一致：只登记，不立刻删 —— 真正删除在下次启动、曲库建立之前
     * （当场删会把游戏弄崩，这是实测结论）。官谱一律拒绝（硬约束）。
     */
    static String nativeDeleteSelectedSongPublic() {
        return nativeDeleteSelectedSong();
    }

    /**
     * 供 {@link PracticeBridge} 复用：**弹"确认删除"并在确认后走完整个删除流程**。
     *
     * <p>需求方 2026-10-06：「删除功能应该和生成功能完全一样啊，逻辑直接照抄悬浮窗的」。
     * 这里就是**照抄面板的 {@code deleteCurrentSelection}**（`PracticeUi.java:348-385`）：
     * 先确认（"登记删除" / "不删"）→ 后台线程调 {@code nativeDeleteSelectedSong()} →
     * 用 {@link #showDeleteReply} 显示结果（含「现在重启」）。整套 UI 与面板同一个。
     */
    static void showDeleteDialogPublic(Activity activity) {
        deleteCurrentSelection(activity);
    }

    /**
     * 供 {@link PracticeBridge} 复用：**弹"确认删除全部练习谱"并走完整批登记流程**。
     *
     * <p>与 {@link #showDeleteDialogPublic} 同一套做法：原生页不自造任何 UI，
     * 弹框、数字来源、登记结果框全部用面板那一份实现
     * （{@link #deleteAllPractice}）。批量判据仍在 native 一处。
     */
    static void showDeleteAllDialogPublic(Activity activity) {
        deleteAllPractice(activity);
    }

    /**
     * 供 {@link PracticeBridge} 复用：**用面板同款 AlertDialog 显示一条信息**。
     *
     * <p>需求方 2026-10-06：「为什么不直接用原来 java 悬浮窗的反馈呢」——
     * 生成结果不再由原生页自造状态节点来显示，而是回到 Java 弹框（本项目已验证的反馈通道）。
     */
    static void showInfoDialogPublic(Activity activity, String title, String message) {
        new AlertDialog.Builder(activity)
                .setTitle(title)
                .setMessage(message)
                .setPositiveButton("好", null)
                .show();
    }

    /**
     * 供 {@link PracticeBridge} 复用：**热重载曲库**（与面板同一份实现）。
     *
     * <p>为什么必须给原生页也留这个入口：生成成功后不调它，引擎就不会重新解析曲库，
     * 结果"生成成功但曲库里找不到"（需求方 2026-10-06 实测）。面板在
     * {@code apply} 的回调里调的就是这个 {@code nativeReloadCharts()}。
     */
    static boolean nativeReloadChartsPublic() {
        return nativeReloadCharts();
    }

    /**
     * 曲名（给原生页的"当前选中"行显示）。
     * 读的是游戏自己的 `songs/songlist`（**只读资产层**，不碰磁盘上的官谱文件）。
     * 找不到就返回空串 —— 调用方显示 id 即可，不要因此报错。
     */
    static String songTitlePublic(String songId) {
        if (songId == null || songId.isEmpty()) return "";
        try {
            final Context c = appContext();
            if (c == null) return "";
            final String raw = new String(AudioTools.readAsset(c, "songs/songlist"), "UTF-8");
            final JSONObject root = new JSONObject(raw);
            final org.json.JSONArray songs = root.optJSONArray("songs");
            if (songs == null) return "";
            for (int i = 0; i < songs.length(); i++) {
                final JSONObject s = songs.optJSONObject(i);
                if (s == null) continue;
                if (!songId.equals(s.optString("id", ""))) continue;
                final JSONObject tl = s.optJSONObject("title_localized");
                if (tl != null) {
                    final String en = tl.optString("en", "");
                    if (!en.isEmpty()) return en;
                }
                return s.optString("title", "");
            }
        } catch (Throwable e) {
            android.util.Log.w("arcpractice", "读曲名失败 song=" + songId + "：" + e);
        }
        return "";
    }

    public static String version() {
        return "practice-ui/0.2 (sdk " + Build.VERSION.SDK_INT + ")";
    }
}
