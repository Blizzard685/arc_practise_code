// 平板本地 Ogg Vorbis 编码（练习面板用）。
//
// 为什么需要它：引擎只吃 Ogg Vorbis。实测把 PCM WAV 命名为 base.ogg 虽然能让
// FMOD 打开（不报格式错），但引擎后续按 Ogg 解析时在 GL 线程上空指针闪退。
// 安卓自带 Vorbis 解码（MediaCodec）却没有编码器，所以把 libogg + libvorbis
// 编进模块，由 Java 侧分窗喂 PCM 流式编码。
//
// 三个 JNI 入口（对应 com.arcpractice.AudioTools 的 native 声明）：
//   nativeOggBegin(String path, int channels, int sampleRate) -> int 句柄；0 = 失败
//   nativeOggWrite(int handle, short[] pcm, int frames)        -> boolean
//   nativeOggEnd(int handle)                                   -> boolean
//
// 关键约束（踩过的坑，别再改回去）：
//   libvorbis block.c 的 _preextrapolate_helper() 用
//   `alloca(v->pcm_current*sizeof(float))` 在**调用线程的栈上**开工作区，
//   而 v->pcm_current 会累积到"本次 vorbis_analysis_buffer() 请求的帧数"那么大。
//   Java 侧一次喂 20 秒 PCM（48 kHz 立体声 = 96 万帧）时，栈上要 3.84 MB，
//   但生成线程（arc-practice-ge）的栈只有约 1 MB → 撞栈保护页 →
//   SIGSEGV(SEGV_ACCERR)，崩在 _preextrapolate_helper 的 work 写入上。
//   （实测 tombstone：nativeOggWrite → vorbis_analysis_wrote → _preextrapolate_helper）
//   所以这里把任意长度的写入切成 kMaxWriteFrames 帧一块，每块都跑完
//   blockout/analysis/flushpacket 把 pcm_current 排空，让它始终停在几千帧量级。

#include <jni.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <ogg/ogg.h>
#include <vorbis/vorbisenc.h>

#include "utils/Log.h"

namespace {

// 每次交给 libvorbis 的帧数上限。官方 encoder_example.c 用 1024；
// 这里取 2048（= 长块长度）。栈上工作区约 8 KB，安全。
constexpr int kMaxWriteFrames = 2048;

struct Encoder {
    bool open = false;
    FILE *file = nullptr;
    ogg_stream_state stream{};
    vorbis_info info{};
    vorbis_comment comment{};
    vorbis_dsp_state dsp{};
    vorbis_block block{};
    long long frames_written = 0;
    long long packets_written = 0;
};

// 同一时刻只允许少量编码任务（面板是串行生成），用固定槽位省掉句柄表。
constexpr int kSlots = 2;
Encoder g_encoders[kSlots];

bool WritePage(FILE *file, ogg_page &page) {
    return std::fwrite(page.header, 1, static_cast<size_t>(page.header_len), file) ==
               static_cast<size_t>(page.header_len) &&
           std::fwrite(page.body, 1, static_cast<size_t>(page.body_len), file) ==
               static_cast<size_t>(page.body_len);
}

bool FlushPages(Encoder &enc) {
    ogg_page page;
    while (ogg_stream_pageout(&enc.stream, &page) != 0) {
        if (!WritePage(enc.file, page)) return false;
    }
    return true;
}

// 把已经喂进去的 PCM 尽可能地变成 packet 写出去。
// 必须每写完一小块就调用一次：blockout() 会推进 pcm_current，
// 从而把 _preextrapolate_helper() 的栈上工作区压在小尺寸。
bool DrainPackets(Encoder &enc) {
    ogg_packet packet;
    while (vorbis_analysis_blockout(&enc.dsp, &enc.block) == 1) {
        vorbis_analysis(&enc.block, nullptr);
        vorbis_bitrate_addblock(&enc.block);
        while (vorbis_bitrate_flushpacket(&enc.dsp, &packet) != 0) {
            ogg_stream_packetin(&enc.stream, &packet);
            ++enc.packets_written;
            if (!FlushPages(enc)) return false;
        }
    }
    return true;
}

} // namespace

extern "C" JNIEXPORT jint JNICALL
Java_com_arcpractice_AudioTools_nativeOggBegin(JNIEnv *env, jclass clazz, jstring path,
                                                      jint channels, jint sample_rate) {
    (void)clazz;
    if (!env || !path || channels <= 0 || sample_rate <= 0) return 0;
    const char *raw = env->GetStringUTFChars(path, nullptr);
    if (!raw) return 0;
    const std::string out_path(raw);
    env->ReleaseStringUTFChars(path, raw);

    for (int i = 0; i < kSlots; ++i) {
        Encoder &enc = g_encoders[i];
        if (enc.open) continue;
        std::memset(&enc, 0, sizeof(enc));
        enc.file = std::fopen(out_path.c_str(), "wb");
        if (!enc.file) {
            ARC_LOGE("Ogg encoder: cannot open %s", out_path.c_str());
            return 0;
        }
        vorbis_info_init(&enc.info);
        const int enc_rc = vorbis_encode_init_vbr(&enc.info, channels, sample_rate, 0.5f);
        if (enc_rc != 0) {
            ARC_LOGE("Ogg encoder: vorbis_encode_init_vbr(%d ch, %d Hz) failed rc=%d", channels,
                     static_cast<int>(sample_rate), enc_rc);
            vorbis_info_clear(&enc.info);
            std::fclose(enc.file);
            enc.file = nullptr;
            return 0;
        }
        vorbis_comment_init(&enc.comment);
        vorbis_comment_add_tag(&enc.comment, const_cast<char *>("ENCODER"),
                               const_cast<char *>("arc-practice"));
        const int ana_rc = vorbis_analysis_init(&enc.dsp, &enc.info);
        const int blk_rc = ana_rc == 0 ? vorbis_block_init(&enc.dsp, &enc.block) : -1;
        if (ana_rc != 0 || blk_rc != 0) {
            ARC_LOGE("Ogg encoder: init failed (analysis=%d block=%d)", ana_rc, blk_rc);
            vorbis_comment_clear(&enc.comment);
            vorbis_info_clear(&enc.info);
            std::fclose(enc.file);
            enc.file = nullptr;
            return 0;
        }
        ogg_stream_init(&enc.stream, std::rand());
        ogg_packet header, header_comment, header_code;
        vorbis_analysis_headerout(&enc.dsp, &enc.comment, &header, &header_comment, &header_code);
        ogg_stream_packetin(&enc.stream, &header);
        ogg_stream_packetin(&enc.stream, &header_comment);
        ogg_stream_packetin(&enc.stream, &header_code);
        ++enc.packets_written;
        ogg_page page;
        while (ogg_stream_flush(&enc.stream, &page) != 0) {
            if (!WritePage(enc.file, page)) break;
        }
        enc.open = true;
        ARC_LOGI("Ogg encoder %d started: %s (%d ch, %d Hz, chunk=%d frames)", i,
                 out_path.c_str(), static_cast<int>(channels), static_cast<int>(sample_rate),
                 kMaxWriteFrames);
        return i + 1;
    }
    ARC_LOGE("Ogg encoder: no free slot");
    return 0;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_arcpractice_AudioTools_nativeOggWrite(JNIEnv *env, jclass clazz, jint handle,
                                                      jshortArray pcm, jint frames) {
    (void)clazz;
    const int index = handle - 1;
    if (!env || index < 0 || index >= kSlots) return JNI_FALSE;
    Encoder &enc = g_encoders[index];
    if (!enc.open || frames <= 0) return JNI_FALSE;
    const jsize available = env->GetArrayLength(pcm);
    const int channels = enc.info.channels;
    if (channels <= 0 || available < frames * channels) {
        ARC_LOGE("Ogg encoder %d: short array (%d < %d*%d)", index, static_cast<int>(available),
                 static_cast<int>(frames), channels);
        return JNI_FALSE;
    }

    jshort *samples = env->GetShortArrayElements(pcm, nullptr);
    if (!samples) return JNI_FALSE;
    bool ok = true;
    for (int done = 0; done < frames; done += kMaxWriteFrames) {
        const int n = std::min(kMaxWriteFrames, frames - done);
        float **buffer = vorbis_analysis_buffer(&enc.dsp, n);
        if (!buffer) {
            ARC_LOGE("Ogg encoder %d: vorbis_analysis_buffer(%d) returned null", index, n);
            ok = false;
            break;
        }
        for (int ch = 0; ch < channels; ++ch) {
            const jshort *src = samples + static_cast<jsize>(done) * channels + ch;
            float *dst = buffer[ch];
            for (int i = 0; i < n; ++i) dst[i] = src[i * channels] / 32768.0f;
        }
        // wrote() 在 pcm_current+vals 超过 pcm_storage 时返回 OV_EINVAL 并丢弃数据，
        // 不检查就会静默丢音（此前正是这么写的）。
        const int wrote_rc = vorbis_analysis_wrote(&enc.dsp, n);
        if (wrote_rc != 0) {
            ARC_LOGE("Ogg encoder %d: vorbis_analysis_wrote(%d) rc=%d", index, n, wrote_rc);
            ok = false;
            break;
        }
        enc.frames_written += n;
        if (!DrainPackets(enc)) {
            ARC_LOGE("Ogg encoder %d: packet drain failed at frame %lld", index,
                     enc.frames_written);
            ok = false;
            break;
        }
    }
    env->ReleaseShortArrayElements(pcm, samples, JNI_ABORT);
    return ok ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_arcpractice_AudioTools_nativeOggEnd(JNIEnv *env, jclass clazz, jint handle) {
    (void)env;
    (void)clazz;
    const int index = handle - 1;
    if (index < 0 || index >= kSlots) return JNI_FALSE;
    Encoder &enc = g_encoders[index];
    if (!enc.open) return JNI_FALSE;

    vorbis_analysis_wrote(&enc.dsp, 0);
    bool ok = DrainPackets(enc);
    ogg_page page;
    while (ogg_stream_flush(&enc.stream, &page) != 0) {
        if (!WritePage(enc.file, page)) ok = false;
    }
    const long long frames = enc.frames_written;
    const long long packets = enc.packets_written;
    vorbis_block_clear(&enc.block);
    vorbis_dsp_clear(&enc.dsp);
    ogg_stream_clear(&enc.stream);
    vorbis_comment_clear(&enc.comment);
    vorbis_info_clear(&enc.info);
    if (std::fclose(enc.file) != 0) ok = false;
    enc.file = nullptr;
    enc.open = false;
    ARC_LOGI("Ogg encoder %d finished: %lld frames -> %lld packets, ok=%d", index, frames, packets,
             ok ? 1 : 0);
    return ok ? JNI_TRUE : JNI_FALSE;
}
