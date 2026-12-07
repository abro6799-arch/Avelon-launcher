// mcport native shim (clean-room rewrite) - shared helpers.
#pragma once

#include <jni.h>
#include <android/log.h>
#include <stdint.h>

#define MCPORT_TAG "mcport"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, MCPORT_TAG, __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, MCPORT_TAG, __VA_ARGS__)

// Defines a JNI export with C linkage and default visibility
// (the library is built with -fvisibility=hidden).
#define JNI_FN(ret, cls, name) \
    extern "C" __attribute__((visibility("default"))) ret JNICALL Java_##cls##_##name

// Address of a direct java.nio.Buffer plus a byte offset, or nullptr.
static inline void* buf_addr(JNIEnv* env, jobject buf, jint byteOffset) {
    if (!buf) return nullptr;
    char* p = static_cast<char*>(env->GetDirectBufferAddress(buf));
    return p ? p + byteOffset : nullptr;
}

struct Stats {
    long long draws;
    long long vertices;
    long long frames;
};
extern Stats g_stats;

// Implemented in gl.cpp; drops every cached GL object (call after a new EGL context).
void mcport_gl_reset();
