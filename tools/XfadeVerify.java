// 把 AudioTools.OggSink 的交叉淡化逻辑在 PC 上照抄一遍，**逐帧**与参考实现比对。
// 目的（C4）：Java 侧那段流式混合很容易写错（第一版就在小块下写错了），而它只在真机上
// 才跑得到 —— 先离线证明"喂进去什么、写出来什么"，再上机。
//
// 编译/运行（JDK 17）：
//   javac -encoding UTF-8 -d .build-verify tools/XfadeVerify.java
//   java -cp .build-verify XfadeVerify
public final class XfadeVerify {
    /** 与 AudioTools 保持一致。 */
    static final int LOOP_XFADE_FRAMES = 64;
    static final int OGG_BLOCK_FRAMES = 4096;
    static boolean DEBUG_ONCE = true;

    /** 照抄 OggSink 的 push / mixHeldTail / finish（只保留与交叉淡化有关的部分）。 */
    static final class OggSink {
        final int channels;
        final int frameLimit;
        final short[] block;
        final short[] head;
        final short[] tailHold;
        final java.util.List<short[]> flushed = new java.util.ArrayList<>();
        int headFrames = 0;
        int blockFrames = 0;
        long written = 0;
        boolean xfaded = false;

        OggSink(int channels, long limitFrames) {
            this.channels = channels;
            final int raw = (int) Math.min(Integer.MAX_VALUE, Math.max(0, limitFrames));
            final int n0 = Math.min(LOOP_XFADE_FRAMES, raw);
            if (raw < 2 * OGG_BLOCK_FRAMES) {
                this.frameLimit = raw;
            } else {
                this.frameLimit = ((raw - n0 - 1) / OGG_BLOCK_FRAMES) * OGG_BLOCK_FRAMES
                        + n0 + 1;
            }
            this.block = new short[OGG_BLOCK_FRAMES * channels];
            final int n = Math.min(LOOP_XFADE_FRAMES, this.frameLimit);
            this.head = new short[n * channels];
            this.tailHold = new short[n * channels];
        }

        void push(short[] samples, int frames) {
            int off = 0;
            final int n = head.length / channels;
            while (off < frames) {
                final int room = Math.min(Math.min(block.length / channels - blockFrames,
                        frames - off), frameLimit - (int) written);
                if (room <= 0) break;
                for (int i = 0; i < room; i++) {
                    final long abs = written + i;
                    final int s = (off + i) * channels;
                    final int d = (blockFrames + i) * channels;
                    if (abs < n) {
                        System.arraycopy(samples, s, head, (int) abs * channels, channels);
                        System.arraycopy(samples, s, block, d, channels);
                        headFrames = Math.max(headFrames, (int) abs + 1);
                    } else if (abs >= frameLimit - n) {
                        final int k = (int) (abs - (frameLimit - n));
                        System.arraycopy(samples, s, tailHold, k * channels, channels);
                        for (int c = 0; c < channels; c++) block[d + c] = 0;
                    } else {
                        System.arraycopy(samples, s, block, d, channels);
                    }
                }
                blockFrames += room;
                off += room;
                written += room;
                if (blockFrames == block.length / channels) flush();
            }
        }

        void flush() {
            if (blockFrames == 0) return;
            short[] b = new short[blockFrames * channels];
            System.arraycopy(block, 0, b, 0, b.length);
            flushed.add(b);
            blockFrames = 0;
        }

        void mixHeldTail() {
            final int n = Math.min(headFrames, tailHold.length / channels);
            if (n < 2) return;
            final int baseAbs = frameLimit - n;
            final long blockStart = written - blockFrames;
            if (baseAbs < blockStart) {
                System.out.println("   !! 末尾 " + n + " 帧跨块：base=" + baseAbs
                        + " blockStart=" + blockStart);
                return;
            }
            for (int k = 0; k < n; k++) {
                final int d = (int) (baseAbs - blockStart + k) * channels;
                final double w = (n <= 1) ? 1.0 : (double) k / (double) (n - 1);
                for (int c = 0; c < channels; c++) {
                    final double tail = tailHold[k * channels + c];
                    final double h = head[k * channels + c];
                    double v = tail * (1.0 - w) + h * w;
                    if (k == n - 1) v = h;
                    block[d + c] = (short) Math.max(Short.MIN_VALUE,
                            Math.min(Short.MAX_VALUE, Math.round(v)));
                }
            }
            xfaded = true;
            if (DEBUG_ONCE && n > 8 && frameLimit == 98369) {
                DEBUG_ONCE = false;
                System.out.println("  [dbg-mix] n=" + n + " frameLimit=" + frameLimit
                        + " baseAbs=" + baseAbs + " blockStart=" + blockStart
                        + " blockFrames=" + blockFrames + " written=" + written
                        + " block[last]=" + block[(int) (baseAbs - blockStart + n - 1) * channels]
                        + " head[last]=" + head[(n - 1) * channels]
                        + " head[0]=" + head[0]);
            }
        }

        void finish() {
            mixHeldTail();
            flush();
        }

        short[] flatten() {
            int total = 0;
            for (short[] b : flushed) total += b.length;
            short[] all = new short[total];
            int p = 0;
            for (short[] b : flushed) {
                System.arraycopy(b, 0, all, p, b.length);
                p += b.length;
            }
            return all;
        }
    }

    public static void main(String[] args) {
        final int channels = 2;
        final int[] totals = {1000, 4096, 5000, 100000, 1323000};
        int failures = 0;
        for (int total : totals) {
            final short[] src = new short[total * channels];
            final java.util.Random rnd = new java.util.Random(20261001 + total);
            for (int i = 0; i < src.length; i++) src[i] = (short) (rnd.nextInt(20001) - 10000);
            for (int chunkFrames : new int[]{1, 7, 64, 1000, 4096, 100000}) {
                OggSink s2 = new OggSink(channels, total);
                int off = 0;
                while (off < total) {
                    final int n = Math.min(chunkFrames, total - off);
                    short[] part = new short[n * channels];
                    System.arraycopy(src, off * channels, part, 0, part.length);
                    s2.push(part, n);
                    off += n;
                }
                s2.finish();
                short[] got = s2.flatten();
                final int L = s2.frameLimit;
                final int n = Math.min(LOOP_XFADE_FRAMES, L);
                int bad = 0, firstBad = -1;
                for (int f = 0; f < L; f++) {
                    for (int c = 0; c < channels; c++) {
                        double want = src[f * channels + c];
                        if (f >= L - n) {
                            final int k = f - (L - n);
                            final double w = (n <= 1) ? 1.0 : (double) k / (double) (n - 1);
                            final double h = src[k * channels + c];
                            want = src[f * channels + c] * (1.0 - w) + h * w;
                            if (k == n - 1) want = h;
                            want = Math.max(Short.MIN_VALUE,
                                    Math.min(Short.MAX_VALUE, Math.round(want)));
                        }
                        if (got[f * channels + c] != (short) want) {
                            if (firstBad < 0) firstBad = f * channels + c;
                            bad++;
                        }
                    }
                }
                final short first = got[0];
                final short last = got[(L - 1) * channels];
                final boolean wrapOk = first == last && first == src[0];
                final boolean pass = bad == 0 && wrapOk && s2.xfaded
                        && got.length == L * channels;
                if (!pass) failures++;
                System.out.printf("total=%-8d chunk=%-7d frameLimit=%-8d 输出帧=%-8d 不符=%-6d "
                                + "xfaded=%-5s got[0]=%-7d got[末]=%-7d head[0]=%-7d 源[0]=%-7d %s%n",
                        total, chunkFrames, L, got.length / channels, bad, s2.xfaded,
                        first, last, s2.head[0], src[0], pass ? "PASS" : "**FAIL**");
                if (firstBad >= 0) System.out.println("     首个不符 = " + firstBad);
            }
        }
        System.out.println();
        System.out.println(failures == 0
                ? "结论：全部 PASS（逐帧与参考实现一致、回卷落差 0、输出长度 == frameLimit）"
                : "结论：有 " + failures + " 组 FAIL —— 不许上机，先修");
    }
}
