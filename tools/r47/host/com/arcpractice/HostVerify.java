package com.arcpractice;

import java.io.File;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;

/**
 * 全量验收：跑**真实的** buildInventory → pickByIndex → 补装饰 → cutBoundaries 链，
 * 逐张谱面量需求方关心的四件事：
 *   1) 边界挪动多带了几个物件（他接受「最多多 2-3 个」）
 *   2) 中间有没有洞（相邻两个保留物件之间，源谱在该空档里其实有可见物件）
 *   3) 时间范围内有没有被丢掉的可见物件
 *   4) 产物本身合不合法（首个物件在 0 ms、末个物件收在 t1-t0、组基准 BPM 齐全）
 */
public final class HostVerify {

    public static void main(String[] args) throws Exception {
        final PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final File dir = new File(args[0]);
        final int i0 = Integer.parseInt(args[1]);
        final int i1 = Integer.parseInt(args[2]);
        final File[] files = dir.listFiles((d, n) -> n.endsWith(".aff"));
        java.util.Arrays.sort(files);

        int charts = 0, withHole = 0, holeOver2s = 0, dropAny = 0, dropOver5 = 0;
        int badHead = 0, badTail = 0, gateFail = 0, parseFail = 0;
        int holeMax = 0;
        long dropTotal = 0;
        final int[] extraHist = new int[8];   // 0,1,2,3,4,5,6,>=7
        final List<String> worst = new ArrayList<>();
        final List<String> extras = new ArrayList<>();

        for (File f : files) {
            final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
            final double[] factor = new double[1];
            final List<int[]> tl = new ArrayList<>();
            final List<Double> bpms = new ArrayList<>();
            final List<PracticeGenerator.Note> notes;
            try {
                notes = PracticeGenerator.buildInventory(aff, factor, tl, bpms);
            } catch (Exception e) { continue; }

            int playableTotal = 0;
            for (PracticeGenerator.Note n : notes) if (!n.noinput) playableTotal++;
            if (playableTotal < i1) continue;

            final List<PracticeGenerator.Note> picked = PracticeGenerator.pickByIndex(notes, i0, i1);
            if (picked.isEmpty()) continue;
            charts++;

            int t0 = Integer.MAX_VALUE, t1 = 0, playablePicked = 0;
            for (PracticeGenerator.Note n : picked) {
                t0 = Math.min(t0, n.start);
                t1 = Math.max(t1, n.end);
                if (!n.noinput) playablePicked++;
            }
            // 与 generateLocked 一致：装饰物件落在范围内就补进来
            for (PracticeGenerator.Note n : notes) {
                if (!n.noinput) continue;
                if ("tap".equals(n.kind)) {
                    if (n.start >= t0 && n.start <= t1) picked.add(n);
                } else if (n.start <= t1 && n.end >= t0) {
                    picked.add(n);
                }
            }
            if (t1 <= t0) continue;

            final int extra = playablePicked - (i1 - i0 + 1);
            extraHist[Math.min(7, Math.max(0, extra))]++;
            if (extra > 3) extras.add(f.getName() + "  多带 " + extra + " 个");

            // 丢件：源谱里落在 [t0,t1] 内、却没进产物的可见物件
            int drop = 0;
            for (PracticeGenerator.Note n : notes) {
                if (n.noinput) continue;
                boolean kept = false;
                for (PracticeGenerator.Note p : picked) if (p.lineNo == n.lineNo) { kept = true; break; }
                if (!kept && n.start <= t1 && n.end >= t0) drop++;
            }
            dropTotal += drop;
            if (drop > 0) dropAny++;
            if (drop > 5) dropOver5++;

            // 破洞：产物里相邻两个可见物件之间，源谱在该空档里其实有可见物件
            final List<PracticeGenerator.Note> vis = new ArrayList<>();
            for (PracticeGenerator.Note n : picked) if (!n.noinput) vis.add(n);
            vis.sort(Comparator.comparingInt(n -> n.start));
            int hole = 0;
            for (int k = 0; k + 1 < vis.size(); k++) {
                final int a = vis.get(k).end;
                final int b = vis.get(k + 1).start;
                if (b <= a) continue;
                for (PracticeGenerator.Note n : notes) {
                    if (n.noinput) continue;
                    if (n.start > a && n.start < b) { hole = Math.max(hole, b - a); break; }
                }
            }
            if (hole > 0) withHole++;
            if (hole > 2000) holeOver2s++;
            holeMax = Math.max(holeMax, hole);

            // 产物本身
            String sliced;
            try {
                sliced = PracticeGenerator.cutBoundaries(aff, picked, t0, t1);
            } catch (Exception e) { parseFail++; continue; }
            final List<PracticeGenerator.Note> prod;
            try {
                final double[] f2 = new double[1];
                final List<int[]> tl2 = new ArrayList<>();
                final List<Double> b2 = new ArrayList<>();
                prod = PracticeGenerator.buildInventory(sliced, f2, tl2, b2);
            } catch (Exception e) { parseFail++; continue; }

            int pMin = Integer.MAX_VALUE, pMax = 0, pCount = 0;
            for (PracticeGenerator.Note n : prod) {
                if (n.noinput) continue;
                pCount++;
                pMin = Math.min(pMin, n.start);
                pMax = Math.max(pMax, n.end);
            }
            if (pCount == 0 || pMin != 0) badHead++;
            if (pCount == 0 || pMax != t1 - t0) badTail++;

            try {
                final List<PracticeGenerator.GroupCheck> srcGroups = PracticeGenerator.checkGroups(aff);
                int srcTimings = 0;
                for (PracticeGenerator.GroupCheck g : srcGroups) srcTimings += g.timings;
                PracticeGenerator.assertGroupsHaveBaseTiming(sliced, srcGroups.size(), srcTimings);
            } catch (Throwable e) { gateFail++; }

            final int score = drop * 10 + hole / 100 + extra * 5;
            if (score > 0) worst.add(f.getName() + "  多带=" + extra + " 丢件=" + drop + " 破洞=" + hole + "ms");
        }

        out.println("跑过的谱面 = " + charts + "（请求 " + i0 + ".." + i1 + " = " + (i1 - i0 + 1) + " 个）");
        out.println();
        out.println("—— 边界挪动多带了几个物件 ——");
        out.println("  0 个 = " + extraHist[0] + "   1 个 = " + extraHist[1] + "   2 个 = " + extraHist[2]
                + "   3 个 = " + extraHist[3]);
        out.println("  4 个 = " + extraHist[4] + "   5 个 = " + extraHist[5] + "   6 个 = " + extraHist[6]
                + "   ≥7 个 = " + extraHist[7]);
        out.println();
        out.println("—— 中间破洞 ——");
        out.println("  有破洞的谱面 = " + withHole + "（超过 2 秒的 = " + holeOver2s + "），破洞最长 = " + holeMax + " ms");
        out.println();
        out.println("—— 范围内丢件 ——");
        out.println("  有丢件的谱面 = " + dropAny + "（超过 5 个的 = " + dropOver5 + "），丢件总数 = " + dropTotal);
        out.println();
        out.println("—— 产物合法性 ——");
        out.println("  首个物件不在 0 ms 的 = " + badHead);
        out.println("  末个物件没收到 t1-t0 的 = " + badTail);
        out.println("  组基准 BPM 自检不过的 = " + gateFail);
        out.println("  产物解析失败的 = " + parseFail);
        out.println();
        out.println("---- 多带超过 3 个的谱面（最多 20 张）----");
        for (int k = 0; k < Math.min(20, extras.size()); k++) out.println("   " + extras.get(k));
        out.println("---- 综合最差 12 张 ----");
        worst.sort((a, b) -> Integer.compare(scoreOf(b), scoreOf(a)));
        for (int k = 0; k < Math.min(12, worst.size()); k++) out.println("   " + worst.get(k));
    }

    private static int scoreOf(String line) {
        try {
            final int extra = Integer.parseInt(line.replaceAll(".*多带=(\\d+).*", "$1"));
            final int drop = Integer.parseInt(line.replaceAll(".*丢件=(\\d+).*", "$1"));
            final int hole = Integer.parseInt(line.replaceAll(".*破洞=(\\d+).*", "$1"));
            return drop * 10 + hole / 100 + extra * 5;
        } catch (Exception e) { return 0; }
    }

    private HostVerify() {}
}
