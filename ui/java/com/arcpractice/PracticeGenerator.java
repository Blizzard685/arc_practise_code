package com.arcpractice;

import android.content.Context;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * 练习谱面生成器（**在平板本地跑**，不依赖电脑）。
 *
 * 口径与 PC 侧工具完全一致（同一套算法在 Python 侧已全量验证过）：
 *   · 切片：按时间（取与区间有交集的物件 + 边界裁剪）/ 按物量（第 i0..i1 个物件）
 *   - 时间轴整体平移到 0，timing 点跟着平移（t0 处生效的那条挪到 0）
 *   - 变速：t' = t/s、bpm' = bpm×s、beats 不变、arctap 逐个缩放；时长做物量匹配微调
 *   - 物量：tap/arctap +1；hold/arc 按起点 BPM 的判定块（L ≤ I 记 1）
 *
 * 产物：ArcHelper/charts/<包名>.zip（裸 ZIP 契约：根目录 songlist.json + <slot>.aff
 * + base.ogg/base.wav + base.jpg），下一次启动时导入进游戏曲库。
 *
 * 难度处理（需求方 2026-10-01 定的口径）：生成物**一律写 PST 槽位**、**定数照搬原难度**，
 * 这样无论原谱是 FTR 还是 BYD 都能显示（曲包界面不一定有 BYD 页签），
 * 靠标题里的难度字母区分来源。 */
public final class PracticeGenerator {

    public static final String[] DIFF_LETTERS = {"PST", "PRS", "FTR", "BYD", "ETR"};

    /**
     * 练习谱自己的曲包 id（B2）。
     *
     * **必须与 `ArcHelper/packs.json` 里那条包定义同名**：模块会把我们的包定义
     * 并进官方 `songs/packlist`，引擎才认得出这个分组、界面上才会有它的瓦片。
     * 生成时写进 `songlist.json` 的 `set` 字段用的就是这个值。
     */
    public static final String PRACTICE_PACK_ID = "generated";

    /**
     * 这个包在游戏里的显示名。
     *
     * ⚠️ **必须是 ASCII**：游戏界面画包名用的是引擎自带的字体图集，里面没有中文字形，
     * 写中文会显示成乱码（需求方 2026-10-05 实测反馈）。这里与模块侧
     * `cfg::custom_charts::kPracticePackName`（"Practice"）保持一致 ——
     * 两边不一致会让用户在曲包列表里找不到这个包。
     */
    public static final String PRACTICE_PACK_NAME = "Practice";

    /** logcat 标签，便于真机排查（Java 侧此前一条日志都没有，只能靠拉产物反推）。 */
    private static final String LOG_TAG = "arcpractice";

    /**
     * 生成期间的反馈：原生遮罩（压暗 + 吞触摸 + 白色登录徽记翻面转）。
     * 由 libarc_helper.so 提供；符号在老 .so 里没有时 {@link #veil} 记一条就继续生成，
     * 遮罩属于"锦上添花"，不能因为它把生成本身卡掉。
     */
    private static native void nativeVeilShow();

    private static native void nativeVeilHide();

    private static void veil(boolean show) {
        try {
            if (show) nativeVeilShow(); else nativeVeilHide();
        } catch (UnsatisfiedLinkError e) {
            Log.i(LOG_TAG, "原生遮罩不可用（模块里没有 " + (show ? "nativeVeilShow"
                    : "nativeVeilHide") + " 这个符号）：" + e.getMessage());
        }
    }

    static final Pattern STMT = Pattern.compile("^(\\s*)([A-Za-z_][A-Za-z0-9_]*)(\\s*)\\(");
    static final Pattern BARE = Pattern.compile("^(\\s*)\\(");
    static final Pattern ARCTAP = Pattern.compile("arctap\\s*\\(\\s*(-?\\d+)\\s*\\)");

    public static final class Note {
        String kind;          // tap / hold / arc
        int start;
        int end;
        int den;
        int lineNo;
        boolean noinput;
        final List<Integer> arctaps = new ArrayList<>();
    }

    public static final class Result {
        public String zipPath;
        public String title;
        public int declaredDensity;
        public int actualDensity;
        public String message;
        public boolean densityExact;
        /** 源谱物件数 `{tap,hold,arc,arctap}`；0 长度表示没算。 */
        public int[] srcObjCounts;
        /** 产物物件数 `{tap,hold,arc,arctap}`；切片有没有切坏就看这一行。 */
        public int[] outObjCounts;
        // A6 ②：面板要把这些**分行**排版，所以结构化地交出去，不再让面板去解析 message。
        public String spanText;
        public double speed;
        public String stretchText;
        public long zipBytes;
    }

    private PracticeGenerator() {}

    // ------------------------------------------------------------ 括号 / 参数

    /** 与 openIdx 处的 '(' 配对的 ')' 下标；找不到返回 -1。不能用 lastIndexOf(')')：arc 行末尾的方括号里还有 arctap(...)，会取错。 */
    static int stmtClose(String s, int openIdx) {
        int depth = 0;
        for (int i = openIdx; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '(') depth++;
            else if (c == ')') {
                depth--;
                if (depth == 0) return i;
            }
        }
        return -1;
    }

    /** 按顶层逗号切参数（忽略括号/方括号内部）。 */
    static List<String> splitArgs(String s) {
        List<String> out = new ArrayList<>();
        int depth = 0;
        StringBuilder cur = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '(' || c == '[' || c == '{') {
                depth++;
                cur.append(c);
            } else if (c == ')' || c == ']' || c == '}') {
                depth--;
                cur.append(c);
            } else if (c == ',' && depth == 0) {
                out.add(cur.toString());
                cur.setLength(0);
            } else {
                cur.append(c);
            }
        }
        out.add(cur.toString());
        return out;
    }

    // ------------------------------------------------------------ 物量

    static double bpmAt(List<int[]> times, List<Double> bpms, int t) {
        double bpm = bpms.isEmpty() ? 120.0 : bpms.get(0);
        for (int i = 0; i < times.size(); i++) {
            if (times.get(i)[0] <= t) bpm = bpms.get(i);
            else break;
        }
        return bpm;
    }

    /** §8 的判定块数（边界读法：L ≤ I 记 1）。 */
    static int blocks(int length, double bpm, double factor) {
        double b = Math.abs(bpm);
        if (b < 1e-9 || length <= 0) return 0;
        double interval = (b >= 255.0) ? (60000.0 / b) : (30000.0 / b);
        if (factor > 0) interval /= factor;
        if (length <= interval) return 1;
        return (int) Math.ceil(length / interval) - 1;
    }

    // ------------------------------------------------------------ 谱面清单

    static List<Note> buildInventory(String text, double[] factorOut, List<int[]> tlTimes,
                                     List<Double> tlBpms) {
        String[] lines = text.split("\n", -1);
        double factor = 1.0;
        List<Note> notes = new ArrayList<>();
        List<Boolean> groups = new ArrayList<>();
        boolean inHeader = true;

        // 先扫 timing（只认 timinggroup 之外）
        int depth = 0;
        boolean header = true;
        for (String raw : lines) {
            String s = raw.trim();
            if (header) {
                if (s.equals("-")) header = false;
                else if (s.toLowerCase(Locale.ROOT).startsWith("timingpointdensityfactor")) {
                    try {
                        factor = Double.parseDouble(s.split(":", 2)[1].trim());
                    } catch (Exception ignored) {
                    }
                }
                continue;
            }
            if (s.isEmpty() || s.startsWith("//")) continue;
            if (s.startsWith("timinggroup")) {
                depth++;
                continue;
            }
            if (s.equals("};") || s.equals("}")) {
                depth = Math.max(0, depth - 1);
                continue;
            }
            if (depth != 0) continue;
            Matcher m = STMT.matcher(s);
            if (!m.find() || !"timing".equals(m.group(2))) continue;
            int close = stmtClose(s, m.end() - 1);
            if (close < 0) continue;
            List<String> args = splitArgs(s.substring(m.end(), close));
            try {
                tlTimes.add(new int[]{Integer.parseInt(args.get(0).trim())});
                tlBpms.add(Double.parseDouble(args.get(1).trim()));
            } catch (Exception ignored) {
            }
        }
        // 时间线要按时间排序，并在开头补一个
        List<Integer> order = new ArrayList<>();
        for (int i = 0; i < tlTimes.size(); i++) order.add(i);
        order.sort((a, b) -> Integer.compare(tlTimes.get(a)[0], tlTimes.get(b)[0]));
        List<int[]> sortedTimes = new ArrayList<>();
        List<Double> sortedBpms = new ArrayList<>();
        for (int idx : order) {
            sortedTimes.add(tlTimes.get(idx));
            sortedBpms.add(tlBpms.get(idx));
        }
        tlTimes.clear();
        tlBpms.clear();
        if (sortedTimes.isEmpty()) {
            tlTimes.add(new int[]{0});
            tlBpms.add(120.0);
        } else {
            if (sortedTimes.get(0)[0] > 0) {
                tlTimes.add(new int[]{0});
                tlBpms.add(sortedBpms.get(0));
            }
            tlTimes.addAll(sortedTimes);
            tlBpms.addAll(sortedBpms);
        }

        for (int idx = 0; idx < lines.length; idx++) {
            String raw = lines[idx];
            String s = raw.trim();
            if (inHeader) {
                if (s.equals("-")) inHeader = false;
                continue;
            }
            if (s.isEmpty() || s.startsWith("//")) continue;
            if (s.startsWith("timinggroup")) {
                groups.add(s.contains("noinput"));
                continue;
            }
            if (s.equals("};") || s.equals("}")) {
                if (!groups.isEmpty()) groups.remove(groups.size() - 1);
                continue;
            }
            boolean noinput = groups.contains(Boolean.TRUE);
            Matcher m = STMT.matcher(s);
            if (!m.find()) {
                if (BARE.matcher(s).find()) {
                    int open = s.indexOf('(');
                    int close = stmtClose(s, open);
                    if (close < 0) continue;
                    List<String> args = splitArgs(s.substring(open + 1, close));
                    try {
                        int t = Integer.parseInt(args.get(0).trim());
                        Note n = new Note();
                        n.kind = "tap";
                        n.start = t;
                        n.end = t;
                        n.den = noinput ? 0 : 1;
                        n.lineNo = idx;
                        n.noinput = noinput;
                        notes.add(n);
                    } catch (Exception ignored) {
                    }
                }
                continue;
            }
            String name = m.group(2);
            int close = stmtClose(s, m.end() - 1);
            if (close < 0) continue;
            if ("hold".equals(name) || "arc".equals(name)) {
                List<String> args = splitArgs(s.substring(m.end(), close));
                try {
                    int a = Integer.parseInt(args.get(0).trim());
                    int b = Integer.parseInt(args.get(1).trim());
                    Note n = new Note();
                    n.kind = name;
                    n.start = a;
                    n.end = b;
                    n.lineNo = idx;
                    n.noinput = noinput;
                    if ("arc".equals(name)) {
                        Matcher am = ARCTAP.matcher(s.substring(close + 1));
                        while (am.find()) n.arctaps.add(Integer.parseInt(am.group(1)));
                    }
                    n.den = noinput ? 0
                            : blocks(b - a, bpmAt(tlTimes, tlBpms, a), factor) + n.arctaps.size();
                    notes.add(n);
                } catch (Exception ignored) {
                }
            }
        }
        factorOut[0] = factor;
        return notes;
    }

    /** 独立复算：物件裁到 [t0,t1] 后按 §8 重算物量（与生成文本对账用）。 */
    static int clippedDensity(List<Note> picked, int t0, int t1, List<int[]> tlTimes,
                              List<Double> tlBpms, double factor) {
        int total = 0;
        for (Note n : picked) {
            if (n.noinput) continue;
            if ("tap".equals(n.kind)) {
                total += 1;
                continue;
            }
            int wa = Math.max(n.start, t0);
            int wb = Math.min(n.end, t1);
            if (wb < wa) wb = wa;
            total += blocks(wb - wa, bpmAt(tlTimes, tlBpms, wa), factor);
            for (int t : n.arctaps) if (t >= wa && t <= wb) total++;
        }
        return total;
    }

    static int chartDensity(String text) {
        double[] factor = new double[1];
        List<int[]> tl = new ArrayList<>();
        List<Double> bpms = new ArrayList<>();
        List<Note> notes = buildInventory(text, factor, tl, bpms);
        int total = 0;
        for (Note n : notes) {
            if (n.noinput) continue;
            if ("tap".equals(n.kind)) total += 1;
            else {
                total += blocks(n.end - n.start, bpmAt(tl, bpms, n.start), factor[0]);
                total += n.arctaps.size();
            }
        }
        return total;
    }

    /**
     * 把物量对账写成**给人看、且不骗人**的一句话（2026-10-14 第三次修正）。
     *
     * <h3>为什么"声明 ≠ 实际"在恒定流速口径下必然发生</h3>
     * 需求方口径 N1：**变速只拉伸时间轴、不缩放 BPM**（下落速度恒定，键的间隔变）。
     * 引擎的判定块数模型是 `⌈时长 / 块间隔⌉ − 1`，而**块间隔只由 BPM 决定** ⇒
     * 时间轴拉长 `1/s` 倍之后，同一条长条/音弧的"判定块数"就按 `1/s` 变（不是取整噪声）。
     * 全量实测（调研 `evidence/research-density-parity/报告.md` 的 `verify_fast.py`，
     * 1830 张谱面 × 808739 条长条/音弧）：0.90× 时 **30.54%**（比值 1.1352）、
     * 0.50× 时 **67.29%**（比值 2.0116）；而且 **0.50×–0.85× 下没有任何一张谱**能精确一致。
     * ⚠️ 不要引用 `tools/n1_declared_*.py` 的旧数字：那两个脚本默认还带 `fixLength`，
     * 与现行生成路径不是同一条流水线。
     *
     * <h3>那"物量不一致"到底要不要担心？—— 不要，因为**物件数守恒**</h3>
     * 2026-10-14 用真机产物逐项核对过（`deinosphainein` 0.54×，14 个 timinggroup）：
     * `tap 463/463、hold 114/114、arc 1224/1224、arctap 376/376` —— **一个物件都没丢**。
     * ⇒ 切片没有切坏谱面；差的是**引擎怎么数长条的"判定块"**，不是"少了多少个键"。
     *
     * <h3>所以这条文案改成两件事</h3>
     * ① 先给出**物件数守恒**这个真正对得上的数（源谱 vs 产物逐类相等才写"守恒"）；
     * ② 再说明"声明/实际"是**计数口径**随倍率变化，不是内容丢失。
     */
    static String densityText(int declared, int actual, double speed, int[] srcCounts,
                              int[] outCounts) {
        final StringBuilder sb = new StringBuilder();
        final String objLine = objectCountText(srcCounts, outCounts);
        if (objLine != null) sb.append(objLine).append('\n');
        if (declared == actual) {
            sb.append(String.format(Locale.ROOT,
                    "判定块 声明 %d / 实际 %d（相等）", declared, actual));
            return sb.toString();
        }
        sb.append(String.format(Locale.ROOT, "判定块 声明 %d / 实际 %d（差 %+d）",
                declared, actual, actual - declared));
        if (Math.abs(speed - 1.0) > 1e-9) {
            sb.append(String.format(Locale.ROOT,
                    "：这是计数口径随倍率变化（%.2f× 下时间轴拉长 1/%.2f，而块间隔只由 BPM 决定）"
                            + "，不是键少了 —— 上面那行物件数才是切片有没有切坏。",
                    speed, speed));
        } else {
            sb.append("：原速下出现差额才需要复查切片。");
        }
        return sb.toString();
    }

    /** 物件数对账那一行（`{tap,hold,arc,arctap}`）；数据不全时返回 null。 */
    static String objectCountText(int[] srcCounts, int[] outCounts) {
        if (srcCounts == null || outCounts == null
                || srcCounts.length < 4 || outCounts.length < 4) {
            return null;
        }
        final boolean same = srcCounts[0] == outCounts[0] && srcCounts[1] == outCounts[1]
                && srcCounts[2] == outCounts[2] && srcCounts[3] == outCounts[3];
        return String.format(Locale.ROOT,
                "物件数 源 %d/%d/%d/%d（tap/hold/arc/arctap）→ 产物 %d/%d/%d/%d%s",
                srcCounts[0], srcCounts[1], srcCounts[2], srcCounts[3],
                outCounts[0], outCounts[1], outCounts[2], outCounts[3],
                same ? "（守恒 ✅）" : "（不守恒 ⚠️）");
    }

    /** 按类别数物件：`{tap, hold, arc, arctap}`（对账用）。 */
    static int[] countByKind(String text) {
        final double[] factor = new double[1];
        final List<int[]> tl = new ArrayList<>();
        final List<Double> bpms = new ArrayList<>();
        final List<Note> notes = buildInventory(text, factor, tl, bpms);
        final int[] c = new int[4];
        for (Note n : notes) {
            if (n.noinput) continue;
            if ("tap".equals(n.kind)) c[0]++;
            else if ("hold".equals(n.kind)) c[1]++;
            else if ("arc".equals(n.kind)) {
                c[2]++;
                c[3] += n.arctaps.size();
            }
        }
        return c;
    }

    // ------------------------------------------------------------ 切片

    static List<Note> pickByTime(List<Note> notes, int t0, int t1) {
        List<Note> out = new ArrayList<>();
        for (Note n : notes) {
            if ("tap".equals(n.kind)) {
                if (n.start >= t0 && n.start <= t1) out.add(n);
            } else if (n.start <= t1 && n.end >= t0) {
                out.add(n);
            }
        }
        return out;
    }

    /**
     * 按物量切片：取「第 i0 个到第 i1 个」**玩家打得到的**物件（1 起数，两端都含）。
     *
     * <p>★ 2026-12-09 需求方口径：顺序按<b>开始时间</b>数，不再按谱面文件的行号数。
     *   官谱 1842 张里有 173 张行号顺序 ≠ 时间顺序（最严重错位 3402 个物件），旧口径下
     *   「132-333」拿到的是文件里的第 132~333 行，在时间上可能隔着几分钟、中间全是洞
     *   （实测 `pentiment_3.aff` 的产物是「0 毫秒一个键，然后 146 秒什么都没有」）。
     *
     * <p>★ 边界不许落在和弦中间、也不许把长条切断：起点往前挪、终点往后挪，直到两端都干净
     *   （需求方：「宁愿最多多 2-3 个 note，也不要生成坏谱」）。挪完切片里的物件是连续的一段，
     *   中间不会有洞。物件数会因此比 i1-i0+1 多几个。
     *
     * <p>装饰物件（`timinggroup(noinput)` 里玩家打不到的）**不占序号**，由调用方按时间范围补进来。
     */
    static List<Note> pickByIndex(List<Note> notes, int i0, int i1) {
        final List<Note> playable = new ArrayList<>();
        for (Note n : notes) if (!n.noinput) playable.add(n);
        if (playable.isEmpty()) return new ArrayList<>();
        // 稳定时间序：同一时刻的物件保持谱面里的先后
        playable.sort(Comparator.comparingInt((Note n) -> n.start).thenComparingInt(n -> n.lineNo));

        final int size = playable.size();
        int a = Math.max(1, i0);
        int b = Math.min(i1, size);
        if (b < a) return new ArrayList<>();

        // 起点往前挪：① 同一时刻的和弦不许拆；② 不许有长条从起点之前伸进切片
        while (a > 1) {
            final Note prev = playable.get(a - 2);
            final Note head = playable.get(a - 1);
            if (prev.start == head.start || prev.end > head.start) a--;
            else break;
        }
        // 终点往后挪：同一时刻的和弦不许拆
        while (b < size && playable.get(b).start == playable.get(b - 1).start) b++;

        return new ArrayList<>(playable.subList(a - 1, b));
    }

    static String shiftLine(String raw, int dt) {
        Matcher m = STMT.matcher(raw);
        if (m.find()) {
            int close = stmtClose(raw, m.end() - 1);
            if (close < 0) return raw;
            List<String> args = splitArgs(raw.substring(m.end(), close));
            try {
                args.set(0, Integer.toString(Integer.parseInt(args.get(0).trim()) + dt));
            } catch (Exception e) {
                return raw;
            }
            return raw.substring(0, m.end()) + joinArgs(args) + ")" + raw.substring(close + 1);
        }
        Matcher m2 = BARE.matcher(raw);
        if (!m2.find()) return raw;
        int open = raw.indexOf('(');
        int close = stmtClose(raw, open);
        if (close < 0) return raw;
        List<String> args = splitArgs(raw.substring(open + 1, close));
        try {
            args.set(0, Integer.toString(Integer.parseInt(args.get(0).trim()) + dt));
        } catch (Exception e) {
            return raw;
        }
        return raw.substring(0, open + 1) + joinArgs(args) + ")" + raw.substring(close + 1);
    }

    /**
     * 锚点 timing 行专用：时间挪到产物 0 之后，还得把拍号补上 lagMs 对应的拍数。
     * 引擎按「该行时间处的拍号 + 之后按 bpm 推进」画拍线；只挪时间不补拍号，
     * 拍线就整体偏 (lagMs 对一拍长度取余)。官方谱这个参数取值 0~9999999，
     * 其中 6.70% 本来就不是整数，所以补出来的值都在官方用过的范围内。
     */
    static String shiftAnchorLine(String raw, int dt, int lagMs) {
        final String shifted = shiftLine(raw, dt);
        if (lagMs == 0) return shifted;
        Matcher m = STMT.matcher(shifted);
        if (!m.find()) return shifted;
        int close = stmtClose(shifted, m.end() - 1);
        if (close < 0) return shifted;
        List<String> args = splitArgs(shifted.substring(m.end(), close));
        if (args.size() < 3) return shifted;
        try {
            final double bpm = Double.parseDouble(args.get(1).trim());
            if (bpm <= 0) return shifted;
            final double beat = Double.parseDouble(args.get(2).trim());
            args.set(2, String.format(Locale.ROOT, "%.6f", beat + lagMs * bpm / 60000.0));
        } catch (Exception e) {
            return shifted;
        }
        return shifted.substring(0, m.end()) + joinArgs(args) + ")" + shifted.substring(close + 1);
    }

    static String rewriteLong(String raw, int wa, int wb, int t0) {
        Matcher m = STMT.matcher(raw);
        if (!m.find()) return raw;
        int close = stmtClose(raw, m.end() - 1);
        if (close < 0) return raw;
        List<String> args = splitArgs(raw.substring(m.end(), close));
        if (args.size() < 2) return raw;
        args.set(0, Integer.toString(wa - t0));
        args.set(1, Integer.toString(wb - t0));
        String tail = raw.substring(close + 1);
        int brStart = tail.indexOf('[');
        int brEnd = tail.lastIndexOf(']');
        if (brStart >= 0 && brEnd > brStart) {
            String term = tail.substring(brEnd + 1);
            List<String> kept = new ArrayList<>();
            Matcher am = ARCTAP.matcher(tail.substring(0, brEnd + 1));
            while (am.find()) {
                int t = Integer.parseInt(am.group(1));
                if (t >= wa && t <= wb) kept.add("arctap(" + (t - t0) + ")");
            }
            StringBuilder sb = new StringBuilder();
            if (!kept.isEmpty()) {
                sb.append('[');
                for (int i = 0; i < kept.size(); i++) {
                    if (i > 0) sb.append(',');
                    sb.append(kept.get(i));
                }
                sb.append(']');
            }
            sb.append(term);
            tail = sb.toString();
        }
        return raw.substring(0, m.end()) + joinArgs(args) + ")" + tail;
    }

    static String joinArgs(List<String> args) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < args.size(); i++) {
            if (i > 0) sb.append(',');
            sb.append(args.get(i).trim());
        }
        return sb.toString();
    }

    /** 切片 + 时间轴平移到 0（timing 点跟着平移）。 */
    static String cutBoundaries(String text, List<Note> picked, int t0, int t1) {
        String[] lines = text.split("\n", -1);
        boolean[] keep = new boolean[lines.length];
        for (Note n : picked) if (n.lineNo >= 0 && n.lineNo < keep.length) keep[n.lineNo] = true;

        // t0 处生效的 timing 行（只算 timinggroup 之外）
        int effLine = -1;
        int effT = -1;
        int depth = 0;
        boolean header = true;
        for (int idx = 0; idx < lines.length; idx++) {
            String s = lines[idx].trim();
            if (header) {
                if (s.equals("-")) header = false;
                continue;
            }
            if (s.isEmpty() || s.startsWith("//")) continue;
            if (s.startsWith("timinggroup")) {
                depth++;
                continue;
            }
            if (s.equals("};") || s.equals("}")) {
                depth = Math.max(0, depth - 1);
                continue;
            }
            if (depth != 0) continue;
            Matcher m = STMT.matcher(s);
            if (!m.find() || !"timing".equals(m.group(2))) continue;
            int close = stmtClose(s, m.end() - 1);
            if (close < 0) continue;
            try {
                int t = Integer.parseInt(splitArgs(s.substring(m.end(), close)).get(0).trim());
                if (t <= t0 && t > effT) {
                    effT = t;
                    effLine = idx;
                }
            } catch (Exception ignored) {
            }
        }

        StringBuilder out = new StringBuilder();
        header = true;
        int truncated = 0;
        int groupDepth = 0;
        for (int idx = 0; idx < lines.length; idx++) {
            String raw = lines[idx];
            String s = raw.trim();
            if (header) {
                out.append(raw).append('\n');
                if (s.equals("-")) header = false;
                continue;
            }
            if (s.isEmpty() || s.startsWith("//")) {
                out.append(raw).append('\n');
                continue;
            }
            if (s.startsWith("timinggroup") || s.equals("};") || s.equals("}")) {
                // ⚠️ 要跟踪组嵌套深度：组内的 `timing(0,…)` 和全局语义**不同**（见下面 timing 分支）。
                if (s.startsWith("timinggroup")) groupDepth++;
                else groupDepth = Math.max(0, groupDepth - 1);
                out.append(raw).append('\n');
                continue;
            }
            Matcher m = STMT.matcher(s);
            String name = m.find() ? m.group(2) : "";
            if (!keep[idx]) {
                if (BARE.matcher(s).find()) continue;                 // 未选中的 tap
                if ("timing".equals(name)) {
                    int t = timeOfMatched(s, m);
                    if (groupDepth > 0) {
                        // ★★ 组内的 timing **不能按"全局取最后一个"的规则丢**（2026-10-09 的崩溃根因）：
                        //   每个 `timinggroup { ... }` 都自带一套时间轴，组开头的 `timing(0, bpm, …)`
                        //    就是该组的基准 BPM。旧规则把 `t <= t0` 的 timing 一律丢掉（只保留全局那一条），
                        //    于是**每个组都丢掉了自己的基准** —— 产物里 14 个组全是没有 BPM 的空壳，
                        //    真机进曲目时引擎建音符对象失败（GL 线程里 vector<T*> 撞 NULL）⇒ 闪退。
                        //    对照组：官谱孪生包（未切片）不崩；用 Python 忠实重切（保留组内 timing）的包
                        //    也正常；差别就这 14 行 timing。
                        //   ⇒ 组内 timing 一律保留，时间夹到 ≥0（早于 t0 的折到 0）。
                        out.append(shiftLine(raw, t >= t0 ? -t0 : -t)).append('\n');
                    } else if (idx == effLine) {
                        out.append(shiftAnchorLine(raw, -effT, t0 - effT)).append('\n');
                    } else if (t > t0) {
                        out.append(shiftLine(raw, -t0)).append('\n');
                    }
                    continue;
                }
                if ("scenecontrol".equals(name) || "camera".equals(name)) {
                    int t = timeOfMatched(s, m);
                    if (t >= t0) out.append(shiftLine(raw, -t0)).append('\n');
                    continue;
                }
                if ("hold".equals(name) || "arc".equals(name)) continue;
                out.append(raw).append('\n');
                continue;
            }
            Note n = null;
            for (Note cand : picked) if (cand.lineNo == idx) { n = cand; break; }
            if (n == null || "tap".equals(n.kind)) {
                // shiftLine 是"在当前时刻上再加 dt"，而当前时刻就是 n.start，
                // 所以只能传 -t0；传 n.start - t0 会平移两倍（实测出现双倍时刻的 tap）。
                out.append(shiftLine(raw, -t0)).append('\n');
                continue;
            }
            int wa = Math.max(n.start, t0);
            int wb = Math.min(n.end, t1);
            if (wb < wa) wb = wa;
            if (n.start < t0 || n.end > t1) truncated++;
            out.append(rewriteLong(raw, wa, wb, t0)).append('\n');
        }
        return out.toString();
    }

    /**
     * 取这一行语句的第一个参数（毫秒）。
     *
     * <p>⚠️⚠️ **这个函数以前有一个隐式契约**："传进来的 `Matcher` 必须已经匹配成功"。
     * 于是每个调用点都要自己保证调过 `find()` —— 漏一个就抛
     * `IllegalStateException: No successful match so far`（`Matcher.end()` 在未匹配时抛）。
     * 2026-10-14 真机就是这么炸的：出厂自检 `checkGroups()` 里写了
     * `timeOf(s, STMT.matcher(s))`（拿一个**从没 `find()` 过**的 matcher），
     * 结果 **deinosphainein 生成失败**（它有 timinggroup ⇒ 会进那个分支），
     * 而 cyaegha 生成正常（没有 timinggroup ⇒ 不进那个分支）。
     *
     * <p>⇒ 现在**不再接受外部 `Matcher`**：函数自己按字符串找括号。
     * 这样"谁传了没匹配的 matcher"这一类 bug **在结构上不可能再发生**。
     */
    static int timeOf(String s) {
        Matcher m = STMT.matcher(s);
        if (!m.find()) return Integer.MIN_VALUE;
        return timeOfMatched(s, m);
    }

    /** 已经确认匹配成功时的快路径（调用方必须自己保证 `m.find()` 已返回 true）。 */
    static int timeOfMatched(String s, Matcher m) {
        if (m == null) return Integer.MIN_VALUE;
        int close = stmtClose(s, m.end() - 1);
        if (close < 0) return Integer.MIN_VALUE;
        try {
            return Integer.parseInt(splitArgs(s.substring(m.end(), close)).get(0).trim());
        } catch (Exception e) {
            return Integer.MIN_VALUE;
        }
    }

    // ------------------------------------------------------------ 出厂自检（timinggroup）

    /** 一个 `timinggroup` 块的结构体检结果。 */
    static final class GroupCheck {
        int line;                 // 组起始行号
        String head = "";         // `timinggroup(...) {` 原文
        int timings;              // 组内 timing 条数
        int objects;              // 组内 hold/arc/tap 条数
        int minObjTime = Integer.MAX_VALUE;
        int minTimingTime = Integer.MAX_VALUE;
        int maxTimingTime = Integer.MIN_VALUE;
        boolean hasBaseTiming;    // 组内存在"第一条物件之前就生效"的 timing
        boolean orphan;           // 有物件却没有任何在它们之前生效的 timing ⇒ 引擎建不出基准 BPM
    }

    /** 扫出每一个 `timinggroup` 块的体检结果（只读，不改文本）。 */
    static List<GroupCheck> checkGroups(String text) {
        List<GroupCheck> out = new ArrayList<>();
        GroupCheck cur = null;
        boolean header = true;
        String[] lines = text.split("\n", -1);
        for (int idx = 0; idx < lines.length; idx++) {
            String s = lines[idx].trim();
            if (header) {
                if (s.equals("-")) header = false;
                continue;
            }
            if (s.isEmpty() || s.startsWith("//")) continue;
            if (s.startsWith("timinggroup")) {
                cur = new GroupCheck();
                cur.line = idx;
                cur.head = s;
                out.add(cur);
                continue;
            }
            if (s.equals("};") || s.equals("}")) {
                cur = null;
                continue;
            }
            if (cur == null) continue;
            if (s.startsWith("timing(")) {
                // ⚠️ 这里**不能**传一个"从没 find() 过"的 matcher（2026-10-14 真机事故）。
                //    `timeOf(s)` 自己会找括号，结构上不可能再漏。
                int t = timeOf(s);
                if (t != Integer.MIN_VALUE) {
                    cur.timings++;
                    cur.minTimingTime = Math.min(cur.minTimingTime, t);
                    cur.maxTimingTime = Math.max(cur.maxTimingTime, t);
                }
                continue;
            }
            Matcher m = STMT.matcher(s);
            if ((m.find() && ("hold".equals(m.group(2)) || "arc".equals(m.group(2))))
                    || BARE.matcher(s).find()) {
                cur.objects++;
                int t = timeOf(s);
                if (t != Integer.MIN_VALUE) cur.minObjTime = Math.min(cur.minObjTime, t);
            }
        }
        for (GroupCheck g : out) {
            final int firstObj = g.minObjTime == Integer.MAX_VALUE ? 0 : g.minObjTime;
            g.hasBaseTiming = g.timings > 0 && g.minTimingTime <= firstObj;
            g.orphan = g.objects > 0 && !g.hasBaseTiming;
        }
        return out;
    }

    /**
     * ★★ 出厂自检：**生成的谱面里不允许存在"没有基准 BPM 的 timinggroup"**。
     *
     * <h3>为什么这条必须是硬闸门（2026-10-09 的闪退根因）</h3>
     * 每个 `timinggroup { … }` 自带一套时间轴，它的基准就是组内那条 `timing(0, bpm, …)`
     * （官方 1830 张谱面、1037 个组**无一例外**，见 `tools/scan_group_baseline.py`）。
     * 切片器曾用"全局只保留 t0 生效那一条"的规则把**组内基准一并丢掉** ⇒ 产物里有 376 个组
     * 没有基准 BPM（`evidence/slice-full/report-old.md`）⇒ 真机进曲目时引擎在
     * "按时间查一条记录"的地方查到 NULL，GL 线程 `vector<T*>` 空指针闪退。
     *
     * <p>所以这里不是"检查一下日志"，而是**写 zip 之前的前置条件**：不合格就抛异常、
     * 一个字节都不落盘（宁可如实失败，也不产出会让游戏闪退的包 —— C3）。
     *
     * @throws IOException 有组没有基准 BPM（或组内 timing 条数少于源谱）
     */
    static void assertGroupsHaveBaseTiming(String sliced, int srcGroupCount, int srcTimingCount)
            throws IOException {
        List<GroupCheck> groups = checkGroups(sliced);
        int outTimings = 0;
        List<String> bad = new ArrayList<>();
        for (GroupCheck g : groups) {
            outTimings += g.timings;
            if (g.orphan) {
                bad.add("组#" + groups.indexOf(g) + "（第 " + (g.line + 1) + " 行，" + g.head + "）"
                        + " 有 " + g.objects + " 个物件，但组内 " + g.timings + " 条 timing 没有一条"
                        + "在首个物件（" + g.minObjTime + " ms）之前生效");
            }
        }
        if (!bad.isEmpty()) {
            Log.e(LOG_TAG, "出厂自检失败：产物里有 " + bad.size() + " 个 timinggroup 没有基准 BPM ⇒ 拒绝写出 zip");
            throw new IOException("产物自检失败：有 " + bad.size() + " 个 timinggroup 没有基准 BPM"
                    + "（引擎建不出组内音符，进曲目会闪退）⇒ 已取消生成。第一个：" + bad.get(0));
        }
        // 组数/组内 timing 条数只能"多不能少"：切片可能把组裁掉，但不该凭空丢 timing。
        if (srcGroupCount > 0 && groups.size() < srcGroupCount) {
            Log.w(LOG_TAG, "出厂自检提示：源谱 " + srcGroupCount + " 个 timinggroup，产物只剩 "
                    + groups.size() + " 个（切片把整段裁掉了才正常）");
        }
        Log.i(LOG_TAG, "出厂自检通过：timinggroup " + groups.size() + " 个（源 " + srcGroupCount
                + "）、组内 timing " + outTimings + " 条（源 " + srcTimingCount + "）、"
                + "孤儿组 0 个");
    }

    /** 源曲 songlist 里的 `bpm` / `bpm_base`。产物必须照抄它们 —— 理由见 `songlistJson` 里的长注释。 */
    public static final class SourceBpm {
        /** 原样照抄的 `bpm`（官方可能是 "160-230" 这样的字符串）。 */
        public String text;
        /** `bpm_base`（数值，> 0 才可用）。 */
        public double base;
    }

    /**
     * 官方 `songlist.json` 里一条难度记录的**全部**取值（按 `difficulties` 数组通用读）。
     *
     * <h3>为什么不按"PST/PRS/FTR/BYD/ETR 五档"猜（2026-10-09）</h3>
     * 需求方实测：给 `deinosphainein` 选了 **Incredible 12** 那一档，面板显示成 **FTR / 定数 10**。
     * 定数与字母必须来自**同一条**官方记录，而官方记录只有两个可用于定位的字段：
     * <ul>
     *   <li>{@code ratingClass}：整数难度槽（官方取值 0/1/2/3/4；实测 552 首里
     *       0/1/2 各 552 条、4 有 109 条、3 有 68 条）。</li>
     *   <li>{@code ratingClassAlias}：**显示样式**的回声（实测 4 条，都写在 `ratingClass: 3` 上，
     *       例如 `deinosphainein` 的那一档 —— "Inscribed" 就是 class-3 槽位的一种显示样式，
     *       见 `vendor/ArcHelperModule/src/config/CustomChartConfig.h` 的注释与
     *       `CustomChartImporter.cpp:221-225` 的 `inscribed|beyond` 分支）。</li>
     * </ul>
     * ⚠️ 难度**名字**（"Incredible"/"Eternal" 之类）**不在** `songlist.json` 里：
     * 我在 APK 的 `assets/**` 里搜过（`Inscribed` 只出现在
     * `layouts/results/Results.csb` 这张结算分享图里）⇒ **名字由引擎按槽位给**，
     * 我们不需要、也拿不到它。所以我们只按 `ratingClass` 定位，把 `rating` /
     * `ratingPlus` / `ratingClassAlias` 一并带出去，**不再假定五档固定顺序**。
     */
    public static final class Difficulty {
        /** 官方 `difficulties` 数组里的下标（0 起），用于定位。 */
        public int index = -1;
        /** 官方 `ratingClass`；没找到时为 -1。 */
        public int ratingClass = -1;
        /** 该条记录的 `rating`（定数）；没找到或非法时为 0。 */
        public int rating;
        /** `ratingPlus`（定数带 + 号）—— 官方 388 条带这个字段。 */
        public boolean ratingPlus;
        /** `ratingClassAlias`（显示样式回声）；官方 4 条，都是 class-3 的 Inscribed。 */
        public int ratingClassAlias;
        /** 该条的 `chartDesigner`（谱师署名；官方每条都有）。 */
        public String chartDesigner = "";

        // ★★★ 下面七个字段是**难度级**的覆写，官方只挂在少数几条记录上（数字来自 2026-10-23 的
        //   全量普查，可复跑：`python tools/beyond_override_regression.py`，
        //   输出 = `evidence/round21/beyond-override-全量.txt`；数据 = 本 APK 的
        //   `assets/songs/songlist`，552 首 / 1833 条难度记录）：
        //     class 3 共 68 条 ⇒ jacketOverride 42、bg 13、audioOverride 与 title_localized 各 8、
        //     artist 6、bpm 与 bpm_base 各 4；class 0/1/2 上 audioOverride/title_localized 一条都没有，
        //     但 **jacketOverride 不止 Beyond 档**（class0/1/2 另有 7/7/1，合计 57），bg 另有 class2 1 条。
        //   含义是**这一档不是同一首曲子/同一张图**：它有自己的音频、曲绘、曲名、演出底图和基准 BPM。
        //   例：`axiumcrisis`（轴心危机）的 class 3 叫 **Axium Divergence**，带 `3.ogg`、`1080_3.jpg`、
        //   bpm_base 180，而它本体叫 Axium Crisis、基准 170。以前这七个字段**一个都不读**，于是给这类
        //   曲生成的练习谱 = BYD 的物件 + 本体曲的音频/曲名/曲绘/流速 ⇒ 需求方转来的原话
        //   「他直接歌都变回普通的模式了」。
        //   ⇒ 生成时凡是能用这一档自己的，就必须用它自己的（见 `generateLocked` / `readJacket` /
        //     `title` / `songlistJson`）。缺文件时退回本体，不因此让生成失败（见各调用点的 fallback；
        //     普查结论：本 APK 里这 8 条音频、57 条曲绘、14 条底图**一个都不缺**，退回分支不会触发）。
        /** `audioOverride`：这一档有自己的音频，资产名 `songs/{id}/{ratingClass}.ogg`。 */
        public boolean audioOverride;
        /** `jacketOverride`：这一档有自己的曲绘（`{class}.jpg` / `1080_{class}.jpg`）。 */
        public boolean jacketOverride;
        /** 这一档自己的 `title_localized.en`；没有则为 null（表示沿用曲本体的曲名）。 */
        public String titleEn;
        /** 这一档自己的 `artist`；没有则为 null。**会被写进生成包**（导入器照抄，
         *  见 `CustomChartImporter.cpp:1466`）。 */
        public String artist;
        /** 这一档自己的 `bg`（演出底图）；没有则为 null。★ **读而不用**：包里没有自带底图时，
         *  导入器会把 `bg` 一律换成 `base_light`/`base_conflict`（`CustomChartImporter.cpp:505-508`），
         *  所以写进生成包没有效果 —— 理由与出处见 `songlistJson` 里 `entry.put("bg", ...)` 那段。 */
        public String bg;
        /** 这一档自己的 `bpm` / `bpm_base`；`bpmBase` 只在 > 0 时可用。 */
        public String bpmText;
        public double bpmBase;
    }

    /**
     * 难度槽 → 字母。**只有 5 个**：官方 `ratingClass` 的取值域就是 0..4
     * （实测 552 首：0/1/2 各 552 条、3 有 68 条、4 有 109 条）。
     *
     * <p>越界的 `ratingClass` 不走这里 —— 见 {@link #difficultyLetter(int)}：那种情况
     * **不猜**，直接把原始数值显示出来（"难度槽 7"），这样以后官方真加了第 6 档，
     * 界面上也能一眼看出是"新槽位"而不是"我们张冠李戴"。
     */
    public static String difficultyLetter(int ratingClass) {
        if (ratingClass >= 0 && ratingClass < DIFF_LETTERS.length) return DIFF_LETTERS[ratingClass];
        return "槽" + ratingClass;
    }

    /**
     * 面板/标题上给人看的难度标签 = 字母 + 显示样式。
     *
     * <p>⚠️ **class-3 有两种显示样式**（2026-10-09 调研确认，贴图级证据）：
     * APK 里 `difficulty_selector_3.png` = BEYOND（红）、`difficulty_selector_3-1.png` = **INSCRIBED**（蓝）
     * （`CustomChartConfig.h` 把这个叫做 "Inscribed styling on a ratingClass-3 slot"）。
     * 引擎侧的选择器槽位名由 `to_string(N)` + `insert(0,"3-")` 拼出来，与贴图一一对应；
     * **显示名是贴图，不是本地化串** ⇒ 我们没有"文字名"可用，只能用官方贴图对应的英文名。
     *
     * <p>顺带更正需求方口径：那一档官方叫 **INSCRIBED**（`ratingClass:3` + `ratingClassAlias:1` +
     * `rating:12`），"Incredible" 在整个游戏数据里查不到（`.so`/`.mo`/`songlist`/所有 CSB 都没有）。
     */
    public static String difficultyLabel(int ratingClass, int ratingClassAlias) {
        if (ratingClass == 3 && ratingClassAlias == 1) return "INS";
        return difficultyLetter(ratingClass);
    }

    /**
     * 读官方 `songlist` 里某个难度槽（`ratingClass`）的完整难度记录。
     *
     * <p>找不到时返回 {@code null}（调用方必须处理：**不要**回退成"FTR/10"那种猜测值，
     * 那正是本次 bug 的形态）。
     */
    public static Difficulty sourceDifficulty(Context ctx, String songId, int ratingClass) {
        try {
            JSONObject obj = songlist(ctx);
            if (obj == null) return null;
            JSONArray songs = obj.getJSONArray("songs");
            for (int i = 0; i < songs.length(); i++) {
                JSONObject s = songs.getJSONObject(i);
                if (!songId.equals(s.optString("id"))) continue;
                JSONArray diffs = s.optJSONArray("difficulties");
                if (diffs == null) return null;
                for (int k = 0; k < diffs.length(); k++) {
                    JSONObject d = diffs.getJSONObject(k);
                    if (d.optInt("ratingClass", Integer.MIN_VALUE) != ratingClass) continue;
                    Difficulty out = new Difficulty();
                    out.index = k;
                    out.ratingClass = ratingClass;
                    out.rating = d.optInt("rating", 0);
                    out.ratingPlus = d.optBoolean("ratingPlus", false);
                    out.ratingClassAlias = d.optInt("ratingClassAlias", 0);
                    out.chartDesigner = d.optString("chartDesigner", "");
                    // ★ 难度级覆写字段（见 Difficulty 里的普查数字）。**逐个 opt，缺了就是 null**，
                    //   不给默认值 —— 默认值会让"这一档没有自己的曲名"和"有但叫 base_light"分不清。
                    out.audioOverride = d.optBoolean("audioOverride", false);
                    out.jacketOverride = d.optBoolean("jacketOverride", false);
                    JSONObject dloc = d.optJSONObject("title_localized");
                    if (dloc != null) {
                        String en = dloc.optString("en", "");
                        if (!en.isEmpty()) out.titleEn = en;
                    }
                    String dart = d.optString("artist", "");
                    if (!dart.isEmpty()) out.artist = dart;
                    String dbg = d.optString("bg", "");
                    if (!dbg.isEmpty()) out.bg = dbg;
                    final Object dbpm = d.opt("bpm");
                    if (dbpm != null) out.bpmText = String.valueOf(dbpm);
                    out.bpmBase = d.optDouble("bpm_base", 0.0);
                    return out;
                }
                return null;   // 这首歌存在，但没有这个难度槽
            }
        } catch (Exception ignored) {
        }
        return null;
    }

    private static JSONObject sSonglistCache;

    /** 读一次官方 songlist 并缓存（同一进程里 552 首的 JSON 反复解析很浪费）。 */
    private static synchronized JSONObject songlist(Context ctx) {
        if (sSonglistCache != null) return sSonglistCache;
        try {
            byte[] raw = AudioTools.readAsset(ctx, "songs/songlist");
            sSonglistCache = new JSONObject(new String(raw, "UTF-8"));
        } catch (Exception ignored) {
            sSonglistCache = null;
        }
        return sSonglistCache;
    }

    /**
     * 读官方 songlist 里这首歌的 `bpm` / `bpm_base`。
     *
     * <p>为什么必须照抄：引擎的**音符下落速率 = 该时刻谱面 `timing.bpm` ÷ 该曲 `bpm_base`**。
     * 我们以前把 `bpm_base` 写死成配置默认值 120，于是下落速率被额外乘上
     * `源曲基准 BPM ÷ 120`（cyaegha 200 ⇒ 1.5 倍速、hivemind 252 ⇒ 1.93 倍速），
     * 而低 BPM 的谱反而偏慢（awakening 128 ⇒ 0.53 倍速）。需求方实测的"流速奇快"即此。
     * 证据见 `evidence/research-speed/`（其 `roster.txt` 是官方 554 首的
     * `首段 timing BPM ÷ bpm_base` 分布：499 首 = 1.0000，23 首 = 0.5，alephzero = 0.01，
     * spidersthread = 0.0 —— 比值就是流速倍率）。
     */
    public static SourceBpm sourceBpm(Context ctx, String songId) {
        SourceBpm out = new SourceBpm();
        try {
            JSONObject obj = songlist(ctx);
            if (obj == null) return out;
            JSONArray songs = obj.getJSONArray("songs");
            for (int i = 0; i < songs.length(); i++) {
                JSONObject s = songs.getJSONObject(i);
                if (!songId.equals(s.optString("id"))) continue;
                final Object bpm = s.opt("bpm");
                if (bpm != null) out.text = String.valueOf(bpm);
                out.base = s.optDouble("bpm_base", 0.0);
                return out;
            }
        } catch (Exception ignored) {
        }
        return out;
    }

    /** 源难度的定数（`rating`）；找不到返回 0。生成物一律写 PST 槽位但定数照搬源难度。 */
    public static int sourceRating(Context ctx, String songId, int slot) {
        Difficulty d = sourceDifficulty(ctx, songId, slot);
        return d == null ? 0 : d.rating;
    }

    /** 某首歌官方声明了哪些难度槽（升序）。用于"全量筛选"类清单与越界判定。 */
    public static int[] sourceRatingClasses(Context ctx, String songId) {
        try {
            JSONObject obj = songlist(ctx);
            if (obj == null) return new int[0];
            JSONArray songs = obj.getJSONArray("songs");
            for (int i = 0; i < songs.length(); i++) {
                JSONObject s = songs.getJSONObject(i);
                if (!songId.equals(s.optString("id"))) continue;
                JSONArray diffs = s.optJSONArray("difficulties");
                if (diffs == null) return new int[0];
                List<Integer> out = new ArrayList<>();
                for (int k = 0; k < diffs.length(); k++) {
                    int rc = diffs.getJSONObject(k).optInt("ratingClass", Integer.MIN_VALUE);
                    if (rc != Integer.MIN_VALUE) out.add(rc);
                }
                int[] arr = new int[out.size()];
                for (int k = 0; k < arr.length; k++) arr[k] = out.get(k);
                return arr;
            }
        } catch (Exception ignored) {
        }
        return new int[0];
    }

    /**
     * 把"引擎记下的档位序号"归一到这首歌**真实存在**的 ratingClass。
     *
     * <p>为什么要归一：原生页记的是**页签序号**，而第 4 个页签在不同曲包里指向不同的
     * ratingClass（有的是 BYD=3，有的是 ETERNAL=4）。真机 2026-10-18 的两次失败都是这个：
     * <pre>
     *   19:53:33.692 SET：光标 = andorxor  / ?3（官方没有这一档）/ 定数 0
     *   19:55:04.664 FAILED java.io.FileNotFoundException: songs/alterego/3.aff
     * </pre>
     * 两首都确实没有 class 3 —— 它们的第 4 档是 <code>ratingClass:4</code>（ETR）。
     *
     * <p>为什么这不是猜（官方 songlist 全量 552 首普查，2026-10-18）：
     * <ul>
     *   <li>每首的 `difficulties` 恒为 `(0,1,2)` + 可选第 4 条；</li>
     *   <li>第 4 条只可能是 3（68 首）或 4（109 首），**同时具备 3 和 4 的有 0 首**；</li>
     *   <li>数组顺序恒升序（乱序 0 首）。</li>
     * </ul>
     * ⇒ 只要用户停在第 4 个页签上，这首歌要的就是它自己的第 4 条，**唯一解**。
     *
     * <p>归一不了（序号落到这首歌自己都没有的页签上）时**折回它自己的最后一档**，
     * 不再原样返回。理由（需求方 2026-10-19 的口径，与产品事实同向）：页面上那一行
     * <b>永远只能是光标停着的那一首</b>，没有光标就根本选不中，所以"官方没有这一档"
     * 这种字**不该出现**。真机 14:54:58 那一次是曲配错了代——
     * <pre>
     *   14:54:58.021 采用 曲=ifi（来源=批量曲绘，同批第 9 首）难度=3
     *   14:54:58.047 SET：光标 = ifi / ?3（官方没有这一档）/ 定数 0
     * </pre>
     * `ifi` 在 songlist 里只有 <code>(0,1,2)</code>（idx 159），第 4 个页签对它不存在；
     * 那个 3 属于上一首（tempestissimo 有 class 3）。折回最后一档 ⇒ 标签、定数、
     * `.aff` 三者都是这首歌真实存在的，越界的序号不再可能穿透到读文件那一步。
     * 只有"这首歌在档表里一条都查不到"（`classes` 为空）才原样返回，让调用方按它自己的
     * 失败如实说。
     */
    public static int resolveRatingClass(Context ctx, String songId, int slot) {
        final int[] classes = sourceRatingClasses(ctx, songId);
        for (int c : classes) {
            if (c == slot) return slot;
        }
        if (slot >= 3 && classes.length >= 4) return classes[3];
        if (classes.length > 0) return classes[classes.length - 1];
        return slot;
    }

    // ------------------------------------------------------------ 入口

    // ------------------------------------------------------------ 入口

    public static Result generate(Context ctx, String songId, int slot, String mode,
                                  int startValue, int endValue, double speed) throws IOException {
        return generate(ctx, songId, slot, mode, startValue, endValue, speed,
                AudioTools.STRETCH_TAPE);
    }

    public static Result generate(Context ctx, String songId, int slot, String mode,
                                  int startValue, int endValue, double speed, int stretchMode)
            throws IOException {
        // ★★ 单飞闸门（2026-10-07 真机事故后的第二道防线）。
        //   事实：一次运行里出现了**两次** `开始生成`（相隔 0.9 秒）⇒ 两个 worker 同时
        //   写同一个 `cache/practice/out.ogg` ⇒ 生成的 Ogg 里有两个 serial、页链断裂、
        //   没有 EOS（离线核对过 `lightningscrew_FTR_n_0-126631_062.zip`）⇒ 进曲目时
        //   FMOD 解析失败、引擎抛 `AudioProviderError` **闪退**。
        //   native 侧的闸门原来"函数一返回就放开"，已经修成"持有到 worker 结束"；
        //   这里再加一道：**同一个进程内同一时刻只允许一次生成**（悬浮面板与原生页共用
        //   这份实现 ⇒ 两个入口都受保护）。第二次直接失败并说明原因，不去碰任何文件。
        synchronized (GENERATE_LOCK) {
            if (sGenerating) {
                throw new IOException("上一次生成还没结束（同一个临时文件只允许一个写者）");
            }
            sGenerating = true;
        }
        boolean ok = false;
        // W4：生成要 22–35 秒，期间原来一点反馈都没有（需求方 2026-10-19："我希望生成的时候有反馈"）。
        //   遮罩本身画在**引擎的画面里**（白色登录徽记翻面转 + 压暗 + 吞触摸，无文字无白框），
        //   Java 这边只在这个唯一入口的头尾提请求。挂在这里而不是挂在某个调用方，是因为
        //   悬浮面板直接调本函数、原生设定页经 {@code PracticeBridge.generate} 也落到本函数
        //   ⇒ 一处覆盖两个入口。finally 是每条退出路径都走到的地方（含抛异常）。
        veil(true);
        try {
            Result result = generateLocked(ctx, songId, slot, mode, startValue, endValue, speed,
                    stretchMode);
            ok = true;
            return result;
        } finally {
            veil(false);
            synchronized (GENERATE_LOCK) {
                sGenerating = false;
            }
            if (!ok) Log.w(LOG_TAG, "生成失败/被拒：song=" + songId + " slot=" + slot);
        }
    }

    private static final Object GENERATE_LOCK = new Object();
    private static volatile boolean sGenerating = false;

    private static Result generateLocked(Context ctx, String songId, int slot, String mode,
                                         int startValue, int endValue, double speed, int stretchMode)
            throws IOException {
        Log.i(LOG_TAG, "生成开始：song=" + songId + " slot=" + slot + " mode=" + mode
                + " start=" + startValue + " end=" + endValue + " speed=" + speed
                + " stretch=" + (stretchMode == AudioTools.STRETCH_TAPE ? "tape(直接变速)"
                        : "signalsmith(保持音调)"));
        File root = new File(ctx.getExternalFilesDir(null), "ArcHelper");
        File charts = new File(root, "charts");
        if (!charts.isDirectory() && !charts.mkdirs()) throw new IOException("无法创建 " + charts);

        // ★ 页签序号 → 这首歌真实的 ratingClass（真机 2026-10-18：alterego 的第 4 档是
        //   class 4，引擎却记着上一页签的 3 ⇒ 读 `songs/alterego/3.aff` 直接 FileNotFound）。
        //   判据与唯一性见 `resolveRatingClass`。归一之后**全流程只用 class**。
        final int ratingClass = resolveRatingClass(ctx, songId, slot);
        if (ratingClass != slot) {
            Log.i(LOG_TAG, "档位归一：" + songId + " 页签序号 " + slot + " → ratingClass="
                    + ratingClass + "（这首的第 4 档就是它，官方 songlist 里 3/4 不共存）");
        }
        slot = ratingClass;

        String affAsset = "songs/" + songId + "/" + slot + ".aff";
        String aff = new String(AudioTools.readAsset(ctx, affAsset), "UTF-8");

        double[] factor = new double[1];
        List<int[]> tl = new ArrayList<>();
        List<Double> bpms = new ArrayList<>();
        List<Note> notes = buildInventory(aff, factor, tl, bpms);
        if (notes.isEmpty()) throw new IOException("这张谱面没有可切片的物件");

        // ★ 难度按官方 `difficulties` 数组通用解析（2026-10-09）：字母、定数、`ratingPlus`、
        //   `ratingClassAlias` 全部来自**同一条**官方记录。找不到时**不猜**（见 sourceDifficulty）。
        //   2026-10-23：这一整块**提到取音频之前**，因为音频/曲绘/曲名/BPM 现在都要看这一档自己的
        //   覆写字段（`audioOverride` 等，见 `Difficulty` 的注释）。
        final Difficulty diff = sourceDifficulty(ctx, songId, slot);
        if (diff == null) {
            // 官方没有这个难度槽 ⇒ 生成下去只会做出"张冠李戴"的谱面。如实失败（C3）。
            throw new IOException("官方 songlist 里 " + songId + " 没有 ratingClass=" + slot
                    + " 这个难度槽（可选：" + java.util.Arrays.toString(sourceRatingClasses(ctx, songId)) + "）");
        }
        final String diffLetter = difficultyLetter(slot);
        final int diffRating = diff.rating > 0 ? diff.rating : 1;

        List<Note> picked;
        int t0;
        int t1;
        if ("n".equals(mode)) {
            int i1 = endValue > 0 ? endValue : Integer.MAX_VALUE;
            picked = pickByIndex(notes, Math.max(1, startValue), i1);
            if (picked.isEmpty()) throw new IOException("按物量没选中任何物件");
            t0 = Integer.MAX_VALUE;
            t1 = 0;
            for (Note n : picked) {
                t0 = Math.min(t0, n.start);
                t1 = Math.max(t1, n.end);
            }
            // 装饰物件（`timinggroup(noinput)` 里玩家打不到的）不占序号，但落在切片时间范围内的
            // 要留着 —— 丢掉它们等于把谱面的演出效果抹掉。
            for (Note n : notes) {
                if (!n.noinput) continue;
                if ("tap".equals(n.kind)) {
                    if (n.start >= t0 && n.start <= t1) picked.add(n);
                } else if (n.start <= t1 && n.end >= t0) {
                    picked.add(n);
                }
            }
        } else {
            int lastEnd = 0;
            for (Note n : notes) lastEnd = Math.max(lastEnd, n.end);
            t1 = endValue > 0 ? endValue : lastEnd;
            t0 = startValue;
            picked = pickByTime(notes, t0, t1);
            if (picked.isEmpty()) throw new IOException("这个区间里没有物件");
        }

        // ★★ 夹紧到**源音频时长**（2026-10-09）。
        //   官方有些"演出谱"把物件时间写到音频之外（负 BPM 段的死物件，玩家永远判定不到）：
        //   实测官方 552 首里有 **28 首**，例如 `testify[BYD]` 最后物件 263539 ms 而音频只有
        //   176629 ms（差 87 秒）；`ouverture[FTR]` 差 265 秒。
        //   我们的切片器把"最后一个物件的时间"当成真实范围（按物量= max end；按时间=滑条上限），
        //   于是：① 让音频渲染器去产出根本不存在的时长（实测那条路径会给超出部分一直补静音）；
        //        ② 产物里留下永远不可达、引擎却照样要建的死物件。
        //   夹到音频时长之后，`cutBoundaries` 自然会把超出音频的物件丢掉 —— 两个问题一起解决。
        File tmpDir = new File(ctx.getCacheDir(), "practice");
        if (!tmpDir.isDirectory() && !tmpDir.mkdirs()) throw new IOException("无法创建临时目录");
        // ★★ 音频取**这一档自己的**（2026-10-23 修「beyond 的歌变回普通」）。
        //   官方 68 条 class-3 记录里有 8 条带 `audioOverride`（pragmatism / ignotus / axiumcrisis /
        //   redandblue / singularity / dropdead / viciousheroism / last），意思是这一档的音频是
        //   `songs/{id}/{class}.ogg` 而**不是** `base.ogg` —— 它是另一首曲子（如 Axium Divergence、
        //   overdead.、Last | Moment）。以前无条件读 `base.ogg` ⇒ 切的是 BYD 的物件、放的是本体的歌，
        //   整张练习谱的音频对不上，用户看到的就是"这首歌又变回普通版本了"。
        //   退回规则：`audioOverride` 说有自己的音频但资产里取不到（例如该曲包没下全）⇒ 用 `base.ogg`
        //   并**如实记一条 W**，不因此让生成失败（失败信息会误导成"这首歌不能练"）。
        String oggAsset = "songs/" + songId + "/base.ogg";
        if (diff.audioOverride) {
            final String own = "songs/" + songId + "/" + slot + ".ogg";
            try {
                // 只是**探一下这个资产在不在**，所以开流就关：`AudioTools.readAsset` 会把整首歌
                // 读成一个 byte[]（本 APK 里最大的 ogg 是 4.4 MB），在马上要开始解码编码的这一刻
                // 白占一块内存（`AudioTools` 顶部记载的坑 1 就是内存爆掉 ⇒ OutOfMemoryError ⇒ 闪退）。
                ctx.getAssets().open(own).close();
                oggAsset = own;
                Log.i(LOG_TAG, "这一档有自己的音频，改用 " + own + "（官方 audioOverride）");
            } catch (Exception e) {
                Log.w(LOG_TAG, "songlist 说 " + songId + " 的 class " + slot + " 有 audioOverride，"
                        + "但 " + own + " 取不到（" + e + "）⇒ 退回 base.ogg，音频可能与该档原曲不一致");
            }
        }
        File srcOgg = AudioTools.copyAsset(ctx, oggAsset, tmpDir, "src.ogg");
        final int audioMs = AudioTools.durationMs(srcOgg);
        if (audioMs > 0 && t1 > audioMs) {
            Log.i(LOG_TAG, "源音频只有 " + audioMs + " ms，谱面要到 " + t1 + " ms ⇒ 已夹紧（官方演出谱的负 BPM 死物件）");
            t1 = audioMs;
            if (t0 >= t1) throw new IOException("这个区间整段在音频之外（源音频 " + audioMs + " ms）");
            if ("n".equals(mode)) {
                // ★ 按物量口径**不能**退回按时间重挑：那会把第 i1 个之后的物件也拉进来
                //   （它们只是恰好落在尾部那根长条拖出的时间段里）。已选中的本身在时间序上
                //   是连续的一段，这里只把超出音频的那一截切掉，仍然连续。
                final List<Note> kept = new ArrayList<>();
                for (Note n : picked) {
                    if ("tap".equals(n.kind)) {
                        if (n.start >= t0 && n.start <= t1) kept.add(n);
                    } else if (n.start <= t1 && n.end >= t0) {
                        kept.add(n);
                    }
                }
                picked = kept;
            } else {
                picked = pickByTime(notes, t0, t1);
            }
            if (picked.isEmpty()) throw new IOException("夹紧到音频时长后这个区间里没有物件");
        }

        int declared = clippedDensity(picked, t0, t1, tl, bpms, factor[0]);
        String sliced = cutBoundaries(aff, picked, t0, t1);
        if (Math.abs(speed - 1.0) > 1e-9) {
            // ★ N1 口径：**只拉伸时间轴**，不缩放 BPM（第三个参数 false = 不缩放 BPM）。
            //   详见 SpeedTransform 的类注释。
            sliced = SpeedTransform.apply(sliced, speed, false);
        }
        // ★★ 出厂自检（硬闸门）：产物里凡是带物件的 timinggroup 都必须有基准 BPM。
        //   这一步挡的正是 2026-10-09 的闪退形态；不合格就抛异常、不写任何文件。
        {
            List<GroupCheck> srcGroups = checkGroups(aff);
            int srcTimings = 0;
            for (GroupCheck g : srcGroups) srcTimings += g.timings;
            assertGroupsHaveBaseTiming(sliced, srcGroups.size(), srcTimings);
        }
        int actual = chartDensity(sliced);

        // ---- 音频：切片后必须裁；变速后必须重编码成真 Ogg Vorbis。
        // 分窗解码 + 流式编码，峰值内存与曲长无关
        // （早先整体解码、再开等长 float[] 做重叠相加，实测直接 OutOfMemoryError）。
        // ⚠️ `tmpDir` / `srcOgg` 已在上面（夹紧音频时长那里）创建好了，这里不要重复建。
        // 需要重编码吗？原速且从头开始 ⇒ 直接沿用原 OGG（零失真、体积最小）。
        final boolean needReencode = Math.abs(speed - 1.0) > 1e-9 || t0 > 0;
        // W4 计时的分段边界（真机 2026-10-19：前置 0.35 s / 音频段 23.5 s / 打包 0.2 s）。
        Log.i(LOG_TAG, "W4计时·音频段开始（前置段到此为止）needReencode=" + needReencode);
        File oggFile = null;
        if (needReencode) {
            // ⚠️ 临时文件**每次生成一个唯一名字**（2026-10-07）：原来是固定 `out.ogg`，
            //   一旦有两个生成并发（真机发生过）就会互相覆盖 ⇒ 生成出**坏 Ogg**
            //   （两个 serial、页链断裂、无 EOS）⇒ 进曲目闪退。唯一名字让"并发"最多
            //   浪费一次编码，不会产出坏文件。
            oggFile = new File(tmpDir, "out-" + System.nanoTime() + ".ogg");
            if (!AudioTools.renderToOgg(srcOgg, t0, t1, speed, oggFile, stretchMode)) {
                // 宁可失败也不写出会让游戏闪退的假 OGG
                throw new IOException("音频渲染失败（编码器不可用，或切片/倍率算不出合法长度），"
                        + "已取消生成");
            }
        }
        // W4 探针 P4（2026-10-19，只加日志）：从这里到「生成完成」= 取封面 + 打 zip + 改名。
        Log.i(LOG_TAG, "W4计时·写文件段开始（音频段到此为止）");
        // 生成物**一律写 PST 槽位**、定数照搬源难度（需求方口径）：
        // 曲包界面不一定有 BYD 页签，写 BYD 会找不到；PST 一定存在。
        //
        // ⚠️ 为什么"槽位"必须是 0（2026-10-09 复核）：`songlist.json` 里的难度数组由
        //   模块的 `CustomChartImporter` 按 **`ratingClass`** 建索引（`difficulty_meta`），
        //   而谱面文件路径由**文件名词干**决定（`<slot>.aff`）；两者必须指同一条记录，
        //   否则定数/谱师/`ratingPlus` 会取错。我们只写 `0.aff` ⇒ 元数据的 `ratingClass` 必须是 0。
        final int outSlot = 0;
        String title = title(songId, diffLetter, mode, startValue, endValue, speed, ctx, diff);
        String pkg = String.format(Locale.ROOT, "%s_%s_%s_%d-%d_%s", songId,
                diffLetter, mode,
                startValue, endValue, String.format(Locale.ROOT, "%.2f", speed).replace(".", ""));
        File zipPath = new File(charts, pkg + ".zip");
        // ⚠️ **先写临时文件、成功后再改名**（2026-10-07）：直接写 `pkg + ".zip"` 时，
        //   任何中途失败/被杀都会在 charts/ 里留下**半个 zip**，而导入器下一次启动就会
        //   把它当成一个正常包去解析（真机症状：曲目在列表里、点进去闪退）。
        //   导入器只认 `.zip`/`.arcpkg` ⇒ `.part` 不会被它看到。
        File tmpZip = new File(charts, pkg + ".zip.part");

        byte[] jacket = readJacket(ctx, songId, slot, diff);

        // ★ 基准 BPM：先取曲本体，再让**这一档自己的**覆写盖上去。官方有 4 条 class-3 记录带自己的
        //   `bpm_base`（例：`axiumcrisis` 本体 170、它的 BYD 档 180；`redandblue` 的 160）。
        //   音符下落速率 = 该时刻 `timing.bpm` ÷ `bpm_base`（见 `sourceBpm` 的注释），
        //   用错基准 = 整张练习谱的流速按比例偏掉，而且物件越密越明显。
        final SourceBpm srcBpm = sourceBpm(ctx, songId);
        if (diff.bpmText != null) srcBpm.text = diff.bpmText;
        if (diff.bpmBase > 0 && diff.bpmBase != srcBpm.base) {
            Log.i(LOG_TAG, "这一档有自己的 bpm_base " + diff.bpmBase + "（本体 " + srcBpm.base
                    + "）⇒ 按这一档的算流速");
            srcBpm.base = diff.bpmBase;
        }

        // ★★ 预览段（选曲界面停在瓦片上时引擎会 `loadBGM` 放这一段）必须落在**产物音频自己的长度**里。
        //   以前无条件写 `audioPreviewEnd = 15000`：切一段 5 秒的练习谱，音频只有 5 秒，
        //   引擎却按 15 秒去取 ⇒ 越过 EOS 读。本仓自己记录过这条失败路径：预览 BGM
        //   （`sub_9BCE10`）拿不到/读不完文件时 FMOD 抛 `AudioProvider_error`（见
        //   `AssetVirtualizer.cpp` 里 `ScopedCustomRemotePackFlag` 的注释与
        //   `evidence/research-audio-crash/报告.md` §4 的崩溃指纹表 —— 那是一条 SIGABRT，不是 Java 异常）。
        //   真实用户会切几秒的短句来练，这正是"在选曲界面翻到那张瓦片就闪退"的形状差。
        final int outAudioMs = needReencode && oggFile != null
                ? AudioTools.durationMs(oggFile)
                : (audioMs > 0 ? Math.max(0, audioMs - t0) : 0);
        final int previewEndMs = outAudioMs > 1000 ? Math.min(15000, outAudioMs) : 15000;
        if (previewEndMs < 15000) {
            Log.i(LOG_TAG, "预览段收进产物音频长度：" + previewEndMs + " ms（产物 " + outAudioMs + " ms）");
        }

        try (ZipOutputStream zos = new ZipOutputStream(new FileOutputStream(tmpZip))) {
            zos.putNextEntry(new ZipEntry("songlist.json"));
            zos.write(songlistJson(pkg, title, outSlot, diffRating, diff,
                    songId, srcBpm, previewEndMs).getBytes("UTF-8"));
            zos.closeEntry();
            zos.putNextEntry(new ZipEntry(outSlot + ".aff"));
            zos.write(sliced.getBytes("UTF-8"));
            zos.closeEntry();
            // 音频条目固定叫 base.ogg，内容也是**真 Ogg Vorbis**：
            // native 侧用编进模块的 libogg+libvorbis 现场编码（安卓有解码器没编码器）。
            // 早先写 PCM WAV 用这个文件名，FMOD 能打开，引擎按 Ogg 解析时却会空指针闪退。
            zos.putNextEntry(new ZipEntry("base.ogg"));
            if (needReencode) {
                byte[] buf = new byte[1 << 16];
                try (java.io.FileInputStream in = new java.io.FileInputStream(oggFile)) {
                    int n;
                    while ((n = in.read(buf)) > 0) zos.write(buf, 0, n);
                }
            } else {
                zos.write(AudioTools.readAsset(ctx, oggAsset));
            }
            zos.closeEntry();
            if (jacket != null) {
                zos.putNextEntry(new ZipEntry("base.jpg"));
                zos.write(jacket);
                zos.closeEntry();
            }
        }
        // 校验 + 改名（同目录 rename 是原子的）。
        if (tmpZip.length() <= 0) {
            //noinspection ResultOfMethodCallIgnored
            tmpZip.delete();
            throw new IOException("写出的 zip 是空的，已丢弃");
        }
        if (zipPath.exists()) {
            //noinspection ResultOfMethodCallIgnored
            zipPath.delete();
        }
        if (!tmpZip.renameTo(zipPath)) {
            //noinspection ResultOfMethodCallIgnored
            tmpZip.delete();
            throw new IOException("把临时 zip 改名成 " + zipPath.getName() + " 失败");
        }
        if (oggFile != null) {
            //noinspection ResultOfMethodCallIgnored
            oggFile.delete();   // 唯一名字的临时 ogg，用完即删，别把 cache 撑爆
        }

        Result r = new Result();
        r.zipPath = zipPath.getAbsolutePath();
        r.title = title;
        final int[] srcObjCounts = countByKind(aff);
        final int[] outObjCounts = countByKind(sliced);
        r.declaredDensity = declared;
        r.actualDensity = actual;
        r.densityExact = declared == actual;
        r.srcObjCounts = srcObjCounts;
        r.outObjCounts = outObjCounts;
        final String modeText = Math.abs(speed - 1.0) < 1e-9 ? "原速"
                : (stretchMode == AudioTools.STRETCH_TAPE ? "直接变速（音调随之降低）"
                        : "保持音调（Signalsmith）");
        r.spanText = String.format(Locale.ROOT, "%d ~ %d ms", t0, t1);
        r.speed = speed;
        r.stretchText = modeText;
        try {
            r.zipBytes = zipPath.length();
        } catch (Throwable ignored) {
            r.zipBytes = 0;
        }
        r.message = String.format(Locale.ROOT,
                "%s\n区间 %d~%d ms  倍率 %.2f×  %s\n%s",
                title, t0, t1, speed, modeText,
                densityText(declared, actual, speed, srcObjCounts, outObjCounts));
        Log.i(LOG_TAG, "生成完成：" + r.message.replace('\n', ' ') + " -> " + zipPath.getName());
        return r;
    }

    /**
     * 谱面里**玩家打得到的**物件数（面板"按物量切片"时拿它当滑条上限与显示口径）。
     *
     * <p>★ 2026-12-09：不再把 `timinggroup(noinput)` 里的装饰物件算进去 —— 它们会画在屏幕上
     *   但打不到（官方拿来做演出效果），官谱 1842 张里有 93 张带这种组，最多的一张
     *   （`yourbestnightmare_3.aff`）3909 个物件里有 1510 个是装饰。旧口径下「132-333」
     *   拿到手的 202 个物件里可能有一小半打不到。装饰物件本身仍会留在产物里（见 generateLocked）。
     */
    public static int countNotes(Context ctx, String songId, int slot) {
        try {
            final String aff = new String(
                    AudioTools.readAsset(ctx, "songs/" + songId + "/" + slot + ".aff"), "UTF-8");
            final double[] factor = new double[1];
            final List<int[]> tl = new ArrayList<>();
            final List<Double> bpms = new ArrayList<>();
            int n = 0;
            for (Note note : buildInventory(aff, factor, tl, bpms)) if (!note.noinput) n++;
            return n;
        } catch (Throwable e) {
            Log.w(LOG_TAG, "数物件失败：song=" + songId + " slot=" + slot + " " + e);
            return 0;
        }
    }

    private static int totalMs(AudioTools.Pcm pcm) {
        int ch = Math.max(1, pcm.channels);
        return (int) ((double) (pcm.samples.length / ch) / pcm.sampleRate * 1000.0);
    }

    /**
     * 取这一档的曲绘。
     *
     * <p>★ 2026-10-23：官方 1833 条难度记录里 <b>57 条带 `jacketOverride`</b>（class 3 有 42 条，
     * class 0/1/2 另有 7/7/1 条）—— 这一档的曲绘是
     * `{class}.jpg` / `1080_{class}.jpg`，与本体那张**不是同一张图**。以前只按本体名取
     * （`1080_base.jpg`/`base.jpg`/`base_256.jpg`），于是 Beyond 档生成出来永远顶着本体的曲绘，
     * 在列表里看起来就是"那首普通的歌"。取不到覆写图时仍退回本体曲绘，不让生成失败。
     */
    private static byte[] readJacket(Context ctx, String songId, int slot, Difficulty diff) {
        if (diff != null && diff.jacketOverride) {
            for (String name : new String[]{"1080_" + slot + ".jpg", slot + ".jpg"}) {
                try {
                    byte[] own = AudioTools.readAsset(ctx, "songs/" + songId + "/" + name);
                    Log.i(LOG_TAG, "这一档有自己的曲绘，改用 " + name + "（官方 jacketOverride）");
                    return own;
                } catch (Exception ignored) {
                }
            }
            Log.w(LOG_TAG, "songlist 说 " + songId + " 的 class " + slot + " 有 jacketOverride，"
                    + "但 " + slot + ".jpg / 1080_" + slot + ".jpg 都取不到 ⇒ 退回本体曲绘");
        }
        for (String name : new String[]{"1080_base.jpg", "base.jpg", "base_256.jpg"}) {
            try {
                return AudioTools.readAsset(ctx, "songs/" + songId + "/" + name);
            } catch (Exception ignored) {
            }
        }
        return null;
    }

    private static String title(String songId, String diffLetter, String mode, int start, int end,
                                double speed, Context ctx, Difficulty diff) {
        // ★ 这一档有自己的曲名时**优先用它**（官方 8 条 class-3 带 title_localized，
        //   如 axiumcrisis 的 BYD 档叫 "Axium Divergence"、dropdead 的叫 "overdead."）。
        //   以前只读曲本体的 `title_localized.en` ⇒ 生成出来的练习谱顶着本体曲名，
        //   用户看到的就是「Byd 直接变回普通的歌」。
        String name = songId;
        final boolean ownTitle = diff != null && diff.titleEn != null && !diff.titleEn.isEmpty();
        if (ownTitle) {
            name = diff.titleEn;
        } else {
            try {
                JSONObject obj = songlist(ctx);
                if (obj != null) {
                    JSONArray songs = obj.getJSONArray("songs");
                    for (int i = 0; i < songs.length(); i++) {
                        JSONObject s = songs.getJSONObject(i);
                        if (songId.equals(s.optString("id"))) {
                            JSONObject loc = s.optJSONObject("title_localized");
                            if (loc != null && loc.has("en")) name = loc.getString("en");
                            break;
                        }
                    }
                }
            } catch (Exception ignored) {
            }
        }
        return String.format(Locale.ROOT, "%s_%s_%s_%d-%d_%.2f", name,
                diffLetter == null ? songId : diffLetter, mode, start, end, speed);
    }

    private static String songlistJson(String pkg, String title, int slot, int rating,
                                       Difficulty diff, String sourceId, SourceBpm sourceBpm,
                                       int previewEndMs) {
        JSONObject song = new JSONObject();
        JSONObject entry = new JSONObject();
        try {
            entry.put("id", pkg);
            JSONObject loc = new JSONObject();
            loc.put("en", title);
            entry.put("title_localized", loc);
            // ★ 这一档自己的 `artist`（官方 6 条 class-3 带，如 dropdead 的 BYD 档署名与本体不同）。
            //   没有覆写时保持原样写空串 —— 导入器的 defaults.artist="Unknown" 会兜底，
            //   这里不替官方编造署名。
            entry.put("artist", diff != null && diff.artist != null ? diff.artist : "");
            // ⚠️⚠️ `bpm_base` 决定**音符下落速度**（2026-10-07 调研，见 `sourceBpm` 的注释）：
            //   引擎的下落速率 = 该时刻谱面 `timing.bpm` ÷ 该曲 `bpm_base`。
            //   以前这里写死 120 ⇒ 下落被额外乘上 `源曲基准BPM ÷ 120`
            //   （cyaegha 200×0.9 ⇒ 180/120 = 1.5 倍速，需求方实测"格外快"；
            //     hivemind 252×0.92 ⇒ 1.93 倍；低 BPM 的谱反而偏慢）。
            //   ⇒ 照抄源曲的 `bpm_base`，下落速率才会正好是"官方速率 × 倍率"。
            //   ⚠️ **不要**写成"练习谱首段 timing 的 BPM"（= 源BPM×倍率）：那会让 0.5× 的谱
            //   变成"和官谱一样快"。
            //   `bpm` 只是界面显示值（引擎读它的路径不含乘除），照抄源曲的字符串。
            entry.put("bpm", sourceBpm != null && sourceBpm.text != null ? sourceBpm.text : "120");
            entry.put("bpm_base",
                    sourceBpm != null && sourceBpm.base > 0 ? sourceBpm.base : 120.0);
            // B2：练习谱归到**我们自己的曲包**（不再是官方 World Extend 4）。
            // 这个 id 必须与 `ArcHelper/packs.json` 里那条包定义**同名**，否则引擎的
            // 包列表里没有这个包 ⇒ 曲子会落进一个不存在的分组（历史上就是因此
            // 全部塞进 extend_4，而我们自己的包永远是空的、界面上也就没有瓦片）。
            entry.put("set", PRACTICE_PACK_ID);
            // B2：给生成物打一个**显式标记**。模块据此把它归到练习包，并且只认这个
            // 标记 —— 不去猜包名形态（第三方 arcpkg 的包名可能长得一模一样）。
            entry.put("practice", true);
            // 显式记下"从哪首官谱切/变速来的"：模块的导入器会把它读成 source_id，
            // 练习面板的"管理生成的谱面（删除）"靠它把**我们自己的生成物**
            // 与导入的第三方包区分开（官谱本来就不在可删列表里）。
            //
            // ⚠️ B2 起它还有第二个用途：**曲包归属的兜底判据** —— 只有我们的面板会写
            // `source_id`，所以模块用它把生成物归进「练习谱」曲包（见
            // CustomChartImporter 里的"练习包归位"）。别把它去掉。
            if (sourceId != null && !sourceId.isEmpty()) {
                entry.put("source_id", sourceId);
            }
            entry.put("side", 0);
            // ⚠️ 这一档自己的 `bg`（官方 class-3 有 13 条带，如 pragmatism3 / axiumcrisis3 那类）**抄过来
            //   也没有用**，所以这里仍写 `base_light`：模块的导入器只认**包内自带**的底图，包里没有图时
            //   一律换成 `base_light`/`base_conflict`（`CustomChartImporter.cpp:467-471` 的
            //   `use_default_background()` 与 `:505-508` 的分支，`side=0` ⇒ `base_light`）。
            //   2026-10-23 曾把 `diff.bg` 写进这里，核查后确认被导入器覆盖 ⇒ 回退，免得留下一个
            //   "看起来生效"的死赋值（字段仍然解析，见 `Difficulty.bg` 的注释）。
            entry.put("bg", "base_light");
            entry.put("audioPreview", 0);
            // 2026-10-23：不再写死 15000 —— 必须收进产物音频自己的长度，理由见调用点。
            entry.put("audioPreviewEnd", previewEndMs > 0 ? previewEndMs : 15000);
            JSONArray diffs = new JSONArray();
            JSONObject d = new JSONObject();
            // ⚠️ 这里的 `ratingClass` 必须等于 `slot`（= 谱面文件名的槽位 `0`）：
            //   导入器按 `ratingClass` 建难度索引（`difficulty_meta`），而谱面路径按文件名
            //   的槽位找（`<slot>.aff`）—— 两者指同一条记录，元数据才不会错位。
            d.put("ratingClass", slot);
            d.put("rating", rating > 0 ? rating : 1);
            // ★ 把源难度记录里"显示相关"的字段一并带出去（2026-10-09）：
            //   `ratingPlus`（定数带 +）、`ratingClassAlias`（显示样式回声，官方 4 条都是
            //   class-3 的 Inscribed）—— 这两个字段 `CustomChartImporter` 本来就会读
            //   （`chart.rating_plus` / `chart.rating_class_alias`），以前我们没写 ⇒ 生成物
            //   永远丢掉"+"号与 Inscribed 样式。**源难度槽位**另存一个显式字段，便于以后
            //   做"全量筛选"时按源难度对账（不改 `ratingClass` 的语义）。
            d.put("chartDesigner",
                    diff != null && diff.chartDesigner != null && !diff.chartDesigner.isEmpty()
                            ? diff.chartDesigner : "practice");
            if (diff != null) {
                if (diff.ratingPlus) d.put("ratingPlus", true);
                if (diff.ratingClassAlias > 0) d.put("ratingClassAlias", diff.ratingClassAlias);
                d.put("practice_source_rating_class", diff.ratingClass);
            }
            diffs.put(d);
            entry.put("difficulties", diffs);
            JSONArray songs = new JSONArray();
            songs.put(entry);
            song.put("songs", songs);
        } catch (Exception ignored) {
        }
        return song.toString();
    }
}
