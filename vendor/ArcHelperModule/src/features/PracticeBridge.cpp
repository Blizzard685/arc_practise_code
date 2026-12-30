// 原生 UI → Java 业务逻辑的桥（实现）。设计说明见 PracticeBridge.hpp。
//
// ⚠️ 所有方法都**不抛异常**：失败一律填 `error` 并返回 false。
//    JNI 的 pending 异常必须在本地清掉（`ClearPendingJniException`），
//    否则它会漏回游戏的 Java 帧 —— 本仓库有过"未捕获异常 → SIGABRT"的实测记录。

#include "features/PracticeBridge.hpp"

#include <cstdlib>
#include <vector>

#include "utils/Log.h"

namespace arc_helper {
namespace {

// 把 "\t" 分隔的回复切成字段。
std::vector<std::string> SplitTab(const std::string &s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        const size_t pos = s.find('\t', start);
        if (pos == std::string::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return out;
}

// ⚠️ 本模块是 `-fno-exceptions`：**不能用 try/catch，也不能用 std::stoi/stoll**
//    （它们靠抛异常报错）。所以下面全部改成"手工解析、出错给默认值"。
int ToInt(const std::string &s, int def = 0) {
    if (s.empty()) return def;
    const char *p = s.c_str();
    char *end = nullptr;
    const long v = std::strtol(p, &end, 10);
    if (end == p) return def;
    return static_cast<int>(v);
}

long long ToLongLong(const std::string &s, long long def = 0) {
    if (s.empty()) return def;
    const char *p = s.c_str();
    char *end = nullptr;
    const long long v = std::strtoll(p, &end, 10);
    if (end == p) return def;
    return v;
}

bool ToBool01(const std::string &s) { return !s.empty() && s[0] == '1'; }

// 把一个 jstring 结果拷成 std::string。返回 false = 调用本身失败（**不是** Java 返回 FAILED，
// 那属于"调用成功、业务失败"，由调用方看 reply 的前缀判断）。
// 入参可为空：`env == nullptr` 时不动作。
bool TakeReply(JNIEnv *env, jstring r, const char *tag, std::string &out) {
    if (env->ExceptionCheck()) {
        ClearPendingJniException(env, tag);
        return false;
    }
    if (!r) return false;
    const char *u = env->GetStringUTFChars(r, nullptr);
    if (!u) {
        if (env->ExceptionCheck()) ClearPendingJniException(env, tag);
        return false;
    }
    out.assign(u);
    env->ReleaseStringUTFChars(r, u);
    return true;
}

jstring MakeString(JNIEnv *env, const std::string &s) { return env->NewStringUTF(s.c_str()); }

} // namespace

std::string PracticeBridge::AfterFailed(const std::string &reply) {
    const auto f = SplitTab(reply);
    if (f.size() >= 2 && f[0] == "FAILED") return f[1];
    return reply.empty() ? std::string("空回复") : reply;
}

PracticeBridge &PracticeBridge::Instance() {
    static PracticeBridge bridge;
    return bridge;
}

void PracticeBridge::CaptureJni(JNIEnv *env) {
    if (!env) return;
    // ⚠️ 只在 JNI_OnLoad 的线程上调（那个线程的 class loader 才能看到 APK dex）。
    class_ = jni::CacheClassGlobal(env, "com/arcpractice/PracticeBridge");
    if (!class_) {
        ARC_LOGE("PracticeBridge：类缓存失败（APK dex 里没有 com/arcpractice/PracticeBridge？）");
        return;
    }
    m_query_ = jni::StaticMethod(env, class_, "querySelection", "()Ljava/lang/String;");
    m_metrics_ = jni::StaticMethod(env, class_, "chartMetrics",
                                   "(Ljava/lang/String;I)Ljava/lang/String;");
    m_generate_ = jni::StaticMethod(
        env, class_, "generate",
        "(Ljava/lang/String;ILjava/lang/String;IIDI)Ljava/lang/String;");
    m_config_bool_ = jni::StaticMethod(env, class_, "configBool",
                                       "(Ljava/lang/String;Ljava/lang/String;Z)Ljava/lang/String;");
    m_reload_ = jni::StaticMethod(env, class_, "reloadCharts", "()Ljava/lang/String;");
    m_delete_ = jni::StaticMethod(env, class_, "deleteSelected", "()Ljava/lang/String;");
    m_show_delete_ =
        jni::StaticMethod(env, class_, "showDeleteDialog", "()Ljava/lang/String;");
    m_show_delete_all_ =
        jni::StaticMethod(env, class_, "showDeleteAllDialog", "()Ljava/lang/String;");
    m_show_info_ = jni::StaticMethod(
        env, class_, "showInfo", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
    if (env->ExceptionCheck()) env->ExceptionClear();
    ARC_LOGI("PracticeBridge：类已缓存，query=%d metrics=%d generate=%d reload=%d delete=%d "
             "dialog=%d dialog_all=%d",
             m_query_ ? 1 : 0, m_metrics_ ? 1 : 0, m_generate_ ? 1 : 0, m_reload_ ? 1 : 0,
             m_delete_ ? 1 : 0, (m_show_delete_ && m_show_info_) ? 1 : 0,
             m_show_delete_all_ ? 1 : 0);
}

bool PracticeBridge::QuerySelection(PracticeSelection &out) {
    out = PracticeSelection{};
    if (!class_ || !m_query_) {
        out.error = "桥未就绪（JNI_OnLoad 时没缓存到类）";
        return false;
    }
    bool attached = false;
    JNIEnv *env = jni::Env(&attached);
    if (!env) {
        out.error = "拿不到 JNIEnv";
        return false;
    }
    jni::NoteFirstUse("querySelection", attached);
    jni::LocalFrame frame(env, 16);

    std::string reply;
    jstring r = static_cast<jstring>(env->CallStaticObjectMethod(class_, m_query_));
    if (!TakeReply(env, r, "querySelection", reply)) {
        out.error = "调用 querySelection 失败";
        return false;
    }
    const auto f = SplitTab(reply);
    // OK \t id \t slot \t 字母 \t 定数 \t 物量 \t 全长ms \t 自制 \t 标题
    if (f.size() < 9 || f[0] != "OK") {
        out.error = AfterFailed(reply);
        return false;
    }
    out.ok = true;
    out.song_id = f[1];
    out.slot = ToInt(f[2], 2);
    out.diff_letter = f[3];
    out.rating = ToInt(f[4]);
    out.note_count = ToInt(f[5]);
    out.chart_max_ms = ToInt(f[6], 60000);
    out.custom = ToBool01(f[7]);
    out.title = f[8];
    return true;
}

bool PracticeBridge::ChartMetrics(const std::string &song_id, int slot, PracticeMetrics &out) {
    out = PracticeMetrics{};
    if (!class_ || !m_metrics_) {
        out.error = "桥未就绪";
        return false;
    }
    bool attached = false;
    JNIEnv *env = jni::Env(&attached);
    if (!env) {
        out.error = "拿不到 JNIEnv";
        return false;
    }
    jni::LocalFrame frame(env, 16);

    jstring a0 = MakeString(env, song_id);
    std::string reply;
    jstring r = static_cast<jstring>(
        env->CallStaticObjectMethod(class_, m_metrics_, a0, static_cast<jint>(slot)));
    if (!TakeReply(env, r, "chartMetrics", reply)) {
        out.error = "调用 chartMetrics 失败";
        return false;
    }
    const auto f = SplitTab(reply);
    // OK \t 定数 \t 物量 \t 全长ms
    if (f.size() < 4 || f[0] != "OK") {
        out.error = AfterFailed(reply);
        return false;
    }
    out.ok = true;
    out.rating = ToInt(f[1]);
    out.note_count = ToInt(f[2]);
    out.chart_max_ms = ToInt(f[3], 60000);
    return true;
}

bool PracticeBridge::Generate(const std::string &song_id, int slot, const char *mode, int start_value,
                              int end_value, double speed, int stretch_mode,
                              PracticeGenerateResult &out) {
    out = PracticeGenerateResult{};
    // ★★ 观测性（2026-10-14）：下面四条早退**必须各留一条日志**。
    //   真机事故：2026-10-11 生成失败 28 次，日志里只有一句 `called=0 ok=0` ——
    //   四条完全不同的故障长得一模一样，导致根因无法定案（需求方纪律 4：禁止猜测）。
    if (!class_ || !m_generate_) {
        out.error = "桥未就绪";
        ARC_LOGE("PracticeBridge::Generate 早退 —— 桥未就绪（class_=%d m_generate_=%d）",
                 class_ ? 1 : 0, m_generate_ ? 1 : 0);
        return false;
    }
    bool attached = false;
    JNIEnv *env = jni::Env(&attached);
    if (!env) {
        out.error = "拿不到 JNIEnv";
        ARC_LOGE("PracticeBridge::Generate 早退 —— 拿不到 JNIEnv（VM 为空或 attach 失败）");
        return false;
    }
    jni::NoteFirstUse("generate", attached);
    jni::LocalFrame frame(env, 16);

    jstring a_song = MakeString(env, song_id);
    jstring a_mode = MakeString(env, mode ? mode : "t");
    jstring r = static_cast<jstring>(env->CallStaticObjectMethod(
        class_, m_generate_, a_song, static_cast<jint>(slot), a_mode,
        static_cast<jint>(start_value), static_cast<jint>(end_value),
        static_cast<jdouble>(speed), static_cast<jint>(stretch_mode)));
    if (env->ExceptionCheck()) {
        ClearPendingJniException(env, "generate");
        out.error = "调用 generate 抛异常";
        ARC_LOGE("PracticeBridge::Generate 早退 —— Java generate 抛异常（logcat 的 arcpractice 有堆栈）");
        return false;
    }
    std::string reply;
    if (r) {
        const char *u = env->GetStringUTFChars(r, nullptr);
        if (u) {
            reply.assign(u);
            env->ReleaseStringUTFChars(r, u);
        }
    }
    // OK \t 标题 \t 区间 \t 倍率 \t 变速 \t 声明 \t 实际 \t 精确 \t 字节 \t zip名
    const auto f = SplitTab(reply);
    if (f.size() < 10 || f[0] != "OK") {
        out.error = AfterFailed(reply);
        // 回复原文一起打出来 —— Java 侧的 `FAILED\t<说明>` 就在里面
        ARC_LOGE("PracticeBridge::Generate 早退 —— 回复不合法（字段 %zu 个，前缀 '%s'）｜原文：%.200s",
                 f.size(), f.empty() ? "(空)" : f[0].c_str(),
                 reply.empty() ? "(空回复)" : reply.c_str());
        return false;
    }
    out.ok = true;
    out.title = f[1];
    out.span_text = f[2];
    out.speed_text = f[3];
    out.stretch_text = f[4];
    out.declared_density = ToInt(f[5]);
    out.actual_density = ToInt(f[6]);
    out.density_exact = ToBool01(f[7]);
    out.zip_bytes = ToLongLong(f[8]);
    out.zip_name = f[9];
    return true;
}

bool PracticeBridge::ShowDeleteDialog(std::string &reply) {
    reply.clear();
    if (!class_ || !m_show_delete_) {
        reply = "桥未就绪（没有缓存到 showDeleteDialog）";
        return false;
    }
    bool attached = false;
    JNIEnv *env = jni::Env(&attached);
    if (!env) {
        reply = "拿不到 JNIEnv";
        return false;
    }
    jni::LocalFrame frame(env, 16);
    jstring r = static_cast<jstring>(env->CallStaticObjectMethod(class_, m_show_delete_));
    if (!TakeReply(env, r, "showDeleteDialog", reply)) {
        reply = "调用 showDeleteDialog 失败";
        return false;
    }
    const auto f = SplitTab(reply);
    return !f.empty() && f[0] == "OK";
}

bool PracticeBridge::ShowDeleteAllDialog(std::string &reply) {
    reply.clear();
    // 与 `ShowDeleteDialog` 同形：S1（桥未就绪）、S2（拿不到 Activity / JNIEnv）都只把原因
    // 写进 `reply` 和日志，**不弹空框**（UI 报告 §4）。真正的框在 Java 侧。
    if (!class_ || !m_show_delete_all_) {
        reply = "桥未就绪（没有缓存到 showDeleteAllDialog）";
        return false;
    }
    bool attached = false;
    JNIEnv *env = jni::Env(&attached);
    if (!env) {
        reply = "拿不到 JNIEnv";
        return false;
    }
    jni::LocalFrame frame(env, 16);
    jstring r = static_cast<jstring>(env->CallStaticObjectMethod(class_, m_show_delete_all_));
    if (!TakeReply(env, r, "showDeleteAllDialog", reply)) {
        reply = "调用 showDeleteAllDialog 失败";
        return false;
    }
    const auto f = SplitTab(reply);
    return !f.empty() && f[0] == "OK";
}

bool PracticeBridge::ShowInfo(const std::string &title, const std::string &message,
                              std::string &reply) {
    reply.clear();
    if (!class_ || !m_show_info_) {
        reply = "桥未就绪（没有缓存到 showInfo）";
        return false;
    }
    bool attached = false;
    JNIEnv *env = jni::Env(&attached);
    if (!env) {
        reply = "拿不到 JNIEnv";
        return false;
    }
    jni::LocalFrame frame(env, 16);
    jstring t = MakeString(env, title);
    jstring m = MakeString(env, message);
    jstring r = static_cast<jstring>(
        env->CallStaticObjectMethod(class_, m_show_info_, t, m));
    if (!TakeReply(env, r, "showInfo", reply)) {
        reply = "调用 showInfo 失败";
        return false;
    }
    const auto f = SplitTab(reply);
    return !f.empty() && f[0] == "OK";
}

bool PracticeBridge::DeleteSelected(std::string &reply) {
    reply.clear();
    if (!class_ || !m_delete_) {
        reply = "桥未就绪（没有缓存到 deleteSelected）";
        return false;
    }
    bool attached = false;
    JNIEnv *env = jni::Env(&attached);
    if (!env) {
        reply = "拿不到 JNIEnv";
        return false;
    }
    jni::LocalFrame frame(env, 16);
    jstring r = static_cast<jstring>(env->CallStaticObjectMethod(class_, m_delete_));
    if (!TakeReply(env, r, "deleteSelected", reply)) {
        reply = "调用 deleteSelected 失败";
        return false;
    }
    const auto f = SplitTab(reply);
    return !f.empty() && f[0] == "OK";
}

bool PracticeBridge::ReloadCharts(std::string &reply) {
    reply.clear();
    if (!class_ || !m_reload_) {
        reply = "桥未就绪（没有缓存到 reloadCharts）";
        return false;
    }
    bool attached = false;
    JNIEnv *env = jni::Env(&attached);
    if (!env) {
        reply = "拿不到 JNIEnv";
        return false;
    }
    jni::LocalFrame frame(env, 16);
    jstring r = static_cast<jstring>(env->CallStaticObjectMethod(class_, m_reload_));
    if (!TakeReply(env, r, "reloadCharts", reply)) {
        reply = "调用 reloadCharts 失败";
        return false;
    }
    const auto f = SplitTab(reply);
    return !f.empty() && f[0] == "OK";
}

} // namespace arc_helper
