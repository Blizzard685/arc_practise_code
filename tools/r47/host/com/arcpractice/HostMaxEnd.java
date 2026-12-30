package com.arcpractice;

import android.content.Context;

import java.io.BufferedReader;
import java.io.File;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * 找出「按物量切片时 t1 会越过源音频时长」的官谱 —— 也就是 `generateLocked` 里
 * 尾部夹紧分支（E 项）唯一可能触发的那批输入。
 *
 * <p>t1 的口径照抄生产代码的 "n" 分支：先 `pickByIndex` 选中的物件里取 max end；
 * 这里用「全部可打物件的 max end」当上界（选中集合的 max end 不会超过它）。
 *
 * <p>音频取哪一只照抄生产代码：songlist 说这一档 `audioOverride` 且 `songs/<id>/<slot>.ogg`
 * 在，就用 `<slot>.ogg`，否则 `base.ogg`。
 *
 * <p>用法：
 *   java com.arcpractice.HostMaxEnd &lt;assetsRoot&gt; &lt;affDir&gt; &lt;audio-durations.tsv&gt;
 */
public final class HostMaxEnd {

    public static void main(String[] args) throws Exception {
        final PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final File assetsRoot = new File(args[0]);
        final File affDir = new File(args[1]);
        final File durTsv = new File(args[2]);

        Context.setAssetsRoot(assetsRoot);
        final Context ctx = new Context(new File(".tmp/r47/hostout-scan"));

        final Map<String, Integer> dur = new HashMap<>();
        for (String line : Files.readAllLines(durTsv.toPath(), StandardCharsets.UTF_8)) {
            if (line.startsWith("song\t")) continue;
            final String[] p = line.split("\t");
            if (p.length < 3) continue;
            dur.put(p[0] + "/" + p[1], Integer.parseInt(p[2]));
        }

        final File[] files = affDir.listFiles((d, n) -> n.endsWith(".aff"));
        java.util.Arrays.sort(files);
        out.println("谱面\t可打物件\t全部物件\t可打 maxEnd\t可打 maxStart\t全部 maxEnd\t音频文件\t音频 ms\t超出 ms");
        int over = 0, overStart = 0, noAudio = 0, total = 0;
        for (File f : files) {
            final String base = f.getName().substring(0, f.getName().length() - 4);
            final int us = base.lastIndexOf('_');
            if (us < 0) continue;
            final String songId = base.substring(0, us);
            final int slot;
            try {
                slot = Integer.parseInt(base.substring(us + 1));
            } catch (NumberFormatException e) {
                continue;
            }
            total++;
            final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
            final double[] factor = new double[1];
            final List<int[]> tl = new ArrayList<>();
            final List<Double> bpms = new ArrayList<>();
            final List<PracticeGenerator.Note> notes =
                    PracticeGenerator.buildInventory(aff, factor, tl, bpms);
            int playMax = 0, playStart = 0, allMax = 0, playCnt = 0;
            for (PracticeGenerator.Note n : notes) {
                allMax = Math.max(allMax, n.end);
                if (n.noinput) continue;
                playCnt++;
                playMax = Math.max(playMax, n.end);
                playStart = Math.max(playStart, n.start);
            }

            String audioName = "base.ogg";
            final PracticeGenerator.Difficulty d =
                    PracticeGenerator.sourceDifficulty(ctx, songId, slot);
            if (d != null && d.audioOverride && dur.containsKey(songId + "/" + slot + ".ogg")) {
                audioName = slot + ".ogg";
            }
            final Integer ms = dur.get(songId + "/" + audioName);
            if (ms == null || ms <= 0) {
                noAudio++;
                out.println(f.getName() + "\t" + playCnt + "\t" + notes.size() + "\t" + playMax
                        + "\t" + playStart + "\t" + allMax + "\t" + audioName + "\t?\t?");
                continue;
            }
            final int diff = playMax - ms;
            if (diff > 0) {
                over++;
                if (playStart > ms) overStart++;
                out.println(f.getName() + "\t" + playCnt + "\t" + notes.size() + "\t" + playMax
                        + "\t" + playStart + "\t" + allMax + "\t" + audioName + "\t" + ms + "\t" + diff);
            }
        }
        out.println();
        out.println("共 " + total + " 张；可打 maxEnd 超出音频时长的 " + over + " 张"
                + "（其中连**起点**也在音频之外的 " + overStart + " 张）；音频时长取不到的 " + noAudio + " 张");
    }

    private HostMaxEnd() {}
}
