package com.arcpractice;

import java.io.File;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.regex.Matcher;

/**
 * 批量对照：现行口径（文件序 + min/max 边界）vs 候选口径（时间序 + 首尾物件边界）。
 * 指标：
 *   丢件  = 源谱里落在 [t0,t1] 内、却没进产物的「玩家看得见的」物件数
 *   破洞  = 产物里相邻两个物件之间，源谱在该空档里其实有可见物件 —— 取最大的那个空档（源 ms）
 *   终点偏 = t1 − 第 i1 个物件的 end
 */
public final class HostCompare {

    public static void main(String[] args) throws Exception {
        PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final File dir = new File(args[0]);
        final int i0 = Integer.parseInt(args[1]);
        final int i1 = Integer.parseInt(args[2]);
        final File[] files = dir.listFiles((d, n) -> n.endsWith(".aff"));
        java.util.Arrays.sort(files);

        final Stat cur = new Stat("现行（文件序 + min/max）");
        final Stat fix = new Stat("候选（时间序 + 首尾物件）");
        final List<String> worstCur = new ArrayList<>();
        final List<String> worstFix = new ArrayList<>();

        for (File f : files) {
            final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
            final double[] factor = new double[1];
            final List<int[]> tlTimes = new ArrayList<>();
            final List<Double> tlBpms = new ArrayList<>();
            List<PracticeGenerator.Note> notes;
            try {
                notes = PracticeGenerator.buildInventory(aff, factor, tlTimes, tlBpms);
            } catch (Exception e) { continue; }
            if (notes.size() < i1) continue;

            // 现行
            run(f, aff, notes, notes, i0, i1, cur, worstCur, true);
            // 候选：按 (start, 文件序) 稳定排序
            final List<PracticeGenerator.Note> sorted = new ArrayList<>(notes);
            sorted.sort(Comparator.comparingInt((PracticeGenerator.Note n) -> n.start)
                    .thenComparingInt(n -> n.lineNo));
            run(f, aff, notes, sorted, i0, i1, fix, worstFix, false);
        }

        for (Stat s : new Stat[]{cur, fix}) {
            out.println("======== " + s.label + " ========");
            out.println("  跑过的谱面 = " + s.charts);
            out.println("  丢件 >5 的谱面       = " + s.dropOver5 + "   （丢件 >50 的 = " + s.dropOver50 + "）");
            out.println("  有破洞的谱面         = " + s.holeAny + "   （破洞 >2000 ms 的 = " + s.holeOver2s + "）");
            out.println("  终点偏 >1000 ms 的谱面 = " + s.endOffOver1s);
            out.println("  起点偏 >0 ms 的谱面   = " + s.startOffAny);
            out.println("  丢件总数 = " + s.dropTotal + "   破洞最大 = " + s.holeMax + " ms");
            out.println();
        }
        out.println("---- 现行：最差 8 张 ----");
        for (int k = 0; k < Math.min(8, worstCur.size()); k++) out.println("   " + worstCur.get(k));
        out.println("---- 候选：最差 8 张 ----");
        for (int k = 0; k < Math.min(8, worstFix.size()); k++) out.println("   " + worstFix.get(k));
    }

    private static void run(File f, String aff, List<PracticeGenerator.Note> notes,
                            List<PracticeGenerator.Note> pool, int i0, int i1, Stat s,
                            List<String> worst, boolean minMax) {
        final List<PracticeGenerator.Note> picked = PracticeGenerator.pickByIndex(pool, i0, i1);
        if (picked.isEmpty()) return;
        s.charts++;
        int t0, t1;
        if (minMax) {
            t0 = Integer.MAX_VALUE;
            t1 = 0;
            for (PracticeGenerator.Note n : picked) { t0 = Math.min(t0, n.start); t1 = Math.max(t1, n.end); }
        } else {
            t0 = picked.get(0).start;
            t1 = picked.get(picked.size() - 1).end;
        }
        if (t1 <= t0) return;

        // 丢件（只看玩家看得见的）
        int drop = 0;
        for (PracticeGenerator.Note n : notes) {
            if (n.noinput) continue;
            boolean kept = false;
            for (PracticeGenerator.Note p : picked) if (p.lineNo == n.lineNo) { kept = true; break; }
            if (!kept && n.start <= t1 && n.end >= t0) drop++;
        }
        s.dropTotal += drop;
        if (drop > 5) s.dropOver5++;
        if (drop > 50) s.dropOver50++;

        // 破洞：产物里相邻两个物件之间的空档，源谱在该空档里有可见物件
        final List<PracticeGenerator.Note> vis = new ArrayList<>();
        for (PracticeGenerator.Note n : picked) if (!n.noinput) vis.add(n);
        vis.sort(Comparator.comparingInt(n -> n.start));
        int holeMax = 0;
        for (int k = 0; k + 1 < vis.size(); k++) {
            final int a = vis.get(k).end;
            final int b = vis.get(k + 1).start;
            if (b <= a) continue;
            boolean filled = false;
            for (PracticeGenerator.Note n : notes) {
                if (n.noinput) continue;
                if (n.start > a && n.start < b) { filled = true; break; }
            }
            if (filled) holeMax = Math.max(holeMax, b - a);
        }
        if (holeMax > 0) s.holeAny++;
        if (holeMax > 2000) s.holeOver2s++;
        s.holeMax = Math.max(s.holeMax, holeMax);

        final int endOff = t1 - picked.get(picked.size() - 1).end;
        if (Math.abs(endOff) > 1000) s.endOffOver1s++;
        final int startOff = t0 - picked.get(0).start;
        if (startOff != 0) s.startOffAny++;

        final int score = drop * 10 + holeMax / 100;
        if (score > 0) worst.add(f.getName() + "  丢件=" + drop + " 破洞=" + holeMax
                + "ms 终点偏=" + endOff + "ms 起点偏=" + startOff + "ms");
        worst.sort((a, b) -> Integer.compare(scoreOf(b), scoreOf(a)));
    }

    private static int scoreOf(String line) {
        try {
            int drop = Integer.parseInt(line.replaceAll(".*丢件=(\\d+).*", "$1"));
            int hole = Integer.parseInt(line.replaceAll(".*破洞=(\\d+).*", "$1"));
            return drop * 10 + hole / 100;
        } catch (Exception e) { return 0; }
    }

    private static final class Stat {
        final String label;
        int charts, dropOver5, dropOver50, holeAny, holeOver2s, endOffOver1s, startOffAny;
        long dropTotal;
        int holeMax;
        Stat(String label) { this.label = label; }
    }

    private HostCompare() {}
}
