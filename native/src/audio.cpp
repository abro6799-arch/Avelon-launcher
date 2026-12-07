// OpenAL bindings: implements org.lwjgl.openal.AL and AL10.

#include "common.h"

#include <AL/al.h>
#include <AL/alc.h>

namespace {

ALCdevice* g_dev = nullptr;
ALCcontext* g_ctx = nullptr;

typedef void (*PauseFn)(ALCdevice*);

}  // namespace

#define AL_CLS org_lwjgl_openal_AL
#define AL10_CLS org_lwjgl_openal_AL10

JNI_FN(jboolean, org_lwjgl_openal_AL, ncreate)(JNIEnv*, jclass) {
    if (g_ctx) return JNI_TRUE;
    g_dev = alcOpenDevice(nullptr);
    if (!g_dev) {
        LOGE("alcOpenDevice failed");
        return JNI_FALSE;
    }
    g_ctx = alcCreateContext(g_dev, nullptr);
    if (!g_ctx || !alcMakeContextCurrent(g_ctx)) {
        LOGE("could not create OpenAL context");
        if (g_ctx) alcDestroyContext(g_ctx);
        alcCloseDevice(g_dev);
        g_ctx = nullptr;
        g_dev = nullptr;
        return JNI_FALSE;
    }
    return JNI_TRUE;
}

JNI_FN(void, org_lwjgl_openal_AL, ndestroy)(JNIEnv*, jclass) {
    if (!g_dev) return;
    alcMakeContextCurrent(nullptr);
    if (g_ctx) alcDestroyContext(g_ctx);
    alcCloseDevice(g_dev);
    g_ctx = nullptr;
    g_dev = nullptr;
}

JNI_FN(void, org_lwjgl_openal_AL, npause)(JNIEnv*, jclass, jboolean pause) {
    if (!g_dev) return;
    // ALC_SOFT_pause_device stops the audio thread; fall back to suspend/process.
    const char* name = pause ? "alcDevicePauseSOFT" : "alcDeviceResumeSOFT";
    PauseFn fn = reinterpret_cast<PauseFn>(alcGetProcAddress(g_dev, name));
    if (fn) {
        fn(g_dev);
    } else if (g_ctx) {
        if (pause) alcSuspendContext(g_ctx); else alcProcessContext(g_ctx);
    }
}

#define AL10(ret, name) JNI_FN(ret, org_lwjgl_openal_AL10, name)

AL10(jint, alGetError)(JNIEnv*, jclass) { return alGetError(); }
AL10(jint, alGetSourcei)(JNIEnv*, jclass, jint src, jint pname) {
    ALint v = 0;
    alGetSourcei(static_cast<ALuint>(src), pname, &v);
    return v;
}
AL10(void, alListenerf)(JNIEnv*, jclass, jint pname, jfloat v) { alListenerf(pname, v); }
AL10(void, alSourcePause)(JNIEnv*, jclass, jint s) { alSourcePause(static_cast<ALuint>(s)); }
AL10(void, alSourcePlay)(JNIEnv*, jclass, jint s) { alSourcePlay(static_cast<ALuint>(s)); }
AL10(void, alSourceRewind)(JNIEnv*, jclass, jint s) { alSourceRewind(static_cast<ALuint>(s)); }
AL10(void, alSourceStop)(JNIEnv*, jclass, jint s) { alSourceStop(static_cast<ALuint>(s)); }
AL10(void, alSourcef)(JNIEnv*, jclass, jint s, jint pname, jfloat v) {
    alSourcef(static_cast<ALuint>(s), pname, v);
}
AL10(void, alSourcei)(JNIEnv*, jclass, jint s, jint pname, jint v) {
    alSourcei(static_cast<ALuint>(s), pname, v);
}

// Buffer based variants: (..., Buffer, byteOffset) with the arguments in the
// exact order the Java declarations use.
AL10(void, nalBufferData)(JNIEnv* env, jclass, jint buffer, jint format, jobject data, jint off,
                          jint len, jint freq) {
    const void* p = buf_addr(env, data, off);
    if (p) alBufferData(static_cast<ALuint>(buffer), format, p, len, freq);
}
AL10(void, nalDeleteBuffers)(JNIEnv* env, jclass, jint n, jobject buf, jint off) {
    const ALuint* p = static_cast<const ALuint*>(buf_addr(env, buf, off));
    if (p) alDeleteBuffers(n, p);
}
AL10(void, nalDeleteSources)(JNIEnv* env, jclass, jint n, jobject buf, jint off) {
    const ALuint* p = static_cast<const ALuint*>(buf_addr(env, buf, off));
    if (p) alDeleteSources(n, p);
}
AL10(void, nalGenBuffers)(JNIEnv* env, jclass, jint n, jobject buf, jint off) {
    ALuint* p = static_cast<ALuint*>(buf_addr(env, buf, off));
    if (p) alGenBuffers(n, p);
}
AL10(void, nalGenSources)(JNIEnv* env, jclass, jint n, jobject buf, jint off) {
    ALuint* p = static_cast<ALuint*>(buf_addr(env, buf, off));
    if (p) alGenSources(n, p);
}
AL10(void, nalListenerfv)(JNIEnv* env, jclass, jint pname, jobject buf, jint off) {
    const ALfloat* p = static_cast<const ALfloat*>(buf_addr(env, buf, off));
    if (p) alListenerfv(pname, p);
}
AL10(void, nalSourceQueueBuffers)(JNIEnv* env, jclass, jint src, jint n, jobject buf, jint off) {
    const ALuint* p = static_cast<const ALuint*>(buf_addr(env, buf, off));
    if (p) alSourceQueueBuffers(static_cast<ALuint>(src), n, p);
}
AL10(void, nalSourceStopv)(JNIEnv* env, jclass, jint n, jobject buf, jint off) {
    const ALuint* p = static_cast<const ALuint*>(buf_addr(env, buf, off));
    if (p) alSourceStopv(n, p);
}
AL10(void, nalSourceUnqueueBuffers)(JNIEnv* env, jclass, jint src, jint n, jobject buf, jint off) {
    ALuint* p = static_cast<ALuint*>(buf_addr(env, buf, off));
    if (p) alSourceUnqueueBuffers(static_cast<ALuint>(src), n, p);
}
AL10(void, nalSourcefv)(JNIEnv* env, jclass, jint src, jint pname, jobject buf, jint off) {
    const ALfloat* p = static_cast<const ALfloat*>(buf_addr(env, buf, off));
    if (p) alSourcefv(static_cast<ALuint>(src), pname, p);
}
