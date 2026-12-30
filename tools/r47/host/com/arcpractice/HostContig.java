package com.arcpractice;

import java.io.File;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;

/**
 * 诚实的验收：选中集合在源谱的**时间序**里是不是连续的一段。
 *
 * 「连续」的定义：把源谱里玩家打得到的物件按（开始时间, 行号）排好，
 * 选中集合的最小序号到最大序号之间，**每一个**源物件都被选中了。
 * 只要连续，中间就不可能缺键；不连续就是真缺键（不管它有没有被某根长条盖住）。
 */
public final class HostContig {

    public static void main(String[] args) throws Exception {
        final PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final File dir = new File(args[0]);
        final int i0 = Integer.parseInt(args[1]);
        final int i1 = Integer.parseInt(args[2]);
        final File[] files = dir.listFiles((d, n) -> n.endsWith(".aff"));
        java.util.Arrays.sort(files);

        int charts = 0, contiguous = 0, broken = 0, brokenOver5 = 0;
        long missingTotal = 0;
        int worstMissing = 0;
        final List<String> worst = new ArrayList<>();
        final int[] extraHist = new int[8];

        for (File f : files) {
            final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
            final double[] factor = new double[1];
            final List<int[]> tl = new ArrayList<>();
            final List<Double> bpms = new ArrayList<>();
            final List<PracticeGenerator.Note> notes;
            try {
                notes = PracticeGenerator.buildInventory(aff, factor, tl, bpms);
            } catch (Exception e) { continue; }

            final List<PracticeGenerator.Note> play = new ArrayList<>();
            for (PracticeGenerator.Note n : notes) if (!n.noinput) play.add(n);
            if (play.size() < i1) continue;
            play.sort(Comparator.comparingInt((PracticeGenerator.Note n) -> n.start)
                    .thenComparingInt(n -> n.lineNo));

            final List<PracticeGenerator.Note> picked = PracticeGenerator.pickByIndex(notes, i0, i1);
            if (picked.isEmpty()) continue;
            charts++;

            final boolean[] isPicked = new boolean[play.size()];
            int lo = Integer.MAX_VALUE, hi = -1;
            for (PracticeGenerator.Note p : picked) {
                for (int k = 0; k < play.size(); k++) {
                    if (play.get(k).lineNo == p.lineNo) {
                        isPicked[k] = true;
                        lo = Math.min(lo, k);
                        hi = Math.max(hi, k);
                        break;
                    }
                }
            }
            if (hi < lo) continue;

            int missing = 0;
            for (int k = lo; k <= hi; k++) if (!isPicked[k]) missing++;
            missingTotal += missing;
            worstMissing = Math.max(worstMissing, missing);
            if (missing == 0) contiguous++;
            else {
                broken++;
                if (missing > 5) brokenOver5++;
                worst.add(f.getName() + "  中间缺 " + missing + " 个（选中序号 "
                        + (lo + 1) + ".." + (hi + 1) + "，共 " + (hi - lo + 1) + " 个）");
            }
            extraHist[Math.min(7, Math.max(0, (hi - lo + 1) - (i1 - i0 + 1)))]++;
        }

        out.println("跑过的谱面 = " + charts + "（请求 " + i0 + ".." + i1 + " = " + (i1 - i0 + 1) + " 个）");
        out.println();
        out.println("—— 选中集合在源谱时间序里连不连续 ——");
        out.println("  连续（中间一个不缺）= " + contiguous);
        out.println("  有缺口 = " + broken + "（缺超过 5 个的 = " + brokenOver5 + "）");
        out.println("  缺件总数 = " + missingTotal + "，单张最多缺 = " + worstMissing);
        out.println();
        out.println("—— 边界挪动多带了几个 ——");
        out.println("  0 个 = " + extraHist[0] + "  1 个 = " + extraHist[1] + "  2 个 = " + extraHist[2]
                + "  3 个 = " + extraHist[3] + "  4 个 = " + extraHist[4] + "  5 个 = " + extraHist[5]
                + "  6 个 = " + extraHist[6] + "  ≥7 个 = " + extraHist[7]);
        out.println();
        out.println("---- 有缺口的谱面（最多 20 张）----");
        worst.sort((a, b) -> Integer.compare(scoreOf(b), scoreOf(a)));
        for (int k = 0; k < Math.min(20, worst.size()); k++) out.println("   " + worst.get(k));
    }

    private static int scoreOf(String line) {
        try { return Integer.parseInt(line.replaceAll(".*中间缺 (\\d+) 个.*", "$1")); }
        catch (Exception e) { return 0; }
    }

    private HostContig() {}
}
