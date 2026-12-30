#pragma once

// 最小可靠的 native → Java 调用基础设施。
//
// ## 为什么需要它
// 本模块此前**只有 Java→native**：全 `src/` 里没有缓存 `JavaVM`、没有
// `AttachCurrentThread`、没有 `NewGlobalRef`（唯一的 JNI 用法是 `JNI_OnLoad` 里
// 一次性 `FindClass` + `CallStaticVoidMethod`，用完就删 local ref）。
// 而练习功能要"原生 UI 驱动 Java 生成器"，所以必须补上这一层。
//
// ## 三条硬规则（都踩过或写在既有注释里）
//   1. **只在 `JNI_OnLoad` 里 `FindClass`**：那条线程的 class loader 能看到 APK 的 dex；
//      自己 attach 的线程看不到（`JniEntryWrapper.cpp:114-116` 记着这个坑）。
//      所以取到的类必须 `NewGlobalRef` 钉住。
//   2. **绝不在 GL 线程做重活**：cocos UI 必须在 GL 线程碰，但"生成"这种几秒的活
//      必须丢到自己的 worker 线程（`AssetVirtualizer.cpp:249-256` 的反证）。
//   3. **自附加线程的 local ref 直到 detach 才释放** ⇒ 每次调用开 `PushLocalFrame`。
//
// ## 异常
// `-fno-exceptions` 不影响 JNI 异常（它是 JVM 线程上的 pending 标志，不是 C++ 异常）。
// 规则：每次 `Call*Method` 后 `ExceptionCheck()`，pending 时**先 Clear 再用 env**
// （用现成的 `ClearPendingJniException`）。根本做法是让 Java 侧永不抛 —— 见 PracticeBridge。

#include <jni.h>
#include <sys/prctl.h>

#include <atomic>

#include "utils/JniUtils.hpp"
#include "utils/Log.h"

namespace arc_helper::jni {

// ★ 进程内唯一的 JavaVM* 存放点。只有 `JNI_OnLoad` 能写。
inline std::atomic<JavaVM *> &VmSlot() {
    static std::atomic<JavaVM *> vm{nullptr};
    return vm;
}
inline void CaptureVm(JavaVM *vm) { VmSlot().store(vm, std::memory_order_release); }
inline JavaVM *Vm() { return VmSlot().load(std::memory_order_acquire); }

// 取当前线程可用的 JNIEnv*。
//   · `GetEnv` 命中 ⇒ 本来就是 Java 线程/已附着 ⇒ 直接返回，**绝不 detach**；
//   · `JNI_EDETACHED` ⇒ `AttachCurrentThread`，并把 `did_attach` 置 true（调用方负责 detach）。
// 返回 nullptr = 桥不可用 ⇒ 调用方什么都不做（**不要退化成 FindClass**，见上面规则 1）。
inline JNIEnv *Env(bool *did_attach = nullptr) {
    if (did_attach) *did_attach = false;
    JavaVM *vm = Vm();
    if (!vm) return nullptr;
    JNIEnv *env = nullptr;
    const jint rc = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (rc == JNI_OK && env) return env;
    if (rc != JNI_EDETACHED) return nullptr;
    JavaVMAttachArgs args{};
    args.version = JNI_VERSION_1_6;
    args.name = const_cast<char *>("arc-practice-jni");
    args.group = nullptr;
    if (vm->AttachCurrentThread(&env, &args) != JNI_OK) return nullptr;
    if (did_attach) *did_attach = true;
    return env;
}

// ★ **只在 `JNI_OnLoad` 里调**：那个线程的 class loader 能看到 APK dex。
// `FindClass` 返回 local ref，`JNI_OnLoad` 返回后即失效 ⇒ 必须 `NewGlobalRef`。
inline jclass CacheClassGlobal(JNIEnv *env, const char *name) {
    if (!env || !name) return nullptr;
    jclass local = env->FindClass(name);
    if (!local) {
        ClearPendingJniException(env, name);
        return nullptr;
    }
    auto *global = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    if (!global) ClearPendingJniException(env, "NewGlobalRef");
    return global;
}

// 取静态方法 id；失败时清掉 pending 异常并返回 nullptr。
inline jmethodID StaticMethod(JNIEnv *env, jclass cls, const char *name, const char *sig) {
    if (!env || !cls || !name || !sig) return nullptr;
    jmethodID id = env->GetStaticMethodID(cls, name, sig);
    if (!id) ClearPendingJniException(env, name);
    return id;
}

// ★ 自附加 native 线程上的 local ref 到 detach 才释放 ⇒ 每次调用必须开帧。
struct LocalFrame {
    JNIEnv *env_ = nullptr;
    bool ok_ = false;
    LocalFrame(JNIEnv *env, jint cap) : env_(env), ok_(env && env->PushLocalFrame(cap) == JNI_OK) {}
    ~LocalFrame() {
        if (ok_) env_->PopLocalFrame(nullptr);
    }
    LocalFrame(const LocalFrame &) = delete;
    LocalFrame &operator=(const LocalFrame &) = delete;
};

// 首调用时打一行"线程名 + 是否本来已附着"，把"GL 线程是否已附着"这个推断变成事实。
inline void NoteFirstUse(const char *tag, bool attached_now) {
    static std::atomic<bool> logged{false};
    bool expected = false;
    if (!logged.compare_exchange_strong(expected, true)) return;
    char name[32] = {0};
    if (prctl(PR_GET_NAME, name) != 0) name[0] = '\0';
    ARC_LOGI("JNI[%s]：首次用桥，线程=%s，本次是否新 attach=%s", tag, name,
             attached_now ? "是" : "否（本来就附着）");
}

} // namespace arc_helper::jni
