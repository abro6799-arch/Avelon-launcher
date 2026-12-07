// EGL context / surface management: implements mcport.NativeDisplay.
//
// One OpenGL ES 2.0 context lives for the whole session. The window surface
// can be dropped (app in background) and re-attached later; a 1x1 pbuffer keeps
// the context current in between so GL objects survive.

#include "common.h"

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>

#include <vector>

namespace {

EGLDisplay g_dpy = EGL_NO_DISPLAY;
EGLContext g_ctx = EGL_NO_CONTEXT;
EGLConfig g_cfg = nullptr;
EGLSurface g_win = EGL_NO_SURFACE;
EGLSurface g_pb = EGL_NO_SURFACE;
ANativeWindow* g_nw = nullptr;
int g_w = 0, g_h = 0;
int g_swapInterval = 1;

bool choose_config(int depthBits) {
    const EGLint attrs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, depthBits,
        EGL_NONE};
    EGLint n = 0;
    return eglChooseConfig(g_dpy, attrs, &g_cfg, 1, &n) && n > 0;
}

void drop_window() {
    if (g_dpy == EGL_NO_DISPLAY) return;
    if (g_win != EGL_NO_SURFACE) {
        // Make the context current on the pbuffer before destroying the window.
        eglMakeCurrent(g_dpy, g_pb, g_pb, g_ctx);
        eglDestroySurface(g_dpy, g_win);
        g_win = EGL_NO_SURFACE;
    }
    if (g_nw) {
        ANativeWindow_release(g_nw);
        g_nw = nullptr;
    }
}

bool attach(JNIEnv* env, jobject surface, int w, int h) {
    drop_window();
    g_nw = ANativeWindow_fromSurface(env, surface);
    if (!g_nw) {
        LOGE("ANativeWindow_fromSurface failed");
        return false;
    }
    EGLint format = 0;
    if (eglGetConfigAttrib(g_dpy, g_cfg, EGL_NATIVE_VISUAL_ID, &format))
        ANativeWindow_setBuffersGeometry(g_nw, 0, 0, format);
    g_win = eglCreateWindowSurface(g_dpy, g_cfg, g_nw, nullptr);
    if (g_win == EGL_NO_SURFACE) {
        LOGE("eglCreateWindowSurface failed: 0x%x", eglGetError());
        ANativeWindow_release(g_nw);
        g_nw = nullptr;
        return false;
    }
    if (!eglMakeCurrent(g_dpy, g_win, g_win, g_ctx)) {
        LOGE("eglMakeCurrent failed: 0x%x", eglGetError());
        return false;
    }
    eglSwapInterval(g_dpy, g_swapInterval);
    EGLint qw = 0, qh = 0;
    eglQuerySurface(g_dpy, g_win, EGL_WIDTH, &qw);
    eglQuerySurface(g_dpy, g_win, EGL_HEIGHT, &qh);
    g_w = qw > 0 ? qw : w;
    g_h = qh > 0 ? qh : h;
    return true;
}

void teardown() {
    drop_window();
    if (g_dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (g_pb != EGL_NO_SURFACE) eglDestroySurface(g_dpy, g_pb);
        if (g_ctx != EGL_NO_CONTEXT) eglDestroyContext(g_dpy, g_ctx);
        eglTerminate(g_dpy);
    }
    g_dpy = EGL_NO_DISPLAY;
    g_ctx = EGL_NO_CONTEXT;
    g_pb = EGL_NO_SURFACE;
    g_cfg = nullptr;
    g_w = g_h = 0;
}

}  // namespace

#define DISPLAY(ret, name) JNI_FN(ret, mcport_NativeDisplay, name)

DISPLAY(jboolean, create)(JNIEnv* env, jclass, jobject surface, jint w, jint h) {
    teardown();
    g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_dpy == EGL_NO_DISPLAY || !eglInitialize(g_dpy, nullptr, nullptr)) {
        LOGE("eglInitialize failed");
        return JNI_FALSE;
    }
    if (!choose_config(24) && !choose_config(16)) {
        LOGE("no suitable EGL config");
        teardown();
        return JNI_FALSE;
    }
    const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    g_ctx = eglCreateContext(g_dpy, g_cfg, EGL_NO_CONTEXT, ctxAttrs);
    const EGLint pbAttrs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    g_pb = eglCreatePbufferSurface(g_dpy, g_cfg, pbAttrs);
    if (g_ctx == EGL_NO_CONTEXT || g_pb == EGL_NO_SURFACE) {
        LOGE("could not create EGL context/pbuffer: 0x%x", eglGetError());
        teardown();
        return JNI_FALSE;
    }
    mcport_gl_reset();
    if (!attach(env, surface, w, h)) {
        teardown();
        return JNI_FALSE;
    }
    LOGI("GL_RENDERER=%s GL_VERSION=%s", (const char*)glGetString(GL_RENDERER),
         (const char*)glGetString(GL_VERSION));
    return JNI_TRUE;
}

DISPLAY(jboolean, attachSurface)(JNIEnv* env, jclass, jobject surface, jint w, jint h) {
    if (g_dpy == EGL_NO_DISPLAY || g_ctx == EGL_NO_CONTEXT) return JNI_FALSE;
    return attach(env, surface, w, h) ? JNI_TRUE : JNI_FALSE;
}

DISPLAY(jboolean, attachPbuffer)(JNIEnv*, jclass) {
    if (g_dpy == EGL_NO_DISPLAY || g_pb == EGL_NO_SURFACE) return JNI_FALSE;
    return eglMakeCurrent(g_dpy, g_pb, g_pb, g_ctx) ? JNI_TRUE : JNI_FALSE;
}

DISPLAY(void, releaseSurface)(JNIEnv*, jclass) { drop_window(); }

DISPLAY(void, destroy)(JNIEnv*, jclass) { teardown(); }

DISPLAY(jboolean, swap)(JNIEnv*, jclass) {
    if (g_dpy == EGL_NO_DISPLAY) return JNI_FALSE;
    if (g_win == EGL_NO_SURFACE) {  // rendering to the pbuffer while backgrounded
        glFlush();
        return JNI_TRUE;
    }
    if (!eglSwapBuffers(g_dpy, g_win)) {
        EGLint err = eglGetError();
        if (err != EGL_BAD_SURFACE && err != EGL_BAD_NATIVE_WINDOW)
            LOGE("eglSwapBuffers failed: 0x%x", err);
        return JNI_FALSE;
    }
    g_stats.frames++;
    return JNI_TRUE;
}

DISPLAY(void, swapInterval)(JNIEnv*, jclass, jint interval) {
    g_swapInterval = interval;
    if (g_dpy != EGL_NO_DISPLAY) eglSwapInterval(g_dpy, interval);
}

DISPLAY(jint, width)(JNIEnv*, jclass) { return g_w; }
DISPLAY(jint, height)(JNIEnv*, jclass) { return g_h; }

DISPLAY(void, readRGBA)(JNIEnv* env, jclass, jobject buf) {
    void* p = buf_addr(env, buf, 0);
    if (!p || g_w <= 0 || g_h <= 0) return;
    jlong cap = env->GetDirectBufferCapacity(buf);
    if (cap < static_cast<jlong>(g_w) * g_h * 4) return;
    GLint oldAlign = 4;
    glGetIntegerv(GL_PACK_ALIGNMENT, &oldAlign);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, g_w, g_h, GL_RGBA, GL_UNSIGNED_BYTE, p);
    glPixelStorei(GL_PACK_ALIGNMENT, oldAlign);
}
