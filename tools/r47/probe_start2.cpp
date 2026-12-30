// 对照两种起步方式：
//   A) 现行：outputSeek(seek_len) 之后从 seek_len 继续 process（预卷是"同一段输入"）
//   B) 候选：把 t0 之前 2000 ms 的真实音频当预卷喂进去，丢掉它对应的输出，再接正片
// 看正片开头 400 ms 的 RMS 与 1 kHz 纯度。
#include <cstdio>
#include <cmath>
#include <vector>
#include <algorithm>
#include "signalsmith-stretch.h"

using signalsmith::stretch::SignalsmithStretch;

static const int SR = 44100;
static const int CH = 2;

static std::vector<float> makeTone(long long frames, double amp) {
    std::vector<float> v(static_cast<size_t>(frames) * CH, 0.0f);
    for (long long i = 0; i < frames; ++i) {
        const float s = static_cast<float>(amp * std::sin(2.0 * M_PI * 1000.0 * i / SR));
        v[static_cast<size_t>(i) * CH + 0] = s;
        v[static_cast<size_t>(i) * CH + 1] = s;
    }
    return v;
}

struct Out { std::vector<float> data; long long frames = 0; };

// A) 现行 JNI 包装的喂法
static Out runCurrent(const std::vector<float> &in, long long totalIn, double speed) {
    SignalsmithStretch<float> eng;
    eng.presetDefault(CH, static_cast<float>(SR));
    const long long seek_len = eng.outputSeekLength(static_cast<float>(speed));
    const long long out_base = std::llround(static_cast<double>(seek_len) / speed);

    std::vector<float> pin(static_cast<size_t>(totalIn) * CH), pout;
    for (int c = 0; c < CH; ++c)
        for (long long i = 0; i < totalIn; ++i)
            pin[static_cast<size_t>(c) * totalIn + i] = in[static_cast<size_t>(i) * CH + c];
    std::vector<float *> inp(CH), outp(CH);
    for (int c = 0; c < CH; ++c) inp[c] = pin.data() + static_cast<size_t>(c) * totalIn;
    eng.outputSeek(inp, static_cast<int>(seek_len));

    const long long input_here = totalIn - seek_len;
    const long long want = std::llround(static_cast<double>(seek_len + input_here) / speed) - out_base;
    pout.assign(static_cast<size_t>(want) * CH, 0.0f);
    for (int c = 0; c < CH; ++c) outp[c] = pout.data() + static_cast<size_t>(c) * want;
    for (int c = 0; c < CH; ++c) inp[c] = pin.data() + static_cast<size_t>(c) * totalIn + seek_len;
    eng.process(inp, static_cast<int>(input_here), outp, static_cast<int>(want));

    Out o;
    o.frames = want;
    for (long long i = 0; i < want; ++i)
        for (int c = 0; c < CH; ++c) o.data.push_back(pout[static_cast<size_t>(c) * want + i]);
    return o;
}

// B) 候选：真实预卷 P 帧，丢掉 round(P/speed) 帧输出，再接正片
static Out runLeadIn(const std::vector<float> &lead, long long leadFrames,
                     const std::vector<float> &in, long long totalIn, double speed) {
    SignalsmithStretch<float> eng;
    eng.presetDefault(CH, static_cast<float>(SR));

    auto planar = [](const std::vector<float> &src, long long n) {
        std::vector<float> p(static_cast<size_t>(n) * CH);
        for (int c = 0; c < CH; ++c)
            for (long long i = 0; i < n; ++i)
                p[static_cast<size_t>(c) * n + i] = src[static_cast<size_t>(i) * CH + c];
        return p;
    };

    std::vector<float *> inp(CH), outp(CH);
    // 预卷：产出 leadFrames/speed 帧，全部丢掉
    {
        std::vector<float> pl = planar(lead, leadFrames);
        const long long discard = std::llround(static_cast<double>(leadFrames) / speed);
        std::vector<float> pd(static_cast<size_t>(discard) * CH, 0.0f);
        for (int c = 0; c < CH; ++c) {
            inp[c] = pl.data() + static_cast<size_t>(c) * leadFrames;
            outp[c] = pd.data() + static_cast<size_t>(c) * discard;
        }
        eng.process(inp, static_cast<int>(leadFrames), outp, static_cast<int>(discard));
    }
    // 正片
    Out o;
    {
        std::vector<float> pn = planar(in, totalIn);
        const long long want = std::llround(static_cast<double>(totalIn) / speed);
        std::vector<float> po(static_cast<size_t>(want) * CH, 0.0f);
        for (int c = 0; c < CH; ++c) {
            inp[c] = pn.data() + static_cast<size_t>(c) * totalIn;
            outp[c] = po.data() + static_cast<size_t>(c) * want;
        }
        eng.process(inp, static_cast<int>(totalIn), outp, static_cast<int>(want));
        o.frames = want;
        for (long long i = 0; i < want; ++i)
            for (int c = 0; c < CH; ++c) o.data.push_back(po[static_cast<size_t>(c) * want + i]);
    }
    return o;
}

static void report(const char *label, const Out &o, double speed) {
    printf("\n---- %s（speed %.2f）----\n", label, speed);
    printf("%-10s %-10s %-10s\n", "输出ms", "RMS", "1kHz纯度");
    const int hop = SR / 100;
    double steady = 0;
    for (int k = 0; k < 40; ++k) {
        const long long a = static_cast<long long>(k) * hop;
        double sum = 0, re = 0, im = 0;
        for (long long i = 0; i < hop; ++i) {
            const double x = o.data[static_cast<size_t>(a + i) * CH];
            sum += x * x;
            const double ph = 2.0 * M_PI * 1000.0 * (a + i) / SR;
            re += x * std::cos(ph);
            im += x * std::sin(ph);
        }
        const double rms = std::sqrt(sum / hop);
        const double tone = 2.0 * std::sqrt(re * re + im * im) / hop;
        if (k == 30) steady = rms;
        if (k < 16 || k % 8 == 0)
            printf("%-10.0f %-10.4f %-10.4f\n", a * 1000.0 / SR, rms, rms > 1e-9 ? tone / rms : 0.0);
    }
    printf("稳定段 RMS = %.4f\n", steady);
}

int main(int argc, char **argv) {
    const double speed = argc > 1 ? atof(argv[1]) : 0.5;
    const long long leadFrames = 2000LL * SR / 1000;
    const long long totalIn = 20LL * SR;
    const std::vector<float> lead = makeTone(leadFrames, 0.8);
    const std::vector<float> in = makeTone(totalIn, 0.8);

    report("A 现行 outputSeek", runCurrent(in, totalIn, speed), speed);
    report("B 候选 真实预卷", runLeadIn(lead, leadFrames, in, totalIn, speed), speed);
    return 0;
}
