// 主机侧的假 JNI：只为让真实的 StretchEngine.cpp 能原样编译并被驱动。
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

typedef int32_t jint;
typedef int16_t jshort;
typedef int32_t jsize;
typedef double jdouble;
typedef uint8_t jboolean;

struct _jclass;
typedef struct _jclass *jclass;

struct _jshortArray {
    std::vector<jshort> data;
};
typedef struct _jshortArray *jshortArray;

#define JNI_ABORT 2
#define JNIEXPORT
#define JNICALL

struct JNIEnv {
    jshortArray NewShortArray(jsize n) { return new _jshortArray{std::vector<jshort>((size_t) n)}; }
    void SetShortArrayRegion(jshortArray arr, jsize start, jsize len, const jshort *buf) {
        for (jsize i = 0; i < len; i++) arr->data[(size_t) (start + i)] = buf[i];
    }
    jsize GetArrayLength(jshortArray arr) { return (jsize) arr->data.size(); }
    jshort *GetShortArrayElements(jshortArray arr, jboolean *is_copy) {
        if (is_copy) *is_copy = 0;
        return arr->data.empty() ? nullptr : arr->data.data();
    }
    void ReleaseShortArrayElements(jshortArray arr, jshort *elems, jint mode) {
        (void) arr;
        (void) elems;
        (void) mode;
    }
};
