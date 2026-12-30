// 验候选喂法（真实预卷）的对齐：包络互相关 + 短促音重心。
#include <cstdio>
#include <cmath>
#include <vector>
#include <algorithm>
#include "signalsmith-stretch.h"

using signalsmith::stretch::SignalsmithStretch;
static const int SR = 44100;
static const int CH = 2;

static std::vector<float> planarize(const std::vector<float> &src, long long n) {
    std::vector<float> p(static_cast<size_t>(n) * CH);
    for (int c = 0; c < CH; ++c)
        for (long long i = 0; i < n; ++i)
            p[static_cast<size_t>(c) * n + i] = src[static_cast<size_t>(i) * CH + c];
    return p;
}

int main(int argc, char **argv) {
    const double speed = argc > 1 ? atof(argv[1]) : 0.75;
    const long long leadFrames = 2000LL * SR / 1000;
    const long long totalIn = 60LL * SR;

    // 预卷段：真实音乐上下文（这里用 1 kHz 连续音），正片：静音 + 已知位置的短促音
    std::vector<float> lead(static_cast<size_t>(leadFrames) * CH, 0.0f);
    for (long long i = 0; i < leadFrames; ++i) {
        const float s = static_cast<float>(0.8 * std::sin(2.0 * M_PI * 1000.0 * i / SR));
        lead[static_cast<size_t>(i) * CH] = s;
        lead[static_cast<size_t>(i) * CH + 1] = s;
    }
    std::vector<double> burstPos = {0.10, 2.0, 5.0, 10.0, 20.0, 30.0, 40.0, 50.0, 58.0};
    std::vector<float> in(static_cast<size_t>(totalIn) * CH, 0.0f);
    for (double pos : burstPos) {
        const long long s0 = static_cast<long long>(pos * SR);
        const long long n = static_cast<long long>(0.12 * SR);
        for (long long i = 0; i < n && s0 + i < totalIn; ++i) {
            double w = 1.0;
            const long long edge = SR / 50;
            if (i < edge) w = double(i) / edge;
            if (n - 1 - i < edge) w = std::min(w, double(n - 1 - i) / edge);
            const float v = static_cast<float>(0.8 * w * std::sin(2.0 * M_PI * 1000.0 * (s0 + i) / SR));
            in[static_cast<size_t>(s0 + i) * CH] = v;
            in[static_cast<size_t>(s0 + i) * CH + 1] = v;
        }
    }

    SignalsmithStretch<float> eng;
    eng.presetDefault(CH, static_cast<float>(SR));
    std::vector<float *> inp(CH), outp(CH);
    {
        std::vector<float> pl = planarize(lead, leadFrames);
        const long long discard = std::llround(static_cast<double>(leadFrames) / speed);
        std::vector<float> pd(static_cast<size_t>(discard) * CH, 0.0f);
        for (int c = 0; c < CH; ++c) {
            inp[c] = pl.data() + static_cast<size_t>(c) * leadFrames;
            outp[c] = pd.data() + static_cast<size_t>(c) * discard;
        }
        eng.process(inp, static_cast<int>(leadFrames), outp, static_cast<int>(discard));
    }
    const long long want = std::llround(static_cast<double>(totalIn) / speed);
    std::vector<float> pn = planarize(in, totalIn);
    std::vector<float> po(static_cast<size_t>(want) * CH, 0.0f);
    for (int c = 0; c < CH; ++c) {
        inp[c] = pn.data() + static_cast<size_t>(c) * totalIn;
        outp[c] = po.data() + static_cast<size_t>(c) * want;
    }
    eng.process(inp, static_cast<int>(totalIn), outp, static_cast<int>(want));

    std::vector<float> out(static_cast<size_t>(want) * CH);
    for (long long i = 0; i < want; ++i)
        for (int c = 0; c < CH; ++c) out[static_cast<size_t>(i) * CH + c] = po[static_cast<size_t>(c) * want + i];

    // 包络
    const int avg = SR / 125;
    std::vector<double> env(static_cast<size_t>(want), 0.0);
    double acc = 0;
    for (long long i = 0; i < want; ++i) {
        acc += std::fabs(out[static_cast<size_t>(i) * CH]);
        if (i >= avg) acc -= std::fabs(out[static_cast<size_t>(i - avg) * CH]);
        env[static_cast<size_t>(i)] = acc / std::min<long long>(i + 1, avg);
    }
    std::vector<double> envRef(static_cast<size_t>(want), 0.0);
    for (long long i = 0; i < want; ++i) {
        const double sp = static_cast<double>(i) * speed;
        const long long k = static_cast<long long>(sp);
        if (k + 1 >= totalIn) break;
        const double fr = sp - k;
        const double a = in[static_cast<size_t>(k) * CH], b = in[static_cast<size_t>(k + 1) * CH];
        envRef[static_cast<size_t>(i)] = std::fabs(a + fr * (b - a));
    }
    std::vector<double> ref(static_cast<size_t>(want), 0.0);
    double acc2 = 0;
    for (long long i = 0; i < want; ++i) {
        acc2 += envRef[static_cast<size_t>(i)];
        if (i >= avg) acc2 -= envRef[static_cast<size_t>(i - avg)];
        ref[static_cast<size_t>(i)] = acc2 / std::min<long long>(i + 1, avg);
    }
    const long long DEC = 32;
    const long long nd = want / DEC;
    std::vector<double> eD(static_cast<size_t>(nd), 0.0), rD(static_cast<size_t>(nd), 0.0);
    for (long long i = 0; i < nd; ++i) {
        double a = 0, b = 0;
        for (long long k = 0; k < DEC; ++k) {
            a += env[static_cast<size_t>(i * DEC + k)];
            b += ref[static_cast<size_t>(i * DEC + k)];
        }
        eD[static_cast<size_t>(i)] = a / DEC;
        rD[static_cast<size_t>(i)] = b / DEC;
    }
    const long long maxLag = (SR / 2) / DEC;
    printf("speed=%.2f  候选喂法（真实预卷 2000 ms）\n", speed);
    for (int seg = 0; seg < 7; ++seg) {
        const long long from = seg == 0 ? 0 : (seg - 1) * nd / 6;
        const long long to = seg == 0 ? nd : seg * nd / 6;
        long long best = 0;
        double bestC = -2;
        for (long long lag = -maxLag; lag <= maxLag; ++lag) {
            double num = 0, d1 = 0, d2 = 0;
            for (long long i = from; i < to; ++i) {
                const long long j = i + lag;
                if (j < 0 || j >= nd) continue;
                num += eD[static_cast<size_t>(i)] * rD[static_cast<size_t>(j)];
                d1 += eD[static_cast<size_t>(i)] * eD[static_cast<size_t>(i)];
                d2 += rD[static_cast<size_t>(j)] * rD[static_cast<size_t>(j)];
            }
            const double c = (d1 > 0 && d2 > 0) ? num / std::sqrt(d1 * d2) : 0.0;
            if (c > bestC) { bestC = c; best = lag; }
        }
        printf("  %-8s 最佳 lag = %+lld 帧（%+7.2f ms） 相关 %.4f\n",
               seg == 0 ? "全曲" : "段", best * DEC, best * DEC * 1000.0 / SR, bestC);
    }
    return 0;
}
