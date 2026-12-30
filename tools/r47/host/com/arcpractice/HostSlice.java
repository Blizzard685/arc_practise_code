package com.arcpractice;

import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.regex.Matcher;

/** 主机侧跑真实的 PracticeGenerator 切片链，量「玩家实际拿到什么」。 */
public final class HostSlice {

    public static void main(String[] args) throws Exception {
        PrintStream out = new PrintStream(System.out, true, "UTF-8");
        final String path = args[0];
        final int i0 = Integer.parseInt(args[1]);
        final int i1 = Integer.parseInt(args[2]);
        final double speed = args.length > 3 ? Double.parseDouble(args[3]) : 1.0;

        final String aff = new String(Files.readAllBytes(Paths.get(path)), StandardCharsets.UTF_8);
        final double[] factor = new double[1];
        final List<int[]> tlTimes = new ArrayList<>();
        final List<Double> tlBpms = new ArrayList<>();
        final List<PracticeGenerator.Note> notes =
                PracticeGenerator.buildInventory(aff, factor, tlTimes, tlBpms);
        out.println("源谱物件数 = " + notes.size() + "（含 noinput "
                + notes.stream().filter(n -> n.noinput).count() + " 个）");

        for (String mode : new String[]{"文件序(现行)", "时间序(玩家预期)"}) {
            final List<PracticeGenerator.Note> pool;
            if (mode.startsWith("文件序")) {
                pool = notes;
            } else {
                pool = new ArrayList<>(notes);
                pool.sort(Comparator.comparingInt((PracticeGenerator.Note n) -> n.start)
                        .thenComparingInt(n -> n.lineNo));
            }
            final List<PracticeGenerator.Note> picked = PracticeGenerator.pickByIndex(pool, i0, i1);
            if (picked.isEmpty()) {
                out.println("\n== " + mode + " == 没选中任何物件");
                continue;
            }
            int t0 = Integer.MAX_VALUE, t1 = 0;
            for (PracticeGenerator.Note n : picked) {
                t0 = Math.min(t0, n.start);
                t1 = Math.max(t1, n.end);
            }
            final String sliced = PracticeGenerator.cutBoundaries(aff, picked, t0, t1);
            final String product = Math.abs(speed - 1.0) > 1e-9
                    ? SpeedTransform.apply(sliced, speed, false) : sliced;

            out.println("\n== " + mode + " ==");
            out.println("  选中 " + picked.size() + " 个；t0=" + t0 + " t1=" + t1
                    + "（源区间 " + (t1 - t0) + " ms）");
            out.println("  第 " + i0 + " 个物件 start=" + picked.get(0).start
                    + "  第 " + i1 + " 个物件 end=" + picked.get(picked.size() - 1).end);
            out.println("  产物音频长度 = round(" + (t1 - t0) + "/" + speed + ") = "
                    + Math.round((t1 - t0) / speed) + " ms");

            // 区间内、但没进产物的物件
            int dropped = 0, droppedVisible = 0;
            for (PracticeGenerator.Note n : notes) {
                boolean kept = false;
                for (PracticeGenerator.Note p : picked) if (p.lineNo == n.lineNo) { kept = true; break; }
                if (!kept && n.start <= t1 && n.end >= t0) {
                    dropped++;
                    if (!n.noinput) droppedVisible++;
                }
            }
            out.println("  区间内被丢掉的物件 = " + dropped + "（其中玩家看得见的 " + droppedVisible + "）");

            // 产物里前若干个物件的时间（只看真正会显示的）
            final List<int[]> prod = productObjects(product);
            out.println("  产物物件数 = " + prod.size());
            StringBuilder sb = new StringBuilder("  产物前 12 个物件(ms)：");
            for (int k = 0; k < Math.min(12, prod.size()); k++) {
                sb.append(' ').append(prod.get(k)[0]);
                if (prod.get(k)[1] != prod.get(k)[0]) sb.append("->").append(prod.get(k)[1]);
            }
            out.println(sb);
            int firstVisible = -1;
            for (int[] o : prod) { if (o[2] == 0) { firstVisible = o[0]; break; } }
            out.println("  产物里第一个「非 noinput」物件 = " + firstVisible + " ms"
                    + (firstVisible > 0 ? "  ⇒ 开头有 " + firstVisible + " ms 没有键" : ""));
            // 尾部：最后一个物件结束之后还有多少音频
            int lastEnd = 0;
            for (int[] o : prod) lastEnd = Math.max(lastEnd, o[1]);
            long audioMs = Math.round((t1 - t0) / speed);
            out.println("  产物最后一个物件结束于 " + lastEnd + " ms，音频长 " + audioMs
                    + " ms ⇒ 尾部空转 " + (audioMs - lastEnd) + " ms");
        }
    }

    /** 解析产物里的物件：{start, end, noinput}。 */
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

    private HostSlice() {}
}
