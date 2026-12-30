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
 * A 项修法的前置核对：全局 timing 第 3 个参数 `beat` 到底以什么为单位。
 *
 * <p>判据：相邻两条全局 timing（t1,bpm1,beat1）、（t2,bpm2,beat2）之间，
 * 若 beat 的单位是「拍」，则 (beat2 - beat1) 应当约等于 (t2 - t1) * bpm1 / 60000，
 * 比值 ≈ 1。实测比值分布就知道单位，还能顺带看出官方谱自己有没有写歪。
 *
 * <p>只统计 bpm1 > 0 的相邻对（bpm<=0 的停表小节 beat 不该按比例走）。
 *
 * <p>用法：java com.arcpractice.HostBeatUnits &lt;aff目录&gt;
 */
public final class HostBeatUnits {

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
        // timing(135771,…) 之后）。buildInventory 是按时间排序的，这里必须跟它一致。
        out.sort((a, b) -> Double.compare(a[0], b[0]));
        return out;
    }

    private static double quantile(List<Double> sorted, double q) {
        if (sorted.isEmpty()) return Double.NaN;
        final double pos = q * (sorted.size() - 1);
        final int lo = (int) Math.floor(pos);
        final int hi = Math.min(sorted.size() - 1, lo + 1);
        return sorted.get(lo) + (sorted.get(hi) - sorted.get(lo)) * (pos - lo);
    }

    public static void main(String[] args) throws Exception {
        final PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final File dir = new File(args[0]);
        final File[] files = dir.listFiles((d, n) -> n.endsWith(".aff"));
        if (files == null || files.length == 0) { out.println("目录里没有 .aff"); return; }
        Arrays.sort(files);

        final List<Double> ratios = new ArrayList<>();
        int pairs = 0, noThirdArg = 0, skippedNonPos = 0;
        double beatMin = Double.MAX_VALUE, beatMax = -Double.MAX_VALUE;
        int fracBeat = 0, beatSeen = 0;
        for (File f : files) {
            final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
            final List<double[]> t = globalTimings(aff);
            for (double[] d : t) {
                beatSeen++;
                beatMin = Math.min(beatMin, d[2]);
                beatMax = Math.max(beatMax, d[2]);
                if (Math.abs(d[2] - Math.rint(d[2])) > 1e-9) fracBeat++;
            }
            for (int i = 0; i + 1 < t.size(); i++) {
                final double bpm = t.get(i)[1];
                if (bpm <= 0) { skippedNonPos++; continue; }
                final double dt = t.get(i + 1)[0] - t.get(i)[0];
                if (dt <= 0) continue;
                final double expectedBeats = dt * bpm / 60000.0;
                if (expectedBeats <= 0) continue;
                pairs++;
                ratios.add((t.get(i + 1)[2] - t.get(i)[2]) / expectedBeats);
            }
        }
        Collections.sort(ratios);

        out.println("相邻全局 timing 对（bpm>0、间隔>0）：" + pairs + " 对；"
                + "因 bpm<=0 跳过 " + skippedNonPos + " 对");
        if (ratios.isEmpty()) { out.println("没有可统计的对"); return; }
        out.println("比值 = (beat2 - beat1) / ((t2 - t1) * bpm1 / 60000) 的分位数（≈1 即单位是「拍」）：");
        out.printf("  最小   %9.4f%n", ratios.get(0));
        out.printf("  5%%     %9.4f%n", quantile(ratios, 0.05));
        out.printf("  25%%    %9.4f%n", quantile(ratios, 0.25));
        out.printf("  中位   %9.4f%n", quantile(ratios, 0.50));
        out.printf("  75%%    %9.4f%n", quantile(ratios, 0.75));
        out.printf("  95%%    %9.4f%n", quantile(ratios, 0.95));
        out.printf("  最大   %9.4f%n", ratios.get(ratios.size() - 1));
        int near1 = 0, near2 = 0, near4 = 0, nearHalf = 0;
        for (double r : ratios) {
            if (Math.abs(r - 1.0) < 0.02) near1++;
            if (Math.abs(r - 2.0) < 0.02) near2++;
            if (Math.abs(r - 4.0) < 0.02) near4++;
            if (Math.abs(r - 0.5) < 0.02) nearHalf++;
        }
        out.println();
        out.printf("  落在 1.00±0.02 的 %d 对（%.1f%%）%n", near1, 100.0 * near1 / ratios.size());
        out.printf("  落在 2.00±0.02 的 %d 对；4.00±0.02 的 %d 对；0.50±0.02 的 %d 对%n",
                near2, near4, nearHalf);
        out.println("（缺第 3 个参数的 timing 行：" + noThirdArg + "）");
        out.println();
        out.println("官方谱全局 timing 的 `beat` 参数取值范围（" + beatSeen + " 行）：");
        out.printf("  最小 %.4f，最大 %.4f；非整数的 %d 行（%.2f%%）%n",
                beatMin, beatMax, fracBeat, beatSeen > 0 ? 100.0 * fracBeat / beatSeen : 0);
    }

    private HostBeatUnits() {}
}
