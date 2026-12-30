package com.arcpractice;

import java.io.File;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.regex.Matcher;

/** 批量：真实算法跑遍全部官谱，量三件事 —— 开头空档、边界偏离、区间内丢件。 */
public final class HostBatch {

    public static void main(String[] args) throws Exception {
        PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final File dir = new File(args[0]);
        final int i0 = Integer.parseInt(args[1]);
        final int i1 = Integer.parseInt(args[2]);
        final double speed = Double.parseDouble(args[3]);
        final File[] files = dir.listFiles((d, n) -> n.endsWith(".aff"));
        java.util.Arrays.sort(files);

        final List<String> headGap = new ArrayList<>();
        final List<String> tailGap = new ArrayList<>();
        final List<String> endOff = new ArrayList<>();
        final List<String> dropped = new ArrayList<>();
        int charts = 0, skipped = 0;
        int headOver500 = 0, headOver2000 = 0, droppedOver5 = 0, endOffOver1000 = 0;

        for (File f : files) {
            final String aff = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
            final double[] factor = new double[1];
            final List<int[]> tlTimes = new ArrayList<>();
            final List<Double> tlBpms = new ArrayList<>();
            final List<PracticeGenerator.Note> notes;
            try {
                notes = PracticeGenerator.buildInventory(aff, factor, tlTimes, tlBpms);
            } catch (Exception e) { skipped++; continue; }
            if (notes.size() < i1) { skipped++; continue; }
            final List<PracticeGenerator.Note> picked = PracticeGenerator.pickByIndex(notes, i0, i1);
            if (picked.isEmpty()) { skipped++; continue; }
            charts++;
            int t0 = Integer.MAX_VALUE, t1 = 0;
            for (PracticeGenerator.Note n : picked) { t0 = Math.min(t0, n.start); t1 = Math.max(t1, n.end); }

            final String sliced = PracticeGenerator.cutBoundaries(aff, picked, t0, t1);
            final String product = Math.abs(speed - 1.0) > 1e-9
                    ? SpeedTransform.apply(sliced, speed, false) : sliced;
            final List<int[]> prod = productObjects(product);

            // 开头：到第一个「非 noinput」物件隔了多久
            int firstVisible = -1;
            for (int[] o : prod) { if (o[2] == 0) { firstVisible = o[0]; break; } }
            if (firstVisible > 500) { headOver500++; headGap.add(f.getName() + " 开头空档 " + firstVisible + " ms"); }
            if (firstVisible > 2000) headOver2000++;

            // 尾部：音频比最后一个物件多出多少
            long audioMs = Math.round((t1 - t0) / speed);
            int lastEnd = 0;
            for (int[] o : prod) lastEnd = Math.max(lastEnd, o[1]);
            long tail = audioMs - lastEnd;
            if (tail > 2000) tailGap.add(f.getName() + " 尾部空转 " + tail + " ms");

            // 边界：产物终点 vs 第 i1 个物件的 end
            int endOfLast = picked.get(picked.size() - 1).end;
            int off = t1 - endOfLast;
            if (Math.abs(off) > 1000) { endOffOver1000++; endOff.add(f.getName() + " t1=" + t1 + " 第" + i1 + "个物件end=" + endOfLast + " 偏 " + off); }

            // 区间内被丢
            int drop = 0;
            for (PracticeGenerator.Note n : notes) {
                boolean kept = false;
                for (PracticeGenerator.Note p : picked) if (p.lineNo == n.lineNo) { kept = true; break; }
                if (!kept && n.start <= t1 && n.end >= t0) drop++;
            }
            if (drop > 5) { droppedOver5++; dropped.add(f.getName() + " 丢 " + drop); }
        }

        out.println("跑过的谱面 = " + charts + "（跳过 " + skipped + "：物件数不足 " + i1 + "）");
        out.println();
        out.println("【开头空档】>500 ms 的谱面 = " + headOver500 + "；>2000 ms = " + headOver2000);
        headGap.sort((a, b) -> Integer.compare(Integer.parseInt(b.replaceAll(".*空档 (\\d+).*", "$1")),
                Integer.parseInt(a.replaceAll(".*空档 (\\d+).*", "$1"))));
        for (int k = 0; k < Math.min(12, headGap.size()); k++) out.println("   " + headGap.get(k));
        out.println();
        out.println("【尾部空转】>2000 ms 的谱面 = " + tailGap.size());
        for (int k = 0; k < Math.min(8, tailGap.size()); k++) out.println("   " + tailGap.get(k));
        out.println();
        out.println("【终点偏离】第 " + i1 + " 个物件 end 与 t1 相差 >1000 ms 的谱面 = " + endOffOver1000);
        for (int k = 0; k < Math.min(8, endOff.size()); k++) out.println("   " + endOff.get(k));
        out.println();
        out.println("【区间内丢件】>5 个的谱面 = " + droppedOver5);
        dropped.sort((a, b) -> Integer.compare(Integer.parseInt(b.replaceAll(".*丢 (\\d+).*", "$1")),
                Integer.parseInt(a.replaceAll(".*丢 (\\d+).*", "$1"))));
        for (int k = 0; k < Math.min(10, dropped.size()); k++) out.println("   " + dropped.get(k));
    }

    private static List<int[]> productObjects(String text) {
        final List<int[]> out = new ArrayList<>();
        final String[] lines = text.split("\n", -1);
        boolean header = true;
        final List<Boolean> groups = new ArrayList<>();
        for (String raw : lines) {
            final String s = raw.trim();
            if (header) { if (s.equals("-")) header = false; continue; }
            if (s.isEmpty() || s.startsWith("//")) continue;
            if (s.startsWith("timinggroup")) { groups.add(s.contains("noinput")); continue; }
            if (s.equals("};") || s.equals("}")) { if (!groups.isEmpty()) groups.remove(groups.size() - 1); continue; }
            final int flag = groups.contains(Boolean.TRUE) ? 1 : 0;
            Matcher m = PracticeGenerator.STMT.matcher(s);
            if (!m.find()) {
                if (PracticeGenerator.BARE.matcher(s).find()) {
                    int open = s.indexOf('(');
                    int close = PracticeGenerator.stmtClose(s, open);
                    if (close < 0) continue;
                    try {
                        int t = Integer.parseInt(
                                PracticeGenerator.splitArgs(s.substring(open + 1, close)).get(0).trim());
                        out.add(new int[]{t, t, flag});
                    } catch (Exception ignored) { }
                }
                continue;
            }
            String name = m.group(2);
            int close = PracticeGenerator.stmtClose(s, m.end() - 1);
            if (close < 0) continue;
            if ("hold".equals(name) || "arc".equals(name)) {
                try {
                    List<String> a = PracticeGenerator.splitArgs(s.substring(m.end(), close));
                    out.add(new int[]{Integer.parseInt(a.get(0).trim()),
                            Integer.parseInt(a.get(1).trim()), flag});
                } catch (Exception ignored) { }
            }
        }
        return out;
    }

    private HostBatch() {}
}
