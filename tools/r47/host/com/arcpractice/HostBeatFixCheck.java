package com.arcpractice;

import java.io.File;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * A 项（拍线相位）产物级验证。生产代码 `PracticeGenerator.shiftAnchorLine` 已带修法，
 * 所以这个验证器量的是**生产现状**；「改前」靠把锚点拍号减回去复现，只作对照。
 *
 * <p>1. 调真实的 `PracticeGenerator.cutBoundaries` 拿产物；
 * <p>2. 按「源谱网格、整体减 t0」推出**音频上真正的拍线时刻**（产物坐标系）；
 * <p>3. 按产物自己的全局 timing 推出**产物画出来的拍线时刻** —— 改后（生产现状）；
 * <p>4. 把锚点 timing 行的 `beat` 减回 (t0-effT)*bpm/60000 重算 —— 改前（对照）；
 * <p>5. 顺带核对生产产物锚点行的拍号是否等于 `源 beat + (t0-effT)*bpm/60000`。
 *
 * <p>拍线时刻定义：某小节 (t_i, bpm_i, beat_i) 覆盖 [t_i, t_{i+1})，
 * 拍值 beat(p) = beat_i + (p - t_i)*bpm_i/60000；整数拍值 k 落在 p = t_i + (k-beat_i)*60000/bpm_i。
 * bpm<=0 的小节不产生拍线（官方谱里有 1234 个这种停表小节）。
 *
 * <p>用法：
 * <pre>
 *   java com.arcpractice.HostBeatFixCheck &lt;aff文件&gt; &lt;i0&gt; &lt;i1&gt;      单张，打印明细
 *   java com.arcpractice.HostBeatFixCheck &lt;aff目录&gt; &lt;i0&gt; &lt;i1&gt;      全目录，打印汇总
 * </pre>
 */
public final class HostBeatFixCheck {

    private static final Pattern STMT = Pattern.compile("^(\\s*)([A-Za-z_][A-Za-z0-9_]*)(\\s*)\\(");

    private static List<double[]> globalTimings(String text) {
        final List<double[]> out = new ArrayList<>();
        int depth = 0;
        boolean header = true;
        for (String raw : text.split("\n", -1)) {
            final String s = raw.trim();
            if (header) {
                if (s.equals("-")) header = false;
                continue;
            }
            if (s.isEmpty() || s.startsWith("//")) continue;
            if (s.startsWith("timinggroup")) { depth++; continue; }
            if (s.equals("};") || s.equals("}")) { depth = Math.max(0, depth - 1); continue; }
            if (depth != 0) continue;
            final Matcher m = STMT.matcher(s);
            if (!m.find() || !"timing".equals(m.group(2))) continue;
            final int close = s.indexOf(')', m.end());
            if (close < 0) continue;
            final String[] a = s.substring(m.end(), close).split(",");
            try {
                out.add(new double[]{
                        Double.parseDouble(a[0].trim()),
                        Double.parseDouble(a[1].trim()),
                        a.length > 2 ? Double.parseDouble(a[2].trim()) : 0.0});
            } catch (Exception ignored) {
            }
        }
        // 官方谱里有时间乱序的 timing 行（last_1 第 29 行 timing(10800,…) 排在
        // timing(135771,…) 之后）。buildInventory 是按时间排序的，这里必须跟它一致，
        // 否则小节边界算错，量出来的偏移是假的。
        out.sort((a, b) -> Double.compare(a[0], b[0]));
        return out;
    }

    private static List<Double> beatLines(List<double[]> timings, double lo, double hi) {
        final List<Double> out = new ArrayList<>();
        for (int i = 0; i < timings.size(); i++) {
            final double t = timings.get(i)[0], bpm = timings.get(i)[1], beat = timings.get(i)[2];
            if (bpm <= 0) continue;
            final double secLo = Math.max(lo, t);
            final double secHi = (i + 1 < timings.size()) ? Math.min(hi, timings.get(i + 1)[0]) : hi;
            if (secHi < secLo) continue;
            final double len = 60000.0 / bpm;
            final double kLo = Math.ceil(beat + (secLo - t) * bpm / 60000.0);
            final double kHi = Math.floor(beat + (secHi - t) * bpm / 60000.0);
            for (double k = kLo; k <= kHi; k++) out.add(t + (k - beat) * len);
        }
        Collections.sort(out);
        return out;
    }

    /**
     * 每个源拍线到最近产物拍线的距离，返回 {条数, 平均, 最大, 最差源线, 最差产物线}。
     */
    private static double[] compare(List<Double> src, List<Double> prod) {
        double worst = 0, sum = 0, worstSrc = Double.NaN, worstProd = Double.NaN;
        int n = 0;
        for (double s : src) {
            double best = Double.MAX_VALUE, bestP = Double.NaN;
            for (double p : prod) {
                final double d = Math.abs(s - p);
                if (d < best) { best = d; bestP = p; }
            }
            if (best == Double.MAX_VALUE) continue;
            if (best > worst) { worst = best; worstSrc = s; worstProd = bestP; }
            sum += best;
            n++;
        }
        return new double[]{n, n > 0 ? sum / n : 0, worst, worstSrc, worstProd};
    }

    /** 覆盖 p 的小节的拍值：beat_i + (p - t_i) * bpm_i / 60000。 */
    private static double beatAt(List<double[]> timings, double p) {
        int idx = -1;
        for (int i = 0; i < timings.size(); i++) {
            if (timings.get(i)[0] <= p) idx = i;
            else break;
        }
        if (idx < 0) return Double.NaN;
        final double[] d = timings.get(idx);
        return d[2] + (p - d[0]) * d[1] / 60000.0;
    }

    /** 覆盖 p 的小节的一拍多长；bpm<=0 的停表小节返回 -1（那里不产生拍线）。 */
    private static double localBeatLen(List<double[]> timings, double p) {
        int idx = -1;
        for (int i = 0; i < timings.size(); i++) {
            if (timings.get(i)[0] <= p) idx = i;
            else break;
        }
        if (idx < 0) return -1;
        final double bpm = timings.get(idx)[1];
        return bpm > 0 ? 60000.0 / bpm : -1;
    }

    /**
     * 连续相位比对：在每条源拍线处直接比较两边的拍值，返回 {最大相位差(拍), 最大相位差(ms), 最差处}。
     * 这个量不依赖「线集合怎么算归属」，所以不会把边界舍入误判成错位。
     */
    private static double[] phaseCompare(List<Double> srcLines, List<double[]> srcShift,
                                         List<double[]> prodT) {
        double worstBeats = 0, worstMs = 0, worstAt = Double.NaN;
        for (double p : srcLines) {
            final double bs = beatAt(srcShift, p);
            final double bp = beatAt(prodT, p);
            if (Double.isNaN(bs) || Double.isNaN(bp)) continue;
            final double len = localBeatLen(srcShift, p);
            if (len <= 0) continue;
            final double d = bs - bp;
            final double frac = Math.abs(d - Math.rint(d));
            final double ms = frac * len;
            if (ms > worstMs) { worstMs = ms; worstBeats = frac; worstAt = p; }
        }
        return new double[]{worstBeats, worstMs, worstAt};
    }

    /**
     * 最差那条源拍线是否压在某个「边界」上 —— 区间首末，或任一全局 timing 行的时间。
     * 压在边界上的线，两边网格对它的归属由浮点/舍入决定（源里算在区间内、产物里算在
     * 区间外就会整拍跳开），这不是相位错位；判据必须把内部小节边界也算进去。
     */
    private static boolean onAnyEdge(double p, List<double[]> srcShift,
                                     List<double[]> prodT, double span) {
        if (Double.isNaN(p)) return false;
        if (p <= 1e-6 || p >= span - 1e-6) return true;
        for (double[] d : srcShift) if (Math.abs(d[0] - p) < 1e-6) return true;
        for (double[] d : prodT) if (Math.abs(d[0] - p) < 1e-6) return true;
        return false;
    }

    private static final class Row {
        String name;
        int t0, t1;
        double effT, effBpm, effBeat, addBeats, expectBeat, gotBeat;
        boolean patched;
        int srcLines, prodBefore, prodAfter;
        double beforeAvg, beforeMax, afterAvg, afterMax;
        double afterWorstSrc, afterWorstProd;
        boolean afterWorstOnEdge;
        double phaseBeforeBeats, phaseBeforeMs, phaseAfterBeats, phaseAfterMs, phaseAfterAt;
        double srcFirst, srcLast, prodFirst, prodLast;
        String skip;
    }

    private static Row runOne(File f, int i0, int i1) throws Exception {
        final Row r = new Row();
        r.name = f.getName();
        final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
        final double[] factor = new double[1];
        final List<int[]> tl = new ArrayList<>();
        final List<Double> bpms = new ArrayList<>();
        final List<PracticeGenerator.Note> notes =
                PracticeGenerator.buildInventory(aff, factor, tl, bpms);
        final List<PracticeGenerator.Note> picked = PracticeGenerator.pickByIndex(notes, i0, i1);
        if (picked.isEmpty()) { r.skip = "没选中物件"; return r; }
        int t0 = Integer.MAX_VALUE, t1 = 0;
        for (PracticeGenerator.Note n : picked) { t0 = Math.min(t0, n.start); t1 = Math.max(t1, n.end); }
        r.t0 = t0;
        r.t1 = t1;
        final double span = t1 - t0;

        final List<double[]> srcT = globalTimings(aff);
        double effT = -1, effBpm = 0, effBeat = 0;
        for (double[] d : srcT) {
            if (d[0] <= t0 && d[0] > effT) { effT = d[0]; effBpm = d[1]; effBeat = d[2]; }
        }
        r.effT = effT;
        r.effBpm = effBpm;
        r.effBeat = effBeat;
        if (effBpm <= 0) { r.skip = "锚点小节 bpm<=0，这一刀不产生拍线"; return r; }

        final List<double[]> srcShift = new ArrayList<>();
        for (double[] d : srcT) srcShift.add(new double[]{d[0] - t0, d[1], d[2]});
        final List<Double> srcLines = beatLines(srcShift, 0, span);

        final String prod = PracticeGenerator.cutBoundaries(aff, picked, t0, t1);
        final List<double[]> prodT = globalTimings(prod);
        // 生产现状：cutBoundaries 已经把锚点拍号补上了
        final List<Double> prodLinesAfter = beatLines(prodT, 0, span);

        r.addBeats = (t0 - effT) * effBpm / 60000.0;
        r.expectBeat = effBeat + r.addBeats;
        // 复现修法之前：把锚点行的拍号减回去
        final List<double[]> prodOld = new ArrayList<>();
        for (double[] d : prodT) {
            if (!r.patched && Math.abs(d[0]) < 0.5 && Math.abs(d[1] - effBpm) < 1e-9) {
                r.gotBeat = d[2];
                prodOld.add(new double[]{d[0], d[1], d[2] - r.addBeats});
                r.patched = true;
            } else {
                prodOld.add(d);
            }
        }
        final List<Double> prodLinesBefore = beatLines(prodOld, 0, span);

        r.srcLines = srcLines.size();
        r.prodBefore = prodLinesBefore.size();
        r.prodAfter = prodLinesAfter.size();
        final double[] b = compare(srcLines, prodLinesBefore);
        final double[] a = compare(srcLines, prodLinesAfter);
        r.beforeAvg = b[1];
        r.beforeMax = b[2];
        r.afterAvg = a[1];
        r.afterMax = a[2];
        r.afterWorstSrc = a[3];
        r.afterWorstProd = a[4];
        r.afterWorstOnEdge = onAnyEdge(a[3], srcShift, prodT, span);
        final double[] pb = phaseCompare(srcLines, srcShift, prodOld);
        final double[] pa = phaseCompare(srcLines, srcShift, prodT);
        r.phaseBeforeBeats = pb[0];
        r.phaseBeforeMs = pb[1];
        r.phaseAfterBeats = pa[0];
        r.phaseAfterMs = pa[1];
        r.phaseAfterAt = pa[2];
        r.srcFirst = srcLines.isEmpty() ? Double.NaN : srcLines.get(0);
        r.srcLast = srcLines.isEmpty() ? Double.NaN : srcLines.get(srcLines.size() - 1);
        r.prodFirst = prodLinesAfter.isEmpty() ? Double.NaN : prodLinesAfter.get(0);
        r.prodLast = prodLinesAfter.isEmpty() ? Double.NaN
                : prodLinesAfter.get(prodLinesAfter.size() - 1);
        return r;
    }

    public static void main(String[] args) throws Exception {
        final PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final File target = new File(args[0]);
        final int i0 = Integer.parseInt(args[1]);
        final int i1 = Integer.parseInt(args[2]);

        if (target.isFile()) {
            final Row r = runOne(target, i0, i1);
            if (r.skip != null) { out.println(r.name + "：" + r.skip); return; }
            out.println("== " + r.name + " 按物量 " + i0 + ".." + i1 + " ==");
            out.println("  t0=" + r.t0 + " t1=" + r.t1 + " 产物时长 " + (r.t1 - r.t0) + " ms");
            out.println("  锚点 effT=" + (long) r.effT + " bpm=" + r.effBpm + " beat=" + r.effBeat
                    + " ⇒ 补 " + String.format("%.4f", r.addBeats) + " 拍"
                    + "（一拍 " + String.format("%.1f", 60000.0 / r.effBpm) + " ms）");
            out.println("  源谱拍线 " + r.srcLines + " 条；产物拍线 改前 " + r.prodBefore
                    + " 条 / 改后 " + r.prodAfter + " 条"
                    + (r.patched ? "" : "   ★★ 没找到锚点行，改后=改前"));
            out.printf("  产物锚点拍号：实出 %.4f，期望 %.4f（源 %.4f + 补 %.4f）%s%n",
                    r.gotBeat, r.expectBeat, r.effBeat, r.addBeats,
                    Math.abs(r.gotBeat - r.expectBeat) < 1e-3 ? "" : "   ★★ 不符");
            out.printf("  改前：源拍线到最近产物拍线  平均 %.2f ms  最大 %.2f ms%n", r.beforeAvg, r.beforeMax);
            out.printf("  改后：源拍线到最近产物拍线  平均 %.2f ms  最大 %.2f ms%n", r.afterAvg, r.afterMax);
            out.printf("  改前 拍值相位差（连续量，不受边界归属影响）：最大 %.6f 拍 = %.4f ms%n",
                    r.phaseBeforeBeats, r.phaseBeforeMs);
            out.printf("  改后 拍值相位差（连续量，不受边界归属影响）：最大 %.6f 拍 = %.4f ms%s%n",
                    r.phaseAfterBeats, r.phaseAfterMs,
                    r.phaseAfterMs > 1.0 ? "   ★★ 仍有错位" : "");
            if (r.afterMax > 1.0) {
                out.printf("  改后最差那一对：源拍线 %.3f ms，最近的产物拍线 %.3f ms%s%n",
                        r.afterWorstSrc, r.afterWorstProd,
                        r.afterWorstOnEdge ? "   ← 压在区间首末或某条 timing 行上" : "   ← 不在任何边界上");
                out.printf("  产物时长 %.0f ms；源拍线 %.3f..%.3f；产物拍线 %.3f..%.3f%n",
                        (double) (r.t1 - r.t0), r.srcFirst, r.srcLast, r.prodFirst, r.prodLast);
            }
            return;
        }

        final File[] files = target.listFiles((d, n) -> n.endsWith(".aff"));
        if (files == null || files.length == 0) { out.println("目录里没有 .aff"); return; }
        Arrays.sort(files);

        int done = 0, skipped = 0, notPatched = 0, beatMismatch = 0;
        int beforeVisible = 0, afterVisible = 0, afterEdge = 0, afterReal = 0;
        int phaseBeforeVisible = 0, phaseAfterVisible = 0;
        double phaseBeforeWorst = 0, phaseAfterWorst = 0;
        final List<String> phaseAfterBad = new ArrayList<>();
        double beforeWorst = 0, afterWorst = 0;
        final List<Double> beforeMaxList = new ArrayList<>();
        final List<Double> afterMaxList = new ArrayList<>();
        final List<String> notPatchedNames = new ArrayList<>();
        final List<String> afterBad = new ArrayList<>();
        final List<String> mismatchNames = new ArrayList<>();
        for (File f : files) {
            final Row r = runOne(f, i0, i1);
            if (r.skip != null) { skipped++; continue; }
            done++;
            if (!r.patched) { notPatched++; notPatchedNames.add(r.name); }
            if (r.patched && Math.abs(r.gotBeat - r.expectBeat) >= 1e-3) {
                beatMismatch++;
                mismatchNames.add(r.name + "(实出 " + String.format("%.4f", r.gotBeat)
                        + " 期望 " + String.format("%.4f", r.expectBeat) + ")");
            }
            beforeMaxList.add(r.beforeMax);
            afterMaxList.add(r.afterMax);
            if (r.beforeMax > 1.0) beforeVisible++;
            if (r.afterMax > 1.0) {
                afterVisible++;
                if (r.afterWorstOnEdge) {
                    afterEdge++;
                } else {
                    afterReal++;
                    afterBad.add(r.name + "(" + String.format("%.2f", r.afterMax) + "ms, t0="
                            + r.t0 + ", effT=" + (long) r.effT + ", bpm=" + r.effBpm
                            + ", 补" + String.format("%.4f", r.addBeats) + "拍"
                            + ", 最差源线 " + String.format("%.3f", r.afterWorstSrc) + "ms)");
                }
            }
            beforeWorst = Math.max(beforeWorst, r.beforeMax);
            afterWorst = Math.max(afterWorst, r.afterMax);
            phaseBeforeWorst = Math.max(phaseBeforeWorst, r.phaseBeforeMs);
            phaseAfterWorst = Math.max(phaseAfterWorst, r.phaseAfterMs);
            if (r.phaseBeforeMs > 1.0) phaseBeforeVisible++;
            if (r.phaseAfterMs > 1.0) {
                phaseAfterVisible++;
                phaseAfterBad.add(r.name + "(" + String.format("%.4f", r.phaseAfterMs)
                        + "ms, 差 " + String.format("%.6f", r.phaseAfterBeats) + " 拍, 在 "
                        + String.format("%.3f", r.phaseAfterAt) + "ms, bpm=" + r.effBpm + ")");
            }
        }
        Collections.sort(beforeMaxList);
        Collections.sort(afterMaxList);

        out.println("按物量 " + i0 + ".." + i1 + " 扫 " + files.length + " 张谱；"
                + "算出结果的 " + done + " 张，跳过 " + skipped + " 张");
        out.println("锚点行没找到（改后=改前）的 " + notPatched + " 张"
                + (notPatchedNames.isEmpty() ? "" : "：" + String.join(", ", notPatchedNames)));
        out.println("产物锚点拍号与期望不符的 " + beatMismatch + " 张"
                + (mismatchNames.isEmpty() ? "" : "：" + String.join(", ", mismatchNames)));
        out.println();
        out.println("改前 每张谱「源拍线到最近产物拍线的最大距离」：");
        out.printf("  最小 %.2f ms；中位 %.2f ms；最大 %.2f ms%n",
                beforeMaxList.isEmpty() ? 0 : beforeMaxList.get(0),
                beforeMaxList.isEmpty() ? 0 : beforeMaxList.get(beforeMaxList.size() / 2),
                beforeWorst);
        out.printf("  最大距离 > 1 ms 的有 %d 张（%.1f%%）%n",
                beforeVisible, done > 0 ? 100.0 * beforeVisible / done : 0);
        out.println("改后 同一个量：");
        out.printf("  最小 %.2f ms；中位 %.2f ms；最大 %.2f ms%n",
                afterMaxList.isEmpty() ? 0 : afterMaxList.get(0),
                afterMaxList.isEmpty() ? 0 : afterMaxList.get(afterMaxList.size() / 2),
                afterWorst);
        out.printf("  最大距离 > 1 ms 的有 %d 张（%.1f%%）%n",
                afterVisible, done > 0 ? 100.0 * afterVisible / done : 0);
        out.println("    其中最差那条源拍线压在边界上（区间首末或某条 timing 行；两边归属由舍入决定，不是错位）："
                + afterEdge + " 张");
        out.println("    不在边界上（真错位）：" + afterReal + " 张");
        for (String s : afterBad) out.println("      " + s);
        out.println();
        out.println("拍值相位差（连续量，不受边界归属影响；每条源拍线处比较两边的拍值）：");
        out.printf("  改前：最大 %.4f ms；> 1 ms 的有 %d 张（%.1f%%）%n",
                phaseBeforeWorst, phaseBeforeVisible,
                done > 0 ? 100.0 * phaseBeforeVisible / done : 0);
        out.printf("  改后：最大 %.4f ms；> 1 ms 的有 %d 张（%.1f%%）%n",
                phaseAfterWorst, phaseAfterVisible,
                done > 0 ? 100.0 * phaseAfterVisible / done : 0);
        for (String s : phaseAfterBad) out.println("      " + s);
    }

    private HostBeatFixCheck() {}
}
