#include "probe_common.h"
extern "C" {
jint Java_com_arcpractice_AudioTools_nativeStretchBegin(JNIEnv *, jclass, jint, jint, jdouble, jint);
jshortArray Java_com_arcpractice_AudioTools_nativeStretchFeed(JNIEnv *, jclass, jint, jshortArray, jint);
jint Java_com_arcpractice_AudioTools_nativeStretchLatency(JNIEnv *, jclass, jint);
jshortArray Java_com_arcpractice_AudioTools_nativeStretchEnd(JNIEnv *, jclass, jint);
}
int main() {
    std::vector<float> tone((size_t) 4000 * RATE / 1000);
    for (size_t i = 0; i < tone.size(); i++)
        tone[i] = 0.8f * std::sin(2.0 * M_PI * 1000.0 * (double) i / RATE);
    JNIEnv env;
    const int stretch = Java_com_arcpractice_AudioTools_nativeStretchBegin(&env, nullptr, CH, RATE, 0.5, 0);
    const int latency = Java_com_arcpractice_AudioTools_nativeStretchLatency(&env, nullptr, stretch);
    std::vector<jshort> pcm((size_t) 44100 * CH);
    for (size_t i = 0; i < 44100; i++) {
        const jshort v = (jshort) std::lround(tone[i] * 32767.0f);
        pcm[i * CH] = v; pcm[i * CH + 1] = v;
    }
    g_out.clear();
    pushOut(Java_com_arcpractice_AudioTools_nativeStretchFeed(&env, nullptr, stretch, new _jshortArray{pcm}, 44100));
    std::vector<jshort> silence((size_t) latency * CH, 0);
    pushOut(Java_com_arcpractice_AudioTools_nativeStretchFeed(&env, nullptr, stretch, new _jshortArray{silence}, latency));
    pushOut(Java_com_arcpractice_AudioTools_nativeStretchEnd(&env, nullptr, stretch));
    long diffN = 0; int maxd = 0; long firstAt = -1;
    for (size_t i = 0; i + 1 < g_out.size(); i += 2) {
        const int d = std::abs((int) g_out[i] - (int) g_out[i + 1]);
        if (d) { diffN++; if (firstAt < 0) firstAt = (long)(i / 2); maxd = std::max(maxd, d); }
    }
    std::printf("总帧 %zu，不同的帧 %ld（%.2f%%），最大差 %d LSB，首个不同在第 %ld 帧\n",
                g_out.size() / CH, diffN, 100.0 * diffN / (g_out.size() / CH), maxd, firstAt);
    return 0;
}
