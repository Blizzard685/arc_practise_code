// 对齐的**无偏**测量：输出包络 vs 理想时间拉伸后的输入包络，做互相关找整体滞后。
// （咔哒能量重心会被库的抹平不对称带偏，不能当对齐判据。）
#include "probe_common.h"

extern "C" {
jint Java_com_arcpractice_AudioTools_nativeStretchBegin(JNIEnv *, jclass, jint, jint, jdouble, jint);
jshortArray Java_com_arcpractice_AudioTools_nativeStretchFeed(JNIEnv *, jclass, jint, jshortArray, jint);
jint Java_com_arcpractice_AudioTools_nativeStretchLatency(JNIEnv *, jclass, jint);
jshortArray Java_com_arcpractice_AudioTools_nativeStretchEnd(JNIEnv *, jclass, jint);
}

static bool renderNew(const std::vector<float> &mono, int startMs, int endMs, double speed,
                      int windowMs) {
    JNIEnv env;
    g_out.clear();
    int stretch = 0, latency = 0;
    bool warmed = false;
    int pos = startMs, guard = 0;
    while (guard++ < 4096) {
        const int end = std::min(endMs, pos + windowMs);
        if (end <= pos) break;
        Pcm win = decodeRange(mono, std::max(0, pos - SEEK_BACK_MS), end);
        const int chFrames = (int) win.samples.size() / CH;
        const int skip = (int) std::max(0L, (long) (pos - win.startMs) * RATE / 1000);
        const int want = (int) ((long) (end - pos) * RATE / 1000);
        const int take = std::max(0, std::min(want, chFrames - skip));
        const int leadFrames = std::min(skip, chFrames);
        if (stretch == 0) {
            stretch = Java_com_arcpractice_AudioTools_nativeStretchBegin(&env, nullptr, CH, RATE,
                                                                        speed, leadFrames);
            if (stretch == 0) return false;
            latency = Java_com_arcpractice_AudioTools_nativeStretchLatency(&env, nullptr, stretch);
        }
        const bool lead = !warmed;
        warmed = true;
        const int from = lead ? 0 : skip;
        const int n = lead ? leadFrames + take : take;
        if (n > 0) {
            std::vector<jshort> slice((size_t) n * CH);
            std::memcpy(slice.data(), win.samples.data() + (size_t) from * CH,
                        slice.size() * sizeof(jshort));
            pushOut(Java_com_arcpractice_AudioTools_nativeStretchFeed(&env, nullptr, stretch,
                                                                      new _jshortArray{slice}, n));
        }
        pos = end;
        if (pos >= endMs) break;
    }
    if (latency > 0) {
        std::vector<jshort> silence((size_t) latency * CH, 0);
        pushOut(Java_com_arcpractice_AudioTools_nativeStretchFeed(&env, nullptr, stretch,
                                                                  new _jshortArray{silence}, latency));
    }
    pushOut(Java_com_arcpractice_AudioTools_nativeStretchEnd(&env, nullptr, stretch));
    return true;
}

static std::vector<double> envelope(const std::vector<jshort> &pcm, int hop) {
    const size_t frames = pcm.size() / CH;
    std::vector<double> e(frames / hop + 1, 0.0);
    for (size_t f = 0; f + hop <= frames; f += hop) {
        double acc = 0;
        for (int k = 0; k < hop; k++) {
            const double v = pcm[(f + k) * CH] / 32767.0;
            acc += v * v;
        }
        e[f / hop] = std::sqrt(acc / hop);
    }
    return e;
}

int main() {
    const int srcMs = 20000;
    const int startMs = 2000, endMs = 10000;
    const long s0 = (long) startMs * RATE / 1000;
    // 伪随机包络调制的 1 kHz：包络有丰富结构，互相关峰才唯一
    std::vector<float> mono((size_t) srcMs * RATE / 1000, 0.0f);
    unsigned seed = 12345;
    std::vector<double> envSrc;
    const int hop = RATE / 1000;   // 1 ms 一格
    for (int ms = 0; ms < srcMs; ms++) {
        seed = seed * 1103515245u + 12345u;
        const double r = ((seed >> 16) & 0x7fff) / 32767.0;
        envSrc.push_back(0.15 + 0.85 * r);
    }
    for (size_t i = 0; i < mono.size(); i++)
        mono[i] = (float) (envSrc[i / hop] *
                           std::sin(2.0 * M_PI * 1000.0 * (double) i / RATE));

    for (double speed : {0.5, 0.75, 0.9}) {
        if (!renderNew(mono, startMs, endMs, speed, 1000)) {
            std::printf("渲染失败\n");
            return 1;
        }
        const std::vector<double> eOut = envelope(g_out, hop);
        // 理想输出包络：源包络按 t*speed 取（相对切片起点）
        std::vector<double> eRef;
        for (size_t k = 0; k < eOut.size(); k++) {
            const double srcMsAt = startMs + (double) k * speed;   // 输出第 k ms ↔ 源第 startMs + k*speed ms
            const long idx = (long) srcMsAt;
            eRef.push_back(idx >= 0 && idx < (long) envSrc.size() ? envSrc[(size_t) idx] : 0.0);
        }
        // 互相关，滞后范围 ±120 ms
        double best = -1e18;
        long bestLag = 0;
        for (long lag = -120; lag <= 120; lag++) {
            double acc = 0;
            for (size_t k = 0; k < eOut.size(); k++) {
                const long j = (long) k + lag;
                if (j < 0 || j >= (long) eRef.size()) continue;
                acc += eOut[k] * eRef[(size_t) j];
            }
            if (acc > best) { best = acc; bestLag = lag; }
        }
        std::printf("倍率 %.2f：包络互相关最佳滞后 = %+ld ms（正 = 输出偏晚）\n", speed, bestLag);
    }
    return 0;
}
