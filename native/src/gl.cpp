// Fixed-function OpenGL 1.x emulation on top of OpenGL ES 2.0.
//
// Implements the native methods of org.lwjgl.opengl.GL11 and
// org.lwjgl.util.glu.GLU as used by Minecraft Beta 1.7.3:
// matrix stacks, client vertex arrays (with GL_QUADS), lighting (2 directional
// lights), fog, alpha test, texturing and compiled display lists.

#include "common.h"

#include <GLES2/gl2.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

Stats g_stats = {0, 0, 0};

namespace {

// ---------------------------------------------------------------- constants
// Desktop GL enums that do not exist in the ES2 headers.
enum : int {
    kGL_QUADS = 7,
    kGL_QUAD_STRIP = 8,
    kGL_POLYGON = 9,

    kGL_ALPHA_TEST = 3008,
    kGL_LIGHTING = 2896,
    kGL_FOG = 2912,
    kGL_COLOR_MATERIAL = 2903,
    kGL_NORMALIZE = 2977,
    kGL_RESCALE_NORMAL = 32826,
    kGL_LIGHT0 = 16384,

    kGL_MODELVIEW = 5888,
    kGL_PROJECTION = 5889,
    kGL_TEXTURE = 5890,

    kGL_MODELVIEW_MATRIX = 2982,
    kGL_PROJECTION_MATRIX = 2983,
    kGL_TEXTURE_MATRIX = 2984,

    kGL_FOG_DENSITY = 2914,
    kGL_FOG_START = 2915,
    kGL_FOG_END = 2916,
    kGL_FOG_MODE = 2917,
    kGL_FOG_COLOR = 2918,
    kGL_EXP = 2048,
    kGL_EXP2 = 2049,
    kGL_LINEAR_FOG = 9729,

    kGL_LIGHT_MODEL_AMBIENT = 2899,
    kGL_AMBIENT = 4608,
    kGL_DIFFUSE = 4609,
    kGL_SPECULAR = 4610,
    kGL_POSITION = 4611,

    kGL_VERTEX_ARRAY = 32884,
    kGL_NORMAL_ARRAY = 32885,
    kGL_COLOR_ARRAY = 32886,
    kGL_TEXTURE_COORD_ARRAY = 32888,

    kGL_COMPILE = 4864,
    kGL_COMPILE_AND_EXECUTE = 4865,

    kGL_CLAMP = 10496,
    kGL_RGB = 6407,
    kGL_UNPACK_ALIGNMENT = 3317,
    kGL_PACK_ALIGNMENT = 3333,
};

constexpr int kStackDepth = 32;
constexpr int kMaxLights = 2;  // the game only uses GL_LIGHT0 and GL_LIGHT1
constexpr int kMaxListDepth = 8;

// ------------------------------------------------------------------- math
struct Mat {
    float m[16];  // column-major, like OpenGL
};

Mat identity() {
    Mat r;
    memset(&r, 0, sizeof r);
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
    return r;
}

Mat multiply(const Mat& a, const Mat& b) {
    Mat r;
    for (int c = 0; c < 4; c++) {
        for (int row = 0; row < 4; row++) {
            float s = 0.0f;
            for (int k = 0; k < 4; k++) s += a.m[k * 4 + row] * b.m[c * 4 + k];
            r.m[c * 4 + row] = s;
        }
    }
    return r;
}

// Inverse-transpose of the upper-left 3x3 of a 4x4, as a column-major mat3.
void normal_matrix(const Mat& mv, float out[9]) {
    float a[3][3];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) a[r][c] = mv.m[c * 4 + r];

    float cof[3][3];
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            int r0 = (i + 1) % 3, r1 = (i + 2) % 3;
            int c0 = (j + 1) % 3, c1 = (j + 2) % 3;
            cof[i][j] = a[r0][c0] * a[r1][c1] - a[r0][c1] * a[r1][c0];
        }
    }
    float det = a[0][0] * cof[0][0] + a[0][1] * cof[0][1] + a[0][2] * cof[0][2];
    if (std::fabs(det) < 1e-12f) {
        static const float id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        memcpy(out, id, sizeof id);
        return;
    }
    float inv = 1.0f / det;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) out[c * 3 + r] = cof[r][c] * inv;
}

// ------------------------------------------------------------ vertex arrays
int type_size(GLenum t) {
    switch (t) {
        case GL_BYTE:
        case GL_UNSIGNED_BYTE: return 1;
        case GL_SHORT:
        case GL_UNSIGNED_SHORT: return 2;
        default: return 4;
    }
}

struct Arr {
    bool enabled = false;
    int size = 4;
    GLenum type = GL_FLOAT;
    int stride = 0;
    const uint8_t* ptr = nullptr;
    int elem() const { return size * type_size(type); }
    int effStride() const { return stride ? stride : elem(); }
};

struct Arrays {
    Arr vertex, normal, color, texcoord;
};

// ------------------------------------------------------------------ state
struct Light {
    float ambient[4] = {0, 0, 0, 1};
    float diffuse[4] = {0, 0, 0, 1};
    float dir[3] = {0, 0, 1};  // eye-space direction towards the light
    bool enabled = false;
};

enum Op {
    OP_MODE, OP_PUSH, OP_POP, OP_IDENT, OP_TRANSLATE, OP_ROTATE, OP_SCALE,
    OP_ORTHO, OP_PERSP, OP_COLOR, OP_NORMAL, OP_BIND, OP_ENABLE, OP_DISABLE,
    OP_BLEND, OP_ALPHAFUNC, OP_DEPTHFUNC, OP_DEPTHMASK, OP_COLORMASK,
    OP_CULLFACE, OP_FOGF, OP_FOGI, OP_FOGFV, OP_LIGHTFV, OP_LIGHTMODEL,
    OP_LINEWIDTH, OP_POLYOFFSET, OP_COLORMATERIAL, OP_CALLLIST, OP_DRAW,
    OP_VIEWPORT,
};

struct Cmd {
    Op op = OP_IDENT;
    int i[4] = {0, 0, 0, 0};
    float f[6] = {0, 0, 0, 0, 0, 0};
    // OP_DRAW only: private copy of the vertex data, re-based so vertex 0 is
    // the first drawn vertex.
    Arrays arrs;
    std::vector<uint8_t> blob[4];
};

struct Program {
    GLuint id = 0;
    bool tried = false;
    GLint mvp = -1, mv = -1, texm = -1, nm = -1, amb = -1, ld0 = -1, ld1 = -1,
          ldiff0 = -1, ldiff1 = -1, fcol = -1, fstart = -1, fend = -1,
          fdens = -1, aref = -1, afunc = -1, sampler = -1;
};

enum : unsigned {
    K_TEX = 1,
    K_LIGHT = 2,
    K_ALPHA = 4,
    K_COLMAT = 8,
    K_FOG_LIN = 16,
    K_FOG_EXP = 32,
    K_FOG_EXP2 = 64,
    K_COUNT = 128,
};

struct State {
    Mat stack[3][kStackDepth];
    int sp[3] = {0, 0, 0};
    int mode = 0;

    bool tex2d = false, lighting = false, fog = false, alphaTest = false,
         colorMaterial = false;
    GLenum alphaFunc = GL_ALWAYS;
    float alphaRef = 0.0f;

    float color[4] = {1, 1, 1, 1};
    float normal[3] = {0, 0, 1};
    float modelAmbient[4] = {0.2f, 0.2f, 0.2f, 1.0f};
    Light lights[kMaxLights];

    int fogMode = kGL_EXP;
    float fogDensity = 1.0f, fogStart = 0.0f, fogEnd = 1.0f;
    float fogColor[4] = {0, 0, 0, 0};

    Arrays arrays;
    int packAlign = 4;

    Program programs[K_COUNT];
    GLuint curProgram = 0;
    bool glReady = false;

    // display lists
    std::unordered_map<int, std::vector<Cmd>> lists;
    int nextList = 1;
    std::vector<Cmd>* recording = nullptr;
    bool recordExecute = false;
    int listDepth = 0;

    State() {
        for (auto& s : stack)
            for (auto& m : s) m = identity();
        lights[0].diffuse[0] = lights[0].diffuse[1] = lights[0].diffuse[2] = 1.0f;
    }
};

State g;

Mat& top(int which) { return g.stack[which][g.sp[which]]; }
Mat& cur() { return top(g.mode); }

// ------------------------------------------------------------ shader build
const char* kVertexSrc = R"(
attribute vec4 a_pos;
attribute vec3 a_nrm;
attribute vec4 a_col;
attribute vec2 a_uv;
uniform mat4 u_mvp;
uniform mat4 u_mv;
uniform mat4 u_texm;
uniform mat3 u_nm;
uniform vec3 u_amb;
uniform vec3 u_ld0;
uniform vec3 u_ld1;
uniform vec3 u_ldiff0;
uniform vec3 u_ldiff1;
varying vec4 v_col;
varying vec2 v_uv;
varying float v_fz;
void main() {
    gl_Position = u_mvp * a_pos;
#ifdef TEX
    v_uv = (u_texm * vec4(a_uv, 0.0, 1.0)).xy;
#else
    v_uv = vec2(0.0);
#endif
#ifdef FOG
    v_fz = abs((u_mv * a_pos).z);
#else
    v_fz = 0.0;
#endif
#ifdef LIGHT
    vec3 n = normalize(u_nm * a_nrm);
#ifdef COLMAT
    vec4 mc = a_col;
    vec3 mamb = mc.rgb;
#else
    vec4 mc = vec4(0.8, 0.8, 0.8, 1.0);
    vec3 mamb = vec3(0.2);
#endif
    vec3 lit = u_amb * mamb
             + max(dot(n, u_ld0), 0.0) * u_ldiff0 * mc.rgb
             + max(dot(n, u_ld1), 0.0) * u_ldiff1 * mc.rgb;
    v_col = vec4(clamp(lit, 0.0, 1.0), mc.a);
#else
    v_col = a_col;
#endif
}
)";

const char* kFragmentSrc = R"(
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
varying vec4 v_col;
varying vec2 v_uv;
varying float v_fz;
uniform sampler2D u_tex;
uniform vec4 u_fcol;
uniform float u_fstart;
uniform float u_fend;
uniform float u_fdens;
uniform float u_aref;
uniform int u_afunc;
void main() {
    vec4 c = v_col;
#ifdef TEX
    c *= texture2D(u_tex, v_uv);
#endif
#ifdef ALPHA
    bool ok = true;
    if (u_afunc == 0) ok = false;
    else if (u_afunc == 1) ok = c.a < u_aref;
    else if (u_afunc == 2) ok = abs(c.a - u_aref) < 0.0001;
    else if (u_afunc == 3) ok = c.a <= u_aref;
    else if (u_afunc == 4) ok = c.a > u_aref;
    else if (u_afunc == 5) ok = abs(c.a - u_aref) >= 0.0001;
    else if (u_afunc == 6) ok = c.a >= u_aref;
    if (!ok) discard;
#endif
#ifdef FOG_LIN
    float f = (u_fend - v_fz) / (u_fend - u_fstart);
#endif
#ifdef FOG_EXP
    float f = exp(-u_fdens * v_fz);
#endif
#ifdef FOG_EXP2
    float fd = u_fdens * v_fz;
    float f = exp(-fd * fd);
#endif
#if defined(FOG_LIN) || defined(FOG_EXP) || defined(FOG_EXP2)
    c.rgb = mix(u_fcol.rgb, c.rgb, clamp(f, 0.0, 1.0));
#endif
    gl_FragColor = c;
}
)";

GLuint compile(GLenum type, const std::string& src) {
    GLuint s = glCreateShader(type);
    const char* p = src.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        LOGE("shader compile failed: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

Program& get_program(unsigned key) {
    Program& p = g.programs[key];
    if (p.tried) return p;
    p.tried = true;

    std::string defs = "#version 100\n";
    if (key & K_TEX) defs += "#define TEX\n";
    if (key & K_LIGHT) defs += "#define LIGHT\n";
    if (key & K_ALPHA) defs += "#define ALPHA\n";
    if (key & K_COLMAT) defs += "#define COLMAT\n";
    if (key & (K_FOG_LIN | K_FOG_EXP | K_FOG_EXP2)) defs += "#define FOG\n";
    if (key & K_FOG_LIN) defs += "#define FOG_LIN\n";
    if (key & K_FOG_EXP) defs += "#define FOG_EXP\n";
    if (key & K_FOG_EXP2) defs += "#define FOG_EXP2\n";

    GLuint vs = compile(GL_VERTEX_SHADER, defs + kVertexSrc);
    GLuint fs = compile(GL_FRAGMENT_SHADER, defs + kFragmentSrc);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return p;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "a_pos");
    glBindAttribLocation(prog, 1, "a_nrm");
    glBindAttribLocation(prog, 2, "a_col");
    glBindAttribLocation(prog, 3, "a_uv");
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(prog, sizeof log, nullptr, log);
        LOGE("program link failed: %s", log);
        glDeleteProgram(prog);
        return p;
    }
    p.id = prog;
#define LOC(field, name) p.field = glGetUniformLocation(prog, name)
    LOC(mvp, "u_mvp"); LOC(mv, "u_mv"); LOC(texm, "u_texm"); LOC(nm, "u_nm");
    LOC(amb, "u_amb"); LOC(ld0, "u_ld0"); LOC(ld1, "u_ld1");
    LOC(ldiff0, "u_ldiff0"); LOC(ldiff1, "u_ldiff1");
    LOC(fcol, "u_fcol"); LOC(fstart, "u_fstart"); LOC(fend, "u_fend");
    LOC(fdens, "u_fdens"); LOC(aref, "u_aref"); LOC(afunc, "u_afunc");
    LOC(sampler, "u_tex");
#undef LOC
    return p;
}

// Quad -> triangle index list, shared by every GL_QUADS draw.
constexpr int kQuadBatch = 8192;  // quads per glDrawElements call
GLushort g_quadIdx[kQuadBatch * 6];
bool g_quadIdxReady = false;

void ensure_quad_indices() {
    if (g_quadIdxReady) return;
    for (int q = 0; q < kQuadBatch; q++) {
        GLushort b = static_cast<GLushort>(q * 4);
        GLushort* o = g_quadIdx + q * 6;
        o[0] = b; o[1] = b + 1; o[2] = b + 2;
        o[3] = b; o[4] = b + 2; o[5] = b + 3;
    }
    g_quadIdxReady = true;
}

void ensure_gl() {
    if (g.glReady) return;
    g.glReady = true;
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_DITHER);
    ensure_quad_indices();
}

// -------------------------------------------------------------- draw
void bind_arrays(const Arrays& a, int firstVertex) {
    auto setp = [&](int loc, const Arr& r, bool norm) {
        if (r.enabled && r.ptr) {
            glEnableVertexAttribArray(loc);
            const uint8_t* base = r.ptr + static_cast<size_t>(firstVertex) * r.effStride();
            glVertexAttribPointer(loc, r.size, r.type, norm ? GL_TRUE : GL_FALSE, r.stride, base);
        } else {
            glDisableVertexAttribArray(loc);
        }
    };
    setp(0, a.vertex, false);
    setp(1, a.normal, true);
    setp(2, a.color, true);
    setp(3, a.texcoord, false);

    if (!(a.normal.enabled && a.normal.ptr))
        glVertexAttrib3f(1, g.normal[0], g.normal[1], g.normal[2]);
    if (!(a.color.enabled && a.color.ptr))
        glVertexAttrib4f(2, g.color[0], g.color[1], g.color[2], g.color[3]);
    if (!(a.texcoord.enabled && a.texcoord.ptr)) glVertexAttrib4f(3, 0, 0, 0, 1);
}

void draw_arrays(int mode, int first, int count, const Arrays& a) {
    if (count <= 0 || !a.vertex.enabled || !a.vertex.ptr) return;
    ensure_gl();

    unsigned key = 0;
    if (g.tex2d) key |= K_TEX;
    if (g.lighting) {
        key |= K_LIGHT;
        if (g.colorMaterial) key |= K_COLMAT;
    }
    if (g.alphaTest) key |= K_ALPHA;
    if (g.fog) {
        key |= g.fogMode == kGL_LINEAR_FOG ? K_FOG_LIN
               : g.fogMode == kGL_EXP2     ? K_FOG_EXP2
                                           : K_FOG_EXP;
    }
    Program& p = get_program(key);
    if (!p.id) return;
    if (g.curProgram != p.id) {
        glUseProgram(p.id);
        g.curProgram = p.id;
    }

    const Mat& mv = top(0);
    Mat mvp = multiply(top(1), mv);
    glUniformMatrix4fv(p.mvp, 1, GL_FALSE, mvp.m);
    if (p.mv >= 0) glUniformMatrix4fv(p.mv, 1, GL_FALSE, mv.m);
    if (p.texm >= 0) glUniformMatrix4fv(p.texm, 1, GL_FALSE, top(2).m);
    if (p.sampler >= 0) glUniform1i(p.sampler, 0);

    if (key & K_LIGHT) {
        float nm[9];
        normal_matrix(mv, nm);
        glUniformMatrix3fv(p.nm, 1, GL_FALSE, nm);
        float amb[3] = {g.modelAmbient[0], g.modelAmbient[1], g.modelAmbient[2]};
        float diff[kMaxLights][3] = {};
        for (int i = 0; i < kMaxLights; i++) {
            if (!g.lights[i].enabled) continue;
            for (int c = 0; c < 3; c++) {
                amb[c] += g.lights[i].ambient[c];
                diff[i][c] = g.lights[i].diffuse[c];
            }
        }
        glUniform3fv(p.amb, 1, amb);
        glUniform3fv(p.ld0, 1, g.lights[0].dir);
        glUniform3fv(p.ld1, 1, g.lights[1].dir);
        glUniform3fv(p.ldiff0, 1, diff[0]);
        glUniform3fv(p.ldiff1, 1, diff[1]);
    }
    if (key & (K_FOG_LIN | K_FOG_EXP | K_FOG_EXP2)) {
        glUniform4fv(p.fcol, 1, g.fogColor);
        glUniform1f(p.fstart, g.fogStart);
        glUniform1f(p.fend, g.fogEnd);
        glUniform1f(p.fdens, g.fogDensity);
    }
    if (key & K_ALPHA) {
        glUniform1f(p.aref, g.alphaRef);
        glUniform1i(p.afunc, static_cast<int>(g.alphaFunc) - GL_NEVER);
    }

    g_stats.draws++;
    g_stats.vertices += count;

    if (mode == kGL_QUADS) {
        int total = count / 4 * 4;
        const int batchVerts = kQuadBatch * 4;
        for (int b = 0; b < total; b += batchVerts) {
            int n = std::min(batchVerts, total - b);
            bind_arrays(a, first + b);
            glDrawElements(GL_TRIANGLES, n / 4 * 6, GL_UNSIGNED_SHORT, g_quadIdx);
        }
        return;
    }
    GLenum gm = static_cast<GLenum>(mode);
    if (mode == kGL_QUAD_STRIP) gm = GL_TRIANGLE_STRIP;
    else if (mode == kGL_POLYGON) gm = GL_TRIANGLE_FAN;
    bind_arrays(a, first);
    glDrawArrays(gm, 0, count);
}

// ----------------------------------------------------------- state change
void set_cap(int cap, bool on) {
    switch (cap) {
        case 3553: g.tex2d = on; return;  // GL_TEXTURE_2D
        case kGL_LIGHTING: g.lighting = on; return;
        case kGL_FOG: g.fog = on; return;
        case kGL_ALPHA_TEST: g.alphaTest = on; return;
        case kGL_COLOR_MATERIAL: g.colorMaterial = on; return;
        case kGL_NORMALIZE:
        case kGL_RESCALE_NORMAL: return;  // normals are always normalised
        case GL_BLEND:
        case GL_CULL_FACE:
        case GL_DEPTH_TEST:
        case GL_POLYGON_OFFSET_FILL:
        case GL_SCISSOR_TEST:
        case GL_STENCIL_TEST:
            if (on) glEnable(cap); else glDisable(cap);
            return;
        default:
            if (cap >= kGL_LIGHT0 && cap < kGL_LIGHT0 + kMaxLights)
                g.lights[cap - kGL_LIGHT0].enabled = on;
            return;  // everything else is unsupported on ES2 and ignored
    }
}

void exec(const Cmd& c);

void call_list(int name) {
    auto it = g.lists.find(name);
    if (it == g.lists.end() || g.listDepth >= kMaxListDepth) return;
    g.listDepth++;
    for (const Cmd& c : it->second) exec(c);
    g.listDepth--;
}

void exec(const Cmd& c) {
    switch (c.op) {
        case OP_MODE:
            g.mode = c.i[0] == kGL_PROJECTION ? 1 : c.i[0] == kGL_TEXTURE ? 2 : 0;
            break;
        case OP_PUSH:
            if (g.sp[g.mode] < kStackDepth - 1) {
                g.stack[g.mode][g.sp[g.mode] + 1] = cur();
                g.sp[g.mode]++;
            }
            break;
        case OP_POP:
            if (g.sp[g.mode] > 0) g.sp[g.mode]--;
            break;
        case OP_IDENT: cur() = identity(); break;
        case OP_TRANSLATE: {
            Mat t = identity();
            t.m[12] = c.f[0]; t.m[13] = c.f[1]; t.m[14] = c.f[2];
            cur() = multiply(cur(), t);
            break;
        }
        case OP_SCALE: {
            Mat t = identity();
            t.m[0] = c.f[0]; t.m[5] = c.f[1]; t.m[10] = c.f[2];
            cur() = multiply(cur(), t);
            break;
        }
        case OP_ROTATE: {
            float x = c.f[1], y = c.f[2], z = c.f[3];
            float len = std::sqrt(x * x + y * y + z * z);
            if (len < 1e-8f) break;
            x /= len; y /= len; z /= len;
            float a = c.f[0] * 3.14159265358979f / 180.0f;
            float cs = std::cos(a), sn = std::sin(a), t1 = 1.0f - cs;
            Mat r = identity();
            r.m[0] = t1 * x * x + cs;      r.m[1] = t1 * x * y + sn * z;  r.m[2] = t1 * x * z - sn * y;
            r.m[4] = t1 * x * y - sn * z;  r.m[5] = t1 * y * y + cs;      r.m[6] = t1 * y * z + sn * x;
            r.m[8] = t1 * x * z + sn * y;  r.m[9] = t1 * y * z - sn * x;  r.m[10] = t1 * z * z + cs;
            cur() = multiply(cur(), r);
            break;
        }
        case OP_ORTHO: {
            float l = c.f[0], r = c.f[1], b = c.f[2], t = c.f[3], n = c.f[4], f = c.f[5];
            Mat o = identity();
            o.m[0] = 2.0f / (r - l);
            o.m[5] = 2.0f / (t - b);
            o.m[10] = -2.0f / (f - n);
            o.m[12] = -(r + l) / (r - l);
            o.m[13] = -(t + b) / (t - b);
            o.m[14] = -(f + n) / (f - n);
            cur() = multiply(cur(), o);
            break;
        }
        case OP_PERSP: {
            float fovy = c.f[0], aspect = c.f[1], zn = c.f[2], zf = c.f[3];
            float f = 1.0f / std::tan(fovy * 3.14159265358979f / 360.0f);
            Mat p;
            memset(&p, 0, sizeof p);
            p.m[0] = f / aspect;
            p.m[5] = f;
            p.m[10] = (zf + zn) / (zn - zf);
            p.m[11] = -1.0f;
            p.m[14] = 2.0f * zf * zn / (zn - zf);
            cur() = multiply(cur(), p);
            break;
        }
        case OP_COLOR: memcpy(g.color, c.f, sizeof(float) * 4); break;
        case OP_NORMAL: memcpy(g.normal, c.f, sizeof(float) * 3); break;
        case OP_BIND: glBindTexture(c.i[0], c.i[1]); break;
        case OP_ENABLE: set_cap(c.i[0], true); break;
        case OP_DISABLE: set_cap(c.i[0], false); break;
        case OP_BLEND: glBlendFunc(c.i[0], c.i[1]); break;
        case OP_ALPHAFUNC:
            g.alphaFunc = static_cast<GLenum>(c.i[0]);
            g.alphaRef = c.f[0];
            break;
        case OP_DEPTHFUNC: glDepthFunc(c.i[0]); break;
        case OP_DEPTHMASK: glDepthMask(c.i[0] ? GL_TRUE : GL_FALSE); break;
        case OP_COLORMASK:
            glColorMask(c.i[0] != 0, c.i[1] != 0, c.i[2] != 0, c.i[3] != 0);
            break;
        case OP_CULLFACE: glCullFace(c.i[0]); break;
        case OP_FOGF:
            if (c.i[0] == kGL_FOG_DENSITY) g.fogDensity = c.f[0];
            else if (c.i[0] == kGL_FOG_START) g.fogStart = c.f[0];
            else if (c.i[0] == kGL_FOG_END) g.fogEnd = c.f[0];
            break;
        case OP_FOGI:
            if (c.i[0] == kGL_FOG_MODE) g.fogMode = c.i[1];
            break;  // GL_FOG_DISTANCE_MODE_NV (34138) is ignored
        case OP_FOGFV:
            if (c.i[0] == kGL_FOG_COLOR) memcpy(g.fogColor, c.f, sizeof(float) * 4);
            break;
        case OP_LIGHTMODEL:
            if (c.i[0] == kGL_LIGHT_MODEL_AMBIENT) memcpy(g.modelAmbient, c.f, sizeof(float) * 4);
            break;
        case OP_LIGHTFV: {
            int idx = c.i[0] - kGL_LIGHT0;
            if (idx < 0 || idx >= kMaxLights) break;
            Light& L = g.lights[idx];
            if (c.i[1] == kGL_AMBIENT) memcpy(L.ambient, c.f, sizeof(float) * 4);
            else if (c.i[1] == kGL_DIFFUSE) memcpy(L.diffuse, c.f, sizeof(float) * 4);
            else if (c.i[1] == kGL_POSITION) {
                // Directional light: rotate by the current modelview matrix.
                const Mat& m = top(0);
                float x = c.f[0], y = c.f[1], z = c.f[2];
                float ex = m.m[0] * x + m.m[4] * y + m.m[8] * z;
                float ey = m.m[1] * x + m.m[5] * y + m.m[9] * z;
                float ez = m.m[2] * x + m.m[6] * y + m.m[10] * z;
                float len = std::sqrt(ex * ex + ey * ey + ez * ez);
                if (len > 1e-8f) { ex /= len; ey /= len; ez /= len; }
                L.dir[0] = ex; L.dir[1] = ey; L.dir[2] = ez;
            }
            break;
        }
        case OP_LINEWIDTH: glLineWidth(c.f[0]); break;
        case OP_POLYOFFSET: glPolygonOffset(c.f[0], c.f[1]); break;
        case OP_COLORMATERIAL: break;  // always ambient+diffuse
        case OP_VIEWPORT: glViewport(c.i[0], c.i[1], c.i[2], c.i[3]); break;
        case OP_CALLLIST: call_list(c.i[0]); break;
        case OP_DRAW: {
            Arrays a = c.arrs;
            if (a.vertex.enabled) a.vertex.ptr = c.blob[0].data();
            if (a.normal.enabled) a.normal.ptr = c.blob[1].data();
            if (a.color.enabled) a.color.ptr = c.blob[2].data();
            if (a.texcoord.enabled) a.texcoord.ptr = c.blob[3].data();
            draw_arrays(c.i[0], 0, c.i[1], a);
            break;
        }
    }
}

// Run now, or append to the display list being compiled.
void submit(Cmd& c) {
    if (g.recording) {
        if (g.recordExecute) exec(c);
        g.recording->push_back(std::move(c));
    } else {
        exec(c);
    }
}

void copy_array(Cmd& c, int slot, const Arr& src, Arr& dst, int first, int count) {
    dst = src;
    if (!src.enabled || !src.ptr) { dst.enabled = false; return; }
    size_t stride = static_cast<size_t>(src.effStride());
    size_t bytes = static_cast<size_t>(count - 1) * stride + static_cast<size_t>(src.elem());
    c.blob[slot].assign(src.ptr + static_cast<size_t>(first) * stride,
                        src.ptr + static_cast<size_t>(first) * stride + bytes);
    dst.stride = static_cast<int>(stride);
    dst.ptr = nullptr;
}

Cmd make(Op op) {
    Cmd c;
    c.op = op;
    return c;
}

}  // namespace

void mcport_gl_reset() {
    for (Program& p : g.programs) p = Program();
    g.curProgram = 0;
    g.glReady = false;
}

// ================================================================== JNI: GL11
#define GL11(name) JNI_FN(void, org_lwjgl_opengl_GL11, name)

GL11(glAlphaFunc)(JNIEnv*, jclass, jint func, jfloat ref) {
    Cmd c = make(OP_ALPHAFUNC); c.i[0] = func; c.f[0] = ref; submit(c);
}
GL11(glBindTexture)(JNIEnv*, jclass, jint target, jint id) {
    Cmd c = make(OP_BIND); c.i[0] = target; c.i[1] = id; submit(c);
}
GL11(glBlendFunc)(JNIEnv*, jclass, jint s, jint d) {
    Cmd c = make(OP_BLEND); c.i[0] = s; c.i[1] = d; submit(c);
}
GL11(glCallList)(JNIEnv*, jclass, jint list) {
    Cmd c = make(OP_CALLLIST); c.i[0] = list; submit(c);
}
GL11(glClear)(JNIEnv*, jclass, jint mask) { glClear(mask); }
GL11(glClearColor)(JNIEnv*, jclass, jfloat r, jfloat gg, jfloat b, jfloat a) {
    glClearColor(r, gg, b, a);
}
GL11(glClearDepth)(JNIEnv*, jclass, jdouble d) { glClearDepthf(static_cast<float>(d)); }
GL11(glColor4f)(JNIEnv*, jclass, jfloat r, jfloat gg, jfloat b, jfloat a) {
    Cmd c = make(OP_COLOR); c.f[0] = r; c.f[1] = gg; c.f[2] = b; c.f[3] = a; submit(c);
}
GL11(glColorMask)(JNIEnv*, jclass, jboolean r, jboolean gg, jboolean b, jboolean a) {
    Cmd c = make(OP_COLORMASK); c.i[0] = r; c.i[1] = gg; c.i[2] = b; c.i[3] = a; submit(c);
}
GL11(glColorMaterial)(JNIEnv*, jclass, jint face, jint mode) {
    Cmd c = make(OP_COLORMATERIAL); c.i[0] = face; c.i[1] = mode; submit(c);
}
GL11(glCullFace)(JNIEnv*, jclass, jint mode) {
    Cmd c = make(OP_CULLFACE); c.i[0] = mode; submit(c);
}
GL11(glDeleteLists)(JNIEnv*, jclass, jint first, jint range) {
    for (int i = 0; i < range; i++) g.lists.erase(first + i);
}
GL11(glDepthFunc)(JNIEnv*, jclass, jint func) {
    Cmd c = make(OP_DEPTHFUNC); c.i[0] = func; submit(c);
}
GL11(glDepthMask)(JNIEnv*, jclass, jboolean flag) {
    Cmd c = make(OP_DEPTHMASK); c.i[0] = flag; submit(c);
}
GL11(glDisable)(JNIEnv*, jclass, jint cap) {
    Cmd c = make(OP_DISABLE); c.i[0] = cap; submit(c);
}
GL11(glEnable)(JNIEnv*, jclass, jint cap) {
    Cmd c = make(OP_ENABLE); c.i[0] = cap; submit(c);
}
// Client-state calls are never compiled into display lists.
GL11(glDisableClientState)(JNIEnv*, jclass, jint arr) {
    switch (arr) {
        case kGL_VERTEX_ARRAY: g.arrays.vertex.enabled = false; break;
        case kGL_NORMAL_ARRAY: g.arrays.normal.enabled = false; break;
        case kGL_COLOR_ARRAY: g.arrays.color.enabled = false; break;
        case kGL_TEXTURE_COORD_ARRAY: g.arrays.texcoord.enabled = false; break;
    }
}
GL11(glEnableClientState)(JNIEnv*, jclass, jint arr) {
    switch (arr) {
        case kGL_VERTEX_ARRAY: g.arrays.vertex.enabled = true; break;
        case kGL_NORMAL_ARRAY: g.arrays.normal.enabled = true; break;
        case kGL_COLOR_ARRAY: g.arrays.color.enabled = true; break;
        case kGL_TEXTURE_COORD_ARRAY: g.arrays.texcoord.enabled = true; break;
    }
}
GL11(glDrawArrays)(JNIEnv*, jclass, jint mode, jint first, jint count) {
    if (!g.recording) {
        draw_arrays(mode, first, count, g.arrays);
        return;
    }
    if (count <= 0 || !g.arrays.vertex.enabled || !g.arrays.vertex.ptr) return;
    Cmd c = make(OP_DRAW);
    c.i[0] = mode;
    c.i[1] = count;
    copy_array(c, 0, g.arrays.vertex, c.arrs.vertex, first, count);
    copy_array(c, 1, g.arrays.normal, c.arrs.normal, first, count);
    copy_array(c, 2, g.arrays.color, c.arrs.color, first, count);
    copy_array(c, 3, g.arrays.texcoord, c.arrs.texcoord, first, count);
    submit(c);
}
GL11(glEndList)(JNIEnv*, jclass) {
    g.recording = nullptr;
    g.recordExecute = false;
}
GL11(glFogf)(JNIEnv*, jclass, jint pname, jfloat v) {
    Cmd c = make(OP_FOGF); c.i[0] = pname; c.f[0] = v; submit(c);
}
GL11(glFogi)(JNIEnv*, jclass, jint pname, jint v) {
    Cmd c = make(OP_FOGI); c.i[0] = pname; c.i[1] = v; submit(c);
}
JNI_FN(jint, org_lwjgl_opengl_GL11, glGenLists)(JNIEnv*, jclass, jint range) {
    if (range <= 0) return 0;
    int first = g.nextList;
    g.nextList += range;
    return first;
}
JNI_FN(jint, org_lwjgl_opengl_GL11, glGetError)(JNIEnv*, jclass) {
    return static_cast<jint>(glGetError());
}
JNI_FN(jstring, org_lwjgl_opengl_GL11, glGetString)(JNIEnv* env, jclass, jint name) {
    const GLubyte* s = glGetString(static_cast<GLenum>(name));
    return env->NewStringUTF(s ? reinterpret_cast<const char*>(s) : "");
}
GL11(glLineWidth)(JNIEnv*, jclass, jfloat w) {
    Cmd c = make(OP_LINEWIDTH); c.f[0] = w; submit(c);
}
GL11(glLoadIdentity)(JNIEnv*, jclass) { Cmd c = make(OP_IDENT); submit(c); }
GL11(glMatrixMode)(JNIEnv*, jclass, jint mode) {
    Cmd c = make(OP_MODE); c.i[0] = mode; submit(c);
}
GL11(glNewList)(JNIEnv*, jclass, jint list, jint mode) {
    std::vector<Cmd>& v = g.lists[list];
    v.clear();
    g.recording = &v;
    g.recordExecute = (mode == kGL_COMPILE_AND_EXECUTE);
}
GL11(glNormal3f)(JNIEnv*, jclass, jfloat x, jfloat y, jfloat z) {
    Cmd c = make(OP_NORMAL); c.f[0] = x; c.f[1] = y; c.f[2] = z; submit(c);
}
GL11(glOrtho)(JNIEnv*, jclass, jdouble l, jdouble r, jdouble b, jdouble t, jdouble n, jdouble f) {
    Cmd c = make(OP_ORTHO);
    c.f[0] = (float)l; c.f[1] = (float)r; c.f[2] = (float)b;
    c.f[3] = (float)t; c.f[4] = (float)n; c.f[5] = (float)f;
    submit(c);
}
GL11(glPixelStorei)(JNIEnv*, jclass, jint pname, jint param) {
    if (pname == kGL_PACK_ALIGNMENT) g.packAlign = param;
    if (pname == kGL_PACK_ALIGNMENT || pname == kGL_UNPACK_ALIGNMENT) glPixelStorei(pname, param);
}
GL11(glPolygonOffset)(JNIEnv*, jclass, jfloat factor, jfloat units) {
    Cmd c = make(OP_POLYOFFSET); c.f[0] = factor; c.f[1] = units; submit(c);
}
GL11(glPopMatrix)(JNIEnv*, jclass) { Cmd c = make(OP_POP); submit(c); }
GL11(glPushMatrix)(JNIEnv*, jclass) { Cmd c = make(OP_PUSH); submit(c); }
GL11(glRotatef)(JNIEnv*, jclass, jfloat a, jfloat x, jfloat y, jfloat z) {
    Cmd c = make(OP_ROTATE); c.f[0] = a; c.f[1] = x; c.f[2] = y; c.f[3] = z; submit(c);
}
GL11(glScalef)(JNIEnv*, jclass, jfloat x, jfloat y, jfloat z) {
    Cmd c = make(OP_SCALE); c.f[0] = x; c.f[1] = y; c.f[2] = z; submit(c);
}
GL11(glShadeModel)(JNIEnv*, jclass, jint) { /* flat shading is not emulated */ }
GL11(glTexParameteri)(JNIEnv*, jclass, jint target, jint pname, jint param) {
    if ((pname == GL_TEXTURE_WRAP_S || pname == GL_TEXTURE_WRAP_T) && param == kGL_CLAMP)
        param = GL_CLAMP_TO_EDGE;
    glTexParameteri(target, pname, param);
}
GL11(glTranslatef)(JNIEnv*, jclass, jfloat x, jfloat y, jfloat z) {
    Cmd c = make(OP_TRANSLATE); c.f[0] = x; c.f[1] = y; c.f[2] = z; submit(c);
}
GL11(glViewport)(JNIEnv*, jclass, jint x, jint y, jint w, jint h) {
    Cmd c = make(OP_VIEWPORT); c.i[0] = x; c.i[1] = y; c.i[2] = w; c.i[3] = h; submit(c);
}

// ---- buffer based entry points (offsets are in bytes) ----
GL11(nglCallLists)(JNIEnv* env, jclass, jobject buf, jint off, jint count) {
    const jint* p = static_cast<const jint*>(buf_addr(env, buf, off));
    if (!p) return;
    for (int i = 0; i < count; i++) {
        Cmd c = make(OP_CALLLIST); c.i[0] = p[i]; submit(c);
    }
}
GL11(nglColorPointer)(JNIEnv* env, jclass, jint size, jint type, jint stride, jobject buf, jint off) {
    Arr& a = g.arrays.color;
    a.size = size; a.type = static_cast<GLenum>(type); a.stride = stride;
    a.ptr = static_cast<const uint8_t*>(buf_addr(env, buf, off));
}
GL11(nglDeleteTextures)(JNIEnv* env, jclass, jobject buf, jint off, jint count) {
    const GLuint* p = static_cast<const GLuint*>(buf_addr(env, buf, off));
    if (p && count > 0) glDeleteTextures(count, p);
}
GL11(nglFogfv)(JNIEnv* env, jclass, jint pname, jobject buf, jint off) {
    const float* p = static_cast<const float*>(buf_addr(env, buf, off));
    if (!p) return;
    Cmd c = make(OP_FOGFV); c.i[0] = pname; memcpy(c.f, p, sizeof(float) * 4); submit(c);
}
GL11(nglGenTextures)(JNIEnv* env, jclass, jobject buf, jint off, jint count) {
    GLuint* p = static_cast<GLuint*>(buf_addr(env, buf, off));
    if (p && count > 0) glGenTextures(count, p);
}
GL11(nglGetFloatv)(JNIEnv* env, jclass, jint pname, jobject buf, jint off) {
    float* p = static_cast<float*>(buf_addr(env, buf, off));
    if (!p) return;
    switch (pname) {
        case kGL_MODELVIEW_MATRIX: memcpy(p, top(0).m, sizeof(float) * 16); break;
        case kGL_PROJECTION_MATRIX: memcpy(p, top(1).m, sizeof(float) * 16); break;
        case kGL_TEXTURE_MATRIX: memcpy(p, top(2).m, sizeof(float) * 16); break;
        default: glGetFloatv(static_cast<GLenum>(pname), p); break;
    }
}
GL11(nglLightModelfv)(JNIEnv* env, jclass, jint pname, jobject buf, jint off) {
    const float* p = static_cast<const float*>(buf_addr(env, buf, off));
    if (!p) return;
    Cmd c = make(OP_LIGHTMODEL); c.i[0] = pname; memcpy(c.f, p, sizeof(float) * 4); submit(c);
}
GL11(nglLightfv)(JNIEnv* env, jclass, jint light, jint pname, jobject buf, jint off) {
    const float* p = static_cast<const float*>(buf_addr(env, buf, off));
    if (!p) return;
    Cmd c = make(OP_LIGHTFV); c.i[0] = light; c.i[1] = pname; memcpy(c.f, p, sizeof(float) * 4);
    submit(c);
}
GL11(nglNormalPointer)(JNIEnv* env, jclass, jint type, jint stride, jobject buf, jint off) {
    Arr& a = g.arrays.normal;
    a.size = 3; a.type = static_cast<GLenum>(type); a.stride = stride;
    a.ptr = static_cast<const uint8_t*>(buf_addr(env, buf, off));
}
GL11(nglReadPixels)(JNIEnv* env, jclass, jint x, jint y, jint w, jint h, jint format, jint type,
                    jobject buf, jint off) {
    uint8_t* dst = static_cast<uint8_t*>(buf_addr(env, buf, off));
    if (!dst || w <= 0 || h <= 0) return;
    if (format == kGL_RGB && type == GL_UNSIGNED_BYTE) {
        // ES2 only guarantees RGBA/UNSIGNED_BYTE reads: convert on the CPU.
        std::vector<uint8_t> tmp(static_cast<size_t>(w) * h * 4);
        GLint oldAlign = 4;
        glGetIntegerv(GL_PACK_ALIGNMENT, &oldAlign);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, tmp.data());
        glPixelStorei(GL_PACK_ALIGNMENT, oldAlign);
        int align = std::max(1, g.packAlign);
        size_t rowBytes = (static_cast<size_t>(w) * 3 + align - 1) / align * align;
        for (int row = 0; row < h; row++) {
            const uint8_t* s = tmp.data() + static_cast<size_t>(row) * w * 4;
            uint8_t* d = dst + row * rowBytes;
            for (int col = 0; col < w; col++) {
                d[col * 3 + 0] = s[col * 4 + 0];
                d[col * 3 + 1] = s[col * 4 + 1];
                d[col * 3 + 2] = s[col * 4 + 2];
            }
        }
        return;
    }
    glReadPixels(x, y, w, h, static_cast<GLenum>(format), static_cast<GLenum>(type), dst);
}
GL11(nglTexCoordPointer)(JNIEnv* env, jclass, jint size, jint type, jint stride, jobject buf, jint off) {
    Arr& a = g.arrays.texcoord;
    a.size = size; a.type = static_cast<GLenum>(type); a.stride = stride;
    a.ptr = static_cast<const uint8_t*>(buf_addr(env, buf, off));
}
GL11(nglTexImage2D)(JNIEnv* env, jclass, jint target, jint level, jint /*internalFormat*/, jint w,
                    jint h, jint border, jint format, jint type, jobject buf, jint off) {
    // ES2 requires internalformat == format.
    glTexImage2D(target, level, format, w, h, border, format, type, buf_addr(env, buf, off));
}
GL11(nglTexSubImage2D)(JNIEnv* env, jclass, jint target, jint level, jint xo, jint yo, jint w,
                       jint h, jint format, jint type, jobject buf, jint off) {
    void* p = buf_addr(env, buf, off);
    if (p) glTexSubImage2D(target, level, xo, yo, w, h, format, type, p);
}
GL11(nglVertexPointer)(JNIEnv* env, jclass, jint size, jint type, jint stride, jobject buf, jint off) {
    Arr& a = g.arrays.vertex;
    a.size = size; a.type = static_cast<GLenum>(type); a.stride = stride;
    a.ptr = static_cast<const uint8_t*>(buf_addr(env, buf, off));
}

// ================================================================== JNI: GLU
JNI_FN(void, org_lwjgl_util_glu_GLU, gluPerspective)(JNIEnv*, jclass, jfloat fovy, jfloat aspect,
                                                      jfloat zNear, jfloat zFar) {
    Cmd c = make(OP_PERSP);
    c.f[0] = fovy; c.f[1] = aspect; c.f[2] = zNear; c.f[3] = zFar;
    submit(c);
}

// =============================================================== JNI: stats
JNI_FN(jlongArray, mcport_NativeStats, read)(JNIEnv* env, jclass) {
    jlong v[3] = {g_stats.draws, g_stats.vertices, g_stats.frames};
    jlongArray arr = env->NewLongArray(3);
    if (arr) env->SetLongArrayRegion(arr, 0, 3, v);
    return arr;
}
