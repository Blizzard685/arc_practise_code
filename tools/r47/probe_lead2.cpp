// 候选 B：不用 outputSeek，从零开始把「真实预卷 + 正片」当一条连续流喂给库。
//
// ⚠️ 库的 process() 是**按本次调用的 inputSamples/outputSamples 推算速率**的
//   （signalsmith-stretch.h:288 `inputOffset = round(outputIndex*inputSamples/outputSamples)`），
//   所以每一块必须恰好要 frames/speed 帧输出，速率才不会跑偏；
//   「丢掉开头 discard 帧」要在**收完之后**做，不能靠少要输出。
//
// 结论要回答两件事：
//   1) discard = round((lead + seek_len)/speed) 能不能把咔哒延迟压到 0
//   2) 开口是否干净（1 kHz 稳态音，RMS 从第 0 个 10 ms 窗就接近 0.5657）
#include <cstdio>
#include <cmath>
#include <vector>
#include <algorithm>
#include "signalsmith-stretch.h"

using signalsmith::stretch::SignalsmithStretch;
static const int SR = 44100;
static const int CH = 2;

static void planarize(const float *src, long long n, std::vector<float> &p) {
    p.assign(static_cast<size_t>(n) * CH, 0.0f);
    for (int c = 0; c < CH; ++c)
        for (long long i = 0; i < n; ++i)
            p[static_cast<size_t>(c) * n + i] = src[static_cast<size_t>(i) * CH + c];
}

int main(int argc, char **argv) {
    const double speed = argc > 1 ? atof(argv[1]) : 0.75;
    const long long leadMs = argc > 2 ? atoll(argv[2]) : 2000;
    const long long discardArg = argc > 3 ? atoll(argv[3]) : -1;   // <0 = 用公式
    const long long totalIn = 20LL * SR;
    const long long leadFrames = leadMs * SR / 1000;

    SignalsmithStretch<float> eng;
    eng.presetDefault(CH, static_cast<float>(SR));
    const long long seek_len = eng.outputSeekLength(static_cast<float>(speed));
    const long long out_base = std::llround(static_cast<double>(seek_len) / speed);
    const long long discard = discardArg >= 0
            ? discardArg
            : std::llround(static_cast<double>(leadFrames + seek_len) / speed);

    // 一条连续流：预卷（700 Hz）+ 正片（前 0.3 s 1 kHz 稳态音，10.0 s 处一个咔哒）
    const long long streamIn = leadFrames + totalIn;
    std::vector<float> stream(static_cast<size_t>(streamIn) * CH, 0.0f);
    // 预卷 = 正片那个 1 kHz 音的**相位连续延伸**（真实场景里就是 t0 之前的同一段音乐）
    for (long long i = 0; i < leadFrames; ++i) {
        const float v = static_cast<float>(0.8 * std::sin(2.0 * M_PI * 1000.0 * (i - leadFrames) / SR));
        stream[static_cast<size_t>(i) * CH] = v;
        stream[static_cast<size_t>(i) * CH + 1] = v;
    }
    for (long long i = 0; i < 3LL * SR / 10; ++i) {
        const float v = static_cast<float>(0.8 * std::sin(2.0 * M_PI * 1000.0 * i / SR));
        stream[static_cast<size_t>(leadFrames + i) * CH] = v;
        stream[static_cast<size_t>(leadFrames + i) * CH + 1] = v;
    }
    const long long clickIn = static_cast<long long>(10.0 * SR);
    const long long clen = SR * 3 / 1000;
    for (long long i = 0; i < clen; ++i) {
        const double w = 0.5 * (1 - std::cos(2.0 * M_PI * (i + 0.5) / clen));
        const float v = static_cast<float>(w * std::sin(2.0 * M_PI * 1000.0 * i / SR));
        stream[static_cast<size_t>(leadFrames + clickIn + i) * CH] = v;
        stream[static_cast<size_t>(leadFrames + clickIn + i) * CH + 1] = v;
    }

    std::vector<float> outAll;      // 已丢掉开头 discard 帧之后的输出
    std::vector<float> pin, pout;
    std::vector<float *> inp(CH), outp(CH);
    long long produced = 0;         // 库累计产出的帧数（含被丢掉的）

    auto feed = [&](const float *src, long long frames) {
        planarize(src, frames, pin);
        const long long need = std::llround(static_cast<double>(frames) / speed);
        pout.assign(static_cast<size_t>(need) * CH, 0.0f);
        for (int c = 0; c < CH; ++c) {
            inp[c] = pin.data() + static_cast<size_t>(c) * frames;
            outp[c] = pout.data() + static_cast<size_t>(c) * need;
        }
        eng.process(inp, static_cast<int>(frames), outp, static_cast<int>(need));
        for (long long i = 0; i < need; ++i) {
            const long long sidx = produced + i;
            if (sidx >= discard) outAll.push_back(pout[static_cast<size_t>(i)]);
        }
        produced += need;
    };

    const long long block = 20LL * SR;
    for (long long p = 0; p < streamIn; p += block)
        feed(stream.data() + static_cast<size_t>(p) * CH, std::min(block, streamIn - p));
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
        for (long long i = 0; i < tail; ++i) {
            const long long sidx = produced + i;
            if (sidx >= discard) outAll.push_back(pout[static_cast<size_t>(i)]);
        }
        produced += tail;
    }

    const long long expectFrames = std::llround(static_cast<double>(totalIn) / speed);
    const long long got = std::min<long long>(expectFrames, static_cast<long long>(outAll.size()));

    printf("speed=%.2f lead=%lld ms  seek_len=%lld out_base=%lld  discard=%lld  实得 %lld/%lld\n",
           speed, leadMs, seek_len, out_base, discard, got, expectFrames);

    const long long w10 = SR / 100;
    printf("  开口 RMS（前 8 个 10 ms 窗，理想 0.5657）：");
    for (int k = 0; k < 8; ++k) {
        const long long a = k * w10, b = a + w10;
        if (b > got) break;
        double sw = 0;
        for (long long i = a; i < b; ++i)
            sw += static_cast<double>(outAll[static_cast<size_t>(i)]) * outAll[static_cast<size_t>(i)];
        printf(" %.4f", std::sqrt(sw / w10));
    }
    printf("\n");

    // 全局找唯一的咔哒（正片只有 10.0 s 处一个）
    std::vector<double> env(static_cast<size_t>(got), 0.0);
    const int avg = SR / 1000;
    double acc = 0;
    for (long long i = 0; i < got; ++i) {
        acc += std::fabs(outAll[static_cast<size_t>(i)]);
        if (i >= avg) acc -= std::fabs(outAll[static_cast<size_t>(i - avg)]);
        env[static_cast<size_t>(i)] = acc / std::min<long long>(i + 1, avg);
    }
    // 1 kHz 稳态音的包络比咔哒高，所以只在音结束之后（输出 1 s 起）找咔哒
    long long pk = std::min<long long>(got - 1, SR);
    for (long long i = SR; i < got; ++i)
        if (env[static_cast<size_t>(i)] > env[static_cast<size_t>(pk)]) pk = i;
    const long long expect = std::llround(static_cast<double>(clickIn) / speed);
    long long a = std::max(0LL, pk - SR / 100), b = std::min<long long>(got - 1, pk + SR / 100);
    double sw = 0, sx = 0;
    for (long long i = a; i <= b; ++i) {
        const double w = env[static_cast<size_t>(i)] * env[static_cast<size_t>(i)];
        sw += w;
        sx += w * static_cast<double>(i);
    }
    const double cen = sw > 0 ? sx / sw : 0;
    printf("  咔哒：期望 %lld 帧，峰值 %lld 帧（%+lld），质心 %+.1f 帧（%+.2f ms）\n",
           expect, pk, pk - expect, cen - expect, (cen - expect) * 1000.0 / SR);
    return 0;
}
