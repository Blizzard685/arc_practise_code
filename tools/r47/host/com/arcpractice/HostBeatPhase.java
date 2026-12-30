package com.arcpractice;

import java.io.File;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/**
 * A 项（节拍网格相位）全量测量。
 *
 * <p>机制（查于 2026-12-09，`PracticeGenerator.cutBoundaries`）：
 *   · 锚点 = t0 之前最后一条**全局** timing（`effT`），它被 `shiftLine(raw, -effT)` 挪到产物时间 0；
 *   · 物件和 t0 之后的 timing 都按 `-t0` 挪。
 *   · `shiftLine` 只改第一个参数（时间），bpm 与 beat 原样保留。
 *   ⇒ 引擎按锚点画出来的拍线，比音频里真正的拍点**晚** (t0 - effT) 毫秒，整段一致。
 *
 * <p>所以误差上界与切在哪无关：t0 落在某两条 timing 之间时，误差 = t0 - 前一条 timing，
 * 最大就是这两条 timing 的间隔。于是本驱动量「相邻全局 timing 的最大空档」，全量 1842 张。
 *
 * <p>用法：java com.arcpractice.HostBeatPhase &lt;affDir&gt; [要单独点名的谱名前缀…]
 */
public final class HostBeatPhase {

    public static void main(String[] args) throws Exception {
        final PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final File dir = new File(args[0]);
        final List<String> named = new ArrayList<>();
        for (int i = 1; i < args.length; i++) named.add(args[i]);

        final File[] files = dir.listFiles((d, n) -> n.endsWith(".aff"));
        java.util.Arrays.sort(files);

        out.println("谱面\t全局timing条数\t最大空档ms\t该处bpm\t一拍ms\t空档/一拍\t末条timing到曲末ms");
        int total = 0;
        long worstMs = 0;
        String worstName = "";
        double worstRatio = 0;
        String worstRatioName = "";
        int over100 = 0, over500 = 0, over1000 = 0, over5000 = 0;
        for (File f : files) {
            total++;
            final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
            final double[] factor = new double[1];
            final List<int[]> tl = new ArrayList<>();
            final List<Double> bpms = new ArrayList<>();
            final List<PracticeGenerator.Note> notes =
                    PracticeGenerator.buildInventory(aff, factor, tl, bpms);
            if (tl.isEmpty()) continue;
            int maxEnd = 0;
            for (PracticeGenerator.Note n : notes) maxEnd = Math.max(maxEnd, n.end);

            int worst = -1, worstAt = 0;
            double worstBpm = 0;
            for (int i = 0; i + 1 < tl.size(); i++) {
                final int gap = tl.get(i + 1)[0] - tl.get(i)[0];
                if (gap > worst) { worst = gap; worstAt = i; worstBpm = bpms.get(i); }
            }
            final int tail = maxEnd - tl.get(tl.size() - 1)[0];
            if (tail > worst) {
                worst = tail;
                worstAt = tl.size() - 1;
                worstBpm = bpms.get(tl.size() - 1);
            }
            final double beatMs = worstBpm > 0 ? 60000.0 / worstBpm : 0;
            final double ratio = beatMs > 0 ? worst / beatMs : 0;
            if (worst > worstMs) { worstMs = worst; worstName = f.getName(); }
            if (ratio > worstRatio) { worstRatio = ratio; worstRatioName = f.getName(); }
            if (worst > 100) over100++;
            if (worst > 500) over500++;
            if (worst > 1000) over1000++;
            if (worst > 5000) over5000++;

            boolean show = false;
            for (String p : named) if (f.getName().startsWith(p)) show = true;
            if (show) {
                out.println(f.getName() + "\t" + tl.size() + "\t" + worst + "\t"
                        + String.format("%.2f", worstBpm) + "\t"
                        + String.format("%.1f", beatMs) + "\t" + String.format("%.2f", ratio)
                        + "\t" + tail);
            }
        }
        out.println();
        out.println("共 " + total + " 张");
        out.println("最大空档 > 100 ms 的 " + over100 + " 张；> 500 ms 的 " + over500
                + " 张；> 1000 ms 的 " + over1000 + " 张；> 5000 ms 的 " + over5000 + " 张");
        out.println("全量最大空档 = " + worstMs + " ms（" + worstName + "）");
        out.println("全量最大「空档/一拍」= " + String.format("%.2f", worstRatio)
                + " 拍（" + worstRatioName + "）");
    }

    private HostBeatPhase() {}
}
