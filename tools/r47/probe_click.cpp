// 用「咔哒串」精确量现行 JNI 包装（outputSeek 路径）的输出对齐。
// 咔哒是瞬态，vocoder 只会把它抹开、不会挪动它的中心，所以能量质心就是无偏的尺。
// 包装的账完全照抄 vendor/ArcHelperModule/src/features/StretchEngine.cpp。
#include <cstdio>
#include <cmath>
#include <vector>
#include <algorithm>
#include "signalsmith-stretch.h"

using signalsmith::stretch::SignalsmithStretch;
static const int SR = 44100;
static const int CH = 2;

static void planarize(const std::vector<float> &src, long long n, std::vector<float> &p) {
    p.assign(static_cast<size_t>(n) * CH, 0.0f);
    for (int c = 0; c < CH; ++c)
        for (long long i = 0; i < n; ++i)
            p[static_cast<size_t>(c) * n + i] = src[static_cast<size_t>(i) * CH + c];
}

// 在 env 里找 expect 附近 ±win 内的能量质心，返回它相对 expect 的偏移（帧）
static double centroidOffset(const std::vector<double> &env, long long expect, long long win) {
    long long lo = std::max(0LL, expect - win);
    long long hi = std::min<long long>(static_cast<long long>(env.size()) - 1, expect + win);
    long long pk = lo;
    for (long long i = lo; i <= hi; ++i)
        if (env[static_cast<size_t>(i)] > env[static_cast<size_t>(pk)]) pk = i;
    long long a = std::max(0LL, pk - SR / 100);
    long long b = std::min<long long>(static_cast<long long>(env.size()) - 1, pk + SR / 100);
    double sw = 0, sx = 0;
    for (long long i = a; i <= b; ++i) {
        const double w = env[static_cast<size_t>(i)] * env[static_cast<size_t>(i)];
        sw += w;
        sx += w * static_cast<double>(i);
    }
    return sw > 0 ? sx / sw - static_cast<double>(expect) : 0.0;
}

int main(int argc, char **argv) {
    const double speed = argc > 1 ? atof(argv[1]) : 0.75;
    const long long totalIn = 20LL * SR;

    // 正片：每 0.5 s 一个 3 ms 的 1 kHz 咔哒，共 39 个
    std::vector<float> in(static_cast<size_t>(totalIn) * CH, 0.0f);
    std::vector<double> clickAt;
    const long long clen = SR * 3 / 1000;
    for (int k = 1; k <= 39; ++k) {
        const long long b0 = static_cast<long long>(k * 0.5 * SR);
        for (long long i = 0; i < clen; ++i) {
            const double w = 0.5 * (1 - std::cos(2.0 * M_PI * (i + 0.5) / clen));
            const float v = static_cast<float>(w * std::sin(2.0 * M_PI * 1000.0 * i / SR));
            in[static_cast<size_t>(b0 + i) * CH] = v;
            in[static_cast<size_t>(b0 + i) * CH + 1] = v;
        }
        clickAt.push_back(static_cast<double>(b0));
    }

    SignalsmithStretch<float> eng;
    eng.presetDefault(CH, static_cast<float>(SR));
    const long long seek_len = eng.outputSeekLength(static_cast<float>(speed));
    const long long out_base = std::llround(static_cast<double>(seek_len) / speed);

    // —— 包装状态 ——
    bool started = false;
    long long in_fed = 0, out_given = 0;
    std::vector<float> poutAll;   // 交给 Java 的全部输出（交错前先存 planar 通道 0）
    std::vector<float> pin, pout;
    std::vector<float *> inp(CH), outp(CH);

    auto feed = [&](const float *src, long long frames) {
        planarize(std::vector<float>(src, src + frames * CH), frames, pin);
        long long offset = 0;
        if (!started) {
            if (frames < seek_len) return;
            for (int c = 0; c < CH; ++c) inp[c] = pin.data() + static_cast<size_t>(c) * frames;
            eng.outputSeek(inp, static_cast<int>(seek_len));
            started = true;
            offset = seek_len;
        }
        const long long input_here = frames - offset;
        if (input_here <= 0) return;
        const long long want = std::llround(
                static_cast<double>(seek_len + in_fed + input_here) / speed) - out_base;
        long long need = want - out_given;
        if (need < 0) need = 0;
        pout.assign(static_cast<size_t>(need) * CH, 0.0f);
        for (int c = 0; c < CH; ++c) {
            inp[c] = pin.data() + static_cast<size_t>(c) * frames + offset;
            outp[c] = pout.data() + static_cast<size_t>(c) * need;
        }
        eng.process(inp, static_cast<int>(input_here), outp, static_cast<int>(need));
        in_fed += input_here;
        out_given += need;
        for (long long i = 0; i < need; ++i) poutAll.push_back(pout[static_cast<size_t>(i)]);
    };

    // Java 侧：20 s 一窗
    const long long block = 20LL * SR;
    for (long long p = 0; p < totalIn; p += block)
        feed(in.data() + static_cast<size_t>(p) * CH, std::min(block, totalIn - p));
    // 收尾前再喂 inputLatency() 帧静音
    {
        const long long lat = eng.inputLatency();
        std::vector<float> sil(static_cast<size_t>(lat) * CH, 0.0f);
        feed(sil.data(), lat);
    }
    // nativeStretchEnd：flush
    {
        const long long tail = static_cast<long long>(eng.outputLatency()) + 2LL * eng.intervalSamples();
        pout.assign(static_cast<size_t>(tail) * CH, 0.0f);
        for (int c = 0; c < CH; ++c) outp[c] = pout.data() + static_cast<size_t>(c) * tail;
        eng.flush(outp, static_cast<int>(tail), static_cast<float>(speed));
        for (long long i = 0; i < tail; ++i) poutAll.push_back(pout[static_cast<size_t>(i)]);
    }

    // Java 侧 sink.finish(expectFrames)：截断到 expectFrames
    const long long expectFrames = std::llround(static_cast<double>(totalIn) / speed);
    const long long got = std::min<long long>(expectFrames, static_cast<long long>(poutAll.size()));

    // 1 ms 平滑包络
    std::vector<double> env(static_cast<size_t>(got), 0.0);
    const int avg = SR / 1000;
    double acc = 0;
    for (long long i = 0; i < got; ++i) {
        acc += std::fabs(poutAll[static_cast<size_t>(i)]);
        if (i >= avg) acc -= std::fabs(poutAll[static_cast<size_t>(i - avg)]);
        env[static_cast<size_t>(i)] = acc / std::min<long long>(i + 1, avg);
    }

    printf("speed=%.2f  seek_len=%lld out_base=%lld  期望 %lld 帧，实得 %lld 帧\n",
           speed, seek_len, out_base, expectFrames, got);
    printf("  %-6s %-12s %-12s %-12s\n", "咔哒", "期望帧", "质心偏移(帧)", "偏移(ms)");
    double sum = 0, sumAbs = 0;
    int n = 0;
    for (size_t k = 0; k < clickAt.size(); ++k) {
        const long long expect = std::llround(clickAt[k] / speed);
        if (expect + SR / 4 >= got) break;
        const double off = centroidOffset(env, expect, SR / 4);
        if (k < 6 || k + 3 >= clickAt.size())
            printf("  #%-5zu %-12lld %-+12.1f %-+12.2f\n", k + 1, expect, off, off * 1000.0 / SR);
        sum += off;
        sumAbs += std::fabs(off);
        ++n;
    }
    printf("  —— %d 个咔哒：平均偏移 %+.1f 帧（%+.2f ms），平均绝对值 %.1f 帧（%.2f ms）\n",
           n, sum / n, sum / n * 1000.0 / SR, sumAbs / n, sumAbs / n * 1000.0 / SR);
    printf("  对照：seek_len=%lld 帧 = %.2f ms（若音频真丢了开头，就是这么多）\n",
           seek_len, seek_len * 1000.0 / SR);
    return 0;
}
