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
 * A 项配套统计：一拍多长。
 *
 * <p>拍线相位差的可见量 = (t0 - effT) mod 一拍，也就是 t0 对一拍长度取余。
 * 切点位置对一拍长度基本均匀 ⇒ 期望值半拍、最坏整拍。
 * 所以要知道它折成毫秒有多大，就得先知道 1842 张谱的一拍长度分布。
 *
 * <p>口径：只取 timinggroup 之外的全局 timing 行，bpm<=0 的小节跳过（官方谱里
 * 有 1234 个这种"停表"小节）。每张谱取**各小节一拍长度的中位数**——不用时长加权，
 * 因为实测有 bpm 极小但时长很长的小节，按时长加权会把整张谱拉到 188 万 ms 的假值。
 * 再对 1842 张取分位数。
 *
 * <p>用法：java com.arcpractice.HostBeatPhaseStats &lt;aff目录&gt;
 */
public final class HostBeatPhaseStats {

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
                        Double.parseDouble(a[1].trim())});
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

        final List<Double> beats = new ArrayList<>();
        final List<Double> weighted = new ArrayList<>();
        int noTiming = 0, zeroOrNegBpm = 0, degenerate = 0;
        for (File f : files) {
            final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
            final List<double[]> t = globalTimings(aff);
            if (t.isEmpty()) { noTiming++; continue; }
            double wsum = 0, dsum = 0;
            final List<Double> per = new ArrayList<>();
            for (int i = 0; i < t.size(); i++) {
                final double bpm = t.get(i)[1];
                if (bpm <= 0) { zeroOrNegBpm++; continue; }
                final double next = (i + 1 < t.size()) ? t.get(i + 1)[0] : t.get(i)[0] + 10000;
                final double dur = Math.max(0, next - t.get(i)[0]);
                wsum += dur * (60000.0 / bpm);
                dsum += dur;
                if (bpm < 20) degenerate++;
                per.add(60000.0 / bpm);
            }
            if (per.isEmpty()) continue;
            Collections.sort(per);
            beats.add(per.get(per.size() / 2));
            if (dsum > 0) weighted.add(wsum / dsum);
        }
        Collections.sort(beats);
        Collections.sort(weighted);

        out.println("共 " + files.length + " 张谱；解析出全局 timing 的 " + beats.size()
                + " 张；一条全局 timing 都没有的 " + noTiming + " 张；"
                + "bpm<=0 被跳过的小节 " + zeroOrNegBpm + " 个；"
                + "0<bpm<20 的退化小节 " + degenerate + " 个");
        out.println();
        out.println("每张谱「各小节一拍长度的中位数」在 " + beats.size() + " 张上的分位数：");
        out.printf("  最小   %7.1f ms%n", beats.get(0));
        out.printf("  10%%    %7.1f ms%n", quantile(beats, 0.10));
        out.printf("  25%%    %7.1f ms%n", quantile(beats, 0.25));
        out.printf("  中位   %7.1f ms%n", quantile(beats, 0.50));
        out.printf("  75%%    %7.1f ms%n", quantile(beats, 0.75));
        out.printf("  90%%    %7.1f ms%n", quantile(beats, 0.90));
        out.printf("  最大   %7.1f ms%n", beats.get(beats.size() - 1));
        out.println();
        out.println("对照（会被退化小节污染、仅留作记录，不当结论）：按段时长加权的一拍长度");
        out.printf("  中位 %.1f ms，最大 %.1f ms%n",
                quantile(weighted, 0.50), weighted.get(weighted.size() - 1));
        out.println();
        out.println("拍线相位差 = (t0 - effT) 对一拍取余，切点对一拍长度近似均匀 ⇒");
        out.printf("  中位谱：期望偏半拍 %.1f ms，最坏偏整拍 %.1f ms%n",
                quantile(beats, 0.50) / 2, quantile(beats, 0.50));
        out.printf("  一拍最长的那张谱：期望 %.1f ms，最坏 %.1f ms%n",
                beats.get(beats.size() - 1) / 2, beats.get(beats.size() - 1));
    }

    private HostBeatPhaseStats() {}
}
