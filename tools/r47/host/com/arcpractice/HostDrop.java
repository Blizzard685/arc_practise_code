package com.arcpractice;

import java.io.File;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;

/** 诊断：某个谱面按物量切片后，那些「落在 [t0,t1] 内却没进产物」的物件到底在哪。 */
public final class HostDrop {

    public static void main(String[] args) throws Exception {
        final PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final File f = new File(args[0]);
        final int i0 = Integer.parseInt(args[1]);
        final int i1 = Integer.parseInt(args[2]);
        final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);

        final double[] factor = new double[1];
        final List<int[]> tl = new ArrayList<>();
        final List<Double> bpms = new ArrayList<>();
        final List<PracticeGenerator.Note> notes = PracticeGenerator.buildInventory(aff, factor, tl, bpms);
        final List<PracticeGenerator.Note> picked = PracticeGenerator.pickByIndex(notes, i0, i1);

        int t0 = Integer.MAX_VALUE, t1 = 0;
        for (PracticeGenerator.Note n : picked) { t0 = Math.min(t0, n.start); t1 = Math.max(t1, n.end); }

        final List<PracticeGenerator.Note> play = new ArrayList<>();
        for (PracticeGenerator.Note n : notes) if (!n.noinput) play.add(n);
        play.sort(Comparator.comparingInt((PracticeGenerator.Note n) -> n.start)
                .thenComparingInt(n -> n.lineNo));

        out.println("谱面 = " + f.getName() + "  可打物件 = " + play.size());
        out.println("切片 t0=" + t0 + "  t1=" + t1 + "  时长 " + (t1 - t0) + " ms  选中 " + picked.size() + " 个");
        out.println();
        out.println("—— 头 4 个选中物件 ——");
        for (int k = 0; k < Math.min(4, picked.size()); k++) {
            final PracticeGenerator.Note n = picked.get(k);
            out.println("   " + n.kind + "  " + n.start + " -> " + n.end + "  行 " + n.lineNo);
        }
        out.println("—— 尾 4 个选中物件 ——");
        for (int k = Math.max(0, picked.size() - 4); k < picked.size(); k++) {
            final PracticeGenerator.Note n = picked.get(k);
            out.println("   " + n.kind + "  " + n.start + " -> " + n.end + "  行 " + n.lineNo);
        }
        out.println();

        // 丢件按「相对切片末尾的位置」分类
        int beforeHead = 0, inTailSpan = 0, other = 0;
        int lastStart = 0;
        for (PracticeGenerator.Note n : picked) lastStart = Math.max(lastStart, n.start);
        final List<PracticeGenerator.Note> tailDrops = new ArrayList<>();
        for (PracticeGenerator.Note n : play) {
            boolean kept = false;
            for (PracticeGenerator.Note p : picked) if (p.lineNo == n.lineNo) { kept = true; break; }
            if (kept) continue;
            if (n.start > t1 || n.end < t0) continue;
            if (n.end <= t0) beforeHead++;
            else if (n.start >= lastStart) { inTailSpan++; tailDrops.add(n); }
            else other++;
        }
        out.println("—— 丢件分类 ——");
        out.println("  整根在起点之前的（长条跨起点，已被边界挪动吃掉）= " + beforeHead);
        out.println("  起点之后、末个选中物件开始之后的 = " + inTailSpan);
        out.println("  其余 = " + other);
        out.println();
        out.println("末个选中物件的开始 = " + lastStart + "，t1 = " + t1
                + " ⇒ 尾部拖出 " + (t1 - lastStart) + " ms");
        out.println("尾部拖出段里的丢件（前 10 个）：");
        for (int k = 0; k < Math.min(10, tailDrops.size()); k++) {
            final PracticeGenerator.Note n = tailDrops.get(k);
            out.println("   " + n.kind + "  " + n.start + " -> " + n.end);
        }
    }

    private HostDrop() {}
}
