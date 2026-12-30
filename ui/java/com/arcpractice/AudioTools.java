package com.arcpractice;

import android.content.Context;
import android.media.MediaCodec;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.ShortBuffer;

/**
 * 音频：解码 OGG/Vorbis → 裁剪 → 变速 → 编成真 Ogg Vorbis 写回曲包。
 *
 * 为什么必须重编码成 Ogg：模块的导入器接受 base.ogg / base.wav（CustomChartConfig.h 的
 * kAudioFileNames），但引擎只按 Ogg 解析：把 PCM WAV 命名成 base.ogg 能让 FMOD 打开
 * （不报格式错），引擎随后却在 GL 线程空指针闪退（实测）。安卓自带 Vorbis **解码**
 * （MediaCodec）却没有编码器，所以 libogg+libvorbis 编进了 libarc_helper.so。
 *
 * 两种变速方式（需求方实测反馈："音频很怪、和 B 站减速谱不一样"）：
 *   · {@link #STRETCH_TAPE} 直接变速：输出第 n 帧读源位置 n×speed，三次插值。
 *     时长严格 = round(源帧数/speed)，单一全局映射 ⇒ **无接缝、无漂移**，零算法失真；
 *     音调随倍率下降 —— 这正是"把歌放慢"的听感。
 *   · {@link #STRETCH_KEEP_PITCH} WSOLA 变速不变调：音高保持，代价是逐窗
 *     round 与重叠相加带来的接缝/轻微颗粒感。
 *
 * 实测踩过的坑：
 *   1) **内存**：早先一次性把整曲解成 short[]、又开两个等长 float[] 做重叠相加，
 *      需求方实测直接 OutOfMemoryError（要 76 MB）。现在**分窗处理 + 流式编码**，
 *      峰值内存降到几 MB。
 *   2) **对齐**：`seekTo` 之后解码器不一定从你要的那一刻开始（Vorbis 按 granule 定位），
 *      早先按"开始时刻"硬丢样本会多丢一截 ⇒ 音画错位。现在用输出缓冲的
 *      presentationTimeUs 算出真实起点再裁。
 *   3) **分窗 WSOLA 的长度误差**：每窗各自 round，实测 60.7 s 的目标产出 60.45 s
 *      （短 0.41% ⇒ 到曲子末尾音画差 ~250 ms）。直接变速按全局帧号算，不存在这个误差。
 */
public final class AudioTools {

    private static final String LOG_TAG = "arcpractice";

    /** 每窗处理 20 秒：够小不爆内存，够大不至于太多接缝。 */
    private static final int WINDOW_MS = 20000;
    /** 接缝交叉淡化长度（仅 WSOLA 路径用）。 */
    private static final int SEAM_MS = 40;
    /** 直接变速一次交给编码器的帧数（native 侧还会再切成 2048 帧）。 */
    private static final int OGG_BLOCK_FRAMES = 4096;
    /** 直接变速每个解码窗口两侧的余量（毫秒）：给三次插值留邻居样本。 */
    private static final int MARGIN_MS = 4;
    /** seek 提前量：`SEEK_TO_PREVIOUS_SYNC` 对 Vorbis 按页对齐，直接 seek 到 startMs
     *  有可能落在请求区间**之后**（真机实测：起点不为 0 时窗口会少一截，拼起来出空洞）。 */
    private static final int SEEK_BACK_MS = 2000;
    /** 变速方式：直接变速（磁带式，音调随倍率下降，零算法失真）。 */
    public static final int STRETCH_TAPE = 0;
    /** 变速方式：WSOLA 变速不变调（音高保持，有接缝/颗粒感）。 */
    public static final int STRETCH_KEEP_PITCH = 1;

    public static final class Pcm {
        public short[] samples;   // 交错
        public int sampleRate;
        public int channels;
        /** 这批样本**实际**对应的起始时刻（毫秒）。解码器可能比请求的起点早/晚，
         *  调用方必须按它换算，不能假定"返回的第一帧就是请求的起点"。 */
        public int startMs;
    }

    private AudioTools() {}

    // ------------------------------------------------------------ 解码

    /**
     * 解码 [startMs, endMs) 为 16bit PCM（交错）。endMs <= 0 表示到结尾。
     * 起点用解码输出的 presentationTimeUs 校准，保证"从哪一刻开始"是准的。
     */
    public static Pcm decodeRange(File file, int startMs, int endMs) throws IOException {
        MediaExtractor extractor = new MediaExtractor();
        MediaCodec codec = null;
        try {
            extractor.setDataSource(file.getAbsolutePath());
            int track = -1;
            MediaFormat format = null;
            for (int i = 0; i < extractor.getTrackCount(); i++) {
                MediaFormat f = extractor.getTrackFormat(i);
                String mime = f.getString(MediaFormat.KEY_MIME);
                if (mime != null && mime.startsWith("audio/")) {
                    track = i;
                    format = f;
                    break;
                }
            }
            if (track < 0 || format == null) throw new IOException("no audio track");
            extractor.selectTrack(track);
            // seek 提前 SEEK_BACK_MS：Vorbis 的同步点按页对齐，直接 seek 到 startMs
            // 可能落在请求区间之后 ⇒ 每个窗口都少一截 ⇒ 相邻窗口之间出现空洞。
            if (startMs > 0) {
                extractor.seekTo(Math.max(0, startMs - SEEK_BACK_MS) * 1000L,
                        MediaExtractor.SEEK_TO_PREVIOUS_SYNC);
            }

            int sampleRate = format.getInteger(MediaFormat.KEY_SAMPLE_RATE);
            int channels = format.getInteger(MediaFormat.KEY_CHANNEL_COUNT);
            final long startUs = startMs * 1000L;
            final long endUs = endMs > 0 ? endMs * 1000L : Long.MAX_VALUE;

            codec = MediaCodec.createDecoderByType(format.getString(MediaFormat.KEY_MIME));
            codec.configure(format, null, null, 0);
            codec.start();

            ByteArrayOutputStream out = new ByteArrayOutputStream(1 << 22);
            MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
            boolean inputDone = false;
            boolean outputDone = false;
            long firstPtsUs = -1;
            long coveredUs = -1;   // 已收集样本覆盖到的时刻

            while (!outputDone) {
                if (!inputDone) {
                    int inIndex = codec.dequeueInputBuffer(10000);
                    if (inIndex >= 0) {
                        ByteBuffer buf = codec.getInputBuffer(inIndex);
                        int size = buf == null ? -1 : extractor.readSampleData(buf, 0);
                        long stamp = extractor.getSampleTime();
                        if (size < 0 || (endMs > 0 && stamp > endUs)) {
                            codec.queueInputBuffer(inIndex, 0, 0, 0,
                                    MediaCodec.BUFFER_FLAG_END_OF_STREAM);
                            inputDone = true;
                        } else {
                            codec.queueInputBuffer(inIndex, 0, size, stamp, 0);
                            extractor.advance();
                        }
                    }
                }
                int outIndex = codec.dequeueOutputBuffer(info, 10000);
                if (outIndex >= 0) {
                    if (info.size > 0) {
                        if (firstPtsUs < 0) firstPtsUs = info.presentationTimeUs;
                        ByteBuffer buf = codec.getOutputBuffer(outIndex);
                        if (buf != null) {
                            buf.position(info.offset);
                            buf.limit(info.offset + info.size);
                            byte[] chunk = new byte[info.size];
                            buf.get(chunk);
                            out.write(chunk);
                            final int ch = Math.max(1, channels);
                            final int frames = info.size / 2 / ch;
                            final long totalFrames = out.size() / 2 / ch;
                            coveredUs = firstPtsUs + totalFrames * 1000000L
                                    / Math.max(1, sampleRate);
                        }
                    }
                    codec.releaseOutputBuffer(outIndex, false);
                    if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) outputDone = true;
                    // 覆盖到请求区间末尾就够（不是"见到越界的输入包就收手"——
                    // 那会把 [最后一个包, endMs) 这段整段丢掉）
                    if (endMs > 0 && coveredUs >= endUs) outputDone = true;
                } else if (outIndex == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    MediaFormat f = codec.getOutputFormat();
                    sampleRate = f.getInteger(MediaFormat.KEY_SAMPLE_RATE);
                    channels = f.getInteger(MediaFormat.KEY_CHANNEL_COUNT);
                }
            }

            byte[] raw = out.toByteArray();
            ShortBuffer sb = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN).asShortBuffer();
            short[] all = new short[sb.remaining()];
            sb.get(all);

            final int ch = Math.max(1, channels);
            final long baseUs = firstPtsUs < 0 ? 0 : firstPtsUs;
            final int from = (int) Math.max(0, Math.min(all.length,
                    (startUs - baseUs) * sampleRate / 1000000L * ch));
            int to = all.length;
            if (endMs > 0) {
                to = (int) Math.max(0, Math.min(all.length,
                        (endUs - baseUs) * sampleRate / 1000000L * ch));
            }
            if (to < from) to = from;
            short[] trimmed = new short[to - from];
            System.arraycopy(all, from, trimmed, 0, trimmed.length);

            Pcm pcm = new Pcm();
            pcm.samples = trimmed;
            pcm.sampleRate = sampleRate;
            pcm.channels = channels;
            // 真实起点：解码器开始的位置 + 被裁掉的那段
            pcm.startMs = (int) ((baseUs + (long) (from / ch) * 1000000L
                    / Math.max(1, sampleRate)) / 1000L);
            final int wantFrames = endMs > 0 ? (endMs - startMs) * sampleRate / 1000 : -1;
            if (wantFrames > 0 && trimmed.length / ch < wantFrames) {
                Log.w(LOG_TAG, "解码窗口偏短：要 " + wantFrames + " 帧，实得 " + (trimmed.length / ch)
                        + " 帧（请求 " + startMs + "~" + endMs + " ms，实际起点 " + pcm.startMs
                        + " ms）");
            }
            return pcm;
        } catch (Exception e) {
            throw new IOException("decode failed: " + e, e);
        } finally {
            try {
                if (codec != null) {
                    codec.stop();
                    codec.release();
                }
            } catch (Exception ignored) {
            }
            extractor.release();
        }
    }

    public static Pcm decode(File file) throws IOException {
        return decodeRange(file, 0, 0);
    }

    public static int durationMs(Pcm pcm) {
        final int ch = Math.max(1, pcm.channels);
        if (pcm.sampleRate <= 0) return 0;
        return (int) ((double) (pcm.samples.length / ch) / pcm.sampleRate * 1000.0);
    }

    /**
     * 源音频文件的时长（ms）；读不到返回 0。
     *
     * <p>为什么需要它：官方有些"演出谱"把物件时间写到**音频之外**（负 BPM 段的死物件，
     * 玩家永远判定不到）——实测 552 首里有 28 首，例如 `testify[BYD]` 最后物件在 263539 ms
     * 而音频只有 176629 ms（差 87 秒）。我们的切片器会把"最后一个物件的时间"当成真实范围，
     * 于是让渲染器去产出根本不存在的时长。生成前用它把区间夹紧（见 PracticeGenerator）。
     */
    public static int durationMs(File file) {
        MediaExtractor ex = new MediaExtractor();
        try {
            ex.setDataSource(file.getAbsolutePath());
            for (int i = 0; i < ex.getTrackCount(); i++) {
                MediaFormat f = ex.getTrackFormat(i);
                String mime = f.getString(MediaFormat.KEY_MIME);
                if (mime != null && mime.startsWith("audio/") && f.containsKey(MediaFormat.KEY_DURATION)) {
                    return (int) (f.getLong(MediaFormat.KEY_DURATION) / 1000L);
                }
            }
        } catch (Exception e) {
            Log.w(LOG_TAG, "读源音频时长失败：" + e);
        } finally {
            try {
                ex.release();
            } catch (Exception ignored) {
            }
        }
        return 0;
    }

    // ------------------------------------------------------------ 变速

    /**
     * WSOLA 变速不变调（对整段做，长度 = round(输入 / speed)）。
     *
     * 每一帧在"上一帧尾部"附近做互相关找相位最接近的起点再重叠相加 ——
     * 拼接处不跳变，也不会逐帧累积漂移（早先取错区域，听感是"沙沙"且鼓点越走越偏）。
     *
     * 只在**窗口内**调用（20 秒量级），所以峰值内存很小。
     */
    public static short[] stretch(Pcm pcm, short[] in, double speed) {
        if (Math.abs(speed - 1.0) < 1e-9 || in.length == 0) return in;
        final int ch = Math.max(1, pcm.channels);
        final int frameFrames = 1024;
        final int frame = frameFrames * ch;
        if (in.length < frame * 2) return in;
        final int overlap = (frameFrames / 2) * ch;
        final int hopOut = frame - overlap;
        int hopIn = (int) Math.round(hopOut * speed);
        if (hopIn <= 0) hopIn = ch;
        final int search = Math.max(ch, (int) (hopIn * 0.25));
        final int target = (int) Math.round((double) in.length / speed);

        final float[] win = new float[frame];
        for (int i = 0; i < frame; i++) {
            win[i] = (float) (0.5 * (1.0 - Math.cos(2.0 * Math.PI * i / (frame - 1))));
        }
        final short[] out = new short[target];
        final float[] norm = new float[target];

        int inPos = 0;
        int prevIn = 0;
        int outPos = 0;
        boolean first = true;
        while (inPos + frame <= in.length && outPos < target) {
            if (!first) {
                final int tail = prevIn + frame - overlap;
                final int nominal = inPos;
                final int from = Math.max(0, Math.min(nominal - search, in.length - frame));
                final int to = Math.max(0, Math.min(nominal + search, in.length - frame));
                int best = nominal;
                double bestScore = Double.NEGATIVE_INFINITY;
                for (int cand = from; cand <= to; cand += ch) {
                    double score = 0;
                    for (int i = 0; i < overlap; i++) {
                        score += (double) in[tail + i] * in[cand + i];
                    }
                    if (score > bestScore) {
                        bestScore = score;
                        best = cand;
                    }
                }
                inPos = best;
            }
            final int limit = Math.min(frame, target - outPos);
            for (int i = 0; i < limit; i++) {
                final float w = win[i];
                out[outPos + i] += (short) Math.max(Short.MIN_VALUE, Math.min(Short.MAX_VALUE,
                        Math.round(in[inPos + i] * w)));
                norm[outPos + i] += w * w;
            }
            prevIn = inPos;
            inPos += hopIn;
            outPos += hopOut;
            first = false;
        }
        for (int i = 0; i < target; i++) {
            if (norm[i] > 1e-4f) {
                double value = out[i] / norm[i];
                out[i] = (short) Math.max(Short.MIN_VALUE, Math.min(Short.MAX_VALUE,
                        Math.round(value)));
            }
        }
        return out;
    }

    // ------------------------------------------------------------ 渲染

    /** 渲染结果：写好的 WAV 与统计。 */
    public static final class Rendered {
        public File wav;
        public int sampleRate;
        public int channels;
        public int outMs;
        public boolean reusedSource;   // true = 没重编码，可直接用原 OGG
    }

    /**
     * 一步到位：分窗解码 → （可选）变速 → 流式写 WAV。
     * 内存与曲长无关（每窗 ~几 MB），这是修 OutOfMemoryError 的关键。
     */
    public static Rendered renderToWav(File src, int startMs, int endMs, double speed, File outWav)
            throws IOException {
        // 先探一次总长与格式（解码第一小段就够）
        Pcm probe = decodeRange(src, startMs, Math.min(endMs > 0 ? endMs : Integer.MAX_VALUE,
                startMs + WINDOW_MS));
        final int sampleRate = probe.sampleRate;
        final int channels = Math.max(1, probe.channels);
        final int windowFrames = Math.max(1, sampleRate * WINDOW_MS / 1000) * channels;
        final int seam = Math.max(channels, sampleRate * SEAM_MS / 1000) * channels;

        // 目标总帧数：用同一段窗口累加得到（保证与逐窗输出严格一致）
        long totalOutFrames = 0;
        {
            int pos = startMs;
            int guard = 0;
            while (guard++ < 4096) {
                int end = endMs > 0 ? Math.min(endMs, pos + WINDOW_MS) : pos + WINDOW_MS;
                Pcm win = decodeRange(src, pos, end);
                int frames = win.samples.length / channels;
                if (frames == 0) break;
                totalOutFrames += Math.round(frames / speed);
                if (endMs <= 0 && frames < windowFrames / channels) break;
                pos = end;
                if (endMs > 0 && pos >= endMs) break;
            }
        }

        try (DataOutputStream os = new DataOutputStream(new FileOutputStream(outWav))) {
            writeWavHeader(os, totalOutFrames * channels * 2L, sampleRate, channels, 16);
            short[] carry = null;
            int pos = startMs;
            int guard = 0;
            while (guard++ < 4096) {
                final int end = endMs > 0 ? Math.min(endMs, pos + WINDOW_MS) : pos + WINDOW_MS;
                Pcm win = decodeRange(src, pos, end);
                final int frames = win.samples.length / channels;
                if (frames == 0) break;
                short[] chunk = win.samples;
                if (Math.abs(speed - 1.0) > 1e-9) {
                    chunk = stretch(win, win.samples, speed);
                }
                if (carry != null) {
                    // 接缝交叉淡化，避免窗与窗之间的咔哒
                    final int n = Math.min(seam, Math.min(carry.length, chunk.length));
                    for (int i = 0; i < n; i++) {
                        final double t = (double) i / Math.max(1, n);
                        chunk[i] = (short) Math.round(carry[carry.length - n + i] * (1 - t)
                                + chunk[i] * t);
                    }
                }
                writeSamples(os, chunk, channels);
                carry = chunk;
                if (endMs <= 0 && frames < windowFrames / channels) break;
                pos = end;
                if (endMs > 0 && pos >= endMs) break;
            }
        }

        Rendered r = new Rendered();
        r.wav = outWav;
        r.sampleRate = sampleRate;
        r.channels = channels;
        r.outMs = (int) (totalOutFrames / channels * 1000L / sampleRate);
        r.reusedSource = false;
        return r;
    }

    private static void writeSamples(OutputStream os, short[] samples, int channels)
            throws IOException {
        byte[] buf = new byte[1 << 16];
        ByteBuffer bb = ByteBuffer.wrap(buf).order(ByteOrder.LITTLE_ENDIAN);
        int i = 0;
        while (i < samples.length) {
            bb.clear();
            int n = Math.min(buf.length / 2, samples.length - i);
            for (int k = 0; k < n; k++) bb.putShort(samples[i + k]);
            os.write(buf, 0, n * 2);
            i += n;
        }
    }

    private static void writeWavHeader(DataOutputStream os, long dataBytes, int sampleRate,
                                       int channels, int bits) throws IOException {
        final int byteRate = sampleRate * channels * bits / 8;
        final int blockAlign = channels * bits / 8;
        os.writeBytes("RIFF");
        writeLeInt(os, (int) Math.min(0xFFFFFFFFL, 36 + dataBytes));
        os.writeBytes("WAVE");
        os.writeBytes("fmt ");
        writeLeInt(os, 16);
        writeLeShort(os, 1);
        writeLeShort(os, channels);
        writeLeInt(os, sampleRate);
        writeLeInt(os, byteRate);
        writeLeShort(os, blockAlign);
        writeLeShort(os, bits);
        os.writeBytes("data");
        writeLeInt(os, (int) Math.min(0xFFFFFFFFL, dataBytes));
    }

    private static void writeLeInt(DataOutputStream os, int value) throws IOException {
        os.write(value & 0xFF);
        os.write((value >> 8) & 0xFF);
        os.write((value >> 16) & 0xFF);
        os.write((value >> 24) & 0xFF);
    }

    private static void writeLeShort(DataOutputStream os, int value) throws IOException {
        os.write(value & 0xFF);
        os.write((value >> 8) & 0xFF);
    }

    // ------------------------------------------------------------ OGG 编码（native）
    //
    // 引擎只吃 Ogg Vorbis：把 PCM WAV 命名为 base.ogg 虽然能让 FMOD 打开（不报格式错），
    // 但引擎随后按 Ogg 解析时会在 GL 线程空指针闪退（实测）。
    // 安卓没有 Vorbis 编码器，所以 libogg+libvorbis 编进了 libarc_helper.so，
    // 由这三个 JNI 入口流式编码（分窗喂 PCM，峰值内存仍是几 MB）。

    private static native int nativeOggBegin(String path, int channels, int sampleRate);
    private static native boolean nativeOggWrite(int handle, short[] pcm, int frames);
    private static native boolean nativeOggEnd(int handle);

    // 变速不变调：模块里编了 MIT 许可的 Signalsmith Stretch（header-only）。
    // 自研 WSOLA 只是退路（听感被需求方判为"很怪"）。
    private static native int nativeStretchBegin(int channels, int sampleRate, double speed,
                                                 int leadFrames);
    private static native short[] nativeStretchFeed(int handle, short[] pcm, int frames);
    private static native short[] nativeStretchEnd(int handle);
    /** 收尾前需要补喂的静音帧数（库的内部输入延迟）。 */
    private static native int nativeStretchLatency(int handle);

    /**
     * 按 OGG_BLOCK_FRAMES 攒块写进编码器，并把总帧数锁在 limitFrames（多截少补）。
     *
     * ⚠️ D6 无缝循环的"交叉淡化"在这里**试过并撤掉了**（留证，别再走一遍）：
     * 想法是"末尾 64 帧与开头 64 帧交叉淡化，并让末样本 == 首样本"。
     * 离线逐帧验证脚本 `tools/XfadeVerify.java` 证明它**数学上不成立**：
     * `w=k/(n−1)` 确实让末样本等于**首样本**，但回卷落差随即变成
     * `|首样本 − 首样本自身邻域|`，实测又回到几千（原始量化单位），
     * 而原本的落差只是 `|首样本 − 末样本|` —— 落差没有消失，只是从
     * "尾部邻域"转移到了"开头邻域"。
     *
     * 唯一物理上正确的做法是**把切割点移到波形相位对齐处**
     * （PC 侧 `tools/d6_loop_probe.py::find_aligned_cut` 已实现：
     * 落差 0.52858 → 0.00049），但它会改变段长 ⇒ 需需求方拍板
     * （三方案见 `计划A-无需反汇编.md` A7）。
     * 所以本类**不做**任何接缝处理：输出与输入逐样本一致。
     */
    private static final class OggSink {
        private final int handle;
        private final int channels;
        private final int frameLimit;
        private final short[] block;
        private int blockFrames = 0;
        private long written = 0;
        private boolean failed = false;

        OggSink(int handle, int channels, long limitFrames) {
            this.handle = handle;
            this.channels = channels;
            this.frameLimit = (int) Math.min(Integer.MAX_VALUE, Math.max(0, limitFrames));
            this.block = new short[OGG_BLOCK_FRAMES * channels];
        }

        boolean push(short[] samples, int frames) {
            int off = 0;
            while (off < frames && !failed) {
                final int room = Math.min(Math.min(block.length / channels - blockFrames,
                        frames - off), frameLimit - (int) written);
                if (room <= 0) break;
                System.arraycopy(samples, off * channels, block, blockFrames * channels,
                        room * channels);
                blockFrames += room;
                off += room;
                written += room;
                if (blockFrames == block.length / channels && !flushBlock()) return false;
            }
            return !failed;
        }

        private boolean flushBlock() {
            if (blockFrames == 0) return true;
            final boolean ok = nativeOggWrite(handle, block, blockFrames);
            if (!ok) failed = true;
            blockFrames = 0;
            return ok;
        }

        /** 收尾：不足 expectedFrames 就补静音（并记日志），够了就正常冲块。 */
        boolean finish(long expectedFrames) {
            if (written < expectedFrames) {
                final long deficit = expectedFrames - written;
                Log.w(LOG_TAG, "变速输出比目标少 " + deficit + " 帧（" + (deficit * 1000L / 44100)
                        + " ms），末尾补静音");
                final short[] zeros = new short[Math.min(65536, (int) Math.min(deficit,
                        Integer.MAX_VALUE)) * channels];
                long left = deficit;
                while (left > 0 && !failed) {
                    final int n = (int) Math.min(left, zeros.length / channels);
                    if (!push(zeros, n)) break;
                    left -= n;
                }
            }
            return flushBlock() && !failed;
        }

        long written() {
            return written;
        }
    }

    /**
     * 分窗解码 → 变速 → 送 native 编码成真 Ogg Vorbis（默认：直接变速）。
     * @return 编码器可用且成功时 true；native 不可用/失败时 false（调用方应放弃生成而不是写出坏文件）
     */
    public static boolean renderToOgg(File src, int startMs, int endMs, double speed, File outOgg)
            throws IOException {
        return renderToOgg(src, startMs, endMs, speed, outOgg, STRETCH_TAPE);
    }

    /** 同上，但可以指定变速方式（见 {@link #STRETCH_TAPE} / {@link #STRETCH_KEEP_PITCH}）。 */
    public static boolean renderToOgg(File src, int startMs, int endMs, double speed, File outOgg,
                                      int stretchMode) throws IOException {
        // 下面这次首窗探测会把**整个源 ogg** 读一遍：2026-10-19 真机实测单独占 2.3–2.6 s，
        // 所以进度文案在这一段只能说"重编码中"，说不了第几格。
        final long tProbe = System.currentTimeMillis();
        Pcm probe = decodeRange(src, startMs, Math.min(endMs > 0 ? endMs : Integer.MAX_VALUE,
                startMs + WINDOW_MS));
        Log.i(LOG_TAG, "W4计时·首窗探测完成（读源+解码 " + (System.currentTimeMillis() - tProbe)
                + " ms）区间 " + startMs + "~" + endMs + " ms，倍率 " + speed);
        final int sampleRate = probe.sampleRate;
        final int channels = Math.max(1, probe.channels);
        final int handle;
        try {
            handle = nativeOggBegin(outOgg.getAbsolutePath(), channels, sampleRate);
        } catch (UnsatisfiedLinkError e) {
            Log.w(LOG_TAG, "nativeOggBegin 不可用：" + e);
            return false;
        }
        if (handle == 0) {
            Log.w(LOG_TAG, "nativeOggBegin 失败（编码器初始化不成功）");
            return false;
        }

        boolean ok;
        final long t0 = System.currentTimeMillis();
        try {
            if (Math.abs(speed - 1.0) < 1e-9 || stretchMode == STRETCH_TAPE) {
                ok = renderTapeToOgg(src, startMs, endMs, speed, handle, sampleRate, channels);
            } else if (renderStretchToOgg(src, startMs, endMs, speed, handle, sampleRate, channels)) {
                ok = true;
            } else {
                // native 库不可用（老 .so）时才退回自研 WSOLA
                ok = renderWsolaToOgg(src, startMs, endMs, speed, handle, sampleRate, channels);
            }
        } catch (IOException e) {
            nativeOggEnd(handle);
            throw e;
        }
        if (!ok) {
            nativeOggEnd(handle);
            Log.w(LOG_TAG, "音频渲染失败（方式 " + stretchMode + "，倍率 " + speed + "）");
            return false;
        }
        final boolean closed = nativeOggEnd(handle);
        Log.i(LOG_TAG, "音频完成：方式 " + (stretchMode == STRETCH_TAPE ? "直接变速" : "保持音调")
                + "，倍率 " + speed + "，用时 " + (System.currentTimeMillis() - t0) + " ms，"
                + "编码器收尾 " + closed);
        return closed;
    }

    /**
     * 直接变速（磁带式）：输出第 n 帧 = 源位置 (s0 + n×speed) 处的三次插值。
     *
     * 输出长度严格 = round(源帧数 / speed)，且映射是**全局**的（不按窗各自取整）：
     * 每窗只负责"插值点落在本窗内"的那些输出帧，所以既没有接缝也不需要交叉淡化。
     */
    private static boolean renderTapeToOgg(File src, int startMs, int endMs, double speed,
                                           int handle, int sampleRate, int channels)
            throws IOException {
        final long s0 = Math.round(startMs * (double) sampleRate / 1000.0);
        final long s1 = endMs > 0 ? Math.round(endMs * (double) sampleRate / 1000.0)
                : totalFrames(src, sampleRate);
        if (s1 <= s0) {
            Log.w(LOG_TAG, "直接变速：切片长度非法 s0=" + s0 + " s1=" + s1);
            return false;
        }
        final long srcFrames = s1 - s0;
        final long outFrames = Math.round(srcFrames / speed);
        final short[] block = new short[OGG_BLOCK_FRAMES * channels];
        int blockFrames = 0;
        long produced = 0;
        int windows = 0;
        int stalled = 0;
        int rewinds = 0;
        int pos = startMs;
        int guard = 0;
        while (produced < outFrames && guard++ < 8192) {
            final int windowEnd = endMs > 0 ? Math.min(endMs, pos + WINDOW_MS) : pos + WINDOW_MS;
            if (windowEnd <= pos) break;
            // 解码窗口前后各留几毫秒余量：三次插值要读 A-1..A+2，窗口边界那几帧的邻居
            // 落在相邻窗里。不留余量的话边界的输出帧既不被本窗接受、也不被下一窗覆盖
            // ⇒ 要么少帧、要么下标越界（实测 ArrayIndexOutOfBoundsException: index=-4）。
            final int decFrom = Math.max(0, pos - MARGIN_MS);
            final int decTo = windowEnd + MARGIN_MS;
            Pcm win = decodeRange(src, decFrom, decTo);
            final int winFrames = win.samples.length / channels;
            if (winFrames <= 0) break;
            windows++;
            // 用**实际**起点换算，而不是假定"返回的第一帧就是 decFrom"
            final long a0 = Math.round(win.startMs * (double) sampleRate / 1000.0);
            final int requested = (int) ((long) (decTo - decFrom) * sampleRate / 1000);
            // 末尾窗口：解码本来就到文件尾，插值右侧用边界样本顶上，否则尾巴会少几帧
            final boolean lastWindow = (endMs > 0 && windowEnd >= endMs)
                    || (endMs <= 0 && winFrames < requested - 2);
            final long producedBefore = produced;
            boolean rewind = false;
            while (produced < outFrames) {
                final double a = s0 + produced * speed;
                final long i = (long) Math.floor(a);
                final int j = (int) (i - a0);
                if (j >= winFrames) break;
                if (j < 0) {
                    // 本窗实际起点晚于待产出的帧 ⇒ 往回退一窗重解（不再直接放弃）
                    rewind = true;
                    break;
                }
                if (j + 2 >= winFrames && !lastWindow) break;   // 右侧不够，交给下一个窗口
                final int jm1 = j > 0 ? j - 1 : 0;              // 全场第 0 帧用 0 号样本顶上
                final int jp1 = Math.min(j + 1, winFrames - 1);
                final int jp2 = Math.min(j + 2, winFrames - 1);
                final double t = a - i;
                for (int c = 0; c < channels; c++) {
                    final double y0 = win.samples[jm1 * channels + c];
                    final double y1 = win.samples[j * channels + c];
                    final double y2 = win.samples[jp1 * channels + c];
                    final double y3 = win.samples[jp2 * channels + c];
                    final double v = y1 + 0.5 * t * (y2 - y0 + t * (2.0 * y0 - 5.0 * y1
                            + 4.0 * y2 - y3 + t * (3.0 * (y1 - y2) + y3 - y0)));
                    block[blockFrames * channels + c] = (short) Math.max(Short.MIN_VALUE,
                            Math.min(Short.MAX_VALUE, Math.round(v)));
                }
                blockFrames++;
                produced++;
                if (blockFrames == OGG_BLOCK_FRAMES) {
                    if (!nativeOggWrite(handle, block, blockFrames)) return false;
                    blockFrames = 0;
                }
            }
            // 解码窗口比预期短时会推不动进度，连续几窗没进展就直接判失败（别空转到 guard）
            if (rewind) {
                if (++rewinds > 8) {
                    Log.w(LOG_TAG, "直接变速：回退重解超过 8 次，放弃");
                    break;
                }
                pos = Math.max(startMs, pos - WINDOW_MS);
                continue;
            }
            if (produced == producedBefore && ++stalled > 3) {
                Log.w(LOG_TAG, "直接变速：连续 " + stalled + " 个窗口没有进展（解码长度异常）");
                break;
            } else if (produced != producedBefore) {
                stalled = 0;
            }
            pos = windowEnd;
            if (endMs > 0 && pos >= endMs) break;
        }
        if (blockFrames > 0) {
            short[] tail = new short[blockFrames * channels];
            System.arraycopy(block, 0, tail, 0, tail.length);
            if (!nativeOggWrite(handle, tail, blockFrames)) return false;
        }
        Log.i(LOG_TAG, "直接变速：源 " + srcFrames + " 帧 → 目标 " + outFrames + " 帧，实出 "
                + produced + " 帧，窗数 " + windows + "，倍率 " + speed);
        if (produced < outFrames) {
            // 如实失败：长度对不上就宁可让上层报错，也不写出时长不对的谱面
            Log.w(LOG_TAG, "直接变速少出 " + (outFrames - produced) + " 帧，判定失败");
            return false;
        }
        return true;
    }

    /**
     * 变速不变调（native 里的 Signalsmith Stretch）：分窗解码 → 流式送库 → 攒块写编码器。
     *
     * 库的累计输出 = round(输入累计/speed)，所以按 round(源帧数/speed) 收尾截断/补零即可；
     * 内部状态跨窗连续，因此**没有接缝**（自研 WSOLA 需要交叉淡化，就是为这个）。
     * @return native 库可用且走完流程时 true；不可用时 false（调用方退回 WSOLA）
     */
    private static boolean renderStretchToOgg(File src, int startMs, int endMs, double speed,
                                              int handle, int sampleRate, int channels)
            throws IOException {
        final long s0 = Math.round(startMs * (double) sampleRate / 1000.0);
        final long s1 = endMs > 0 ? Math.round(endMs * (double) sampleRate / 1000.0)
                : totalFrames(src, sampleRate);
        if (s1 <= s0) {
            Log.w(LOG_TAG, "保持音调：切片长度非法 s0=" + s0 + " s1=" + s1);
            return false;
        }
        final long expectFrames = Math.round((s1 - s0) / speed);
        final OggSink sink = new OggSink(handle, channels, expectFrames);
        // ★ 建库推迟到第一次真正解码完：预热长度就是那一窗里 pos 之前的真实帧数。
        //   以前用库的 outputSeek 对齐延迟，但它只往 STFT 里写 60 ms 真实上下文（不足一个
        //   分析块）⇒ 起头实测掉 -6.5 dB（需求方：「不是平滑开始的，而是没有键的开始」）。
        int stretch = 0;
        int latency = 0;
        boolean warmed = false;
        int pos = startMs;
        int guard = 0;
        long fedFrames = 0;
        // W4 进度遮罩：进度条的分母就是这个窗口数（每格 = 20 s 源音频，实测每格约 3.5 s）。
        final int kTotal = endMs > startMs
                ? Math.max(1, (endMs - startMs + WINDOW_MS - 1) / WINDOW_MS) : 1;
        int winNo = 0;
        while (guard++ < 4096) {
            final int end = endMs > 0 ? Math.min(endMs, pos + WINDOW_MS) : pos + WINDOW_MS;
            if (end <= pos) break;
            // 多要 SEEK_BACK_MS 前导，再按**实际起点**裁出 [pos, end)：喂给库的必须是
            // 连续不重叠的 PCM（重叠喂就会把音频拉长一倍）。
            Pcm win = decodeRange(src, Math.max(0, pos - SEEK_BACK_MS), end);
            final int chFrames = win.samples.length / channels;
            final int skip = (int) Math.max(0,
                    (long) (pos - win.startMs) * sampleRate / 1000);
            final int want = (int) ((long) (end - pos) * sampleRate / 1000);
            final int take = Math.max(0, Math.min(want, chFrames - skip));
            // 实际能喂的前导帧数（解码被截断时比 skip 少）
            final int leadFrames = Math.min(skip, chFrames);

            if (stretch == 0) {
                try {
                    stretch = nativeStretchBegin(channels, sampleRate, speed, leadFrames);
                } catch (UnsatisfiedLinkError e) {
                    Log.w(LOG_TAG, "nativeStretchBegin 不存在：" + e);
                    return false;
                }
                if (stretch == 0) {
                    Log.w(LOG_TAG, "nativeStretchBegin 失败");
                    return false;
                }
                latency = nativeStretchLatency(stretch);
            }
            // 第一次把整窗（前导 + 内容）喂进去当预热，之后只喂 [pos, end)
            final boolean lead = !warmed;
            warmed = true;

            if (take <= 0) {
                Log.w(LOG_TAG, "保持音调：窗口 " + pos + "~" + end + " ms 没解出可用样本"
                        + "（实际起点 " + win.startMs + " ms，解出 " + chFrames + " 帧），跳过");
            } else if (take < want) {
                Log.w(LOG_TAG, "保持音调：窗口 " + pos + "~" + end + " ms 少 "
                        + (want - take) + " 帧（实际起点 " + win.startMs + " ms）");
            }
            final int from = lead ? 0 : skip;
            final int n = lead ? leadFrames + take : take;
            if (n > 0) {
                final short[] slice = new short[n * channels];
                System.arraycopy(win.samples, from * channels, slice, 0, slice.length);
                fedFrames += n;
                final short[] out = nativeStretchFeed(stretch, slice, n);
                if (out != null && out.length > 0 && !sink.push(out, out.length / channels)) {
                    nativeStretchEnd(stretch);
                    return false;
                }
            }
            Log.i(LOG_TAG, "W4计时·窗口 " + (++winNo) + "/" + kTotal + " 完成：" + pos + "~" + end
                    + " ms（喂 " + take + "/" + want + " 帧）");
            if (endMs <= 0 && take < want) break;
            pos = end;
            if (endMs > 0 && pos >= endMs) break;
        }
        if (stretch == 0) {
            Log.w(LOG_TAG, "保持音调：一个窗口都没解出来");
            return false;
        }
        // 固定长度素材在收尾前要再喂 inputLatency() 帧静音，让处理时间走到素材末尾，
        // 否则末尾会缺一截（实测少 18,618 帧 = 422 ms，只能靠补静音凑长度）。
        if (latency > 0) {
            final short[] silence = new short[latency * channels];
            final short[] out = nativeStretchFeed(stretch, silence, latency);
            if (out != null && out.length > 0) sink.push(out, out.length / channels);
        }
        final short[] tail = nativeStretchEnd(stretch);
        if (tail != null && tail.length > 0) {
            sink.push(tail, tail.length / channels);
        }
        final boolean ok = sink.finish(expectFrames);
        Log.i(LOG_TAG, "保持音调（Signalsmith）：喂 " + fedFrames + " 帧（含起头预热）@ " + sampleRate
                + " Hz，目标 " + expectFrames + " 帧，实写 " + sink.written() + " 帧，倍率 " + speed);
        return ok;
    }

    /** WSOLA 变速不变调（分窗 + 接缝淡化，历史路径，保留给"保持音调"选项）。 */    private static boolean renderWsolaToOgg(File src, int startMs, int endMs, double speed,
                                            int handle, int sampleRate, int channels)
            throws IOException {
        final int windowFrames = Math.max(1, sampleRate * WINDOW_MS / 1000) * channels;
        final int seam = Math.max(channels, sampleRate * SEAM_MS / 1000) * channels;
        short[] carry = null;
        long produced = 0;
        int pos = startMs;
        int guard = 0;
        while (guard++ < 4096) {
            final int end = endMs > 0 ? Math.min(endMs, pos + WINDOW_MS) : pos + WINDOW_MS;
            if (end <= pos) break;
            Pcm win = decodeRange(src, pos, end);
            final int frames = win.samples.length / channels;
            if (frames == 0) break;
            short[] chunk = stretch(win, win.samples, speed);
            if (carry != null) {
                final int n = Math.min(seam, Math.min(carry.length, chunk.length));
                for (int i = 0; i < n; i++) {
                    final double t = (double) i / Math.max(1, n);
                    chunk[i] = (short) Math.round(carry[carry.length - n + i] * (1 - t)
                            + chunk[i] * t);
                }
            }
            if (!nativeOggWrite(handle, chunk, chunk.length / channels)) return false;
            produced += chunk.length / channels;
            carry = chunk;
            if (endMs <= 0 && frames < windowFrames / channels) break;
            pos = end;
            if (endMs > 0 && pos >= endMs) break;
        }
        Log.i(LOG_TAG, "保持音调（WSOLA）：共出 " + produced + " 帧，倍率 " + speed);
        return true;
    }

    /** 源文件总帧数（拿不到时长时返回 0）。 */
    private static long totalFrames(File file, int sampleRate) throws IOException {
        MediaExtractor ex = new MediaExtractor();
        try {
            ex.setDataSource(file.getAbsolutePath());
            for (int i = 0; i < ex.getTrackCount(); i++) {
                MediaFormat f = ex.getTrackFormat(i);
                String mime = f.getString(MediaFormat.KEY_MIME);
                if (mime != null && mime.startsWith("audio/")) {
                    if (!f.containsKey(MediaFormat.KEY_DURATION)) return 0;
                    final long us = f.getLong(MediaFormat.KEY_DURATION);
                    return Math.round(us * sampleRate / 1000000.0);
                }
            }
        } catch (Exception e) {
            Log.w(LOG_TAG, "读源时长失败：" + e);
        } finally {
            ex.release();
        }
        return 0;
    }

    // ------------------------------------------------------------ 资产

    public static File copyAsset(Context ctx, String assetPath, File dstDir, String name)
            throws IOException {
        File out = new File(dstDir, name);
        try (InputStream in = ctx.getAssets().open(assetPath);
             OutputStream os = new FileOutputStream(out)) {
            byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) os.write(buf, 0, n);
        }
        return out;
    }

    public static byte[] readAsset(Context ctx, String assetPath) throws IOException {
        try (InputStream in = ctx.getAssets().open(assetPath)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream(1 << 16);
            byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            return out.toByteArray();
        }
    }
}
