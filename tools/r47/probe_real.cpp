// 新实现：用**真实的**新 StretchEngine.cpp + 新版 renderStretchToOgg 循环
// （nativeStretchBegin 推迟到第一次解码完、第一次喂整窗含前导）。
#include "probe_common.h"

extern "C" {
jint Java_com_arcpractice_AudioTools_nativeStretchBegin(JNIEnv *, jclass, jint, jint, jdouble,
                                                        jint);
jshortArray Java_com_arcpractice_AudioTools_nativeStretchFeed(JNIEnv *, jclass, jint, jshortArray,
                                                              jint);
jint Java_com_arcpractice_AudioTools_nativeStretchLatency(JNIEnv *, jclass, jint);
jshortArray Java_com_arcpractice_AudioTools_nativeStretchEnd(JNIEnv *, jclass, jint);
}

static bool render(const std::vector<float> &mono, int startMs, int endMs, double speed,
                   int windowMs, long *expectFrames) {
    JNIEnv env;
    const long s0 = std::lround(startMs * (double) RATE / 1000.0);
    const long s1 = std::lround(endMs * (double) RATE / 1000.0);
    *expectFrames = std::lround((double) (s1 - s0) / speed);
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
    if (stretch == 0) return false;
    if (latency > 0) {
        std::vector<jshort> silence((size_t) latency * CH, 0);
        pushOut(Java_com_arcpractice_AudioTools_nativeStretchFeed(&env, nullptr, stretch,
                                                                  new _jshortArray{silence}, latency));
    }
    pushOut(Java_com_arcpractice_AudioTools_nativeStretchEnd(&env, nullptr, stretch));
    return true;
}

int main() {
    const int srcMs = 20000;
    std::vector<float> tone((size_t) srcMs * RATE / 1000);
    for (size_t i = 0; i < tone.size(); i++)
        tone[i] = 0.8f * std::sin(2.0 * M_PI * 1000.0 * (double) i / RATE);

    for (int startMs : {0, 2000}) {
        const int endMs = startMs + 8000;
        const long s0 = (long) startMs * RATE / 1000;
        std::vector<float> clicks(tone.size(), 0.0f);
        std::vector<long> clickSrc;
        for (int k = 0; k < 16; k++) {
            const long f = s0 + (long) (1000 + 500 * k) * RATE / 1000;
            clickSrc.push_back(f);
            for (long i = 0; i < 20 * RATE / 1000; i++)
                clicks[(size_t) (f + i)] =
                        0.9f * std::sin(2.0 * M_PI * 1000.0 * (double) (f + i) / RATE);
        }
        for (int windowMs : {1000, 20000}) {
            for (double speed : {0.5, 0.75, 0.9}) {
                long expect = 0;
                if (!render(tone, startMs, endMs, speed, windowMs, &expect)) {
                    std::printf("渲染失败\n");
                    return 1;
                }
                reportTone("新实现", startMs, windowMs, speed, expect, g_out);
                if (!render(clicks, startMs, endMs, speed, windowMs, &expect)) {
                    std::printf("渲染失败\n");
                    return 1;
                }
                reportClicks(g_out, clickSrc, s0, speed);
            }
        }
    }
    return 0;
}
