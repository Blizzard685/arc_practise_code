// 探针公共部分：信号、假 decodeRange、测量。两个 main（新版/旧版封装）共用。
#pragma once

#include "jni.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const int RATE = 44100;
static const int CH = 2;
static const int SEEK_BACK_MS = 2000;

struct Pcm {
    std::vector<jshort> samples;
    int startMs = 0;
};

// 与 Java 的 decodeRange 同口径：按 fromMs 解码，startMs 用**实际起点**换算（整数毫秒向下取整）
static Pcm decodeRange(const std::vector<float> &mono, int fromMs, int toMs) {
    long fromFrame = (long) fromMs * RATE / 1000;
    long toFrame = (long) toMs * RATE / 1000;
    if (toFrame > (long) mono.size()) toFrame = (long) mono.size();
    if (fromFrame > toFrame) fromFrame = toFrame;
    Pcm p;
    p.startMs = (int) (fromFrame * 1000L / RATE);
    p.samples.resize((size_t) (toFrame - fromFrame) * CH);
    for (long i = fromFrame; i < toFrame; i++) {
        const jshort v = (jshort) std::lround(mono[(size_t) i] * 32767.0f);
        p.samples[(size_t) (i - fromFrame) * CH + 0] = v;
        p.samples[(size_t) (i - fromFrame) * CH + 1] = v;
    }
    return p;
}

static std::vector<jshort> g_out;

static void pushOut(jshortArray arr) {
    if (!arr) return;
    g_out.insert(g_out.end(), arr->data.begin(), arr->data.end());
    delete arr;
}

static double rmsAt(const std::vector<jshort> &out, long from, long frames) {
    double acc = 0;
    long n = 0;
    for (long i = from; i < from + frames; i++) {
        if (i < 0 || (size_t) (i * CH) >= out.size()) continue;
        const double v = out[(size_t) (i * CH)] / 32767.0;
        acc += v * v;
        n++;
    }
    return n ? std::sqrt(acc / n) : 0.0;
}

static bool channelsIdentical() {
    for (size_t i = 0; i + 1 < g_out.size(); i += 2)
        if (g_out[i] != g_out[i + 1]) return false;
    return true;
}

// 打印一组测量（起头 RMS + 总长），两个 main 都调它
static void reportTone(const char *tag, int startMs, int windowMs, double speed, long expect,
                       const std::vector<jshort> &out) {
    std::printf("== %s 起点 %5d ms  窗长 %5d ms  倍率 %.2f ==\n", tag, startMs, windowMs, speed);
    const long got = (long) out.size() / CH;
    std::printf("   总帧数 实出 %ld / 期望 %ld（差 %+ld 帧 = %+.2f ms）\n", got, expect, got - expect,
                (double) (got - expect) * 1000.0 / RATE);
    std::printf("   头 12 个 10 ms 窗 RMS（理想 0.5657）：");
    for (int k = 0; k < 12; k++) std::printf(" %.4f", rmsAt(out, (long) k * RATE / 100, RATE / 100));
    std::printf("\n   1 s 处 RMS = %.4f\n", rmsAt(out, RATE, RATE / 10));
}

// 咔哒串对齐 + 两声道一致性 + 头 100 ms 能量
static void reportClicks(const std::vector<jshort> &out, const std::vector<long> &clickSrc,
                         long s0, double speed) {
    double sum = 0, worst = 0;
    int cnt = 0;
    for (long cf : clickSrc) {
        const double expectOut = (double) (cf - s0) / speed;
        const long center = (long) expectOut;
        const long half = (long) (150.0 * RATE / 1000.0 / speed) + 2000;
        double acc = 0, wsum = 0;
        for (long i = center - half; i <= center + half; i++) {
            if (i < 0 || (size_t) (i * CH) >= out.size()) continue;
            const double v = out[(size_t) (i * CH)] / 32767.0;
            acc += v * v;
            wsum += v * v * (double) i;
        }
        if (acc <= 1e-9) continue;
        const double offMs = (wsum / acc - expectOut) * 1000.0 / RATE;
        sum += offMs;
        worst = std::max(worst, std::fabs(offMs));
        cnt++;
    }
    std::printf("   对齐：%d 个咔哒，平均偏移 %+.3f ms，最大 |偏移| %.3f ms%s\n", cnt,
                cnt ? sum / cnt : 0.0, worst, channelsIdentical() ? "" : "   ★★ 两声道不一致");
    std::printf("   咔哒版头 100 ms 能量 = %.6f（应当接近 0）\n\n", rmsAt(out, 0, RATE / 10));
}
