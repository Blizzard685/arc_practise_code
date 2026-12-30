// Signalsmith Stretch（MIT，header-only）流式"变速不变调"。
//
// 为什么要引第三方库：自研的 50% 重叠 WSOLA 被需求方判为"音频很怪"，而社区同类工具
// （ArcaeaSheetSpeedChanger）用的是 SoundTouch；这里选 MIT 许可的 Signalsmith Stretch，
// 效果就是"把歌整体放慢、音调不变"——B 站减速稿的听感（参考视频实测 α=1.000）。
//
// JNI（对应 com.arcpractice.AudioTools 的 native 声明）：
//   nativeStretchBegin(int channels, int sampleRate, double speed, int leadFrames) -> int 句柄（0=失败）
//   nativeStretchFeed(int handle, short[] pcm, int frames)         -> short[] 本次可取的输出
//   nativeStretchEnd(int handle)                                   -> short[] 收尾输出
//
// 帧数账：输出累计 = round(输入累计 / speed)；Java 侧按 round(源帧数/speed) 收尾截断/补零。
//
// ★ 2026-12-09 起头预热（需求方：「练习谱开始部分不是平滑开始的，而是没有键的开始」）：
//   以前用库的 `outputSeek()` 对齐延迟，但它只往 STFT 里写 `inputLatency()`=2646 帧（60 ms）
//   的真实上下文，不足一个分析块（`blockSamples()`=5292）⇒ 头几个分析窗大半是零填充，
//   实测 0.5x 时起头 60 ms 掉到 -6.5 dB。
//   现在**不用** `outputSeek`：调用方把切片起点之前 `leadFrames` 帧真实 PCM 一起喂进来当
//   预热，输出流开头丢掉 `round((leadFrames + seek_len) / speed)` 帧 —— 库因此在真正要
//   交付的第一个样本之前就已经跑满一个完整分析块。实测起头 RMS 拉平（0.5x：0.556/0.557/
//   0.556…，理想 0.566），而**对齐与旧实现完全一致**（+3.43 ms @0.5x、+2.41 ms @0.75x、
//   +2.01 ms @0.9x）。`leadFrames = 0`（切片从歌头开始）时没有可预热的音频，退化成冷启动。
//
// ⚠️ `process()` 的播放速率是**每次调用**由 `inputSamples/outputSamples` 反推的
//   （signalsmith-stretch.h:288），所以每次都必须按累计口径要满 `round(累计输入/speed)`
//   帧；预热那段只能**先收下来再丢**，不能少要 —— 少要会把速率推偏（实测会到 1.79x）。

#include <jni.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <vector>

// 第三方头文件不参与仓库的 warnings-as-failures 策略（同 rapidyaml/c4core 的处理）
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#include "signalsmith-stretch.h"
#pragma GCC diagnostic pop

#include "utils/Log.h"

namespace {

// 面板是串行生成，固定槽位足够（与 OggEncoder 一致）
constexpr int kSlots = 2;

struct Stretcher {
    signalsmith::stretch::SignalsmithStretch<float> engine;
    bool open = false;
    int channels = 0;
    int rate = 0;
    double speed = 1.0;
    long long discard = 0;      // 输出流开头要丢掉的帧数（预热 + 库的对齐量）
    long long dropped = 0;      // 已经丢掉的
    long long in_fed = 0;       // 已送进 process 的输入帧（含预热那段）
    long long out_asked = 0;    // 已向 process 要过的输出帧
    std::vector<float> pin;     // 本块输入的 planar 副本
    std::vector<float> pout;    // planar 输出
    std::vector<float> carry;   // 还没丢完的 planar 输出（每声道 carry_frames 帧）
    long long carry_frames = 0;
    std::vector<float *> inp;
    std::vector<float *> outp;
};

Stretcher *g_slots[kSlots] = {nullptr, nullptr};

void Planarize(const jshort *src, int frames, int channels, std::vector<float> &dst) {
    dst.resize(static_cast<size_t>(frames) * channels);
    for (int c = 0; c < channels; ++c) {
        float *out = dst.data() + static_cast<size_t>(c) * frames;
        for (int i = 0; i < frames; ++i) {
            out[i] = src[static_cast<size_t>(i) * channels + c] / 32768.0f;
        }
    }
}

jshortArray Interleaved(JNIEnv *env, const float *planar, long long frames, int channels,
                        long long offset) {
    const jsize count = static_cast<jsize>(frames) * channels;
    jshortArray arr = env->NewShortArray(count);
    if (!arr || count <= 0) return arr;
    std::vector<jshort> tmp(static_cast<size_t>(count));
    for (int c = 0; c < channels; ++c) {
        const float *in = planar + static_cast<size_t>(c) * (offset + frames) + offset;
        for (long long i = 0; i < frames; ++i) {
            float v = in[i] * 32768.0f;
            if (v > 32767.0f) v = 32767.0f;
            if (v < -32768.0f) v = -32768.0f;
            tmp[static_cast<size_t>(i) * channels + c] = static_cast<jshort>(std::lround(v));
        }
    }
    env->SetShortArrayRegion(arr, 0, count, tmp.data());
    return arr;
}

// 把 process/flush 产出的 planar 块收进 carry，先补齐 discard，再把剩下的整块交出去。
jshortArray Collect(JNIEnv *env, Stretcher *s, const std::vector<float> &block, long long frames) {
    const int ch = s->channels;
    if (frames <= 0) return env->NewShortArray(0);
    const long long old = s->carry_frames;
    const long long total = old + frames;
    s->carry.resize(static_cast<size_t>(total) * ch);
    for (int c = 0; c < ch; ++c) {
        std::memcpy(s->carry.data() + static_cast<size_t>(c) * total + old,
                    block.data() + static_cast<size_t>(c) * frames,
                    sizeof(float) * static_cast<size_t>(frames));
    }
    s->carry_frames = total;

    const long long want_drop = s->discard - s->dropped;
    const long long drop = std::max(0LL, std::min(total, want_drop));
    s->dropped += drop;
    const long long give = total - drop;
    jshortArray arr = Interleaved(env, s->carry.data(), give, ch, drop);
    s->carry.clear();
    s->carry_frames = 0;
    return arr;
}

} // namespace

extern "C" JNIEXPORT jint JNICALL
Java_com_arcpractice_AudioTools_nativeStretchBegin(JNIEnv *env, jclass clazz, jint channels,
                                                   jint sample_rate, jdouble speed,
                                                   jint lead_frames) {
    (void)env;
    (void)clazz;
    if (channels <= 0 || sample_rate <= 0 || speed <= 0.0 || lead_frames < 0) return 0;
    for (int i = 0; i < kSlots; ++i) {
        if (g_slots[i]) continue;
        Stretcher *s = new (std::nothrow) Stretcher();
        if (!s) return 0;
        s->channels = static_cast<int>(channels);
        s->rate = static_cast<int>(sample_rate);
        s->speed = speed;
        s->engine.presetDefault(s->channels, static_cast<float>(s->rate));
        const long long seek_len = s->engine.outputSeekLength(static_cast<float>(speed));
        s->discard = std::llround(static_cast<double>(lead_frames + seek_len) / speed);
        s->inp.resize(static_cast<size_t>(s->channels));
        s->outp.resize(static_cast<size_t>(s->channels));
        s->open = true;
        g_slots[i] = s;
        ARC_LOGI("Stretch %d: %d ch %d Hz speed=%.4f block=%d interval=%d 预热=%d 帧 "
                 "seek=%lld 帧 ⇒ 丢头 %lld 帧", i, s->channels, s->rate, speed,
                 s->engine.blockSamples(), s->engine.intervalSamples(),
                 static_cast<int>(lead_frames), seek_len, s->discard);
        return i + 1;
    }
    ARC_LOGE("Stretch: 没有空闲槽位");
    return 0;
}

extern "C" JNIEXPORT jshortArray JNICALL
Java_com_arcpractice_AudioTools_nativeStretchFeed(JNIEnv *env, jclass clazz, jint handle,
                                                  jshortArray pcm, jint frames) {
    (void)clazz;
    const int index = static_cast<int>(handle) - 1;
    if (!env || index < 0 || index >= kSlots) return nullptr;
    Stretcher *s = g_slots[index];
    if (!s || !s->open || frames <= 0) return nullptr;
    const jsize available = env->GetArrayLength(pcm);
    if (available < static_cast<jsize>(frames) * s->channels) {
        ARC_LOGE("Stretch %d: 数组太短 %d < %d×%d", index, static_cast<int>(available),
                 static_cast<int>(frames), s->channels);
        return nullptr;
    }
    jshort *samples = env->GetShortArrayElements(pcm, nullptr);
    if (!samples) return nullptr;
    Planarize(samples, static_cast<int>(frames), s->channels, s->pin);
    env->ReleaseShortArrayElements(pcm, samples, JNI_ABORT);

    const int ch = s->channels;
    // 累计口径要满 round(累计输入/speed)，每次的 input/output 比才正好是 speed
    const long long want =
            std::llround(static_cast<double>(s->in_fed + frames) / s->speed) - s->out_asked;
    if (want <= 0) return env->NewShortArray(0);

    s->pout.assign(static_cast<size_t>(want) * ch, 0.0f);
    for (int c = 0; c < ch; ++c) {
        s->inp[c] = s->pin.data() + static_cast<size_t>(c) * frames;
        s->outp[c] = s->pout.data() + static_cast<size_t>(c) * want;
    }
    s->engine.process(s->inp, static_cast<int>(frames), s->outp, static_cast<int>(want));
    s->in_fed += frames;
    s->out_asked += want;
    return Collect(env, s, s->pout, want);
}

extern "C" JNIEXPORT jint JNICALL
Java_com_arcpractice_AudioTools_nativeStretchLatency(JNIEnv *env, jclass clazz, jint handle) {
    (void)env;
    (void)clazz;
    const int index = static_cast<int>(handle) - 1;
    if (index < 0 || index >= kSlots) return 0;
    Stretcher *s = g_slots[index];
    if (!s || !s->open) return 0;
    return s->engine.inputLatency();
}

extern "C" JNIEXPORT jshortArray JNICALL
Java_com_arcpractice_AudioTools_nativeStretchEnd(JNIEnv *env, jclass clazz, jint handle) {
    (void)clazz;
    const int index = static_cast<int>(handle) - 1;
    if (!env || index < 0 || index >= kSlots) return nullptr;
    Stretcher *s = g_slots[index];
    if (!s || !s->open) return nullptr;
    const int ch = s->channels;
    const long long tail = static_cast<long long>(s->engine.outputLatency()) +
                           2LL * s->engine.intervalSamples();
    s->pout.assign(static_cast<size_t>(tail) * ch, 0.0f);
    for (int c = 0; c < ch; ++c) {
        s->outp[c] = s->pout.data() + static_cast<size_t>(c) * tail;
    }
    s->engine.flush(s->outp, static_cast<int>(tail), static_cast<float>(s->speed));
    jshortArray arr = Collect(env, s, s->pout, tail);
    ARC_LOGI("Stretch %d 收尾：已喂 %lld 帧、已要 %lld 帧、已丢 %lld/%lld 帧，flush %lld 帧", index,
             s->in_fed, s->out_asked, s->dropped, s->discard, tail);
    delete s;
    g_slots[index] = nullptr;
    return arr;
}
