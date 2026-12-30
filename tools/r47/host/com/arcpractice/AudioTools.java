package com.arcpractice;

import android.content.Context;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;

/**
 * 主机侧打桩（2026-12-09 扩过）。
 *
 * <p>原先只求编译通过、运行期一律抛；为了让 E 项（`generateLocked` 尾部夹紧分支零覆盖）
 * 能在主机上真跑，扩成：
 *   · `readAsset` / `copyAsset` —— 从 {@link Context#setAssetsRoot} 指向的解包 assets 目录真读；
 *   · `durationMs(File)` —— 真读 Ogg 的 granule 位置算时长。**源音频的时长是真的**，
 *     所以夹紧判据是真的；不是 Ogg 就返回 -1（调用方按"取不到时长"处理）。
 *   · `renderToOgg` —— **不渲染音频**，只写一个带标记的占位文件让打包走完。
 *     产物 zip 里的 `base.ogg` 是假的，主机产物**不许装机**。
 *
 * <p>降速通路（`renderStretchToOgg` 的预热 / skip / leadFrames / want / take）主机上跑不了，
 * 那是 F 项，要真机。
 */
final class AudioTools {
    public static final int STRETCH_TAPE = 0;
    public static final int STRETCH_KEEP_PITCH = 1;

    public static final class Pcm {
        public short[] samples;
        public int sampleRate;
        public int channels;
        public int startMs;
    }

    static int durationMs(Pcm pcm) { throw new UnsupportedOperationException("stub"); }

    static int durationMs(File file) { return oggDurationMs(file); }

    static boolean renderToOgg(File src, int startMs, int endMs, double speed, File outOgg) {
        return renderToOgg(src, startMs, endMs, speed, outOgg, STRETCH_TAPE);
    }

    static boolean renderToOgg(File src, int startMs, int endMs, double speed, File outOgg,
                               int stretchMode) {
        final String marker = "HOST-STUB-NOT-A-REAL-OGG\n"
                + "src=" + src.getName() + " startMs=" + startMs + " endMs=" + endMs
                + " speed=" + speed + " stretchMode=" + stretchMode + "\n";
        try (OutputStream out = new FileOutputStream(outOgg)) {
            out.write(marker.getBytes("UTF-8"));
        } catch (IOException e) {
            return false;
        }
        android.util.Log.w("HostStub", "renderToOgg 是主机桩：只写了占位文件，产物里的 base.ogg 是假的，不许装机");
        return true;
    }

    static File copyAsset(Context ctx, String assetPath, File dstDir, String name) {
        try {
            final byte[] raw = readAsset(ctx, assetPath);
            //noinspection ResultOfMethodCallIgnored
            dstDir.mkdirs();
            final File dst = new File(dstDir, name);
            Files.write(dst.toPath(), raw);
            return dst;
        } catch (IOException e) {
            throw new RuntimeException("copyAsset 失败：" + assetPath, e);
        }
    }

    static byte[] readAsset(Context ctx, String assetPath) throws IOException {
        try (InputStream in = ctx.getAssets().open(assetPath)) {
            return in.readAllBytes();
        }
    }

    /** Ogg：最后一个 granule 位置 / 采样率。不是 Ogg 或取不到就 -1。 */
    private static int oggDurationMs(File f) {
        try {
            final byte[] d = Files.readAllBytes(f.toPath());
            int rate = -1;
            long last = -1;
            int i = 0;
            final int n = d.length;
            while (i + 27 <= n) {
                if (d[i] != 'O' || d[i + 1] != 'g' || d[i + 2] != 'g' || d[i + 3] != 'S') {
                    i++;
                    continue;
                }
                long gp = 0;
                for (int b = 7; b >= 0; b--) gp = (gp << 8) | (d[i + 6 + b] & 0xffL);
                final int nseg = d[i + 26] & 0xff;
                if (i + 27 + nseg > n) break;
                final int body = i + 27 + nseg;
                if (rate < 0 && body + 16 <= n
                        && d[body] == 0x01 && d[body + 1] == 'v' && d[body + 2] == 'o'
                        && d[body + 3] == 'r' && d[body + 4] == 'b' && d[body + 5] == 'i'
                        && d[body + 6] == 's') {
                    rate = (d[body + 12] & 0xff) | ((d[body + 13] & 0xff) << 8)
                            | ((d[body + 14] & 0xff) << 16) | ((d[body + 15] & 0xff) << 24);
                }
                if (gp > 0) last = gp;
                int payload = 0;
                for (int k = 0; k < nseg; k++) payload += d[i + 27 + k] & 0xff;
                i = body + payload;
            }
            if (rate <= 0 || last <= 0) return -1;
            return (int) Math.round(last * 1000.0 / rate);
        } catch (Exception e) {
            return -1;
        }
    }

    private AudioTools() {}
}
