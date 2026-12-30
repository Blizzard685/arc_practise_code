package com.arcpractice;

import java.io.File;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * A 项（节拍网格相位）产物级核对：把 `cutBoundaries` 的产物拿出来，直接比对
 * 产物与源谱的全局 timing 行，不靠"我觉得 beat 是这个意思"。
 *
 * <p>读法：产物时间 p 对应源时间 t0 + p（音频就是源音频从 t0 开始）。
 *   · 源谱的拍值在 t0 处是 `beatA + (t0 - effT) * bpm / 60000`；
 *   · 产物的拍值在 p=0 处是 `beatA`（锚点被挪到 0，beat 没动）。
 * 两者之差就是拍线相对音频的相位差。
 *
 * <p>用法：java com.arcpractice.HostBeatCheck &lt;aff文件&gt; &lt;i0&gt; &lt;i1&gt;
 */
public final class HostBeatCheck {

    private static final Pattern STMT = Pattern.compile("^(\\s*)([A-Za-z_][A-Za-z0-9_]*)(\\s*)\\(");

    /** 收集全局（timinggroup 之外）的 timing 行：{time, bpm, beat}。 */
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
        // timing(135771,…) 之后）。buildInventory 是按时间排序的，这里必须跟它一致。
        out.sort((a, b) -> Double.compare(a[0], b[0]));
        return out;
    }

    public static void main(String[] args) throws Exception {
        final PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final File f = new File(args[0]);
        final int i0 = Integer.parseInt(args[1]);
        final int i1 = Integer.parseInt(args[2]);

        final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
        final double[] factor = new double[1];
        final List<int[]> tl = new ArrayList<>();
        final List<Double> bpms = new ArrayList<>();
        final List<PracticeGenerator.Note> notes =
                PracticeGenerator.buildInventory(aff, factor, tl, bpms);
        final List<PracticeGenerator.Note> picked = PracticeGenerator.pickByIndex(notes, i0, i1);
        if (picked.isEmpty()) { out.println("没选中物件"); return; }
        int t0 = Integer.MAX_VALUE, t1 = 0;
        for (PracticeGenerator.Note n : picked) { t0 = Math.min(t0, n.start); t1 = Math.max(t1, n.end); }

        final List<double[]> srcT = globalTimings(aff);
        double effT = -1, effBpm = 0, effBeat = 0;
        for (double[] d : srcT) {
            if (d[0] <= t0 && d[0] > effT) { effT = d[0]; effBpm = d[1]; effBeat = d[2]; }
        }

        out.println("== " + f.getName() + " 按物量 " + i0 + ".." + i1 + " ==");
        out.println("  t0=" + t0 + " t1=" + t1 + "；锚点 effT=" + (long) effT
                + "（bpm=" + effBpm + " beat=" + effBeat + "）");
        out.println("  锚点被挪到产物时间 0，而音频在产物时间 0 处其实是源时间 " + t0
                + " ⇒ 锚点该在产物时间 " + (long) (effT - t0) + " ms");

        final String prod = PracticeGenerator.cutBoundaries(aff, picked, t0, t1);
        final List<double[]> prodT = globalTimings(prod);
        out.println("  源谱全局 timing " + srcT.size() + " 条；产物全局 timing " + prodT.size() + " 条");
        out.println("  产物前 3 条：");
        for (int i = 0; i < Math.min(3, prodT.size()); i++) {
            out.println("    timing(" + (long) prodT.get(i)[0] + ", " + prodT.get(i)[1]
                    + ", " + prodT.get(i)[2] + ")");
        }
        out.println("  源谱对应位置（减 t0=" + t0 + "）：");
        for (int i = 0; i < Math.min(3, srcT.size()); i++) {
            out.println("    timing(" + (long) (srcT.get(i)[0] - t0) + ", " + srcT.get(i)[1]
                    + ", " + srcT.get(i)[2] + ")   ← 源时间 " + (long) srcT.get(i)[0]);
        }

        final double beatLen = effBpm > 0 ? 60000.0 / effBpm : 0;
        final double shiftMs = t0 - effT;
        out.println();
        out.println("  拍线相位差 = t0 - effT = " + (long) shiftMs + " ms"
                + (beatLen > 0 ? " = " + String.format("%.3f", shiftMs / beatLen) + " 拍"
                + "（一拍 " + String.format("%.1f", beatLen) + " ms）" : ""));
        if (beatLen > 0) {
            out.println("  折算成 beat 参数要补的量 = " + String.format("%.4f", shiftMs / beatLen)
                    + "（按 beat 以「拍」为单位）");
        }
    }

    private HostBeatCheck() {}
}
