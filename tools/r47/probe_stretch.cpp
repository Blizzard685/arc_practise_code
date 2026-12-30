// 复现 StretchEngine.cpp 的 JNI 包装 + AudioTools.renderStretchToOgg 的 Java 侧喂法，
// 用来量「产物音频相对源音频到底偏移多少、偏移是否随时间收敛」。
#include <cstdio>
#include <cmath>
#include <cstring>
#include <vector>
#include <algorithm>
#include "signalsmith-stretch.h"

using signalsmith::stretch::SignalsmithStretch;

static const int SR = 44100;
static const int CH = 2;

struct Stretcher {
    SignalsmithStretch<float> engine;
    int channels = CH;
    int rate = SR;
    double speed = 1.0;
    bool started = false;
    long long seek_len = 0;
    long long out_base = 0;
    long long in_fed = 0;
    long long out_given = 0;
    std::vector<float> pin, pout;
    std::vector<float *> inp, outp;
};

// 与 nativeStretchFeed 逐行一致；返回本次交出的帧数，out 追加到 dst（交错）
static long long feed(Stretcher &s, const std::vector<float> &interleaved, int frames,
                      std::vector<float> &dst) {
    const int ch = s.channels;
    s.pin.assign(static_cast<size_t>(frames) * ch, 0.0f);
    for (int c = 0; c < ch; ++c)
        for (int i = 0; i < frames; ++i)
            s.pin[static_cast<size_t>(c) * frames + i] = interleaved[static_cast<size_t>(i) * ch + c];

    long long offset = 0;
    if (!s.started) {
        if (frames < s.seek_len) return 0;   // JNI：直接返回空数组（输入被丢掉）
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

// 与 nativeStretchEnd 逐行一致
static long long endFlush(Stretcher &s, std::vector<float> &dst) {
    const int ch = s.channels;
    const long long tail = static_cast<long long>(s.engine.outputLatency()) + 2LL * s.engine.intervalSamples();
    s.pout.assign(static_cast<size_t>(tail) * ch, 0.0f);
    for (int c = 0; c < ch; ++c) s.outp[c] = s.pout.data() + static_cast<size_t>(c) * tail;
    s.engine.flush(s.outp, static_cast<int>(tail), static_cast<float>(s.speed));
    for (long long i = 0; i < tail; ++i)
        for (int c = 0; c < ch; ++c) dst.push_back(s.pout[static_cast<size_t>(c) * tail + i]);
    return tail;
}

struct Burst { double pos_s; double len_s; };

int main(int argc, char **argv) {
    const double speed = argc > 1 ? atof(argv[1]) : 0.75;
    const int WINDOW_MS = 20000;
    const double DUR_S = 60.0;
    const long long totalIn = static_cast<long long>(DUR_S * SR);

    // 输入：静音 + 若干 1kHz 短促音（每个 120 ms），位置已知
    std::vector<Burst> bursts = {{0.10, 0.12}, {2.0, 0.12}, {5.0, 0.12}, {10.0, 0.12},
                                 {20.0, 0.12}, {30.0, 0.12}, {40.0, 0.12}, {50.0, 0.12},
                                 {58.0, 0.12}};
    std::vector<float> in(static_cast<size_t>(totalIn) * CH, 0.0f);
    for (const Burst &b : bursts) {
        const long long s0 = static_cast<long long>(b.pos_s * SR);
        const long long n = static_cast<long long>(b.len_s * SR);
        for (long long i = 0; i < n && s0 + i < totalIn; ++i) {
            // 20 ms 淡入淡出，避免硬边
            double w = 1.0;
            const long long edge = SR / 50;
            if (i < edge) w = double(i) / edge;
            if (n - 1 - i < edge) w = std::min(w, double(n - 1 - i) / edge);
            const float v = static_cast<float>(0.8 * w * std::sin(2.0 * M_PI * 1000.0 * (s0 + i) / SR));
            in[static_cast<size_t>(s0 + i) * CH + 0] = v;
            in[static_cast<size_t>(s0 + i) * CH + 1] = v;
        }
    }

    Stretcher s;
    s.speed = speed;
    s.engine.presetDefault(CH, static_cast<float>(SR));
    s.seek_len = s.engine.outputSeekLength(static_cast<float>(speed));
    s.out_base = std::llround(static_cast<double>(s.seek_len) / speed);
    s.inp.resize(CH);
    s.outp.resize(CH);
    const int latency = s.engine.inputLatency();
    printf("speed=%.2f block=%d interval=%d inputLatency=%d outputLatency=%d seek_len=%lld out_base=%lld\n",
           speed, s.engine.blockSamples(), s.engine.intervalSamples(), latency, s.engine.outputLatency(),
           s.seek_len, s.out_base);

    // Java 侧：20 s 一窗连续喂，最后补 latency 帧静音，再 flush
    std::vector<float> out;
    const long long winFrames = static_cast<long long>(WINDOW_MS) * SR / 1000;
    long long fed = 0;
    while (fed < totalIn) {
        const long long n = std::min(winFrames, totalIn - fed);
        std::vector<float> slice(in.begin() + fed * CH, in.begin() + (fed + n) * CH);
        feed(s, slice, static_cast<int>(n), out);
        fed += n;
    }
    {
        std::vector<float> silence(static_cast<size_t>(latency) * CH, 0.0f);
        feed(s, silence, latency, out);
    }
    endFlush(s, out);

    const long long expectFrames = std::llround(static_cast<double>(totalIn) / speed);
    const long long produced = static_cast<long long>(out.size() / CH);
    printf("fed=%lld expectFrames=%lld produced=%lld (sink 会截到 %lld)\n", totalIn, expectFrames,
           produced, expectFrames);

    // 包络（|x| 的 8 ms 滑动平均），只看通道 0
    const long long used = std::min(produced, expectFrames);
    std::vector<double> env(static_cast<size_t>(used), 0.0);
    const int avg = SR / 125;
    double acc = 0;
    for (long long i = 0; i < used; ++i) {
        acc += std::fabs(out[static_cast<size_t>(i) * CH]);
        if (i >= avg) acc -= std::fabs(out[static_cast<size_t>(i - avg) * CH]);
        env[static_cast<size_t>(i)] = acc / std::min<long long>(i + 1, avg);
    }

    printf("\n%-10s %-14s %-14s %-12s %-10s\n", "burst@s", "expected_out_s", "measured_out_s",
           "offset_ms", "peak_amp");
    for (const Burst &b : bursts) {
        const double expectS = b.pos_s / speed;
        const long long centre = static_cast<long long>(expectS * SR);
        const long long half = static_cast<long long>(0.35 * SR);   // ±350 ms 搜索窗
        const long long lo = std::max(0LL, centre - half);
        const long long hi = std::min(used - 1, centre + half);
        // 以「能量重心」定位：先找峰值，再取峰值附近 ±60 ms 的重心
        long long peak = lo;
        double peakV = -1;
        for (long long i = lo; i <= hi; ++i)
            if (env[static_cast<size_t>(i)] > peakV) { peakV = env[static_cast<size_t>(i)]; peak = i; }
        const long long w = SR / 16;   // ±62 ms
        double num = 0, den = 0;
        for (long long i = std::max(0LL, peak - w); i <= std::min(used - 1, peak + w); ++i) {
            const double e = env[static_cast<size_t>(i)];
            num += e * double(i);
            den += e;
        }
        const double measuredS = den > 0 ? (num / den) / SR : -1;
        printf("%-10.2f %-14.4f %-14.4f %-+12.2f %-10.4f\n", b.pos_s, expectS, measuredS,
               (measuredS - expectS) * 1000.0, peakV);
    }
    // ---- 精确对齐：把源按 speed 拉长当参考，对包络做互相关 ----
    {
        std::vector<double> envRef(static_cast<size_t>(used), 0.0);
        for (long long i = 0; i < used; ++i) {
            const double srcPos = static_cast<double>(i) * speed;
            const long long k = static_cast<long long>(srcPos);
            if (k + 1 >= totalIn) break;
            const double fr = srcPos - k;
            const double a = in[static_cast<size_t>(k) * CH], b = in[static_cast<size_t>(k + 1) * CH];
            envRef[static_cast<size_t>(i)] = std::fabs(a + fr * (b - a));
        }
        // 两侧都做 8 ms 滑动平均
        std::vector<double> ref(static_cast<size_t>(used), 0.0);
        double acc2 = 0;
        for (long long i = 0; i < used; ++i) {
            acc2 += envRef[static_cast<size_t>(i)];
            if (i >= avg) acc2 -= envRef[static_cast<size_t>(i - avg)];
            ref[static_cast<size_t>(i)] = acc2 / std::min<long long>(i + 1, avg);
        }
        const long long DEC = 32;                      // 包络降采样，lag 分辨率 0.73 ms
        const long long nd = used / DEC;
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
        const long long maxLag = (SR / 2) / DEC;        // ±500 ms
        auto corrAt = [&](long long lag, long long from, long long to) {
            double num = 0, d1 = 0, d2 = 0;
            for (long long i = from; i < to; ++i) {
                const long long j = i + lag;
                if (j < 0 || j >= nd) continue;
                const double a = eD[static_cast<size_t>(i)], b = rD[static_cast<size_t>(j)];
                num += a * b; d1 += a * a; d2 += b * b;
            }
            return (d1 > 0 && d2 > 0) ? num / std::sqrt(d1 * d2) : 0.0;
        };
        auto scan = [&](long long from, long long to, const char *label) {
            long long bestLag = 0;
            double bestC = -2;
            for (long long lag = -maxLag; lag <= maxLag; ++lag) {
                const double c = corrAt(lag, from, to);
                if (c > bestC) { bestC = c; bestLag = lag; }
            }
            printf("%-14s 最佳 lag = %+lld 帧（%+8.2f ms）  相关峰值 %.4f\n", label, bestLag * DEC,
                   bestLag * DEC * 1000.0 / SR, bestC);
        };
        printf("\n---- 包络互相关（out 相对「源×1/speed」的参考）----\n");
        scan(0, nd, "全曲");
        const long long seg = nd / 6;
        for (int k = 0; k < 6; ++k) {
            char buf[32];
            snprintf(buf, sizeof buf, "第 %d 段", k + 1);
            scan(k * seg, (k + 1) * seg, buf);
        }
        printf("out_base=%lld 帧（%.2f ms）  seek_len=%lld 帧  L_in=%d  L_out=%d\n", s.out_base,
               s.out_base * 1000.0 / SR, s.seek_len, latency, s.engine.outputLatency());
    }
    return 0;
}
