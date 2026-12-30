package com.arcpractice;

import java.io.File;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;

/** 打印某张谱按物量切片时，起点/终点各自往前/往后挪了哪几个物件（看清多带的原因）。 */
public final class HostHead {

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

        final List<PracticeGenerator.Note> play = new ArrayList<>();
        for (PracticeGenerator.Note n : notes) if (!n.noinput) play.add(n);
        play.sort(Comparator.comparingInt((PracticeGenerator.Note n) -> n.start)
                .thenComparingInt(n -> n.lineNo));

        final List<PracticeGenerator.Note> picked = PracticeGenerator.pickByIndex(notes, i0, i1);
        out.println("谱面 = " + f.getName() + "  可打物件 = " + play.size()
                + "  选中 = " + picked.size() + "（请求 " + i0 + ".." + i1 + "）");
        out.println("—— 起点：选中集合的前 20 个 ——");
        for (int k = 0; k < Math.min(20, picked.size()); k++) {
            final PracticeGenerator.Note n = picked.get(k);
            out.println("   " + n.kind + "  " + n.start + " -> " + n.end + "  行 " + n.lineNo);
        }
        out.println("—— 源谱里第 " + (i0 - 3) + "~" + (i0 + 3) + " 个可打物件 ——");
        for (int k = Math.max(0, i0 - 4); k < Math.min(play.size(), i0 + 3); k++) {
            final PracticeGenerator.Note n = play.get(k);
            out.println("   #" + (k + 1) + "  " + n.kind + "  " + n.start + " -> " + n.end
                    + "  行 " + n.lineNo);
        }
        out.println("—— 终点：选中集合的后 20 个 ——");
        for (int k = Math.max(0, picked.size() - 20); k < picked.size(); k++) {
            final PracticeGenerator.Note n = picked.get(k);
            out.println("   " + n.kind + "  " + n.start + " -> " + n.end + "  行 " + n.lineNo);
        }
        out.println("—— 源谱里第 " + (i1 - 3) + "~" + (i1 + 18) + " 个可打物件 ——");
        for (int k = Math.max(0, i1 - 4); k < Math.min(play.size(), i1 + 18); k++) {
            final PracticeGenerator.Note n = play.get(k);
            out.println("   #" + (k + 1) + "  " + n.kind + "  " + n.start + " -> " + n.end
                    + "  行 " + n.lineNo);
        }
    }

    private HostHead() {}
}
