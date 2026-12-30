package com.arcpractice;

import android.app.Activity;
import android.content.Context;
import android.content.pm.ApplicationInfo;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.util.Locale;

/**
 * 原生 UI（cocos 练习页签）→ Java 业务逻辑的**唯一入口**。
 *
 * <p>为什么要单独一个类（而不往 {@link PracticeUi} 里加）：{@code PracticeUi} 已经有 1100+ 行，
 * 且它是"Android 悬浮面板"那套；这里要的是"给 native 调、不碰任何 Android View"的一组静态方法。
 *
 * <h3>两条硬规则（都是踩过的坑）</h3>
 * <ol>
 *   <li><b>一次问完</b>：凡是"读某个状态 + 基于它做判定"的，必须**在同一次 JNI 调用里完成**。
 *       本仓库已经因为这个踩过一次真机事故：面板分两次问（先问 id、再问"是不是自制谱"），
 *       中间状态被改写 ⇒ 拿 A 的 id 用 B 的判定 ⇒ <b>我们自己的练习谱被当成官谱拒绝</b>
 *       （见 {@code PracticeUi} 129-133 行的原注释）。所以这里把"曲 + 难度 + 定数 + 物量 +
 *       全曲长度 + 是否自制"打包成**一次** {@link #querySelection()}。</li>
 *   <li><b>永不抛异常</b>：native 侧是 {@code -fno-exceptions}，JNI 的 pending 异常
 *       若漏回游戏的 Java 帧会导致 SIGABRT（本仓库有过实测记录）。所以每个对外方法整体
 *       {@code try/catch (Throwable)}，失败一律返回 {@code "FAILED\t<说明>"}，
 *       让 native 侧只需解析字符串、不需要写 try/catch 逻辑。</li>
 * </ol>
 *
 * <h3>协议</h3>
 * 只传基本类型与 String；字段用 {@code \t} 分隔、多行记录用 {@code \n} 分隔
 * （与 native 侧既有的 {@code nativeSelectedSongInfo} 等回复同风格）。
 */
public final class PracticeBridge {

    /** 与 {@code PracticeGenerator.DIFF_LETTERS} 同源，避免两处各写一份。 */
    public static final String[] DIFF_LETTERS = PracticeGenerator.DIFF_LETTERS;

    /** 变速方式：保持音调（需求方裁定要这个）。值必须与 {@code AudioTools.STRETCH_KEEP_PITCH} 一致。 */
    public static final int STRETCH_KEEP_PITCH = AudioTools.STRETCH_KEEP_PITCH;

    /** 倍率范围与步进（与悬浮面板的滑条完全一致：0.50–1.00 步进 0.01）。 */
    public static final int RATE_MIN_X100 = 50;
    public static final int RATE_MAX_X100 = 100;
    public static final int RATE_STEP_X100 = 1;

    private PracticeBridge() {}

    private static Context ctx() {
        return PracticeUi.appContext();
    }

    /**
     * 从 Context 拿到 Activity（弹框必须挂 Activity；Application context 弹不出来）。
     * 返回 {@code null} 表示拿不到 —— 调用方必须处理，**不要**用 null 去 Builder。
     *
     * <p>⚠️ 2026-10-07 真机修正：{@link PracticeUi#appContext()} 返回的是
     * <b>Application context</b>（不是 Activity），所以这里原来**永远返回 null** ——
     * 真机日志：{@code 删除确认框 弹出失败 —— FAILED 拿不到 Activity}、
     * {@code 生成结果弹框 弹出失败 —— FAILED 拿不到 Activity}。
     * 现在退回面板那份"反射 mActivities 找当前 Activity"的实现。
     */
    private static Activity activityOf(Context c) {
        if (c instanceof Activity) return (Activity) c;
        final Activity current = PracticeUi.currentActivityPublic();
        if (current != null) return current;
        return null;
    }

    // ------------------------------------------------------------ 一次问完

    /**
     * ★ **一次问完**的"当前光标"查询。native 侧只调这一个，不要拆成多次。
     *
     * <p>返回（{@code \t} 分隔，失败则 {@code FAILED\t<说明>}）：
     * <pre>
     *   OK \t id \t slot \t 难度字母 \t 定数 \t 物量 \t 全曲长度ms \t 是否自制(1/0) \t 标题
     * </pre>
     *
     * <p>语义要点（都照搬悬浮面板的既有口径）：
     * <ul>
     *   <li>{@code slot} 是**游戏当前选中的难度**（0..4）。换歌但没按 START 时引擎只会报
     *       song + 难度 2(FTR)，这是数据层事实（用户文案里"选歌后按一次 START"就是为这个）。</li>
     *   <li>{@code 是否自制} 用的是模块自己的导入快照；**未识别时模块侧返回 false（失败开放）**，
     *       所以这里额外把标题一并带出来，native 侧可以显示给用户看。</li>
     *   <li>{@code 物量/全曲长度} 取自**游戏资产层**（{@code songs/<id>/<slot>.aff} 等），
     *       原生页**不要**自己去读磁盘文件 —— 官谱在 APK assets 里，读不到。</li>
     * </ul>
     */
    public static String querySelection() {
        try {
            final Context c = ctx();
            if (c == null) return "FAILED\t应用上下文还没准备好";

            final String[] sel = PracticeUi.currentSelectionPublic();
            if (sel == null) {
                return "FAILED\t引擎还没报过当前选中（先在选曲界面把光标停到曲子上，必要时按一次 START）";
            }
            final String songId = sel[0];
            int slot;
            try {
                slot = Integer.parseInt(sel[1]);
            } catch (Throwable t) {
                slot = 2;
            }
            if (slot < 0 || slot >= DIFF_LETTERS.length) slot = 2;

            // ★ 页签序号 → 这首歌真实的 ratingClass（判据与唯一性见 resolveRatingClass）。
            //   引擎记的是**页签**，第 4 个页签在有的曲包是 BYD(3)、在另一些是 ETERNAL(4)。
            //   不归一时：stale 的 3 落到 alterego/andorxor 这类四档歌上 ⇒ 显示"官方没有这一档"、
            //   定数/物量 0、生成读 `songs/alterego/3.aff` 直接 FileNotFoundException
            //   （真机 2026-10-18 19:53:33 与 19:55:04）。
            //   **归一后的值就是回给 native 的第 3 段** ⇒ 原生页缓存的、生成时传回来的也是它。
            final int resolved = PracticeGenerator.resolveRatingClass(c, songId, slot);
            if (resolved != slot) {
                android.util.Log.i("arcpractice", "querySelection：档位归一 曲=" + songId
                        + " 页签=" + slot + " → ratingClass=" + resolved);
            }
            slot = resolved;

            // ★ 取证（2026-10-14）：把"引擎报的难度槽"单独打一条 —— 用来区分
            //   "控制器记录错"与"面板显示错"（这两种以前在日志里分不出来）。
            android.util.Log.i("arcpractice", "querySelection：引擎报的难度槽=" + slot
                    + " 曲=" + songId);

            // ★ 标签（难度）通用化（2026-10-09）：字母/定数/`ratingPlus`/`ratingClassAlias`
            //   全部来自官方 `difficulties` 数组里**同一条**记录；查不到就如实说查不到，
            //   不再用 `DIFF_LETTERS[slot]` + `sourceRating(slot)` 各查一次（那会张冠李戴）。
            // ★ 2026-10-19：走到"查不到"这条路已经需要**两个前提同时成立** ——
            //   native 的采用规则挑出的是光标那一首（批量曲绘不算，见 AssetVirtualizer 的
            //   `AdoptedSelectionLocked`），而 `resolveRatingClass` 又把越界的页签序号折回
            //   那首歌自己的最后一档。所以剩下的只有"这首曲子根本不在档表里"，
            //   文案照实改成这一件事，不再写成"官方没有这一档"（那行字给人的是"游戏缺档"，
            //   而需求方 14:54 那次的真机数据证明缺的是我方记录：ifi 只有 0/1/2，
            //   3 是从上一首 tempestissimo 身上留下的）。
            final PracticeGenerator.Difficulty diff =
                    PracticeGenerator.sourceDifficulty(c, songId, slot);
            final String diffText = diff == null
                    ? ("?" + slot + "（档表里读不到这首曲子的档位）")
                    : (PracticeGenerator.difficultyLabel(slot, diff.ratingClassAlias)
                            + (diff.ratingPlus ? "+" : ""));
            final int rating = diff == null ? 0 : diff.rating;
            final int notes = PracticeGenerator.countNotes(c, songId, slot);
            final int maxMs = PracticeUi.chartLengthPublic(c, songId, slot);
            final boolean custom = PracticeUi.selectionIsCustomPublic();
            final String title = PracticeUi.songTitlePublic(songId);

            return "OK\t" + songId + "\t" + slot + "\t" + diffText + "\t" + rating
                    + "\t" + notes + "\t" + maxMs + "\t" + (custom ? "1" : "0") + "\t" + title;
        } catch (Throwable e) {
            android.util.Log.e("arcpractice", "querySelection 失败", e);
            return "FAILED\t" + why(e);
        }
    }

    /**
     * 只重算"难度相关的三件事"（换难度后必须调，否则区间上限还是旧难度的）。
     *
     * <p>返回 {@code OK \t 定数 \t 物量 \t 全曲长度ms} 或 {@code FAILED\t<说明>}。
     * 这正是悬浮面板 {@code diffButton} 回调里做的四件重算（rating / chartLength /
     * noteCount / refresh）中**前三件**，第四件（刷新显示）由 native 侧自己做。
     */
    public static String chartMetrics(String songId, int slot) {
        try {
            final Context c = ctx();
            if (c == null) return "FAILED\t应用上下文还没准备好";
            if (songId == null || songId.isEmpty()) return "FAILED\t没有选中的曲目";
            if (slot < 0 || slot >= DIFF_LETTERS.length) slot = 2;
            // 同 querySelection：先归一，否则三件指标全按一个这首歌没有的档位去查
            // （定数 0 / 物量 0 / 长度退成 60000 就是这么来的）。
            slot = PracticeGenerator.resolveRatingClass(c, songId, slot);
            final int rating = PracticeGenerator.sourceRating(c, songId, slot);
            final int notes = PracticeGenerator.countNotes(c, songId, slot);
            final int maxMs = PracticeUi.chartLengthPublic(c, songId, slot);
            return "OK\t" + rating + "\t" + notes + "\t" + maxMs;
        } catch (Throwable e) {
            android.util.Log.e("arcpractice", "chartMetrics 失败 song=" + songId + " slot=" + slot, e);
            return "FAILED\t" + why(e);
        }
    }

    // ------------------------------------------------------------ 生成

    /**
     * 生成练习谱（**同步阻塞**，调用方必须在自己的 worker 线程里调，绝不能在 GL 线程）。
     *
     * <p>参数**原样**转给 {@link PracticeGenerator#generate}：
     * <ul>
     *   <li>{@code mode} = {@code "t"}（按时间，startValue/endValue 是毫秒）
     *       或 {@code "n"}（按物量，是**物件序号**，1 起）。<b>不要做 ms↔序号 换算</b> ——
     *       两套读数是各自独立的。</li>
     *   <li>{@code speed} 0.50–1.00。<b>必须走带 stretchMode 的 8 参重载</b>：
     *       7 参重载默认 {@code STRETCH_TAPE}（会降调），而需求方裁定要"保持音调"。</li>
     * </ul>
     *
     * <p>返回（{@code \t} 分隔；失败 {@code FAILED\t<说明>}）：
     * <pre>
     *   OK \t 标题 \t 区间文本 \t 倍率 \t 变速说明 \t 声明物量 \t 实际物量 \t 是否精确(1/0) \t 字节数 \t zip 文件名
     * </pre>
     *
     * <p><b>不弹任何对话框</b>（悬浮面板会弹 AlertDialog；原生页要的是文本，弹框逻辑留在面板那条老路上）。
     * <p>生成成功后**不在这里**做热重载 —— 热重载由 native 侧在 worker 线程里调
     * {@code PracticeUi.nativeReloadCharts()}，这样"生成"与"热重载"两步在日志里分得清。
     */
    public static String generate(String songId, int slot, String mode,
                                  int startValue, int endValue, double speed, int stretchMode) {
        try {
            final Context c = ctx();
            if (c == null) return "FAILED\t应用上下文还没准备好";
            if (songId == null || songId.isEmpty()) return "FAILED\t没有选中的曲目";
            if (mode == null || mode.isEmpty()) mode = "t";
            if (slot < 0 || slot >= DIFF_LETTERS.length) slot = 2;

            // 自制谱拦截（红线：自制谱再切片会出现未定义状态）。
            // ⚠️ 这里**再问一次**是**有意**的：调用方（native）拿到的是"点生成那一刻"的快照，
            //    而生成是异步的，中间用户可能换了曲。所以生成入口必须自己再确认一次，
            //    并且**是同一次调用里既拿判定也用同一个 id**（满足"一次问完"）。
            if (PracticeUi.selectionIsCustomPublic()) {
                return "FAILED\t当前选中的是自制谱，不能再用练习功能切片（自制谱套谱面会出现未定义状态）";
            }

            final PracticeGenerator.Result r = PracticeGenerator.generate(
                    c, songId, slot, mode, startValue, endValue, speed, stretchMode);
            if (r == null) return "FAILED\t生成器返回空结果";

            final String zipName = r.zipPath == null ? "" : new File(r.zipPath).getName();
            return "OK\t" + nz(r.title) + "\t" + nz(r.spanText) + "\t"
                    + String.format(Locale.ROOT, "%.2f", r.speed) + "\t" + nz(r.stretchText) + "\t"
                    + r.declaredDensity + "\t" + r.actualDensity + "\t"
                    + (r.densityExact ? "1" : "0") + "\t" + r.zipBytes + "\t" + zipName;
        } catch (Throwable e) {
            // 失败必须留痕（悬浮面板的原注释：此前只弹框不写 log，事后无从查起）
            android.util.Log.e("arcpractice", "原生页生成失败：song=" + songId + " slot=" + slot
                    + " mode=" + mode + " start=" + startValue + " end=" + endValue
                    + " speed=" + speed + " stretch=" + stretchMode, e);
            return "FAILED\t" + why(e);
        }
    }

    // ------------------------------------------------------------ 杂项

    /**
     * ★ 弹"确认删除"并走完整个删除流程 —— **完全照抄悬浮面板**（需求方 2026-10-06 要求）。
     *
     * <p>面板的实现是 {@code PracticeUi.deleteCurrentSelection}（`PracticeUi.java:348-385`）：
     * 确认框（「登记删除」/「不删」）→ 后台线程调 {@code nativeDeleteSelectedSong()}
     * → {@code showDeleteReply} 显示结果（含「现在重启」）。这里直接复用，
     * <b>不重复实现任何逻辑、不自造任何 UI</b>。
     *
     * <p>返回 {@code OK\t…} 表示"弹框已请求"（真正的删除结果由那个对话框告诉用户）。
     */
    public static String showDeleteDialog() {
        try {
            final Context c = ctx();
            if (c == null) return "FAILED\t应用上下文还没准备好";
            final Activity a = activityOf(c);
            if (a == null) return "FAILED\t拿不到 Activity";
            a.runOnUiThread(() -> PracticeUi.showDeleteDialogPublic(a));
            return "OK\t弹框已请求";
        } catch (Throwable e) {
            android.util.Log.e("arcpractice", "showDeleteDialog 失败", e);
            return "FAILED\t" + why(e);
        }
    }

    /**
     * ★ A1「一键删除全部练习谱」：弹**面板同款确认框**走完整批登记流程。
     *
     * <p>与 {@link #showDeleteDialog()} 同一套做法：复用 {@code PracticeUi.deleteAllPractice}
     * （预览 → 确认 → 整批登记 → 结果框），原生页一行 UI 都不自造；
     * 批量判据与数字都由 native 给出（面板只展示）。
     *
     * <p>返回 {@code OK\t…} 只表示"弹框已请求"（真正的结果由那个对话框告诉用户）。
     *
     * <p>⚠️ Runnable **体内**全包 try/catch：过去各处只包"投递"，而 {@code .show()} 在
     * Activity 失效时抛 {@code BadTokenException} 会落在主线程 ⇒ 闪退（上一轮复盘的 P1）。
     */
    public static String showDeleteAllDialog() {
        try {
            final Context c = ctx();
            if (c == null) return "FAILED\t应用上下文还没准备好";
            final Activity a = activityOf(c);
            if (a == null) return "FAILED\t拿不到 Activity";
            a.runOnUiThread(() -> {
                try {
                    PracticeUi.showDeleteAllDialogPublic(a);
                } catch (Throwable e) {
                    android.util.Log.e("arcpractice", "批量删除入口弹出失败（已兜住，不闪退）", e);
                }
            });
            return "OK\t弹框已请求";
        } catch (Throwable e) {
            android.util.Log.e("arcpractice", "showDeleteAllDialog 失败", e);
            return "FAILED\t" + why(e);
        }
    }

    /**
     * ★ 用**面板同款 AlertDialog** 显示一条信息（生成结果等）。
     *
     * <p>需求方 2026-10-06：「为什么不直接用原来 java 悬浮窗的反馈呢」。
     * 于是生成结果不再由原生页自造状态节点显示，而是回到这个已验证的反馈通道。
     */
    public static String showInfo(String title, String message) {
        try {
            final Context c = ctx();
            if (c == null) return "FAILED\t应用上下文还没准备好";
            final Activity a = activityOf(c);
            if (a == null) return "FAILED\t拿不到 Activity";
            a.runOnUiThread(() -> PracticeUi.showInfoDialogPublic(a, title, message));
            return "OK\t弹框已请求";
        } catch (Throwable e) {
            android.util.Log.e("arcpractice", "showInfo 失败", e);
            return "FAILED\t" + why(e);
        }
    }

    /**
     * ★ 登记删除"当前选中"的练习谱面。
     *
     * <p><b>为什么是"登记"而不是立刻删</b>：游戏正在用着它加载过的资源，当场删会把游戏
     * 弄崩（面板的注释记着这是**实测**过的）。所以这里只把待删项写进
     * {@code pending-deletes}，真正删除发生在<b>下次启动、曲库建立之前</b>
     * （{@code PracticeUi.java:378-380} 的原话）。
     *
     * <p>返回 {@code OK\t...} 或 {@code FAILED\t说明}；调用方应在本线程（worker）等它跑完。
     * 官方曲目一律拒绝（这是本项目的硬约束）。
     */
    public static String deleteSelected() {
        try {
            final String reply = PracticeUi.nativeDeleteSelectedSongPublic();
            if (reply == null || reply.isEmpty()) return "FAILED\t模块没有返回说明";
            return reply;
        } catch (Throwable e) {
            android.util.Log.e("arcpractice", "deleteSelected 失败", e);
            return "FAILED\t" + why(e);
        }
    }

    /**
     * ★ 生成成功之后**必须**调它 —— 否则曲库里看不到刚生成的谱面。
     *
     * <p>这正是悬浮面板在生成成功后做的事（{@code PracticeUi.java:1195} 的
     * {@code nativeReloadCharts()}）：重扫练习谱目录 + 丢掉合并 songlist 缓存 +
     * <b>请引擎重新解析曲库</b>。原生页第一版漏了这一步，结果"生成成功但曲库找不到"
     * （需求方 2026-10-06 实测反馈）。
     *
     * <p>返回 {@code OK\t…} 或 {@code FAILED\t说明}；调用方应在本线程（worker）等它跑完。
     */
    public static String reloadCharts() {
        try {
            final boolean ok = PracticeUi.nativeReloadChartsPublic();
            return ok ? "OK\treloaded" : "FAILED\t热重载返回 false";
        } catch (Throwable e) {
            android.util.Log.e("arcpractice", "reloadCharts 失败", e);
            return "FAILED\t" + why(e);
        }
    }

    /** 读 config.json 里某个 section 的布尔值；键不存在/任何异常一律返回 {@code def}。 */
    public static String configBool(String section, String key, boolean def) {
        try {
            final Context c = ctx();
            if (c == null) return "FAILED\t应用上下文还没准备好";
            final File root = c.getExternalFilesDir(null);
            if (root == null) return "OK\t" + (def ? "1" : "0");
            final File cfg = new File(new File(root, "ArcHelper"), "config.json");
            if (!cfg.isFile()) return "OK\t" + (def ? "1" : "0");
            final JSONObject obj = new JSONObject(readText(cfg));
            final JSONObject sec = obj.optJSONObject(section);
            final boolean v = sec != null && sec.optBoolean(key, def);
            return "OK\t" + (v ? "1" : "0");
        } catch (Throwable e) {
            return "OK\t" + (def ? "1" : "0");
        }
    }

    /** 版本/构建标识，便于日志里确认 native 与 Java 是同一批。 */
    public static String version() {
        try {
            final Context c = ctx();
            if (c == null) return "FAILED\t应用上下文还没准备好";
            final ApplicationInfo ai = c.getApplicationInfo();
            return "OK\tpractice-bridge-1\t" + ai.packageName;
        } catch (Throwable e) {
            // 这个入口原来**只回话不留痕**（9 个 FAILED 出口里唯一的一个）。
            // 界面文案现在不提异常原文了 ⇒ 日志就是唯一的证据，必须补上。
            android.util.Log.e("arcpractice", "version 失败", e);
            return "FAILED\t" + why(e);
        }
    }

    // ------------------------------------------------------------ 内部

    /**
     * ★ release 口径（需求方 2026-10-20 拍板「分类人话 + 兜底一句」）：
     * **屏幕上不再出现 Java 异常原文**。
     *
     * <p>以前 9 个入口一律 `return "FAILED\t" + e`，于是弹框里会整段印出
     * 类名 + 英文消息 + 私有存储路径（`java.io.FileNotFoundException: …`）。
     * 这里把它们归成玩家看得懂的几类，认不出来的一律走最后那句兜底。
     *
     * <p><b>原文一个字都没丢</b>：每个调用点都先 `Log.e("arcpractice", …, e)`，
     * 类名、消息、完整栈全在日志里（"删字之前先把分身补上"这条规矩）。
     * 所以出问题照样能查，只是不再拿它当界面文案。
     */
    static String why(Throwable e) {
        if (e == null) return FALLBACK;
        if (e instanceof OutOfMemoryError) {
            return "区间太长、内存不够：把区间缩短一些（例如先切 30 秒）再生成。";
        }
        if (e instanceof UnsatisfiedLinkError
                || e instanceof NoSuchMethodError
                || e instanceof NoClassDefFoundError) {
            return "模块与界面版本对不上：请把整套安装包更新到同一个版本。";
        }
        if (e instanceof java.io.FileNotFoundException) {
            return "需要的文件不在：请确认这首歌在游戏里能正常打开，再回来生成。";
        }
        final String msg = e.getMessage() == null ? "" : e.getMessage();
        if (msg.contains("no audio track")) {
            return "读不出这首歌的音频：换一首，或重启游戏后再试。";
        }
        if (msg.contains("decode failed")) {
            return "音频解码失败：换一首，或把区间缩短后再试。";
        }
        // 生成器自己抛的那 13 条本来就是给人看的中文，原样放过（只把制表符/换行
        // 洗掉 —— 它们是 `FAILED\t<说明>` 协议，字段里不能带分隔符）。
        if (hasChinese(msg)) return nz(msg);
        return FALLBACK;
    }

    private static final String FALLBACK = "模块遇到了意外情况（已记录，可在日志里查）。";

    /** 只要有一个汉字，就认为这句话本来就是写给人看的。 */
    private static boolean hasChinese(String s) {
        for (int i = 0; i < s.length(); i++) {
            final char ch = s.charAt(i);
            if (ch >= 0x4E00 && ch <= 0x9FFF) return true;
        }
        return false;
    }

    private static String nz(String s) {
        return s == null ? "" : s.replace('\t', ' ').replace('\n', ' ');
    }

    private static String readText(File file) throws java.io.IOException {
        try (InputStream in = new FileInputStream(file)) {
            final ByteArrayOutputStream out = new ByteArrayOutputStream((int) file.length());
            final byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            return out.toString("UTF-8");
        }
    }
}
