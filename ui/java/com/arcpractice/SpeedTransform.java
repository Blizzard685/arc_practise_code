package com.arcpractice;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;

/**
 * 变速（慢速谱）：**只拉伸时间轴** —— `t' = t/s`、`beats` 不变、`arctap` 逐个缩放。
 *
 * <h3>为什么不缩放 BPM（需求方口径 N1，2026-10-09）</h3>
 * 需求方原话：「**流速不管多少倍率，都应该保持啊，只是谱面里面键的间隔变了而已**」。
 * 引擎的下落速率 = 该时刻 `timing.bpm` ÷ 该曲 `songlist.json` 的 `bpm_base`（真机四变体实验确认，
 * 见 `交接文档-第七轮.md` §2.1）。若这里把 `bpm' = bpm×s`，变速谱的下落速率就会跟着变成
 * `倍率 × 官谱速率` —— 0.5× 的谱会掉得只有官谱一半快（观感完全变了，练习时找不到手感）。
 * ⇒ **BPM 一律照抄源值**，变速只体现为时间轴被拉长。
 *
 * <h3>为什么停用"时长物量匹配"（fixLength）</h3>
 * `fixLength` 是为"缩 BPM"那套口径服务的：那时 `hold/arc` 的块数会因 BPM 缩放而变，
 * 需要微调毫秒数把块数凑回去。BPM 不再缩放之后，块数判据 `⌈L/I⌉-1` 在 `L→L/s`、`I→I/s`
 * 下**整体不变**（只差 1 ms 的取整），所以每帧去搜 `±4/16/64/256/2048 ms` 既没必要、
 * 又会平白改动谱面时间 ⇒ **删掉**。（`d9_scroll_rate_check.py` 里"产物 BPM / 源谱 BPM == s"
 * 那条口径也随之作废。）
 *
 * 保留的两处处理（都是实测逼出来的，与 BPM 口径无关）：
 *   1) 与 timing 点重合的事件起点改用该 timing 点的缩放值（绑定缩放），
 *      否则 1ms 舍入会把物件挪进上一段 BPM；
 *   2) arctap 必须落在所属 arc 的 `[start, end]` 内 —— 弧尾要能兜住最后一个 arctap。
 */
final class SpeedTransform {

    private SpeedTransform() {}

    static String apply(String text, double s) {
        return apply(text, s, false);
    }

    /**
     * @param scaleBpm 是否把 `timing` 的 BPM 也乘 `s`。
     *                 ⚠️ **只在复现历史产物时用 true**：现行口径必须传 {@code false}（N1）。
     */
    static String apply(String text, double s, boolean scaleBpm) {
        String[] lines = text.split("\n", -1);
        Map<Integer, Integer> snap = buildTimingSnap(text, s);

        StringBuilder out = new StringBuilder();
        boolean header = true;
        for (String raw : lines) {
            String stripped = raw.trim();
            if (header) {
                out.append(raw).append('\n');
                if (stripped.equals("-")) header = false;
                continue;
            }
            if (stripped.isEmpty() || stripped.startsWith("//")
                    || stripped.equals("};") || stripped.equals("}") || stripped.equals("{")) {
                out.append(raw).append('\n');
                continue;
            }
            Matcher m = PracticeGenerator.STMT.matcher(raw);
            boolean bare = false;
            int openIdx;
            String name;
            if (m.find()) {
                name = m.group(2);
                openIdx = m.end() - 1;
            } else {
                Matcher m2 = PracticeGenerator.BARE.matcher(raw);
                if (!m2.find()) {
                    out.append(raw).append('\n');
                    continue;
                }
                name = "";
                bare = true;
                openIdx = m2.end() - 1;
            }
            int close = PracticeGenerator.stmtClose(raw, openIdx);
            if (close < 0) {
                out.append(raw).append('\n');
                continue;
            }
            List<String> args = PracticeGenerator.splitArgs(raw.substring(openIdx + 1, close));
            boolean changed = false;
            if ("timing".equals(name) && args.size() >= 2) {
                int a0 = Integer.parseInt(args.get(0).trim());
                args.set(0, Integer.toString(snap.containsKey(a0) ? snap.get(a0)
                        : (int) Math.round(a0 / s)));
                double bpm = Double.parseDouble(args.get(1).trim());
                // ★ N1：默认**不缩放 BPM**（scaleBpm 只在复现历史产物时为 true）。
                args.set(1, String.format(Locale.ROOT, "%.2f", scaleBpm ? bpm * s : bpm));
                changed = true;
            } else if ("hold".equals(name) || "arc".equals(name)) {
                if (args.size() >= 2 && isInt(args.get(0)) && isInt(args.get(1))) {
                    int a0 = Integer.parseInt(args.get(0).trim());
                    int b0 = Integer.parseInt(args.get(1).trim());
                    int a1 = scaleEventTime(a0, s, snap);
                    int len1 = (int) Math.round((b0 - a0) / s);
                    // ⚠️ 这里**不再**做 fixLength 微调：BPM 不缩放 ⇒ 块数判据整体不变
                    //    （见类注释 §"为什么停用时长物量匹配"）。历史产物要复现时，
                    //    那套逻辑在 git 历史里（commit d6700bc 之前的 SpeedTransform）。
                    args.set(0, Integer.toString(a1));
                    args.set(1, Integer.toString(a1 + len1));
                    changed = true;
                }
            } else if (bare || "camera".equals(name) || "scenecontrol".equals(name)) {
                if (!args.isEmpty() && isInt(args.get(0))) {
                    int t = Integer.parseInt(args.get(0).trim());
                    args.set(0, Integer.toString(scaleEventTime(t, s, snap)));
                    changed = true;
                }
            }
            if (!changed) {
                out.append(raw).append('\n');
                continue;
            }
            String head = raw.substring(0, openIdx + 1);
            String tail = raw.substring(close + 1);
            StringBuilder sb = new StringBuilder(tail.length());
            Matcher am = PracticeGenerator.ARCTAP.matcher(tail);
            int last = 0;
            long maxArctap = Long.MIN_VALUE;
            while (am.find()) {
                sb.append(tail, last, am.start());
                long scaled = Math.round(Integer.parseInt(am.group(1)) / s);
                maxArctap = Math.max(maxArctap, scaled);
                sb.append("arctap(").append(scaled).append(')');
                last = am.end();
            }
            sb.append(tail.substring(last));
            // arctap 必须落在它所属 arc 的 [start, end] 内。
            // 变速会给弧长做四舍五入（`len1 = round((b0-a0)/s)`），而 arctap 是独立四舍五入的，
            // 于是弧尾的 arctap 可能落到终点之外 —— 实测平板生成的谱里出现 6 处
            // （源谱里 0 处）。这类"没有载体的 arctap"在引擎里的行为未定，不冒这个险。
            //
            // ⚠️ 历史坑（A1，2026-10-01 PC 侧实测钉死）：**延长弧尾会改变物量块数**。
            //    当年为了保块数写了一大段"延长/平移二选一"的判据；那些判据只在
            //    "BPM 被缩放"（scaleBpm=true）时才有意义。BPM 不再缩放之后，
            //    延长 `±d` 毫秒不会跨过任何块边界 ⇒ **直接延长到最后一个 arctap 即可**。
            //    仅当最后一个 arctap **严格晚于**弧尾时才需要延长（等于时是恒等操作，
            //    却会把 len+1 写进谱面 —— 那正是 A1 那个"声明 251/实际 252"的来源）。
            if (maxArctap != Long.MIN_VALUE && args.size() >= 2 && isInt(args.get(1))) {
                final long end = Long.parseLong(args.get(1).trim());
                if (maxArctap > end) {
                    args.set(1, Long.toString(maxArctap));
                    extendedArctapCarrier++;
                }
            }
            out.append(head).append(PracticeGenerator.joinArgs(args)).append(')').append(sb);
            out.append('\n');
        }
        return out.toString();
    }

    /** 诊断用：因为"最后一个 arctap 在弧尾之外"而把弧尾延长的次数。 */
    static int extendedArctapCarrier = 0;

    private static boolean isInt(String s) {
        return s.trim().matches("-?\\d+");
    }

    static Map<Integer, Integer> buildTimingSnap(String text, double s) {
        Map<Integer, Integer> snap = new HashMap<>();
        boolean header = true;
        for (String raw : text.split("\n", -1)) {
            String line = raw.trim();
            if (header) {
                if (line.equals("-")) header = false;
                continue;
            }
            if (line.isEmpty() || line.startsWith("//") || line.startsWith("timinggroup")) continue;
            Matcher m = PracticeGenerator.STMT.matcher(line);
            if (!m.find() || !"timing".equals(m.group(2))) continue;
            int close = PracticeGenerator.stmtClose(line, m.end() - 1);
            if (close < 0) continue;
            try {
                int t0 = Integer.parseInt(
                        PracticeGenerator.splitArgs(line.substring(m.end(), close)).get(0).trim());
                snap.put(t0, (int) Math.round(t0 / s));
            } catch (Exception ignored) {
            }
        }
        return snap;
    }

    static int scaleEventTime(int t, double s, Map<Integer, Integer> snap) {
        Integer hit = snap.get(t);
        return hit != null ? hit : (int) Math.round(t / s);
    }

    /** timinggroup 之外的 timing 点（与 Python 侧 build_bpm_timeline 同口径）。 */
    static List<int[]> outerTiming(String text) {
        List<int[]> out = new ArrayList<>();
        boolean header = true;
        int depth = 0;
        for (String raw : text.split("\n", -1)) {
            String line = raw.trim();
            if (header) {
                if (line.equals("-")) header = false;
                continue;
            }
            if (line.isEmpty() || line.startsWith("//")) continue;
            if (line.startsWith("timinggroup")) {
                depth++;
                continue;
            }
            if (line.equals("};") || line.equals("}")) {
                depth = Math.max(0, depth - 1);
                continue;
            }
            if (depth != 0) continue;
            Matcher m = PracticeGenerator.STMT.matcher(line);
            if (!m.find() || !"timing".equals(m.group(2))) continue;
            int close = PracticeGenerator.stmtClose(line, m.end() - 1);
            if (close < 0) continue;
            try {
                List<String> args = PracticeGenerator.splitArgs(line.substring(m.end(), close));
                out.add(new int[]{Integer.parseInt(args.get(0).trim()),
                        (int) Math.round(Double.parseDouble(args.get(1).trim()))});
            } catch (Exception ignored) {
            }
        }
        out.sort((a, b) -> Integer.compare(a[0], b[0]));
        return out;
    }

    static double bpmLookup(List<int[]> tl, int t) {
        if (tl.isEmpty()) return 120.0;
        double bpm = tl.get(0)[1];
        for (int[] e : tl) {
            if (e[0] <= t) bpm = e[1];
            else break;
        }
        return bpm;
    }

    static double bpmLookup(List<double[]> tl, double t) {
        if (tl.isEmpty()) return 120.0;
        double bpm = tl.get(0)[1];
        for (double[] e : tl) {
            if (e[0] <= t) bpm = e[1];
            else break;
        }
        return bpm;
    }

    /**
     * ⚠️ **已停用**（2026-10-09，N1 口径改动）：`fixLength` 只在"BPM 被缩放"时才有意义
     * —— 那时 `hold/arc` 的块数会随 BPM 变，需要微调毫秒数把 ⌈L/I⌉ 凑回去。
     * BPM 不再缩放之后块数判据整体不变（`L→L/s`、`I→I/s`），再微调就是平白改谱面时间。
     *
     * <p>保留函数体是为了「复现历史产物」这条路径（`apply(text, s, true)` 的调用者
     * 需要它做对照）；**现行生成路径不要调用它**。
     *
     * @deprecated 见上：新口径下不再使用。
     */
    @Deprecated
    static int fixLength(int len1, double bpm1, int target, double factor) {
        if (PracticeGenerator.blocks(len1, bpm1, factor) == target) return len1;
        for (int limit : new int[]{4, 16, 64, 256, 2048}) {
            for (int d = 1; d <= limit; d++) {
                for (int cand : new int[]{len1 + d, len1 - d}) {
                    if (cand <= 0) continue;
                    if (PracticeGenerator.blocks(cand, bpm1, factor) == target) return cand;
                }
            }
        }
        return len1;
    }
}
