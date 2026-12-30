package com.arcpractice;

import android.content.Context;
import android.util.Log;

import java.io.File;
import java.io.PrintStream;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * E 项：让 `generateLocked` 的**尾部夹紧分支**真的跑一次，并报读数。
 *
 * <p>为什么要有这个驱动：`HostVerify` / `HostContig` / `Chk` 都直接调 `pickByIndex`，
 * 绕过了 `generateLocked`；而 r47 新加的「按物量口径下、超出源音频的那一截只在已选中物件内
 * 切掉」那一段在 `generateLocked` 里面，所以它至今零覆盖。
 *
 * <p>怎么跑：`generateLocked` 是 private static，这里用反射调它；`Context` / `AudioTools` /
 * `org.json` 的主机桩已经扩成能真读解包出来的 assets 目录（见 `tools/r47/host/` 里各桩的注释）。
 *
 * <p>⚠️ 主机产物的 `base.ogg` 是占位文件（除非 t0=0 且倍率 1.00 走的是"沿用原 OGG"），
 * **不许装机**。这个驱动只验谱面侧。
 *
 * <p>用法：
 *   java com.arcpractice.HostTail &lt;assetsRoot&gt; &lt;workRoot&gt; &lt;songId&gt; &lt;slot&gt; &lt;i0&gt; &lt;i1&gt; [speed]
 *   java com.arcpractice.HostTail &lt;assetsRoot&gt; &lt;workRoot&gt; &lt;songId&gt; &lt;slot&gt; scout
 */
public final class HostTail {

    public static void main(String[] args) throws Exception {
        final PrintStream out = new PrintStream(System.out, true, "UTF-8");
        if (args.length < 5) {
            out.println("用法：HostTail <assetsRoot> <workRoot> <songId> <slot> <i0|i1|scout> [i1] [speed]");
            return;
        }
        final File assetsRoot = new File(args[0]);
        final File workRoot = new File(args[1]);
        final String songId = args[2];
        final int slot = Integer.parseInt(args[3]);
        final String mode = args[4];

        Context.setAssetsRoot(assetsRoot);
        Log.ENABLED = true;
        final Context ctx = new Context(workRoot);

        final String aff = new String(
                AudioTools.readAsset(ctx, "songs/" + songId + "/" + slot + ".aff"), "UTF-8");
        final double[] factor = new double[1];
        final List<int[]> tl = new ArrayList<>();
        final List<Double> bpms = new ArrayList<>();
        final List<PracticeGenerator.Note> notes =
                PracticeGenerator.buildInventory(aff, factor, tl, bpms);

        final List<PracticeGenerator.Note> playable = new ArrayList<>();
        for (PracticeGenerator.Note n : notes) if (!n.noinput) playable.add(n);
        playable.sort(Comparator.comparingInt((PracticeGenerator.Note n) -> n.start)
                .thenComparingInt(n -> n.lineNo));

        final File srcOgg = new File(assetsRoot, "songs/" + songId + "/base.ogg");
        final int audioMs = AudioTools.durationMs(srcOgg);

        out.println("== " + songId + " 档 " + slot + " ==");
        out.println("  源谱物件 " + notes.size() + "，其中玩家打得到 " + playable.size());
        out.println("  源音频 base.ogg = " + audioMs + " ms");
        if (!playable.isEmpty()) {
            final PracticeGenerator.Note first = playable.get(0);
            final PracticeGenerator.Note last = playable.get(playable.size() - 1);
            out.println("  第 1 个可打物件 start=" + first.start + "；最后一个 start=" + last.start
                    + " end=" + last.end);
        }

        if ("scout".equals(mode)) {
            // 找出"尾部会越过音频时长"的最小 i1：二分不了（时间不单调），直接扫。
            int firstOver = -1;
            for (int i1 = 1; i1 <= playable.size(); i1++) {
                final PracticeGenerator.Note n = playable.get(i1 - 1);
                if (n.end > audioMs) { firstOver = i1; break; }
            }
            out.println("  第一个 end 超过音频时长的可打物件序号 = " + firstOver
                    + (firstOver > 0 ? "（start=" + playable.get(firstOver - 1).start
                    + " end=" + playable.get(firstOver - 1).end + "）" : ""));
            return;
        }

        final int i0 = Integer.parseInt(args[4]);
        final int i1 = Integer.parseInt(args[5]);
        final double speed = args.length > 6 ? Double.parseDouble(args[6]) : 1.0;

        // ---- 期望值：先按 pickByIndex 拿"未夹紧"的选中集合，再套一遍夹紧判据 ----
        final List<PracticeGenerator.Note> picked = PracticeGenerator.pickByIndex(notes, i0, i1);
        if (picked.isEmpty()) { out.println("  pickByIndex 没选中任何物件"); return; }
        int t0 = Integer.MAX_VALUE, t1 = 0;
        for (PracticeGenerator.Note n : picked) { t0 = Math.min(t0, n.start); t1 = Math.max(t1, n.end); }
        out.println("  pickByIndex(" + i0 + "," + i1 + ") 选中 " + picked.size()
                + " 个；t0=" + t0 + " t1=" + t1);
        out.println("  t1(" + t1 + ") " + (t1 > audioMs ? ">" : "<=") + " audioMs(" + audioMs + ") ⇒ 夹紧分支"
                + (t1 > audioMs ? "**会**触发" : "不会触发"));

        // 生产代码里夹紧分支对 "n" 口径的过滤（这里只当**期望值**用，不替代真跑）
        final List<PracticeGenerator.Note> expect = new ArrayList<>();
        for (PracticeGenerator.Note n : picked) {
            if ("tap".equals(n.kind)) {
                if (n.start >= t0 && n.start <= audioMs) expect.add(n);
            } else if (n.start <= audioMs && n.end >= t0) {
                expect.add(n);
            }
        }
        out.println("  期望：夹紧后剩 " + expect.size() + " 个（未夹紧 " + picked.size() + "）");

        // 期望值在源谱时间序里是不是连续的一段（r47 那条分支的核心承诺）
        final Set<Integer> expectLines = new HashSet<>();
        for (PracticeGenerator.Note n : expect) expectLines.add(n.lineNo);
        int lo = Integer.MAX_VALUE, hi = -1, holes = 0;
        for (int k = 0; k < playable.size(); k++) {
            if (!expectLines.contains(playable.get(k).lineNo)) continue;
            lo = Math.min(lo, k);
            hi = Math.max(hi, k);
        }
        for (int k = lo; k <= hi; k++) {
            if (!expectLines.contains(playable.get(k).lineNo)) holes++;
        }
        out.println("  期望集合在源谱时间序里：下标 " + lo + ".." + hi + "，中间缺 " + holes + " 个");

        // ---- 真跑 generateLocked ----
        out.println("  ---- 调 generateLocked（反射）----");
        final Method m = PracticeGenerator.class.getDeclaredMethod("generateLocked",
                Context.class, String.class, int.class, String.class,
                int.class, int.class, double.class, int.class);
        m.setAccessible(true);
        PracticeGenerator.Result res = null;
        try {
            res = (PracticeGenerator.Result) m.invoke(null, ctx, songId, slot, "n",
                    i0, i1, speed, AudioTools.STRETCH_KEEP_PITCH);
        } catch (InvocationTargetException e) {
            out.println("  generateLocked 抛出：" + e.getCause());
            out.println("  （日志里若已出现「源音频只有 … ⇒ 已夹紧」，说明分支已跑到，失败在其后）");
            return;
        }

        out.println("  产物 zip = " + res.zipPath);
        out.println("  declaredDensity=" + res.declaredDensity + " actualDensity=" + res.actualDensity);
        out.println("  srcObjCounts=" + java.util.Arrays.toString(res.srcObjCounts)
                + " outObjCounts=" + java.util.Arrays.toString(res.outObjCounts));

        final File zip = new File(res.zipPath);
        if (!zip.isFile()) { out.println("  产物 zip 不存在：" + zip); return; }
        String prodAff;
        try (ZipFile zf = new ZipFile(zip)) {
            final ZipEntry e = zf.getEntry("0.aff");
            if (e == null) { out.println("  产物 zip 里没有 0.aff"); return; }
            prodAff = new String(zf.getInputStream(e).readAllBytes(), StandardCharsets.UTF_8);
        }
        final double[] f2 = new double[1];
        final List<int[]> tl2 = new ArrayList<>();
        final List<Double> b2 = new ArrayList<>();
        final List<PracticeGenerator.Note> pn = PracticeGenerator.buildInventory(prodAff, f2, tl2, b2);
        int pMin = Integer.MAX_VALUE, pMax = 0, pPlay = 0, pArcTap = 0;
        for (PracticeGenerator.Note n : pn) {
            pMin = Math.min(pMin, n.start);
            pMax = Math.max(pMax, n.end);
            if (!n.noinput) pPlay++;
            pArcTap += n.arctaps.size();
        }
        out.println("  产物 0.aff：物件 " + pn.size() + "（可打 " + pPlay + "，arctap " + pArcTap
                + "）；时间 " + pMin + ".." + pMax + " ms");
        out.println("  产物时间跨度换回源时间 = " + (pMin + t0) + ".." + (pMax + t0)
                + " ms；音频时长 " + audioMs + " ms ⇒ 尾部"
                + (pMax + t0 <= audioMs ? "**没有**超出" : "仍超出 " + (pMax + t0 - audioMs) + " ms"));
        out.println("  判定：产物可打物件数 " + pPlay + " vs 期望 " + expect.size()
                + " ⇒ " + (pPlay == expect.size() ? "一致" : "**不一致**"));
    }

    private HostTail() {}
}
