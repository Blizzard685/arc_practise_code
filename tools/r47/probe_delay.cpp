// 精确量「候选喂法」的输出延迟：正片里放一个硬边短促音，量它在输出里的起点。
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
    const long long extra = argc > 2 ? atoll(argv[2]) : 0;   // 额外多丢的帧数
    const long long leadFrames = 2000LL * SR / 1000;
    const long long totalIn = 30LL * SR;

    std::vector<float> lead(static_cast<size_t>(leadFrames) * CH, 0.0f);
    for (long long i = 0; i < leadFrames; ++i) {
        const float s = static_cast<float>(0.5 * std::sin(2.0 * M_PI * 1000.0 * i / SR));
        lead[static_cast<size_t>(i) * CH] = s;
        lead[static_cast<size_t>(i) * CH + 1] = s;
    }
    // 正片：整段静音。预卷是有声的 1 kHz ⇒ 输出里「有声 → 无声」的交界就是正片起点。
    const double burstAt = 0.0;
    std::vector<float> in(static_cast<size_t>(totalIn) * CH, 0.0f);

    SignalsmithStretch<float> eng;
    eng.presetDefault(CH, static_cast<float>(SR));
    std::vector<float *> inp(CH), outp(CH);
    {
        std::vector<float> pl = planarize(lead, leadFrames);
        const long long sk = eng.outputSeekLength(static_cast<float>(speed));
        const long long discard = std::llround(static_cast<double>(leadFrames - sk) / speed) + extra;
        std::vector<float> pd(static_cast<size_t>(discard) * CH, 0.0f);
        for (int c = 0; c < CH; ++c) {
            inp[c] = pl.data() + static_cast<size_t>(c) * leadFrames;
            outp[c] = pd.data() + static_cast<size_t>(c) * discard;
        }
        eng.process(inp, static_cast<int>(leadFrames), outp, static_cast<int>(discard));
        long long produced = discard;
        while (produced > 0 && pd[static_cast<size_t>(produced - 1) * CH] == 0.0f) --produced;
        printf("  [预卷] 请求丢弃 %lld 帧，引擎实产 %lld 帧（缺口 %lld）
", discard, produced, discard - produced);
    }
    const long long want = std::llround(static_cast<double>(totalIn) / speed);
    std::vector<float> pn = planarize(in, totalIn);
    std::vector<float> po(static_cast<size_t>(want) * CH, 0.0f);
    for (int c = 0; c < CH; ++c) {
        inp[c] = pn.data() + static_cast<size_t>(c) * totalIn;
        outp[c] = po.data() + static_cast<size_t>(c) * want;
    }
    eng.process(inp, static_cast<int>(totalIn), outp, static_cast<int>(want));

    // 在输出里找短促音的起点：包络首次超过阈值的帧
    const int avg = SR / 250;   // 4 ms
    std::vector<double> env(static_cast<size_t>(want), 0.0);
    double acc = 0;
    for (long long i = 0; i < want; ++i) {
        acc += std::fabs(po[i]);   // 通道 0
        if (i >= avg) acc -= std::fabs(po[i - avg]);
        env[static_cast<size_t>(i)] = acc / std::min<long long>(i + 1, avg);
    }
    // 最后一次「有声」的帧 = 正片起点（之后全静音）
    long long onset = -1;
    for (long long i = want - 1; i >= 0; --i)
        if (env[static_cast<size_t>(i)] > 0.02) { onset = i + 1; break; }
    long long half = -1;
    double peak = 0;
    for (long long i = 0; i < want; ++i) peak = std::max(peak, env[static_cast<size_t>(i)]);
    for (long long i = want - 1; i >= 0; --i)
        if (env[static_cast<size_t>(i)] > peak * 0.5) { half = i + 1; break; }
    const double expect = 0.0;

    const long long seek_len = eng.outputSeekLength(static_cast<float>(speed));
    const long long out_base = std::llround(static_cast<double>(seek_len) / speed);
    printf("speed=%.2f extra=%lld  seek_len=%lld out_base=%lld\n", speed, extra, seek_len, out_base);
    printf("  期望起点 = %.1f 帧（%.2f ms）\n", expect, expect * 1000.0 / SR);
    printf("  实测起点 = %lld 帧  ⇒ 偏 %+lld 帧（%+7.2f ms）\n",
           onset, onset - static_cast<long long>(expect), (onset - expect) * 1000.0 / SR);
    printf("  半高点   = %lld 帧  ⇒ 偏 %+lld 帧（%+7.2f ms）\n",
           half, half - static_cast<long long>(expect), (half - expect) * 1000.0 / SR);
    return 0;
}
