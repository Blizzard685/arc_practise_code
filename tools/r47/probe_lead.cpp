// 现行包装（outputSeek，无预卷） vs 候选（outputSeek + 真实预卷）——同一次跑里量两件事：
//   1) 开头质量：正片是 1 kHz 稳态音，量输出前 20 个 10 ms 窗的 RMS 与 1 kHz 频谱纯度
//   2) 对齐：正片后段放咔哒串，量能量质心相对期望位置的偏移
// 候选做法：把真实音频的 lead 帧接在第一块前面一起喂，丢弃量 += round((lead - seek_len)/speed)。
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

// Goertzel：x[0..n) 在 f 处的功率
static double goertzel(const float *x, long long n, double f) {
    const double w = 2.0 * M_PI * f / SR;
    const double c = 2.0 * std::cos(w);
    double s1 = 0, s2 = 0;
    for (long long i = 0; i < n; ++i) {
        const double s0 = x[i] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return (s1 * s1 + s2 * s2 - c * s1 * s2) / (static_cast<double>(n) * n);
}

struct Result {
    std::vector<float> out;
    long long seek_len = 0, out_base = 0, discard = 0;
};

static Result run(const std::vector<float> &content, long long totalIn, double speed,
                  long long leadFrames) {
    Result r;
    SignalsmithStretch<float> eng;
    eng.presetDefault(CH, static_cast<float>(SR));
    const long long seek_len = eng.outputSeekLength(static_cast<float>(speed));
    long long out_base = std::llround(static_cast<double>(seek_len) / speed);
    if (leadFrames > 0)
        out_base += std::llround(static_cast<double>(leadFrames - seek_len) / speed);
    r.seek_len = seek_len;
    r.out_base = out_base;
    r.discard = out_base;

    // 预卷：700 Hz（与正片的 1 kHz 不同频，能看出泄漏）
    std::vector<float> lead(static_cast<size_t>(std::max<long long>(leadFrames, 1)) * CH, 0.0f);
    for (long long i = 0; i < leadFrames; ++i) {
        const float v = static_cast<float>(0.8 * std::sin(2.0 * M_PI * 700.0 * i / SR));
        lead[static_cast<size_t>(i) * CH] = v;
        lead[static_cast<size_t>(i) * CH + 1] = v;
    }

    // 第一块 = lead + content[0, block)
    const long long block = 20LL * SR;
    const long long first = std::min(block, totalIn);
    std::vector<float> firstBlock;
    firstBlock.reserve(static_cast<size_t>(leadFrames + first) * CH);
    firstBlock.insert(firstBlock.end(), lead.begin(), lead.begin() + static_cast<long>(leadFrames) * CH);
    firstBlock.insert(firstBlock.end(), content.begin(), content.begin() + static_cast<long>(first) * CH);

    bool started = false;
    long long in_fed = 0, out_given = 0;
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
        long long produced = need;
        while (produced > 0 && pout[static_cast<size_t>(produced - 1)] == 0.0f) --produced;
        if (produced != need)
            fprintf(stderr, "    [feed] 请求 %lld 帧，实产 %lld 帧（缺 %lld）
", need, produced, need - produced);
        in_fed += input_here;
        out_given += need;
        for (long long i = 0; i < need; ++i) r.out.push_back(pout[static_cast<size_t>(i)]);
    };

    feed(firstBlock.data(), leadFrames + first);
    for (long long p = first; p < totalIn; p += block)
        feed(content.data() + static_cast<size_t>(p) * CH, std::min(block, totalIn - p));
    {
        const long long lat = eng.inputLatency();
        std::vector<float> sil(static_cast<size_t>(lat) * CH, 0.0f);
        feed(sil.data(), lat);
    }
    {
        const long long tail = static_cast<long long>(eng.outputLatency()) + 2LL * eng.intervalSamples();
        pout.assign(static_cast<size_t>(tail) * CH, 0.0f);
        for (int c = 0; c < CH; ++c) outp[c] = pout.data() + static_cast<size_t>(c) * tail;
        eng.flush(outp, static_cast<int>(tail), static_cast<float>(speed));
        for (long long i = 0; i < tail; ++i) r.out.push_back(pout[static_cast<size_t>(i)]);
    }
    return r;
}

int main(int argc, char **argv) {
    const double speed = argc > 1 ? atof(argv[1]) : 0.75;
    const long long leadMs = argc > 2 ? atoll(argv[2]) : 0;
    const long long totalIn = 20LL * SR;

    // 正片：前 2 s 是 1 kHz 稳态音（量开头质量），之后每 0.5 s 一个咔哒（量对齐）
    std::vector<float> content(static_cast<size_t>(totalIn) * CH, 0.0f);
    for (long long i = 0; i < 3LL * SR / 10; ++i) {
        const float v = static_cast<float>(0.8 * std::sin(2.0 * M_PI * 1000.0 * i / SR));
        content[static_cast<size_t>(i) * CH] = v;
        content[static_cast<size_t>(i) * CH + 1] = v;
    }
    std::vector<double> clickAt;
    const long long clen = SR * 3 / 1000;
    for (int k = 2; k <= 39; ++k) {
        const long long b0 = static_cast<long long>(k * 0.5 * SR);
        for (long long i = 0; i < clen; ++i) {
            const double w = 0.5 * (1 - std::cos(2.0 * M_PI * (i + 0.5) / clen));
            const float v = static_cast<float>(w * std::sin(2.0 * M_PI * 1000.0 * i / SR));
            content[static_cast<size_t>(b0 + i) * CH] = v;
            content[static_cast<size_t>(b0 + i) * CH + 1] = v;
        }
        clickAt.push_back(static_cast<double>(b0));
    }

    const Result r = run(content, totalIn, speed, leadMs * SR / 1000);
    const long long expectFrames = std::llround(static_cast<double>(totalIn) / speed);
    const long long got = std::min<long long>(expectFrames, static_cast<long long>(r.out.size()));

    printf("speed=%.2f lead=%lld ms  seek_len=%lld  丢弃=%lld 帧  实得 %lld/%lld 帧\n",
           speed, leadMs, r.seek_len, r.discard, got, expectFrames);

    // —— 开头质量：前 20 个 10 ms 窗 ——
    printf("  开头质量（1 kHz 稳态音，理想 RMS=0.5657、纯度=1.000）\n");
    printf("  %-8s %-10s %-10s\n", "窗(ms)", "RMS", "1kHz纯度");
    const long long w10 = SR / 100;
    for (int k = 0; k < 20; ++k) {
        const long long a = k * w10, b = a + w10;
        if (b > got) break;
        double sw = 0;
        for (long long i = a; i < b; ++i) sw += static_cast<double>(r.out[static_cast<size_t>(i)]) *
                                                     r.out[static_cast<size_t>(i)];
        const double rms = std::sqrt(sw / w10);
        double ptot = 0;
        for (long long i = a; i < b; ++i) ptot += static_cast<double>(r.out[static_cast<size_t>(i)]) *
                                                        r.out[static_cast<size_t>(i)];
        const double p1k = goertzel(r.out.data() + a, w10, 1000.0);
        printf("  %-8s %-10.4f %-10.4f\n", (std::to_string(k * 10) + "~" + std::to_string(k * 10 + 10)).c_str(),
               rms, ptot > 0 ? p1k * 2.0 / ptot : 0.0);
    }

    // —— 对齐 ——
    std::vector<double> env(static_cast<size_t>(got), 0.0);
    const int avg = SR / 1000;
    double acc = 0;
    for (long long i = 0; i < got; ++i) {
        acc += std::fabs(r.out[static_cast<size_t>(i)]);
        if (i >= avg) acc -= std::fabs(r.out[static_cast<size_t>(i - avg)]);
        env[static_cast<size_t>(i)] = acc / std::min<long long>(i + 1, avg);
    }
    double sum = 0, mn = 1e18, mx = -1e18;
    int n = 0;
    for (size_t k = 0; k < clickAt.size(); ++k) {
        const long long expect = std::llround(clickAt[k] / speed);
        if (expect + SR / 4 >= got) break;
        const double off = centroidOffset(env, expect, SR / 4);
        sum += off;
        mn = std::min(mn, off);
        mx = std::max(mx, off);
        ++n;
    }
    printf("  对齐：%d 个咔哒，平均 %+.1f 帧（%+.2f ms），范围 %+.1f ~ %+.1f 帧\n",
           n, sum / n, sum / n * 1000.0 / SR, mn, mx);
    return 0;
}
