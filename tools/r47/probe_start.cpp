// 量「产物音频开头是否被抹平」：输入从第 0 帧就硬起一个连续音（真实切片就是从曲子中间硬切），
// 看输出开头若干毫秒的包络/频谱纯度，与稳定段对比。
#include <cstdio>
#include <cmath>
#include <vector>
#include <algorithm>
#include "signalsmith-stretch.h"

using signalsmith::stretch::SignalsmithStretch;

static const int SR = 44100;
static const int CH = 2;

struct Stretcher {
    SignalsmithStretch<float> engine;
    double speed = 1.0;
    bool started = false;
    long long seek_len = 0, out_base = 0, in_fed = 0, out_given = 0;
    std::vector<float> pin, pout;
    std::vector<float *> inp, outp;
};

static long long feed(Stretcher &s, const std::vector<float> &interleaved, int frames,
                      std::vector<float> &dst) {
    const int ch = CH;
    s.pin.assign(static_cast<size_t>(frames) * ch, 0.0f);
    for (int c = 0; c < ch; ++c)
        for (int i = 0; i < frames; ++i)
            s.pin[static_cast<size_t>(c) * frames + i] = interleaved[static_cast<size_t>(i) * ch + c];
    long long offset = 0;
    if (!s.started) {
        if (frames < s.seek_len) return 0;
        for (int c = 0; c < ch; ++c) s.inp[c] = s.pin.data() + static_cast<size_t>(c) * frames;
        s.engine.outputSeek(s.inp, static_cast<int>(s.seek_len));
        s.started = true;
        offset = s.seek_len;
    }
    const long long input_here = static_cast<long long>(frames) - offset;
    if (input_here <= 0) return 0;
    const long long want =
            std::llround(static_cast<double>(s.seek_len + s.in_fed + input_here) / s.speed) - s.out_base;
    long long need = want - s.out_given;
    if (need < 0) need = 0;
    s.pout.assign(static_cast<size_t>(need) * ch, 0.0f);
    for (int c = 0; c < ch; ++c) {
        s.inp[c] = s.pin.data() + static_cast<size_t>(c) * frames + offset;
        s.outp[c] = s.pout.data() + static_cast<size_t>(c) * need;
    }
    s.engine.process(s.inp, static_cast<int>(input_here), s.outp, static_cast<int>(need));
    s.in_fed += input_here;
    s.out_given += need;
    for (long long i = 0; i < need; ++i)
        for (int c = 0; c < ch; ++c) dst.push_back(s.pout[static_cast<size_t>(c) * need + i]);
    return need;
}

int main(int argc, char **argv) {
    const double speed = argc > 1 ? atof(argv[1]) : 0.75;
    const long long totalIn = 20LL * SR;      // 20 秒，够一窗

    // 硬起的连续音：1 kHz 从第 0 帧就是满幅（真实切片是曲子中间硬切）
    std::vector<float> in(static_cast<size_t>(totalIn) * CH, 0.0f);
    for (long long i = 0; i < totalIn; ++i) {
        const float v = static_cast<float>(0.8 * std::sin(2.0 * M_PI * 1000.0 * i / SR));
        in[static_cast<size_t>(i) * CH + 0] = v;
        in[static_cast<size_t>(i) * CH + 1] = v;
    }

    Stretcher s;
    s.speed = speed;
    s.engine.presetDefault(CH, static_cast<float>(SR));
    s.seek_len = s.engine.outputSeekLength(static_cast<float>(speed));
    s.out_base = std::llround(static_cast<double>(s.seek_len) / speed);
    s.inp.resize(CH);
    s.outp.resize(CH);

    std::vector<float> out;
    feed(s, in, static_cast<int>(totalIn), out);
    const long long produced = static_cast<long long>(out.size() / CH);
    const long long expectFrames = std::llround(static_cast<double>(totalIn) / speed);
    const long long used = std::min(produced, expectFrames);
    printf("speed=%.2f seek_len=%lld out_base=%lld  产出 %lld / 目标 %lld 帧\n", speed, s.seek_len,
           s.out_base, produced, expectFrames);

    // 每 10 ms 一格：RMS 幅度 + 1 kHz 处的谱纯度（Goertzel 幅度 / RMS）
    const int hop = SR / 100;
    printf("\n%-12s %-10s %-12s\n", "输出时间", "RMS", "1kHz纯度");
    for (int k = 0; k < 40; ++k) {       // 前 400 ms
        const long long a = static_cast<long long>(k) * hop;
        double sum = 0, re = 0, im = 0;
        for (long long i = 0; i < hop && a + i < used; ++i) {
            const double x = out[static_cast<size_t>(a + i) * CH];
            sum += x * x;
            const double ph = 2.0 * M_PI * 1000.0 * (a + i) / SR;
            re += x * std::cos(ph);
            im += x * std::sin(ph);
        }
        const double rms = std::sqrt(sum / hop);
        const double tone = 2.0 * std::sqrt(re * re + im * im) / hop;
        printf("%-12.1f %-10.4f %-12.4f\n", a * 1000.0 / SR, rms, rms > 1e-9 ? tone / rms : 0.0);
    }
    // 稳定段对照
    printf("---- 稳定段对照 ----\n");
    for (long long base : {5LL * SR, 10LL * SR}) {
        double sum = 0, re = 0, im = 0;
        for (long long i = 0; i < hop; ++i) {
            const double x = out[static_cast<size_t>(base + i) * CH];
            sum += x * x;
            const double ph = 2.0 * M_PI * 1000.0 * (base + i) / SR;
            re += x * std::cos(ph);
            im += x * std::sin(ph);
        }
        const double rms = std::sqrt(sum / hop);
        const double tone = 2.0 * std::sqrt(re * re + im * im) / hop;
        printf("%-12.1f %-10.4f %-12.4f\n", base * 1000.0 / SR, rms, tone / rms);
    }
    return 0;
}
