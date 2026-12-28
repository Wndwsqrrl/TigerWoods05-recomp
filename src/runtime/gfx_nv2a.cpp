// NV2A hardware render back end: OpenGL 3.3 Core (desktop) / OpenGL ES 3.0
// (Android), registered with the toolkit's pushbuffer executor.
//
// The executor decodes the title's GPU commands. Vertex-program batches come
// here untransformed: the program is translated to a GLSL vertex shader and
// runs on the GPU with the raw attribute arrays (TW05_GFX_VSH=cpu leaves them
// to the executor's interpreter). Fixed-function and pre-transformed batches
// arrive as surface-space triangles the executor transformed and clipped. Render targets are GL framebuffers keyed by
// the guest colour surface; their pixels are written back to guest memory when
// the title moves to another surface and before each present, so the toolkit's
// window, frame dumps and render-to-texture keep reading guest memory.
//
// Portability: no platform or system GL headers. GL entry points are loaded
// through SDL_GL_GetProcAddress; shaders use the GLSL subset shared by
// "330 core" and "300 es" and only their #version line differs.
//
// TW05_GFX=soft keeps the executor's CPU rasteriser.

#include <SDL3/SDL.h>

#include "tex_replace.h"
#include "settings.h"
#include "ui_upscale.h"

#include <array>
#include "touch_pad.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <unordered_map>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
#include "nv2a_backend.h"   // third_party/xboxrecomp/src/kernel (public)
extern ptrdiff_t g_xbox_mem_offset;
// fb_present.c: the next flip of fb_va shows these XRGB pixels instead of
// guest memory (NULL clears). Valid until the flip's snapshot returns.
void xbox_FramebufferWindowSetHostFrame(uint32_t fb_va, const uint32_t *xrgb, uint32_t w,
                                        uint32_t h);
// src/input/keyboard.h: the keyboard pad stand-in takes Win32 VK codes.
void xbox_InputKeySet(int vk, int down);
void xbox_InputKeysClear(void);
// src/platform/recomp_exit_hook.h
void recomp_exit_hook_run(const char *why);
// src/video/video_player.h: the PVIDEO overlay for this window (banks handed
// back to the title, as the toolkit's window does).
int xbox_PvideoHostOverlay(uint32_t *dst, unsigned w, unsigned h);
}

void tw_async_log_drain();   // src/platform

namespace {

// ---------------------------------------------------------------------------
// Minimal GL binding (core 3.3 / ES 3.0 subset).
// ---------------------------------------------------------------------------
using GLenum = unsigned int;
using GLuint = unsigned int;
using GLint = int;
using GLsizei = int;
using GLboolean = unsigned char;
using GLbitfield = unsigned int;
using GLfloat = float;
using GLchar = char;
using GLsizeiptr = std::ptrdiff_t;
using GLintptr = std::ptrdiff_t;
using GLuint64 = uint64_t;
using GLsync = struct __GLsync *;

#if defined(_WIN32) && !defined(_WIN64)
#define TW05_GLAPI __stdcall
#else
#define TW05_GLAPI
#endif

constexpr GLenum GL_NO_ERROR_ = 0;
constexpr GLenum GL_TRIANGLES = 0x0004, GL_TRIANGLE_STRIP = 0x0005;
constexpr GLenum GL_SAMPLES = 0x80A9, GL_SAMPLE_BUFFERS = 0x80A8;
constexpr GLenum GL_SRC_ALPHA = 0x0302, GL_ONE_MINUS_SRC_ALPHA = 0x0303;
constexpr GLenum GL_FRONT = 0x0404, GL_BACK = 0x0405, GL_FRONT_AND_BACK = 0x0408;
constexpr GLenum GL_CW = 0x0900, GL_CCW = 0x0901;
constexpr GLenum GL_CULL_FACE = 0x0B44, GL_DEPTH_TEST = 0x0B71, GL_STENCIL_TEST = 0x0B90;
constexpr GLenum GL_BLEND = 0x0BE2, GL_SCISSOR_TEST = 0x0C11;
constexpr GLenum GL_UNPACK_ALIGNMENT = 0x0CF5, GL_PACK_ALIGNMENT = 0x0D05;
constexpr GLenum GL_TEXTURE_2D = 0x0DE1;
constexpr GLenum GL_UNSIGNED_BYTE = 0x1401, GL_UNSIGNED_INT = 0x1405, GL_FLOAT = 0x1406;
constexpr GLenum GL_RGBA = 0x1908;
constexpr GLenum GL_NEAREST = 0x2600, GL_LINEAR = 0x2601;
constexpr GLenum GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_MIN_FILTER = 0x2801;
constexpr GLenum GL_TEXTURE_WRAP_S = 0x2802, GL_TEXTURE_WRAP_T = 0x2803;
constexpr GLenum GL_REPEAT = 0x2901, GL_CLAMP_TO_EDGE = 0x812F, GL_MIRRORED_REPEAT = 0x8370;
constexpr GLenum GL_RGBA8 = 0x8058;
constexpr GLenum GL_TEXTURE0 = 0x84C0;
constexpr GLenum GL_TEXTURE_CUBE_MAP = 0x8513, GL_TEXTURE_CUBE_MAP_POSITIVE_X = 0x8515;
constexpr GLenum GL_TEXTURE_MAX_LEVEL = 0x813D;
constexpr GLenum GL_ARRAY_BUFFER = 0x8892, GL_ELEMENT_ARRAY_BUFFER = 0x8893, GL_STREAM_DRAW = 0x88E0;
constexpr GLenum GL_UNIFORM_BUFFER = 0x8A11, GL_SHORT = 0x1402;
constexpr GLuint GL_INVALID_INDEX = 0xFFFFFFFFu;
constexpr GLenum GL_DEPTH_CLAMP = 0x864F, GL_CLIP_DISTANCE0 = 0x3000;
constexpr GLenum GL_FRAGMENT_SHADER = 0x8B30, GL_VERTEX_SHADER = 0x8B31;
constexpr GLenum GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82;
constexpr GLenum GL_DEPTH24_STENCIL8 = 0x88F0;
constexpr GLenum GL_BGRA = 0x80E1, GL_PACK_ROW_LENGTH = 0x0D02;
constexpr GLenum GL_EXTENSIONS = 0x1F03, GL_NUM_EXTENSIONS = 0x821D;
constexpr GLenum GL_IMPLEMENTATION_COLOR_READ_FORMAT = 0x8B9B;
// EXT_texture_compression_s3tc
constexpr GLenum GL_COMPRESSED_RGBA_S3TC_DXT1 = 0x83F1, GL_COMPRESSED_RGBA_S3TC_DXT3 = 0x83F2,
                 GL_COMPRESSED_RGBA_S3TC_DXT5 = 0x83F3;
constexpr GLenum GL_FRAMEBUFFER = 0x8D40, GL_RENDERBUFFER = 0x8D41;
constexpr GLenum GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9;
constexpr GLenum GL_PIXEL_PACK_BUFFER = 0x88EB, GL_STREAM_READ = 0x88E1;
constexpr GLbitfield GL_MAP_READ_BIT = 0x0001, GL_SYNC_FLUSH_COMMANDS_BIT = 0x0001;
constexpr GLbitfield GL_MAP_WRITE_BIT = 0x0002, GL_MAP_INVALIDATE_RANGE_BIT = 0x0004,
                     GL_MAP_UNSYNCHRONIZED_BIT = 0x0020;
constexpr GLbitfield GL_MAP_PERSISTENT_BIT = 0x0040, GL_MAP_COHERENT_BIT = 0x0080;
constexpr GLenum GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT = 0x8A34, GL_DYNAMIC_DRAW = 0x88E8;
constexpr GLenum GL_SYNC_GPU_COMMANDS_COMPLETE = 0x9117;
constexpr GLenum GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_DEPTH_STENCIL_ATTACHMENT = 0x821A;
constexpr GLenum GL_FRAMEBUFFER_COMPLETE = 0x8CD5;
constexpr GLbitfield GL_DEPTH_BUFFER_BIT = 0x0100, GL_STENCIL_BUFFER_BIT = 0x0400,
                     GL_COLOR_BUFFER_BIT = 0x4000;

struct Gl {
#define GLFN(ret, name, args) ret(TW05_GLAPI *name) args = nullptr;
#include "gfx_nv2a_glfuncs.inl"
#undef GLFN
} gl;

// Immutable buffer storage (GL 4.4, ARB/EXT_buffer_storage): the streaming
// rings are mapped once, persistently, when the driver has it.
void(TW05_GLAPI *gl_buffer_storage)(GLenum, GLsizeiptr, const void *, GLbitfield) = nullptr;
// Program binaries (ES 3.0, GL 4.1 / ARB_get_program_binary): optional.
void(TW05_GLAPI *gl_get_program_binary)(GLuint, GLsizei, GLsizei *, GLenum *, void *) = nullptr;
void(TW05_GLAPI *gl_program_binary)(GLuint, GLenum, const void *, GLsizei) = nullptr;
void(TW05_GLAPI *gl_program_parameteri)(GLuint, GLenum, GLint) = nullptr;
// Depth clear exists as glClearDepthf (ES, GL 4.1+) or glClearDepth (GL).
void(TW05_GLAPI *gl_clear_depthf)(GLfloat) = nullptr;
void(TW05_GLAPI *gl_clear_depth)(double) = nullptr;

bool load_gl() {
    bool ok = true;
    gl_clear_depthf = reinterpret_cast<void(TW05_GLAPI *)(GLfloat)>(SDL_GL_GetProcAddress("glClearDepthf"));
    gl_clear_depth = reinterpret_cast<void(TW05_GLAPI *)(double)>(SDL_GL_GetProcAddress("glClearDepth"));
    gl_get_program_binary = reinterpret_cast<void(TW05_GLAPI *)(GLuint, GLsizei, GLsizei *, GLenum *, void *)>(
        SDL_GL_GetProcAddress("glGetProgramBinary"));
    gl_program_binary = reinterpret_cast<void(TW05_GLAPI *)(GLuint, GLenum, const void *, GLsizei)>(
        SDL_GL_GetProcAddress("glProgramBinary"));
    gl_program_parameteri = reinterpret_cast<void(TW05_GLAPI *)(GLuint, GLenum, GLint)>(
        SDL_GL_GetProcAddress("glProgramParameteri"));
    using BufferStorageFn = void(TW05_GLAPI *)(GLenum, GLsizeiptr, const void *, GLbitfield);
    if (SDL_GL_ExtensionSupported("GL_ARB_buffer_storage"))
        gl_buffer_storage = reinterpret_cast<BufferStorageFn>(SDL_GL_GetProcAddress("glBufferStorage"));
    if (!gl_buffer_storage && SDL_GL_ExtensionSupported("GL_EXT_buffer_storage"))
        gl_buffer_storage = reinterpret_cast<BufferStorageFn>(SDL_GL_GetProcAddress("glBufferStorageEXT"));
#define GLFN(ret, name, args)                                                   \
    gl.name = reinterpret_cast<ret(TW05_GLAPI *) args>(SDL_GL_GetProcAddress(#name)); \
    if (!gl.name) { std::fprintf(stderr, "[GFX] missing GL entry %s\n", #name); ok = false; }
#include "gfx_nv2a_glfuncs.inl"
#undef GLFN
    return ok;
}

// ---------------------------------------------------------------------------
// Shaders (GLSL 330 core / 300 es common subset).
// ---------------------------------------------------------------------------
// OpenGL ES 3.0 context and "300 es" shaders: always on Android; elsewhere
// TW05_GFX_GLES=1 runs the same ES path on a desktop driver.
bool gles_mode() {
#if defined(__ANDROID__)
    return true;
#else
    static const bool on = [] {
        const char *v = std::getenv("TW05_GFX_GLES");
        return v && v[0] && v[0] != '0';
    }();
    return on;
#endif
}
constexpr const char *kGlslVersionEs = "#version 300 es\nprecision highp float;\nprecision highp int;\n";
constexpr const char *kGlslVersionCore = "#version 330 core\n";

// Per-draw state shared by every program (the fixed vertex shader below and
// each translated vertex program), as one std140 uniform block: StateUbo.
constexpr const char *kStateBlock = R"(
layout(std140) uniform State {
    uvec4 u_rc[8];      // colour ICW, alpha ICW, colour OCW, alpha OCW
    vec4 u_rc_c0[8];
    vec4 u_rc_c1[8];
    uvec4 u_rc_misc;    // final CW0, final CW1, control >> 8, t0 enabled
    vec4 u_rc_fc0;
    vec4 u_rc_fc1;
    vec4 u_fog_color;
    ivec4 u_fi;         // textured, alpha func, combiner stages, fog mode
    vec4 u_ff;          // alpha ref, 1 / depth range, near plane z, 16:9 x scale
    vec4 u_surf;        // surface size px, texture size texels
    vec4 u_xf;          // stage 0 texel scale, anti-aliasing scale
    vec4 u_fogp;        // fog parameters 0, 1
    vec4 u_tcm[3];      // stages 1-3: texcoord scale xy, z mode (1 2D, 2 cube, 3 dot,
                        // 4 dot-reflect diffuse, 5 specular); [0].w debug, [1].w dot map
};
#define u_textured u_fi.x
#define u_alpha_func u_fi.y
#define u_rc_stages u_fi.z
#define u_alpha_ref u_ff.x
#define u_zscale u_ff.y
#define u_near_z u_ff.z
#define u_ws_x u_ff.w
#define u_surface u_surf.xy
#define u_texsize u_surf.zw
)";

struct StateUbo {
    uint32_t rc[8][4];
    float rc_c0[8][4], rc_c1[8][4];
    uint32_t rc_misc[4];
    float rc_fc0[4], rc_fc1[4], fog_color[4];
    int32_t fi[4];
    float ff[4], surf[4], xf[4], fogp[4];
    float tcm[3][4];
};
static_assert(sizeof(StateUbo) == 576, "std140 State block");

constexpr const char *kVertexSrc = R"(
layout(location = 0) in vec4 a_pos;      // x, y (surface px), z, rhw
layout(location = 1) in uint a_diffuse;  // 0xAARRGGBB
layout(location = 2) in vec2 a_uv;       // texels
layout(location = 3) in uint a_specular; // 0xAARRGGBB
layout(location = 4) in float a_fog;     // fog factor, 1 = none
layout(location = 5) in vec2 a_uv1;      // stages 1-3, texels
layout(location = 6) in vec2 a_uv2;
layout(location = 7) in vec2 a_uv3;
out vec4 v_color;
out vec4 v_specular;
out vec3 v_uv;           // xy, q (PROJECT2D divides by q per pixel)
out vec4 v_uv1, v_uv2, v_uv3;
out float v_fog;
vec4 unpack_argb(uint c) {
    return vec4(float((c >> 16u) & 255u), float((c >> 8u) & 255u),
                float(c & 255u), float((c >> 24u) & 255u)) / 255.0;
}
void main() {
    float w = a_pos.w > 0.0 ? 1.0 / a_pos.w : 1.0;
    vec2 ndc = a_pos.xy / u_surface * 2.0 - 1.0;   // guest row y -> GL row y
    float z = clamp(a_pos.z * u_zscale, 0.0, 1.0) * 2.0 - 1.0;
    gl_Position = vec4(ndc * w, z * w, w);
    // 16:9, per draw (see ws_scale_cpu): x' = x * scale + anchor offset.
    gl_Position.x = gl_Position.x * u_ws_x + u_tcm[2].w * gl_Position.w;
    v_color = unpack_argb(a_diffuse);
    v_specular = unpack_argb(a_specular);
    v_uv = vec3(a_uv / u_texsize, 1.0);
    // u_tcm[n].xy: 1 / that stage's texture size (0 for a stage that is off).
    v_uv1 = vec4(a_uv1 * u_tcm[0].xy, 0.0, 1.0);
    v_uv2 = vec4(a_uv2 * u_tcm[1].xy, 0.0, 1.0);
    v_uv3 = vec4(a_uv3 * u_tcm[2].xy, 0.0, 1.0);
    v_fog = a_fog;
}
)";

// NV2A register combiners (the title's pixel pipeline): up to eight general
// stages and the final stage, evaluated from the raw ICW/OCW words.
// Registers: 0 zero, 1 c0, 2 c1, 3 fog, 4 v0, 5 v1, 8-11 t0-t3, 12 r0,
// 13 r1, 14 v1+r0 sum, 15 E*F (final stage only). An input byte is
// reg | alpha << 4 | mapping << 5.
constexpr const char *kFragmentTmpl = R"($PREC
in vec4 v_color;
in vec4 v_specular;
in highp vec3 v_uv;
in highp vec4 v_uv1, v_uv2, v_uv3;
in float v_fog;
uniform sampler2D u_tex, u_tex1, u_tex2, u_tex3;
uniform samplerCube u_cube1, u_cube2, u_cube3;
// u_alpha_func: 0 off, else GL compare enum - 0x1FF. u_rc_stages -1: no
// combiners (texel * diffuse).
out vec4 o_color;
vec4 R[16];
highp vec2 proj(highp vec3 t) { return t.z != 0.0 ? t.xy / t.z : t.xy; }
vec3 dotmap(vec3 c, uint m) {   // SET_DOT_RGBMAPPING: texel to vector (xemu)
    vec3 b = floor(c * 255.0 + 0.5);
    vec3 hi = step(128.0, b);
    if (m == 1u) return (b - 128.0) / 127.0;                                   // -1..1 D3D: biased
    if (m == 2u) return mix((b + 0.5) / 127.5, (b - 255.5) / 127.5, hi);       // -1..1 GL
    if (m == 3u) return mix(b / 127.0, (b - 256.0) / 127.0, hi);               // -1..1: signed
    return c;                                                                  // 0..1 (HILO unhandled)
}
vec3 map_in(vec3 x, uint b) {
    vec3 p = max(x, vec3(0.0));
    uint m = (b >> 5u) & 7u;
    if (m == 0u) return p;
    if (m == 1u) return 1.0 - clamp(x, 0.0, 1.0);
    if (m == 2u) return 2.0 * p - 1.0;
    if (m == 3u) return -2.0 * p + 1.0;
    if (m == 4u) return p - 0.5;
    if (m == 5u) return -p + 0.5;
    if (m == 6u) return x;
    return -x;
}
vec3 read_rgb(uint b) {
    vec4 r = R[int(b & 15u)];
    return map_in((b & 16u) != 0u ? vec3(r.a) : r.rgb, b);
}
float read_alpha(uint b) {
    vec4 r = R[int(b & 15u)];
    return map_in(vec3((b & 16u) != 0u ? r.a : r.b), b).x;
}
vec3 map_out(vec3 x, uint m) {
    if (m == 0x08u) return x - 0.5;
    if (m == 0x10u) return x * 2.0;
    if (m == 0x18u) return (x - 0.5) * 2.0;
    if (m == 0x20u) return x * 4.0;
    if (m == 0x30u) return x * 0.5;
    return x;
}
vec4 combiners(vec4 t0) {
    for (int i = 0; i < 16; ++i) R[i] = vec4(0.0);
    R[3] = vec4(u_fog_color.rgb, v_fog);
    R[4] = v_color;
    R[5] = v_specular;
    R[8] = t0;
    // Dot-product stages (texm3x3): each dots its texcoord with the mapped
    // stage 0 texel; reflect stages look up a cube map with the result.
    float z1 = $Z1, z2 = $Z2, z3 = $Z3;
    uint dm = $DM;
    highp vec3 dn = vec3(dot(v_uv1.xyz, dotmap(t0.rgb, dm & 7u)), dot(v_uv2.xyz, dotmap(t0.rgb, (dm >> 4u) & 7u)),
                         dot(v_uv3.xyz, dotmap(t0.rgb, (dm >> 8u) & 7u)));
    highp vec3 de = vec3(v_uv1.w, v_uv2.w, v_uv3.w);
    highp vec3 dr = 2.0 * dn * dot(dn, de) / max(dot(dn, dn), 1e-8) - de;
    const vec4 none = vec4(0.0, 0.0, 0.0, 1.0);
    R[9] = z1 == 2.0 ? texture(u_cube1, v_uv1.xyz) : z1 == 1.0 ? texture(u_tex1, proj(v_uv1.xyw))
         : z1 == 3.0 ? vec4(dn.x) : none;
    R[10] = z2 == 2.0 ? texture(u_cube2, v_uv2.xyz) : z2 == 1.0 ? texture(u_tex2, proj(v_uv2.xyw))
          : z2 == 3.0 ? vec4(dn.y) : z2 == 4.0 ? texture(u_cube2, dn) : none;
    R[11] = z3 == 2.0 ? texture(u_cube3, v_uv3.xyz) : z3 == 1.0 ? texture(u_tex3, proj(v_uv3.xyw))
          : z3 == 3.0 ? vec4(dn.z) : z3 == 5.0 ? texture(u_cube3, dr) : none;
    R[12].a = $T0 != 0u ? t0.a : 1.0;   // r0.a starts as t0.a
    uint flags = $FLAGS;
$STAGES_CODE$DEBUG
    uint f0 = $F0, f1 = $F1;
    vec4 o;
    if (f0 != 0u || f1 != 0u) {
        uint ff = f1 & 255u;
        R[1] = u_rc_fc0;
        R[2] = u_rc_fc1;
        vec3 a = (ff & 0x40u) != 0u ? 1.0 - R[5].rgb : R[5].rgb;
        vec3 b = (ff & 0x20u) != 0u ? 1.0 - R[12].rgb : R[12].rgb;
        R[14] = vec4((ff & 0x80u) != 0u ? clamp(a + b, 0.0, 1.0) : a + b, 0.0);
        R[15] = vec4(read_rgb(f1 >> 24u) * read_rgb((f1 >> 16u) & 255u), 0.0);
        vec3 A = read_rgb(f0 >> 24u), B = read_rgb((f0 >> 16u) & 255u);
        vec3 C = read_rgb((f0 >> 8u) & 255u), D = read_rgb(f0 & 255u);
        o = vec4(D + C * (1.0 - A) + B * A, read_alpha((f1 >> 8u) & 255u));
    } else {
        o = R[12];
    }
    return clamp(o, 0.0, 1.0);
}
bool alpha_pass(float a) {
    int af = $AFUNC;
    if (af == 0) return true;
    if (af == 1) return false;              // NEVER
    if (af == 2) return a <  u_alpha_ref;   // LESS
    if (af == 3) return a == u_alpha_ref;   // EQUAL
    if (af == 4) return a <= u_alpha_ref;   // LEQUAL
    if (af == 5) return a >  u_alpha_ref;   // GREATER
    if (af == 6) return a != u_alpha_ref;   // NOTEQUAL
    if (af == 7) return a >= u_alpha_ref;   // GEQUAL
    return true;                            // ALWAYS
}
void main() {
    vec4 c;
    if ($STAGES >= 0) {
        c = combiners($TEXTURED != 0 ? texture(u_tex, proj(v_uv)) : vec4(0.0, 0.0, 0.0, 1.0));
    } else {
        c = v_color;
        if ($TEXTURED != 0) c *= texture(u_tex, proj(v_uv));
    }
    if (!alpha_pass(c.a)) discard;
    o_color = c;
}
)";

// One general combiner stage: w is the stage's ICW/OCW words, s its index.
constexpr const char *kFragmentStage = R"(        uint fl = w.z >> 12u, afl = w.w >> 12u;
        R[1] = u_rc_c0[(flags & 0x010u) != 0u ? s : 0];
        R[2] = u_rc_c1[(flags & 0x100u) != 0u ? s : 0];
        bool mux_cd = (flags & 1u) != 0u ? R[12].a >= 0.5
                                         : (int(R[12].a * 255.0) & 1) != 0;
        vec3 A = read_rgb(w.x >> 24u), B = read_rgb((w.x >> 16u) & 255u);
        vec3 C = read_rgb((w.x >> 8u) & 255u), D = read_rgb(w.x & 255u);
        float aA = read_alpha(w.y >> 24u), aB = read_alpha((w.y >> 16u) & 255u);
        float aC = read_alpha((w.y >> 8u) & 255u), aD = read_alpha(w.y & 255u);
        vec3 pab = (fl & 2u) != 0u ? vec3(dot(A, B)) : A * B;
        vec3 pcd = (fl & 1u) != 0u ? vec3(dot(C, D)) : C * D;
        vec3 sum = (fl & 4u) != 0u ? (mux_cd ? pcd : pab) : pab + pcd;
        vec3 ab = clamp(map_out(pab, fl & 0x38u), -1.0, 1.0);
        vec3 cd = clamp(map_out(pcd, fl & 0x38u), -1.0, 1.0);
        vec3 ms = clamp(map_out(sum, fl & 0x38u), -1.0, 1.0);
        float apab = aA * aB, apcd = aC * aD;
        float asum = (afl & 4u) != 0u ? (mux_cd ? apcd : apab) : apab + apcd;
        float aab = clamp(map_out(vec3(apab), afl & 0x38u).x, -1.0, 1.0);
        float acd = clamp(map_out(vec3(apcd), afl & 0x38u).x, -1.0, 1.0);
        float ams = clamp(map_out(vec3(asum), afl & 0x38u).x, -1.0, 1.0);
        uint d = (w.z >> 4u) & 15u;
        if (d != 0u) { R[int(d)].rgb = ab; if ((fl & 0x80u) != 0u) R[int(d)].a = ab.b; }
        d = w.z & 15u;
        if (d != 0u) { R[int(d)].rgb = cd; if ((fl & 0x40u) != 0u) R[int(d)].a = cd.b; }
        d = (w.z >> 8u) & 15u;
        if (d != 0u) R[int(d)].rgb = ms;
        d = (w.w >> 4u) & 15u;
        if (d != 0u) R[int(d)].a = aab;
        d = w.w & 15u;
        if (d != 0u) R[int(d)].a = acd;
        d = (w.w >> 8u) & 15u;
        if (d != 0u) R[int(d)].a = ams;
        R[0] = vec4(0.0);
)";

// The combiner configuration a specialised fragment shader bakes in: what the
// generic shader reads from the State block to decide what to compute.
// Constants (c0/c1, final c0/c1, fog colour, alpha reference) stay uniforms.
struct FsKey {
    int32_t stages = -1, textured = 0, afunc = 0;
    uint32_t rc[8][4] = {};
    uint32_t misc[4] = {};
    float z[3] = {};
    uint32_t dm = 0;
};

void replace_all(std::string &s, const char *from, const std::string &to) {
    const size_t n = std::strlen(from);
    for (size_t i = s.find(from); i != std::string::npos; i = s.find(from, i + to.size()))
        s.replace(i, n, to);
}

std::string flt(float v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f", static_cast<double>(v));
    return b;
}

std::string hexu(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "0x%08Xu", v);
    return b;
}

// The fragment shader: generic (k == nullptr), reading the combiner setup
// from the State block at every pixel, or specialised to k: the same code
// with that setup as constants, so the compiler unrolls the stages, keeps
// R[] in registers and drops the texture lookups nothing reads. In ES the
// specialised colour math is mediump (texcoords and the dot-product stages'
// vectors stay highp).
std::string fs_source(const FsKey *k, bool gles) {
    std::string s = kFragmentTmpl;
    if (!k) {
        replace_all(s, "$PREC", "");
        replace_all(s, "$Z1", "u_tcm[0].z");
        replace_all(s, "$Z2", "u_tcm[1].z");
        replace_all(s, "$Z3", "u_tcm[2].z");
        replace_all(s, "$DM", "uint(u_tcm[1].w)");
        replace_all(s, "$T0", "u_rc_misc.w");
        replace_all(s, "$FLAGS", "u_rc_misc.z");
        replace_all(s, "$STAGES_CODE", std::string("    for (int s = 0; s < 8; ++s) {\n"
                                                   "        if (s >= u_rc_stages) break;\n"
                                                   "        uvec4 w = u_rc[s];\n") + kFragmentStage + "    }\n");
        replace_all(s, "$DEBUG", R"(    int dsel = int(u_tcm[0].w), dbg = dsel % 100;
    if (dbg > 0 && (dsel < 100 ? u_rc_stages >= 4 : u_rc_stages == dsel / 100))
        return vec4(clamp(dbg <= 16 ? R[dbg - 1].rgb : vec3(R[(dbg - 17) & 15].a), 0.0, 1.0), 1.0);
)");
        replace_all(s, "$F0", "u_rc_misc.x");
        replace_all(s, "$F1", "u_rc_misc.y");
        replace_all(s, "$AFUNC", "u_alpha_func");
        replace_all(s, "$STAGES", "u_rc_stages");
        replace_all(s, "$TEXTURED", "u_textured");
        return s;
    }
    replace_all(s, "$PREC", gles ? "precision mediump float;" : "");
    replace_all(s, "$Z1", flt(k->z[0]));
    replace_all(s, "$Z2", flt(k->z[1]));
    replace_all(s, "$Z3", flt(k->z[2]));
    replace_all(s, "$DM", std::to_string(k->dm) + "u");
    replace_all(s, "$T0", std::to_string(k->misc[3]) + "u");
    replace_all(s, "$FLAGS", hexu(k->misc[2]));
    std::string st;
    for (int i = 0; i < k->stages; ++i)
        st += "    { const int s = " + std::to_string(i) + "; const uvec4 w = uvec4(" + hexu(k->rc[i][0]) +
              ", " + hexu(k->rc[i][1]) + ", " + hexu(k->rc[i][2]) + ", " + hexu(k->rc[i][3]) + ");\n" +
              kFragmentStage + "    }\n";
    replace_all(s, "$STAGES_CODE", st);
    replace_all(s, "$DEBUG", "");
    replace_all(s, "$F0", hexu(k->misc[0]));
    replace_all(s, "$F1", hexu(k->misc[1]));
    replace_all(s, "$AFUNC", std::to_string(k->afunc));
    replace_all(s, "$STAGES", std::to_string(k->stages));
    replace_all(s, "$TEXTURED", std::to_string(k->textured));
    return s;
}

// ---------------------------------------------------------------------------
// State.
// ---------------------------------------------------------------------------
struct Target {
    GLuint fbo = 0, color = 0, depth = 0;
    GLuint attached_depth = 0;   // depth/stencil now attached (own or shared)
    uint32_t width = 0, height = 0, pitch = 0, bpp = 0;
    uint32_t sw = 0, sh = 0;   // GL size: guest size times the resolution scale
    // Asynchronous readback: pixels on their way to a pack buffer, written
    // to guest memory once the fence passes (at the next present, or when
    // something needs guest memory sooner).
    GLuint pbo = 0;
    uint32_t pbo_bytes = 0;
    GLsync fence = nullptr;
    bool pending = false, pending_bgra = false;
    bool dirty = false;   // GPU has pixels guest memory does not
    // Sampled as a texture: an intermediate render target (render-to-texture),
    // never the image on screen (see present_target). Only while recent
    // (sampled_flip, see sampled_now): a menu transition samples the back
    // buffer once, and a lasting mark left the screen showing the golfer's
    // target alone, black around it, from user select on.
    bool sampled = false;
    uint64_t sampled_flip = 0;
    bool has_readback = false;
    uint32_t rb_check_gen = 0;   // rt_memory_unchanged: memoised per generation/readback
    uint64_t rb_check_seq = 0;
    bool rb_check_ok = false;
    uint64_t readback_hash = 0;   // guest bytes as last written back
    // The largest surface the title bound at this address since the last
    // readback started: what it drew to, and all a readback may write. The
    // target itself can be larger (bind_target keeps its largest extent).
    uint32_t ext_w = 0, ext_h = 0;
    // An asynchronous readback's extent, and the guest bytes there when it
    // started: changed by completion time means the title reused the memory.
    uint32_t rb_w = 0, rb_h = 0;
    uint64_t rb_pre_hash = 0;
    uint64_t bind_flip = 0, rb_flip = 0;   // flip_no when last bound for drawing / read back
    // The clips this frame's draws used (not its clears, which cover the
    // whole buffer), with how many draws each: the one most draws used is
    // the picture the title meant to show. TW05 also draws a 255x255 pass at
    // the corner and one full-screen pass past its safe area into the frame.
    // Read and reset at each present (present_crop).
    struct DrawClip { uint32_t x0, y0, x1, y1, draws; };
    DrawClip clips[4] = {};
};

// A draw into t through surf: count it under its clip.
void note_draw_clip(Target &t, const Nv2aSurface *surf) {
    Target::DrawClip *free_slot = nullptr;
    for (auto &c : t.clips) {
        if (c.draws && c.x0 == surf->clip_x && c.y0 == surf->clip_y && c.x1 == surf->width &&
            c.y1 == surf->height) {
            ++c.draws;
            return;
        }
        if (!c.draws && !free_slot) free_slot = &c;
    }
    if (free_slot) *free_slot = {surf->clip_x, surf->clip_y, surf->width, surf->height, 1};
}

struct TexEntry {
    GLuint tex = 0;
    uint32_t generation = 0;
    uint32_t rb_seq = 0;   // readbacks already checked against this texture
    uint64_t hash = 0;   // of the guest bytes last decoded
    bool decoded = false;   // hash describes a successful decode
    bool failed = false;    // the decoder rejects this texture
    uint32_t mips = 1;      // mip levels in the GL texture
    int style = 0;          // prompt style, upscaler and mods setting the upload was made under
    bool scaled = false;    // uploaded through the UI upscaler
    bool want_up = false;   // a 2D texture left unscaled while it was changing
    uint32_t burst = 0;     // decodes in a row less than 10 flips apart
    uint64_t dec_flip = 0;  // flip_no + 1 at the last decode
};

// A streaming buffer for per-draw data (vertices, indices, uniforms). One
// GL buffer, allocated once, written front to back through unsynchronised
// maps; the GPU may still read a segment the writer comes back to, so each
// segment gets a fence when the writer leaves it and is waited on when the
// writer returns. glBufferData per draw instead (orphaning) costs a driver
// allocation each time: on Adreno a kernel call (kgsl_sharedmem_alloc) that
// took ~70% of the executor on the heaviest menus.
struct StreamRing {
    static constexpr int kSegs = 4;
    GLuint buf = 0;
    GLenum target = 0;
    size_t size = 0, head = 0;
    int cur = 0;                  // the segment the writer is in
    GLsync fence[kSegs] = {};
    uint32_t laps = 0;            // wraps so far: a block kept bound across draws
                                  // is only safe within the lap it was written in
    uint8_t *mapped = nullptr;    // persistent, coherent map (buffer storage)
};

struct State {
    bool init_tried = false, ready = false;
    SDL_Window *window = nullptr;
    SDL_GLContext ctx = nullptr;
    GLuint program = 0, vao = 0, vbo = 0, fs = 0;
    // Uniform blocks: State (binding 0) and the vertex-program constant file
    // (binding 1). ubo is what the next draw reads; ubo_sent what GL holds.
    GLuint state_ubo = 0, const_ubo = 0;
    StateUbo ubo{}, ubo_sent{};
    bool ubo_valid = false;
    uint32_t const_rev = 0;
    bool const_valid = false;
    // Vertex programs run on the GPU (TW05_GFX_VSH=cpu: by the executor).
    bool vsh_gpu = true, clip_dist = false;
    bool es_clip = false;   // ES with GL_EXT_clip_cull_distance: the near-plane clip distance
    // Reframing, on under RECOMP_WIDESCREEN (a 16:9 window) or
    // RECOMP_FULL_FRAME (default on; the 4:3 window): each frame is cropped
    // to what the title drew (present_crop, the TV-safe area) and stretched
    // over the window, and perspective draws are narrowed by
    // ws_x = crop aspect / window aspect (0.75 for a whole 640x480 frame in
    // 16:9, 0.964 for the 576x448 safe area in 4:3). See ws_scale_for.
    bool widescreen = false;
    float ws_x = 1.0f;
    float ws_l = 0.0f, ws_r = 0.0f;   // last crop's left/right edge, guest px (0, 0: whole target)
    // 2D elements placed this frame and last (ws_scale_cpu): a string drawn a
    // glyph per draw keeps the anchor of its first glyph and is classified by
    // its whole extent as last frame drew it; text and icons inside a panel
    // take the panel's anchor. ws_open: this frame's element a run extends.
    // k: first draw's corner; sa/sb: mode 3's x' = sa * x + sb, fixed when the
    // element is classified so later pieces of the run share it.
    struct WsElem { float x0, x1, y0, y1; uint32_t tex; int mode; float kx, ky, sa = 1.0f, sb = 0.0f; bool ghost = false; };
    std::vector<WsElem> ws_prev, ws_cur;
    int ws_open = -1;
    // Visibility tests (the sun's): GL queries on their way to the title's reports.
    struct VisTest { GLuint query; uint32_t report; float per_pixel, area; uint64_t flip; };
    std::vector<VisTest> vis_pending;
    std::vector<GLuint> vis_free;
    GLuint vis_query = 0, vis_done = 0;   // counting now; counted, not reported yet
    float vis_per_pixel = 1.0f, vis_area = 0.0f;
    float ws_run_x1 = -1e30f;   // right end of the whole line the batch belongs to (LineQueue)
    // 3D draws into a 4:3 frame this frame, and whether last frame had a
    // world behind its 2D (ws_scale_cpu: without one, a menu or loading
    // screen, the 2D is kept whole and centred rather than pinned apart).
    uint32_t ws_3d = 0;
    bool ws_backdrop = false;   // a menu's backdrop was drawn before any 3D
    // GameFace's pages (ws_scale_cpu): the title's letter widths, and the box
    // around the panels that start at the left edge, this frame and last.
    struct WsBox {
        float x1 = 0.0f, y0 = 1e30f, y1 = 0.0f;
        bool holds(float bx0, float by0, float by1) const {
            // Beside them, or over them and taller (the store's wheel).
            return (bx0 < x1 + 60.0f && by0 >= y0 - 30.0f && by1 <= y1 + 6.0f) ||
                   (bx0 < x1 && by0 < y1 && by1 > y0);
        }
    };
    std::vector<float> ws_title;
    bool ws_tabs = false, ws_tabs_prev = false;   // a tab strip drawn over a course
    WsBox ws_side, ws_side_prev;
    bool ws_world = false;
    bool ultrawide = false;   // RECOMP_ULTRAWIDE: 21:9 on the course, 16:9 in the menus
    bool ws_ui_seen = false;   // this frame drew a menu piece (past the backdrop)
    bool bind_2d = false;      // the draw binding textures is screen-space 2D (not a movie)
    bool bind_movie = false;
    // The 2D quad's own texture, and whether its coordinates stay inside it
    // across (u) and down (v): one picture, not a tiling.
    const Nv2aTexture *bind_once = nullptr;
    bool once_u = false, once_v = false;
    std::vector<uint32_t> ws_bg_tex;   // textures seen as a menu backdrop (ws_scale_cpu)
    // Menu pieces in the middle that cross the centre (panels), this frame and last.
    std::vector<std::array<float, 4>> ws_cross, ws_cross_prev;
    bool flip_repeats = false;   // this flip shows an earlier frame again (present_target)
    uint32_t ws_sides = 0, ws_sides_prev = 0;   // free middle pieces seen: 1 left, 2 right   // ... is a movie frame (a full-screen 2D quad, or Y/Cb/Cr planes)
    // The last screen-space draw's anchor when it was pinned to an edge
    // (left or right), and the draw number it was: a vertex-program draw
    // straight after it is a 3D piece of that HUD element (ws_follow_2d).
    // Stage 0's UV range (texels) of the batch being bound, for the
    // feedback copy (bind_texture); valid only while be_draw binds stage 0.
    struct { bool valid = false; float u0, u1, v0, v1; } fb_uv;
    uint64_t st_fb_partial = 0, st_fb_pixels = 0;
    uint64_t draw_seq = 0, ws_pin_seq = ~0ull;
    uint64_t render_seq = 0;   // draws and clears: a flip without either drew nothing
    float ws_pin_a = 1.0f, ws_pin_b = 0.0f;
    GLuint pvao = 0, pvbo = 0, pibo = 0;
    StreamRing vring, iring, uring;   // vertices, indices, uniform blocks
    uint32_t ubo_lap = 0, const_lap = 0;   // uring lap the bound State / Consts blocks were written in
    size_t ubo_align = 256;
    // Programs by (vertex shader, fragment specialisation); 0: failed.
    std::unordered_map<uint64_t, GLuint> programs;
    std::unordered_map<uint64_t, GLuint> vs_shaders, fs_shaders;   // compiled on a miss
    std::unordered_map<uint64_t, bool> vsh_failed;                 // vertex programs left to the CPU
    GLuint fixed_vs = 0;
    // On-disk program binaries (TW05_SHADER_CACHE, default ./shadercache).
    bool bin_ok = false;
    std::string bin_dir;
    uint64_t bin_salt = 0;
    uint64_t st_bin_loads = 0, st_fs_builds = 0;
    GLint aniso = 1;   // RECOMP_AF, clamped to the driver's maximum (1: off)
    GLint aniso_max = 1;
    const void *vsh_last_ptr = nullptr;
    uint32_t vsh_last_rev = 0, vsh_last_len = 0;
    uint64_t vsh_last_hash = 0;
    std::vector<uint8_t> vstage;
    Nv2aCombiner rc_last{};      // combiner words last uploaded
    uint32_t rc_last_fog = 0, rc_last_t0 = 0;
    bool rc_valid = false;
    bool s3tc = false, bgra_read = false;
    // RECOMP_RES_SCALE: every target is drawn at its guest size times this;
    // guest memory still gets guest-sized pixels (downsampled on readback).
    float scale = 1.0f;
    uint32_t color_mask = 0x01010101u;   // last applied, for blit_color
    struct Staging { GLuint fbo = 0, tex = 0; uint32_t w = 0, h = 0; };
    Staging xfer;                         // guest-sized, for up/down blits
    Staging out;                          // the window's frame size
    uint32_t out_w = 0, out_h = 0;        // that frame (RECOMP_FB_HEIGHT, aspect)
    std::vector<uint32_t> host_frame;     // the presented target at full size
    // Host presentation (RECOMP_HOST_PRESENT): s.window is the game's
    // window and each flip blits the target straight to it.
    bool host_present = false;
    GLuint present_prog = 0;              // textured quad into the window
    int vsync = 1;
    GLuint ov_tex = 0;                    // PVIDEO overlay, display-mode sized
    uint32_t ov_w = 0, ov_h = 0;
    std::vector<uint32_t> ov_px;
    // TW05_CAPTURE=<flag file>: while the file exists, every flip is written
    // as <flag>_NNNNN.bmp at 480x270 and logged with its wall-clock time.
    const char *cap_flag = nullptr;
    bool capturing = false;
    uint32_t cap_tick = 0, cap_n = 0;
    Staging cap;
    bool async_rb = false;                // RECOMP_ASYNC_READBACK (default on)
    // The window belongs to its own thread, which pumps its events: a
    // window being dragged or resized runs the OS's modal loop inside the
    // pump, and on the executor thread that stopped the GPU (and the game
    // waiting on it) for as long as the mouse was held.
    std::thread win_thread;
    std::mutex win_mu;
    std::condition_variable win_cv;
    bool win_done = false;                // the thread made the window (or failed)
    bool win_request = false;             // Android: the main thread is asked to make it
    std::string win_title;                // set by the executor, shown by the thread
    std::atomic<bool> win_title_dirty{false};
    // Frames for the window: the executor composites each flip into one of
    // three textures (shared between its context and the window thread's)
    // and publishes it with a fence; the window thread draws the newest and
    // swaps. Neither waits on the other's vsync or event loop.
    struct PresentBuf {
        GLuint tex = 0, fbo = 0;
        uint32_t w = 0, h = 0;
        uint32_t aw = 0, ah = 0;  // the frame shape it was drawn for (out_w x out_h then)
        GLsync ready = nullptr;   // executor's drawing into it done
        GLsync done = nullptr;    // window thread's sampling of it done
    };
    PresentBuf pbuf[3];
    int p_latest = -1, p_reading = -1;
    uint64_t p_seq = 0;
    std::condition_variable p_cv;         // with win_mu
    SDL_GLContext win_ctx = nullptr;      // the window thread's (shared) context
    bool win_ctx_ready = false;
    // The executor's context lives on its own hidden window: the game's
    // window and its context are the window thread's alone.
    SDL_Window *gpu_win = nullptr;
    bool share_ready = false;             // the window thread's context exists
    uint32_t win_flips = 0;
    uint64_t win_t0 = 0;
    uint32_t dump_every = 0, dump_n = 0;
    const char *dump_path = nullptr;
    GLuint feedback_tex = 0;              // copy of the current target, to sample
    uint32_t feedback_w = 0, feedback_h = 0;
    std::unordered_map<uint32_t, Target> targets;   // by guest colour VA
    uint32_t current_va = 0;
    // The last target drawn into that is not sampled as a texture: the frame
    // the title is building for the screen (see present_target).
    uint32_t present_va = 0;
    // Guest ranges written back since the last flip; a texture overlapping
    // one is re-hashed before its next use. rb_seq counts readbacks.
    struct RbRange { uint32_t seq, begin, end; };
    std::vector<RbRange> rb_log;
    uint32_t rb_seq = 0;
    std::unordered_map<uint64_t, TexEntry> textures;
    std::unordered_map<uint64_t, TexEntry> cubes;   // cube-map stages
    // Depth/stencil per guest zeta surface, shared by every colour target
    // drawn with it, as on the NV2A.
    struct Zeta { GLuint rb = 0; uint32_t width = 0, height = 0; };
    std::unordered_map<uint32_t, Zeta> zetas;
    uint32_t tex_generation = 1;
    std::vector<uint32_t> argb;
    std::vector<uint8_t> rgba;
    // TW05_GFX_STATS=1: per-second counters.
    int stats = -1;
    int rcdbg = 0;   // TW05_GFX_RCDBG file: combiner register to show (debug)
    uint64_t st_draws = 0, st_tris = 0, st_decodes = 0, st_readbacks = 0, st_flips = 0, st_rt_samples = 0;
    uint64_t st_vsh_draws = 0, st_vsh_builds = 0;
    double st_decode_ms = 0, st_readback_ms = 0, st_draw_ms = 0;
    // RECOMP_STALL_MS=<ms>: a flip later than this after the previous one is
    // logged with what this back end spent in between (the rest of the gap
    // the executor waited for the title's next frame).
    struct FrameCost {
        uint32_t draws = 0, decodes = 0, vsh_builds = 0, readbacks = 0;
        double draw_ms = 0, decode_ms = 0, vsh_ms = 0, readback_ms = 0, present_ms = 0;
    } fc;
    double stall_ms = -1;
    std::chrono::steady_clock::time_point last_flip{};
    uint64_t flip_no = 0;
    std::chrono::steady_clock::time_point st_t0{};
    // TW05_GFX_TRACE=<flag file>: once the file exists, log every draw of
    // the next frame, then delete the file.
    const char *trace_flag = nullptr;
    bool trace_active = false;
    GLuint bound_tex = 0;   // what bind_texture last bound to unit 0
    uint32_t trace_n = 0;
    const char *last_bind = "none";
} s;

uint32_t scaled(uint32_t v) {
    return static_cast<uint32_t>(static_cast<float>(v) * s.scale + 0.5f);
}

uint8_t *guest_ptr(uint32_t va) {
    return reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(g_xbox_mem_offset) + va);
}

GLuint compile(GLenum type, const char *body) {
    // ES vertex shaders write gl_ClipDistance through the extension.
    std::string head = gles_mode() ? kGlslVersionEs : kGlslVersionCore;
    if (gles_mode() && s.es_clip && type == GL_VERTEX_SHADER)
        head.insert(head.find('\n') + 1, "#extension GL_EXT_clip_cull_distance : enable\n");
    const GLchar *srcs[3] = {head.c_str(), kStateBlock, body};
    GLuint sh = gl.glCreateShader(type);
    gl.glShaderSource(sh, 3, srcs, nullptr);
    gl.glCompileShader(sh);
    GLint ok = 0;
    gl.glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        gl.glGetShaderInfoLog(sh, sizeof log, nullptr, log);
        std::fprintf(stderr, "[GFX] shader compile failed: %s\n", log);
        gl.glDeleteShader(sh);
        return 0;
    }
    return sh;
}

constexpr GLsizeiptr kConstBytes = 192 * 16;   // c[0..191]

// Link a program and bind its uniform blocks and sampler. 0 on failure.
void setup_program(GLuint p);
GLuint link_program(GLuint vs, GLuint fs) {
    if (!vs || !fs) return 0;
    GLuint p = gl.glCreateProgram();
    gl.glAttachShader(p, vs);
    gl.glAttachShader(p, fs);
    if (gl_program_parameteri) gl_program_parameteri(p, 0x8257, 1);   // PROGRAM_BINARY_RETRIEVABLE_HINT
    gl.glLinkProgram(p);
    GLint linked = 0;
    gl.glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = {};
        gl.glGetProgramInfoLog(p, sizeof log, nullptr, log);
        std::fprintf(stderr, "[GFX] program link failed: %s\n", log);
        gl.glDeleteProgram(p);
        return 0;
    }
    setup_program(p);
    return p;
}

// Uniform block bindings and sampler units: per program, and not part of a
// program binary, so set again after one is loaded.
void setup_program(GLuint p) {
    if (GLuint b = gl.glGetUniformBlockIndex(p, "State"); b != GL_INVALID_INDEX)
        gl.glUniformBlockBinding(p, b, 0);
    if (GLuint b = gl.glGetUniformBlockIndex(p, "Consts"); b != GL_INVALID_INDEX)
        gl.glUniformBlockBinding(p, b, 1);
    gl.glUseProgram(p);
    gl.glUniform1i(gl.glGetUniformLocation(p, "u_tex"), 0);
    gl.glUniform1i(gl.glGetUniformLocation(p, "u_tex1"), 1);
    gl.glUniform1i(gl.glGetUniformLocation(p, "u_tex2"), 2);
    gl.glUniform1i(gl.glGetUniformLocation(p, "u_tex3"), 3);
    gl.glUniform1i(gl.glGetUniformLocation(p, "u_cube1"), 4);
    gl.glUniform1i(gl.glGetUniformLocation(p, "u_cube2"), 5);
    gl.glUniform1i(gl.glGetUniformLocation(p, "u_cube3"), 6);
}

// Send the State block if a draw changed it.
// With buffer storage the ring is mapped once (persistent, coherent): a put
// is a memcpy. Without it each put maps its range unsynchronised, which on
// Adreno costs a command-buffer submission per map.
constexpr uint64_t kFixedVsKey = 2;   // the fixed-function vertex shader (vsh keys are odd)

uint64_t key_hash(const void *p, size_t n, uint64_t h = 1469598103934665603ull) {
    const auto *b = static_cast<const uint8_t *>(p);
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

// The fragment specialisation for the State block as it stands: false (and
// the generic shader) while a combiner debug view is on.
bool fs_key_from_state(FsKey &k) {
    // TW05_GFX_SPECIALIZE=0: every draw on the generic combiner shader.
    static const bool off = [] {
        const char *e = std::getenv("TW05_GFX_SPECIALIZE");
        return e && *e == '0';
    }();
    if (off || s.ubo.tcm[0][3] != 0.0f) return false;
    k.stages = s.ubo.fi[2];
    k.textured = s.ubo.fi[0];
    k.afunc = s.ubo.fi[1];
    if (k.stages >= 0) {
        for (int i = 0; i < k.stages && i < 8; ++i)
            std::memcpy(k.rc[i], s.ubo.rc[i], sizeof k.rc[i]);
        std::memcpy(k.misc, s.ubo.rc_misc, sizeof k.misc);
        bool dot = false;
        for (int i = 0; i < 3; ++i) {
            k.z[i] = s.ubo.tcm[i][2];
            dot |= k.z[i] >= 3.0f;
        }
        if (dot) k.dm = static_cast<uint32_t>(s.ubo.tcm[1][3]);
    }
    return true;
}

std::string bin_path(uint64_t key) {
    char name[32];
    std::snprintf(name, sizeof name, "%016llx.bin", static_cast<unsigned long long>(key ^ s.bin_salt));
    return (std::filesystem::path(s.bin_dir) / name).string();
}

// A program from its saved binary, or 0 (none, or the driver refused it).
GLuint load_program_binary(uint64_t key) {
    if (!s.bin_ok) return 0;
    std::ifstream f(bin_path(key), std::ios::binary | std::ios::ate);
    if (!f) return 0;
    const std::streamsize n = f.tellg();
    if (n <= 4) return 0;
    std::vector<char> buf(static_cast<size_t>(n));
    f.seekg(0);
    if (!f.read(buf.data(), n)) return 0;
    GLenum fmt;
    std::memcpy(&fmt, buf.data(), 4);
    GLuint p = gl.glCreateProgram();
    gl_program_binary(p, fmt, buf.data() + 4, static_cast<GLsizei>(n - 4));
    GLint linked = 0;
    gl.glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked) {   // a driver update, typically: build it again
        gl.glDeleteProgram(p);
        std::error_code ec;
        std::filesystem::remove(bin_path(key), ec);
        return 0;
    }
    setup_program(p);
    return p;
}

void save_program_binary(uint64_t key, GLuint p) {
    if (!s.bin_ok || !p) return;
    GLint len = 0;
    gl.glGetProgramiv(p, 0x8741 /* PROGRAM_BINARY_LENGTH */, &len);
    if (len <= 0) return;
    std::vector<char> buf(static_cast<size_t>(len) + 4);
    GLenum fmt = 0;
    GLsizei got = 0;
    gl_get_program_binary(p, len, &got, &fmt, buf.data() + 4);
    if (got <= 0) return;
    std::memcpy(buf.data(), &fmt, 4);
    std::ofstream f(bin_path(key), std::ios::binary | std::ios::trunc);
    f.write(buf.data(), got + 4);
}

void program_cache_init() {
    const char *dir = std::getenv("TW05_SHADER_CACHE");
    if (dir && std::strcmp(dir, "0") == 0) return;
    GLint formats = 0;
    gl.glGetIntegerv(0x87FE /* NUM_PROGRAM_BINARY_FORMATS */, &formats);
    if (!gl_get_program_binary || !gl_program_binary || formats <= 0) {
        std::fprintf(stderr, "[GFX] program binaries unsupported: shaders compile every run\n");
        return;
    }
    s.bin_dir = dir && *dir ? dir : "shadercache";
    std::error_code ec;
    std::filesystem::create_directories(s.bin_dir, ec);
    // A binary is only good for this driver and this shader code.
    std::string id = reinterpret_cast<const char *>(gl.glGetString(0x1F01));   // RENDERER
    id += reinterpret_cast<const char *>(gl.glGetString(0x1F02));               // VERSION
    id += kStateBlock;
    id += kVertexSrc;
    id += kFragmentTmpl;
    id += kFragmentStage;
    id += gles_mode() ? "es" : "core";
    id += s.es_clip ? "es-clip" : "";
    id += "vsh-translate-3";   // bump with every change to vsh_source's output
    s.bin_salt = key_hash(id.data(), id.size());
    s.bin_ok = true;
    std::fprintf(stderr, "[GFX] program binaries: %s\n", s.bin_dir.c_str());
}

// The program for this vertex shader and the current combiner setup:
// memory, then disk, then compiled (vertex shader, fragment specialisation)
// and linked, and saved. 0 when the vertex shader does not build.
GLuint program_for(uint64_t vs_key, const std::function<std::string()> &vs_src) {
    FsKey k;
    const bool special = fs_key_from_state(k);
    const uint64_t fs_key = special ? key_hash(&k, sizeof k) : 0;
    const uint64_t key = key_hash(&fs_key, sizeof fs_key, vs_key * 0x9E3779B97F4A7C15ull);
    if (auto it = s.programs.find(key); it != s.programs.end()) return it->second;
    GLuint p = load_program_binary(key);
    if (p) {
        ++s.st_bin_loads;
        s.programs.emplace(key, p);
        return p;
    }
    GLuint vs;
    if (vs_key == kFixedVsKey) {
        vs = s.fixed_vs;
    } else if (auto it = s.vs_shaders.find(vs_key); it != s.vs_shaders.end()) {
        vs = it->second;
    } else {
        const auto t0 = std::chrono::steady_clock::now();
        vs = compile(GL_VERTEX_SHADER, vs_src().c_str());
        s.fc.vsh_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        s.vs_shaders.emplace(vs_key, vs);
    }
    GLuint fs = s.fs;
    if (special) {
        if (auto it = s.fs_shaders.find(fs_key); it != s.fs_shaders.end()) {
            fs = it->second;
        } else {
            const GLuint sh = compile(GL_FRAGMENT_SHADER, fs_source(&k, gles_mode()).c_str());
            ++s.st_fs_builds;
            s.fs_shaders.emplace(fs_key, sh);   // 0: stays on the generic shader
            if (sh) fs = sh;
        }
        if (!fs) fs = s.fs;
    }
    p = link_program(vs, fs);
    save_program_binary(key, p);
    s.programs.emplace(key, p);
    return p;
}

void ring_init(StreamRing &r, GLenum target, size_t size) {
    r.target = target;
    r.size = size;
    gl.glGenBuffers(1, &r.buf);
    gl.glBindBuffer(target, r.buf);
    if (gl_buffer_storage) {
        constexpr GLbitfield f = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        gl_buffer_storage(target, static_cast<GLsizeiptr>(size), nullptr, f);
        r.mapped = static_cast<uint8_t *>(gl.glMapBufferRange(target, 0, static_cast<GLsizeiptr>(size), f));
        if (r.mapped) return;
        gl.glDeleteBuffers(1, &r.buf);   // immutable: start again without
        gl.glGenBuffers(1, &r.buf);
        gl.glBindBuffer(target, r.buf);
    }
    gl.glBufferData(target, static_cast<GLsizeiptr>(size), nullptr, GL_DYNAMIC_DRAW);
}

void ring_wait(GLsync &f) {
    if (!f) return;
    gl.glClientWaitSync(f, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
    gl.glDeleteSync(f);
    f = nullptr;
}

// Copies n bytes into the ring at a multiple of align (any value, e.g. a
// vertex size) and returns the offset. Leaves r.buf bound to r.target.
size_t ring_put(StreamRing &r, const void *data, size_t n, size_t align) {
    size_t seg = r.size / StreamRing::kSegs;
    if (n > seg && r.mapped) {
        // Immutable storage cannot grow; the rings are sized far past any
        // batch seen. Should one come, the GPU is drained and it goes in at 0.
        static bool told;
        if (!told) std::fprintf(stderr, "[GFX] %zu-byte upload exceeds a stream segment\n", n);
        told = true;
        for (GLsync &f : r.fence) ring_wait(f);
        r.head = 0;
        r.cur = 0;
        ++r.laps;
        if (n > r.size) return 0;
        seg = r.size;   // the whole ring, just drained
    } else if (n > seg) {
        // Bigger than a segment: new, larger storage (the old stays alive
        // for draws still reading it), and start over.
        for (GLsync &f : r.fence) ring_wait(f);
        r.size = n * StreamRing::kSegs * 2;
        gl.glBindBuffer(r.target, r.buf);
        gl.glBufferData(r.target, static_cast<GLsizeiptr>(r.size), nullptr, GL_DYNAMIC_DRAW);
        r.head = 0;
        r.cur = 0;
        ++r.laps;
        seg = r.size / StreamRing::kSegs;
    }
    size_t off = (r.head + align - 1) / align * align;
    if (off + n > r.size) {
        off = 0;
        ++r.laps;
    }
    const int last = static_cast<int>((off + n - 1) / seg);
    // Walk the writer forward (wrapping) to the segment the data ends in.
    while (r.cur != last) {
        r.fence[r.cur] = gl.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        r.cur = (r.cur + 1) % StreamRing::kSegs;
        ring_wait(r.fence[r.cur]);
    }
    gl.glBindBuffer(r.target, r.buf);
    if (r.mapped) {
        std::memcpy(r.mapped + off, data, n);
        r.head = off + n;
        return off;
    }
    void *dst = gl.glMapBufferRange(r.target, static_cast<GLintptr>(off), static_cast<GLsizeiptr>(n),
                                    GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
    if (dst) {
        std::memcpy(dst, data, n);
        gl.glUnmapBuffer(r.target);
    }
    r.head = off + n;
    return off;
}

void flush_state() {
    // An unchanged block is left bound only while the ring has not wrapped
    // since it was written: past that its bytes may already be overwritten.
    if (s.ubo_valid && s.ubo_lap == s.uring.laps && std::memcmp(&s.ubo, &s.ubo_sent, sizeof s.ubo) == 0)
        return;
    const size_t off = ring_put(s.uring, &s.ubo, sizeof s.ubo, s.ubo_align);
    gl.glBindBufferRange(GL_UNIFORM_BUFFER, 0, s.uring.buf, static_cast<GLintptr>(off), sizeof s.ubo);
    s.ubo_lap = s.uring.laps;
    s.ubo_sent = s.ubo;
    s.ubo_valid = true;
}

void host_window_main();
GLuint window_program();
GLuint touch_program();
void draw_touch_overlay(GLuint prog, GLuint vao, int ww, int wh);

#if defined(__ANDROID__)
// Moves this thread's current EGL context off the window surface: no surface
// if the driver allows it, else a 1x1 pbuffer. EGL entry points come through
// SDL (no EGL headers); the types are EGL's opaque handles.
bool egl_detach_from_window() {
    using EglBool = unsigned int;
    using MakeCurrentFn = EglBool (*)(void *, void *, void *, void *);
    using GetCurrentContextFn = void *(*)();
    using QueryStringFn = const char *(*)(void *, int);
    using CreatePbufferFn = void *(*)(void *, void *, const int *);
    auto make_current = reinterpret_cast<MakeCurrentFn>(SDL_EGL_GetProcAddress("eglMakeCurrent"));
    auto current_ctx = reinterpret_cast<GetCurrentContextFn>(SDL_EGL_GetProcAddress("eglGetCurrentContext"));
    auto query = reinterpret_cast<QueryStringFn>(SDL_EGL_GetProcAddress("eglQueryString"));
    auto pbuffer = reinterpret_cast<CreatePbufferFn>(SDL_EGL_GetProcAddress("eglCreatePbufferSurface"));
    void *dpy = SDL_EGL_GetCurrentDisplay();
    void *ctx = current_ctx ? current_ctx() : nullptr;
    if (!make_current || !dpy || !ctx) {
        std::fprintf(stderr, "[GFX] EGL unavailable for the GPU thread's context\n");
        return false;
    }
    const char *ext = query ? query(dpy, 0x3055 /* EGL_EXTENSIONS */) : nullptr;
    const bool khr_surfaceless = ext && std::strstr(ext, "EGL_KHR_surfaceless_context");
    if (make_current(dpy, nullptr, nullptr, ctx)) {
        std::fprintf(stderr, "[GFX] GPU thread context: surfaceless (EGL_KHR_surfaceless_context %s)\n",
                     khr_surfaceless ? "listed" : "not listed");
        return true;
    }
    const int attrs[] = {0x3057 /* EGL_WIDTH */, 1, 0x3056 /* EGL_HEIGHT */, 1, 0x3038 /* EGL_NONE */};
    void *pb = pbuffer ? pbuffer(dpy, SDL_EGL_GetCurrentConfig(), attrs) : nullptr;
    if (pb && make_current(dpy, pb, pb, ctx)) {
        std::fprintf(stderr, "[GFX] GPU thread context: 1x1 pbuffer (no surfaceless context)\n");
        return true;
    }
    std::fprintf(stderr, "[GFX] GPU thread context: neither surfaceless nor pbuffer worked\n");
    return false;
}
#endif

// Context version and profile for every context made from here on. Only
// after SDL video is up: SDL_InitSubSystem(SDL_INIT_VIDEO) resets them.
void set_gl_attributes() {
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        gles_mode() ? SDL_GL_CONTEXT_PROFILE_ES : SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, gles_mode() ? 0 : 3);
}

bool init_gl() {
    if (s.init_tried) return s.ready;
    s.init_tried = true;
    if (s.host_present) {
        // Made (and pumped) on the window thread; this thread renders into it.
        // Android: SDL's video and event calls belong to SDL's main thread,
        // which waits in tw_gfx_main_thread for this request.
#if defined(__ANDROID__)
        std::unique_lock<std::mutex> lk(s.win_mu);
        s.win_request = true;
        s.win_cv.notify_all();
#else
        s.win_thread = std::thread(host_window_main);
        s.win_thread.detach();
        std::unique_lock<std::mutex> lk(s.win_mu);
#endif
        s.win_cv.wait(lk, [] { return s.win_done; });
    } else {
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
            std::fprintf(stderr, "[GFX] SDL video init failed: %s\n", SDL_GetError());
            return false;
        }
        set_gl_attributes();
        // Off-screen: the toolkit's presenter shows guest memory.
        s.window = SDL_CreateWindow("tw2005 gpu", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    }
    if (!s.window) {
        std::fprintf(stderr, "[GFX] window failed: %s\n", SDL_GetError());
        return false;
    }
    // This thread's drawable: the hidden window (off-screen), or with the
    // host window a hidden one of its own.
    if (s.host_present) {
        // The game window's context is made (and kept) by the window thread,
        // which lends it while this thread's context is made on a hidden
        // window of its own as a share of it (textures and sync objects).
#if defined(__ANDROID__)
        // One native window per activity: no hidden window of its own. The
        // context is made on the game window (lent, as below) and then moved
        // off its surface; it only ever draws into FBOs. SDL's Android
        // backend turns SDL_GL_MakeCurrent(NULL, ctx) into a release, so the
        // move is EGL's own: no surface (EGL_KHR_surfaceless_context), else
        // a 1x1 pbuffer. SDL is not asked to make it current again here.
        {
            std::unique_lock<std::mutex> lk(s.win_mu);
            s.p_cv.wait(lk, [] { return s.share_ready; });
        }
        if (s.win_ctx && SDL_GL_MakeCurrent(s.window, s.win_ctx)) {
            SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
            s.ctx = SDL_GL_CreateContext(s.window);   // current here, on the window
            SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
            if (s.ctx && !egl_detach_from_window()) {
                SDL_GL_DestroyContext(s.ctx);
                s.ctx = nullptr;
            }
        }
        s.gpu_win = nullptr;
#else
        s.gpu_win = SDL_CreateWindow("tw2005 gpu", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
        {
            std::unique_lock<std::mutex> lk(s.win_mu);
            s.p_cv.wait(lk, [] { return s.share_ready; });
        }
        if (s.gpu_win && s.win_ctx && SDL_GL_MakeCurrent(s.gpu_win, s.win_ctx)) {
            SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
            s.ctx = SDL_GL_CreateContext(s.gpu_win);   // current here from now on
            SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
        }
#endif
    } else {
        s.gpu_win = s.window;
        s.ctx = s.gpu_win ? SDL_GL_CreateContext(s.gpu_win) : nullptr;
    }
#if defined(__ANDROID__)
    // Already current (egl_detach_from_window); SDL would release it.
    const bool gl_ok = s.ctx && load_gl();
#else
    const bool gl_ok = s.ctx && SDL_GL_MakeCurrent(s.gpu_win, s.ctx) && load_gl();
#endif
    if (s.host_present) {
        // The window thread takes its context back (and uses the GL entry
        // points loaded above).
        {
            std::lock_guard<std::mutex> lk(s.win_mu);
            s.win_ctx_ready = true;
            if (!gl_ok) s.win_ctx = nullptr;
        }
        s.p_cv.notify_all();
    }
    if (!gl_ok) {
        std::fprintf(stderr, "[GFX] GL context failed: %s\n", SDL_GetError());
        return false;
    }

    s.es_clip = gles_mode() && SDL_GL_ExtensionSupported("GL_EXT_clip_cull_distance");
    s.fixed_vs = compile(GL_VERTEX_SHADER, kVertexSrc);
    s.fs = compile(GL_FRAGMENT_SHADER, fs_source(nullptr, gles_mode()).c_str());
    s.program = link_program(s.fixed_vs, s.fs);   // the generic fallback
    if (!s.program) return false;
    program_cache_init();
    s.ubo.fi[2] = -1;
    gl.glGenBuffers(1, &s.state_ubo);
    gl.glGenBuffers(1, &s.const_ubo);
    gl.glBindBuffer(GL_UNIFORM_BUFFER, s.const_ubo);
    gl.glBufferData(GL_UNIFORM_BUFFER, kConstBytes, nullptr, GL_STREAM_DRAW);
    gl.glBindBuffer(GL_UNIFORM_BUFFER, s.state_ubo);
    gl.glBufferData(GL_UNIFORM_BUFFER, sizeof s.ubo, &s.ubo, GL_STREAM_DRAW);
    gl.glBindBufferBase(GL_UNIFORM_BUFFER, 0, s.state_ubo);
    gl.glBindBufferBase(GL_UNIFORM_BUFFER, 1, s.const_ubo);
    {
        GLint a = 0;
        gl.glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &a);
        if (a > 0) s.ubo_align = static_cast<size_t>(a);
    }
    ring_init(s.vring, GL_ARRAY_BUFFER, 64u << 20);
    ring_init(s.iring, GL_ELEMENT_ARRAY_BUFFER, 32u << 20);
    ring_init(s.uring, GL_UNIFORM_BUFFER, 4u << 20);
    // RECOMP_AF (default 16): anisotropic filtering of mipmapped 2D
    // textures, where the driver has EXT/ARB_texture_filter_anisotropic.
    if (SDL_GL_ExtensionSupported("GL_EXT_texture_filter_anisotropic") ||
        SDL_GL_ExtensionSupported("GL_ARB_texture_filter_anisotropic")) {
        GLint max_af = 1;
        gl.glGetIntegerv(0x84FF /* MAX_TEXTURE_MAX_ANISOTROPY */, &max_af);
        const char *e = std::getenv("RECOMP_AF");
        const GLint want = e && *e ? static_cast<GLint>(std::atoi(e)) : 16;
        s.aniso_max = std::max<GLint>(1, max_af);
        s.aniso = std::max<GLint>(1, std::min(want, max_af));
    }
    std::fprintf(stderr, "[GFX] anisotropic filtering %dx\n", s.aniso);
    std::fprintf(stderr, "[GFX] stream buffers: %s\n",
                 s.vring.mapped ? "persistent map (buffer storage)" : "per-draw unsynchronised map");
    if (const char *v = std::getenv("TW05_GFX_VSH"); v && std::strcmp(v, "cpu") == 0) s.vsh_gpu = false;
    s.clip_dist = !gles_mode();   // gl_ClipDistance, GL_DEPTH_CLAMP: core 3.2, not ES 3.0
    gl.glGenVertexArrays(1, &s.pvao);
    gl.glGenBuffers(1, &s.pvbo);
    gl.glGenBuffers(1, &s.pibo);
    gl.glBindVertexArray(s.pvao);
    gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s.pibo);

    gl.glGenVertexArrays(1, &s.vao);
    gl.glBindVertexArray(s.vao);
    // The fixed path's vertices live in the vertex ring; a draw starts at
    // its offset / sizeof(Nv2aVertex) (ring_put aligns to it).
    gl.glBindBuffer(GL_ARRAY_BUFFER, s.vring.buf);
    static_assert(sizeof(Nv2aVertex) == 60, "Nv2aVertex layout");
    gl.glVertexAttribPointer(0, 4, GL_FLOAT, 0, sizeof(Nv2aVertex),
                             reinterpret_cast<const void *>(offsetof(Nv2aVertex, x)));
    gl.glVertexAttribIPointer(1, 1, GL_UNSIGNED_INT, sizeof(Nv2aVertex),
                              reinterpret_cast<const void *>(offsetof(Nv2aVertex, diffuse)));
    gl.glVertexAttribPointer(2, 2, GL_FLOAT, 0, sizeof(Nv2aVertex),
                             reinterpret_cast<const void *>(offsetof(Nv2aVertex, u)));
    gl.glVertexAttribIPointer(3, 1, GL_UNSIGNED_INT, sizeof(Nv2aVertex),
                              reinterpret_cast<const void *>(offsetof(Nv2aVertex, specular)));
    gl.glVertexAttribPointer(4, 1, GL_FLOAT, 0, sizeof(Nv2aVertex),
                             reinterpret_cast<const void *>(offsetof(Nv2aVertex, fog)));
    gl.glEnableVertexAttribArray(0);
    gl.glEnableVertexAttribArray(1);
    gl.glEnableVertexAttribArray(2);
    gl.glEnableVertexAttribArray(3);
    gl.glEnableVertexAttribArray(4);
    for (GLuint st = 0; st < 3; ++st) {   // stages 1-3 texcoords, locations 5-7
        gl.glVertexAttribPointer(5 + st, 2, GL_FLOAT, 0, sizeof(Nv2aVertex),
                                 reinterpret_cast<const void *>(offsetof(Nv2aVertex, tc) + st * 2 * sizeof(float)));
        gl.glEnableVertexAttribArray(5 + st);
    }
    gl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    // DXT textures upload as they are where the driver has DXT1/3/5 (desktop;
    // some Android GPUs); elsewhere they are decoded on the CPU. ES drivers
    // may name it EXT/NV s3tc, or split it into EXT dxt1 + ANGLE dxt3/dxt5.
    GLint next = 0;
    bool dxt1 = false, dxt3 = false, dxt5 = false;
    gl.glGetIntegerv(GL_NUM_EXTENSIONS, &next);
    for (GLint i = 0; i < next; ++i) {
        const char *e = reinterpret_cast<const char *>(gl.glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
        if (!e) continue;
        if (std::strcmp(e, "GL_EXT_texture_compression_s3tc") == 0 ||
            std::strcmp(e, "GL_NV_texture_compression_s3tc") == 0)
            dxt1 = dxt3 = dxt5 = true;
        else if (std::strcmp(e, "GL_EXT_texture_compression_dxt1") == 0) dxt1 = true;
        else if (std::strcmp(e, "GL_ANGLE_texture_compression_dxt3") == 0) dxt3 = true;
        else if (std::strcmp(e, "GL_ANGLE_texture_compression_dxt5") == 0) dxt5 = true;
    }
    s.s3tc = dxt1 && dxt3 && dxt5;
    if (const char *v = std::getenv("TW05_GFX_S3TC"); v && v[0] == '0') s.s3tc = false;
    // Readback straight into guest memory as BGRA (= A8R8G8B8 bytes): core
    // GL always can; ES only where the implementation says so.
    if (gles_mode()) {
        // Asked of an RGBA8 FBO like the ones read back: this thread's
        // context may have no default framebuffer at all (surfaceless on
        // Android, where Adreno faults on the query against FBO 0).
        GLint rf = 0;
        GLuint tex = 0, fbo = 0;
        gl.glGenTextures(1, &tex);
        gl.glBindTexture(GL_TEXTURE_2D, tex);
        gl.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA8), 1, 1, 0, GL_RGBA,
                        GL_UNSIGNED_BYTE, nullptr);
        gl.glGenFramebuffers(1, &fbo);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        if (gl.glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
            gl.glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &rf);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.glDeleteFramebuffers(1, &fbo);
        gl.glBindTexture(GL_TEXTURE_2D, 0);
        gl.glDeleteTextures(1, &tex);
        s.bgra_read = rf == static_cast<GLint>(GL_BGRA);
    } else {
        s.bgra_read = true;
    }

    std::fprintf(stderr, "[GFX] NV2A GPU back end: %s / %s (s3tc %d, bgra readback %d)\n",
                 reinterpret_cast<const char *>(gl.glGetString(0x1F01)),   // GL_RENDERER
                 reinterpret_cast<const char *>(gl.glGetString(0x1F02)),   // GL_VERSION
                 s.s3tc ? 1 : 0, s.bgra_read ? 1 : 0);
    s.ready = true;
    return true;
}

// ---------------------------------------------------------------------------
// Guest <-> GPU pixel transfer. Guest 32-bit surfaces are A8R8G8B8 (bytes
// B,G,R,A); 16-bit are R5G6B5.
// ---------------------------------------------------------------------------
// A staging colour surface of w x h (its texture bound to GL_TEXTURE_2D on
// return).
void bind_staging(State::Staging &st, uint32_t w, uint32_t h) {
    if (!st.fbo) {
        gl.glGenTextures(1, &st.tex);
        gl.glGenFramebuffers(1, &st.fbo);
    }
    gl.glBindTexture(GL_TEXTURE_2D, st.tex);
    if (st.w != w || st.h != h) {
        gl.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA8), static_cast<GLsizei>(w),
                        static_cast<GLsizei>(h), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_LINEAR));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_LINEAR));
        gl.glBindFramebuffer(GL_FRAMEBUFFER, st.fbo);
        gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, st.tex, 0);
        st.w = w;
        st.h = h;
    }
}

// Stretch one framebuffer's colour into another, leaving `to` bound. The
// scissor test and the colour mask would clip the copy: lifted, put back.
void blit_color(GLuint from, uint32_t fw, uint32_t fh, GLuint to, uint32_t tw, uint32_t th) {
    const bool scissor = gl.glIsEnabled(GL_SCISSOR_TEST) != 0;
    if (scissor) gl.glDisable(GL_SCISSOR_TEST);
    gl.glColorMask(1, 1, 1, 1);
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, to);
    gl.glBlitFramebuffer(0, 0, static_cast<GLint>(fw), static_cast<GLint>(fh), 0, 0,
                         static_cast<GLint>(tw), static_cast<GLint>(th), GL_COLOR_BUFFER_BIT, GL_LINEAR);
    gl.glBindFramebuffer(GL_FRAMEBUFFER, to);
    const uint32_t m = s.color_mask;
    gl.glColorMask((m & 0x00010000u) != 0, (m & 0x00000100u) != 0, (m & 0x00000001u) != 0,
                   (m & 0x01000000u) != 0);
    if (scissor) gl.glEnable(GL_SCISSOR_TEST);
}

void upload_guest(const Target &t, uint32_t va) {
    s.rgba.resize(static_cast<size_t>(t.width) * t.height * 4);
    const uint8_t *src = guest_ptr(va);
    for (uint32_t y = 0; y < t.height; ++y) {
        const uint8_t *row = src + static_cast<size_t>(y) * t.pitch;
        uint8_t *dst = &s.rgba[static_cast<size_t>(y) * t.width * 4];
        for (uint32_t x = 0; x < t.width; ++x, dst += 4) {
            if (t.bpp == 4) {
                dst[0] = row[x * 4 + 2]; dst[1] = row[x * 4 + 1];
                dst[2] = row[x * 4 + 0]; dst[3] = row[x * 4 + 3];
            } else {
                const uint16_t p = static_cast<uint16_t>(row[x * 2] | (row[x * 2 + 1] << 8));
                dst[0] = static_cast<uint8_t>(((p >> 11) & 31) * 255 / 31);
                dst[1] = static_cast<uint8_t>(((p >> 5) & 63) * 255 / 63);
                dst[2] = static_cast<uint8_t>((p & 31) * 255 / 31);
                dst[3] = 255;
            }
        }
    }
    if (t.sw == t.width && t.sh == t.height) {
        gl.glBindTexture(GL_TEXTURE_2D, t.color);
        gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(t.width),
                           static_cast<GLsizei>(t.height), GL_RGBA, GL_UNSIGNED_BYTE, s.rgba.data());
        return;
    }
    // Scaled: guest pixels into the staging surface, then stretched up.
    bind_staging(s.xfer, t.width, t.height);
    gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(t.width),
                       static_cast<GLsizei>(t.height), GL_RGBA, GL_UNSIGNED_BYTE, s.rgba.data());
    blit_color(s.xfer.fbo, t.width, t.height, t.fbo, t.sw, t.sh);
}

uint64_t hash_guest(uint32_t va, uint32_t bytes);

// Guest-sized pixels (bgra: B,G,R,A bytes, else R,G,B,A; rows tight) into
// the surface's guest memory, and the bookkeeping of a finished readback.
void store_guest(Target &t, uint32_t va, const uint8_t *px, bool bgra, uint32_t w, uint32_t h) {
    uint8_t *dst = guest_ptr(va);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *src = px + static_cast<size_t>(y) * w * 4;
        uint8_t *row = dst + static_cast<size_t>(y) * t.pitch;
        if (t.bpp == 4 && bgra) {
            std::memcpy(row, src, static_cast<size_t>(w) * 4);
            continue;
        }
        const int r = bgra ? 2 : 0, b = bgra ? 0 : 2;
        for (uint32_t x = 0; x < w; ++x, src += 4) {
            if (t.bpp == 4) {
                row[x * 4 + 0] = src[b]; row[x * 4 + 1] = src[1];
                row[x * 4 + 2] = src[r]; row[x * 4 + 3] = src[3];
            } else {
                const uint16_t p = static_cast<uint16_t>(((src[r] >> 3) << 11) |
                                                         ((src[1] >> 2) << 5) | (src[b] >> 3));
                row[x * 2] = static_cast<uint8_t>(p);
                row[x * 2 + 1] = static_cast<uint8_t>(p >> 8);
            }
        }
    }
    t.readback_hash = hash_guest(va, t.pitch * t.height);
    t.has_readback = true;
    // A texture may sample what was just written back.
    s.rb_log.push_back({++s.rb_seq, va, va + t.pitch * h});
}

// What a readback may write: the extent the title bound since the last one,
// never more than the target. The extent restarts with each readback.
void take_rb_extent(Target &t, uint32_t &w, uint32_t &h) {
    w = t.ext_w ? std::min(t.ext_w, t.width) : t.width;
    h = t.ext_h ? std::min(t.ext_h, t.height) : t.height;
    t.ext_w = t.ext_h = 0;
}

// Bind the guest-sized colour of a target for reading (filtered down from
// its GL size when scaled).
void bind_guest_sized(const Target &t) {
    gl.glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    if (t.sw != t.width || t.sh != t.height) {
        bind_staging(s.xfer, t.width, t.height);
        blit_color(t.fbo, t.sw, t.sh, s.xfer.fbo, t.width, t.height);
    }
}

void drop_pending(Target &t) {
    if (t.fence) gl.glDeleteSync(t.fence);
    t.fence = nullptr;
    t.pending = false;
}

// Finish an asynchronous readback: wait for its fence (long passed when
// called a frame later) and copy the pack buffer into guest memory.
void complete_readback(uint32_t va, Target &t) {
    if (!t.pending) return;
    const auto t_rb = std::chrono::steady_clock::now();
    gl.glClientWaitSync(t.fence, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
    drop_pending(t);
    gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, t.pbo);
    // The guest bytes changed since the readback started: the title wrote
    // there (reused the memory -- Tiger Woods PGA TOUR 2005 frees and
    // reallocates its scene pool on the way into a round). On the console the
    // GPU's pixels landed before those writes; a frame-late copy over them
    // corrupts what the title put there.
    const bool reused = hash_guest(va, t.pitch * t.rb_h) != t.rb_pre_hash;
    const void *px = reused ? nullptr : gl.glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, t.pbo_bytes, GL_MAP_READ_BIT);
    if (reused) {
        static int told = 0;
        if (told++ < 4)
            std::fprintf(stderr, "[GFX] readback of 0x%08X dropped: guest memory rewritten since it started\n", va);
    }
    if (px) {
        store_guest(t, va, static_cast<const uint8_t *>(px), t.pending_bgra, t.rb_w, t.rb_h);
        gl.glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    }
    gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    const double rb_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_rb).count();
    s.st_readback_ms += rb_ms;
    s.fc.readback_ms += rb_ms;
}

// Start a readback without waiting for the GPU: the target's guest-sized
// pixels go to its pack buffer; guest memory gets them at completion.
void readback_async(uint32_t va, Target &t) {
    if (!t.dirty) return;
    ++s.st_readbacks;
    ++s.fc.readbacks;
    drop_pending(t);
    bind_guest_sized(t);
    take_rb_extent(t, t.rb_w, t.rb_h);
    t.rb_pre_hash = hash_guest(va, t.pitch * t.rb_h);
    const uint32_t bytes = t.rb_w * t.rb_h * 4;
    if (!t.pbo) gl.glGenBuffers(1, &t.pbo);
    gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, t.pbo);
    if (t.pbo_bytes != bytes) {
        gl.glBufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_READ);
        t.pbo_bytes = bytes;
    }
    gl.glReadPixels(0, 0, static_cast<GLsizei>(t.rb_w), static_cast<GLsizei>(t.rb_h),
                    s.bgra_read ? GL_BGRA : GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    t.fence = gl.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    t.pending = true;
    t.pending_bgra = s.bgra_read;
    // The GPU copy stays the newest; guest memory still holds the last
    // readback, so render-to-texture keeps sampling the GPU copy.
    t.dirty = false;
}

// Bring a target's guest memory up to date now.
void readback(uint32_t va) {
    auto it = s.targets.find(va);
    if (it == s.targets.end()) return;
    if (it->second.pending) {
        if (!it->second.dirty) {
            complete_readback(va, it->second);
            return;
        }
        drop_pending(it->second);   // drawn again since: read it afresh
    }
    if (!it->second.dirty) return;
    const auto t_rb = std::chrono::steady_clock::now();
    ++s.st_readbacks;
    ++s.fc.readbacks;
    Target &t = it->second;
    uint32_t rw = 0, rh = 0;
    take_rb_extent(t, rw, rh);
    s.rgba.resize(static_cast<size_t>(rw) * rh * 4);
    bind_guest_sized(t);   // scaled: filtered down to guest size
    uint8_t *dst = guest_ptr(va);
    if (t.bpp == 4 && s.bgra_read && t.pitch % 4 == 0 && t.pitch >= t.width * 4) {
        // BGRA bytes are A8R8G8B8 in memory: read straight into the surface.
        gl.glPixelStorei(GL_PACK_ROW_LENGTH, static_cast<GLint>(t.pitch / 4));
        gl.glReadPixels(0, 0, static_cast<GLsizei>(rw), static_cast<GLsizei>(rh), GL_BGRA,
                        GL_UNSIGNED_BYTE, dst);
        gl.glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        t.dirty = false;
        t.readback_hash = hash_guest(va, t.pitch * t.height);
        t.has_readback = true;
        s.rb_log.push_back({++s.rb_seq, va, va + t.pitch * rh});
        const double rb_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_rb).count();
        s.st_readback_ms += rb_ms;
        s.fc.readback_ms += rb_ms;
        return;
    }
    gl.glReadPixels(0, 0, static_cast<GLsizei>(rw), static_cast<GLsizei>(rh), GL_RGBA,
                    GL_UNSIGNED_BYTE, s.rgba.data());
    t.dirty = false;
    store_guest(t, va, s.rgba.data(), false, rw, rh);
    const double rb_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_rb).count();
    s.st_readback_ms += rb_ms;
    s.fc.readback_ms += rb_ms;
}

// Rebind the current target's framebuffer after a readback bound another.
void bind_fbo(uint32_t va) {
    auto it = s.targets.find(va);
    if (it == s.targets.end() || !it->second.fbo) return;
    gl.glBindFramebuffer(GL_FRAMEBUFFER, it->second.fbo);
}

// Sampled as a texture this frame or the two before (Target::sampled_flip).
bool sampled_now(const Target &t) { return t.sampled && s.flip_no - t.sampled_flip <= 2; }

// Bind (creating if needed) the framebuffer for the title's colour surface.
Target *bind_target(const Nv2aSurface *surf, uint32_t zeta_va) {
    if (!init_gl() || !surf->color_va || !surf->width || !surf->height) return nullptr;
    // Only a surface inside guest RAM (or its contiguous mirror at
    // 0x80000000): a colour offset left over from a torn-down scene
    // (0xE96C0001, end of the attract demo) otherwise had its readback
    // written through a wild host pointer.
    {
        const uint64_t lo = surf->color_va & 0x7FFFFFFFu;
        const uint64_t span = static_cast<uint64_t>(std::max(surf->pitch, surf->width * surf->bytes_per_pixel)) *
                              surf->height;
        // Nor one over the title's image or a thread stack: its readback
        // would write pixels over code, globals or a TIB (the executor's
        // software path refuses the same surfaces).
        if (lo + span > 0x08000000u ||
            !nv2a_pb_surface_writable(surf->color_va, static_cast<uint32_t>(span))) {
            static int told = 0;
            if (told++ < 4)
                std::fprintf(stderr, "[GFX] surface 0x%08X (%ux%u pitch %u) is outside guest RAM or over the image/stacks: not drawn\n",
                             surf->color_va, surf->width, surf->height, surf->pitch);
            return nullptr;
        }
    }
    // TW05_GFX_EAGER_READBACK=1: write a target back as soon as the title
    // leaves it (the old behaviour) instead of at present.
    static const bool eager = std::getenv("TW05_GFX_EAGER_READBACK") != nullptr;
    if (eager && s.current_va && s.current_va != surf->color_va) readback(s.current_va);
    if (s.trace_active && s.current_va != surf->color_va)
        std::fprintf(stderr, "[GFXTRACE] target %08X -> %08X %ux%u pitch %u bpp %u aa %ux%u zeta %08X\n",
                     s.current_va, surf->color_va, surf->width, surf->height, surf->pitch,
                     surf->bytes_per_pixel, surf->aa_sx, surf->aa_sy, zeta_va);
    s.current_va = surf->color_va;

    Target &t = s.targets[surf->color_va];
    // A surface's extent follows the clip, which differs between its clears
    // and its draws (Tiger Woods PGA TOUR 2005: Clear over 640x480, draws
    // clipped to 576x448 at +32,+16). A target that already covers the
    // request is kept; one that must grow takes the larger of both extents,
    // its unread pixels written back first so the new one starts from them.
    // Remaking it at every switch dropped what had not been read back yet
    // and re-uploaded the whole surface.
    uint32_t want_w = surf->width, want_h = surf->height;
    if (t.fbo && t.bpp == surf->bytes_per_pixel && t.pitch == surf->pitch) {
        if (t.width >= want_w && t.height >= want_h) {
            want_w = t.width;
            want_h = t.height;
        } else {
            readback(surf->color_va);
            complete_readback(surf->color_va, t);
            want_w = std::max(want_w, t.width);
            want_h = std::max(want_h, t.height);
        }
    }
    if (t.fbo && (t.width != want_w || t.height != want_h ||
                  t.bpp != surf->bytes_per_pixel)) {
        gl.glDeleteFramebuffers(1, &t.fbo);
        gl.glDeleteTextures(1, &t.color);
        gl.glDeleteRenderbuffers(1, &t.depth);
        drop_pending(t);
        if (t.pbo) gl.glDeleteBuffers(1, &t.pbo);
        t = Target{};
    }
    if (!t.fbo) {
        t.width = want_w;
        t.height = want_h;
        t.pitch = surf->pitch;
        t.bpp = surf->bytes_per_pixel;
        t.sw = scaled(t.width);
        t.sh = scaled(t.height);
        gl.glGenTextures(1, &t.color);
        gl.glBindTexture(GL_TEXTURE_2D, t.color);
        gl.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA8), static_cast<GLsizei>(t.sw),
                        static_cast<GLsizei>(t.sh), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_NEAREST));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_NEAREST));
        gl.glGenRenderbuffers(1, &t.depth);
        gl.glBindRenderbuffer(GL_RENDERBUFFER, t.depth);
        gl.glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, static_cast<GLsizei>(t.sw),
                                 static_cast<GLsizei>(t.sh));
        gl.glGenFramebuffers(1, &t.fbo);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.color, 0);
        gl.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER,
                                     t.depth);
        if (gl.glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            std::fprintf(stderr, "[GFX] framebuffer incomplete for surface 0x%08X\n",
                         surf->color_va);
        t.attached_depth = t.depth;
        upload_guest(t, surf->color_va);   // keep what the CPU already put there
    }
    t.ext_w = std::min(t.width, std::max(t.ext_w, surf->width));
    t.ext_h = std::min(t.height, std::max(t.ext_h, surf->height));
    t.bind_flip = s.flip_no;
    gl.glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    // A second colour target drawn with the frame's zeta surface (MLB 2K5's
    // player lighting buffer) depth-tests against that frame's depth, not a
    // private, never-cleared buffer. TW05_GFX_SHARED_ZETA=0: per-target depth.
    static const bool shared = [] {
        const char *v = std::getenv("TW05_GFX_SHARED_ZETA");
        return !(v && v[0] == '0');
    }();
    GLuint want = t.depth;
    if (shared && zeta_va) {
        auto &z = s.zetas[zeta_va];
        if (!z.rb || z.width < t.sw || z.height < t.sh) {   // GL (scaled) size
            if (z.rb) gl.glDeleteRenderbuffers(1, &z.rb);
            z.width = std::max(z.width, t.sw);
            z.height = std::max(z.height, t.sh);
            gl.glGenRenderbuffers(1, &z.rb);
            gl.glBindRenderbuffer(GL_RENDERBUFFER, z.rb);
            gl.glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, static_cast<GLsizei>(z.width),
                                     static_cast<GLsizei>(z.height));
            for (auto &[va, o] : s.targets)
                if (o.attached_depth && o.attached_depth != o.depth) o.attached_depth = 0;   // stale
        }
        want = z.rb;
    }
    if (t.attached_depth != want) {
        gl.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, want);
        t.attached_depth = want;
    }
    // Shaders map guest pixels through u_surface (guest size), so a scaled
    // viewport scales every draw.
    gl.glViewport(0, 0, static_cast<GLsizei>(t.sw), static_cast<GLsizei>(t.sh));
    if (!sampled_now(t)) s.present_va = surf->color_va;
    return &t;
}

void apply_masks(const Nv2aRenderState *rs) {
    const uint32_t m = rs->color_mask;
    s.color_mask = m;
    gl.glColorMask((m & 0x00010000u) != 0, (m & 0x00000100u) != 0, (m & 0x00000001u) != 0,
                   (m & 0x01000000u) != 0);
    gl.glDepthMask(rs->depth_write != 0);
    gl.glStencilMask(rs->stencil_write_mask);
}

// Guest rows map to GL rows unflipped, so a guest rectangle is a GL one.
void apply_scissor(uint32_t on, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    if (!on) {
        gl.glDisable(GL_SCISSOR_TEST);
        return;
    }
    gl.glEnable(GL_SCISSOR_TEST);
    // Guest pixels to GL pixels: edges scale, so adjacent rectangles still meet.
    const GLint gx0 = static_cast<GLint>(scaled(x0)), gy0 = static_cast<GLint>(scaled(y0));
    const GLint gx1 = static_cast<GLint>(scaled(x1)), gy1 = static_cast<GLint>(scaled(y1));
    gl.glScissor(gx0, gy0, std::max(gx1 - gx0, 0), std::max(gy1 - gy0, 0));
}

// The surface clip, narrowed by the window clip (the baserunner inset's
// geometry spans the screen). Nothing is drawn outside the surface clip: the
// target can be larger (a Clear over the whole buffer grows it), and TW05's
// last full-screen pass reaches past its 576x448 clip at +32,+16, which drew
// white into the margins. A draw narrowed for 16:9 (ws_x below 1, about
// x' = a x + b) has its window clip moved alike, so what it clips stays put.
void apply_draw_clip(const Nv2aRenderState *rs, const Nv2aSurface *surf, float a, float b) {
    uint32_t x0 = surf->clip_x, y0 = surf->clip_y, x1 = surf->width, y1 = surf->height;
    if (rs->scissor_enable) {
        uint32_t sx0 = rs->scissor_x0, sx1 = rs->scissor_x1;
        if (a != 1.0f || b != 0.0f) {
            sx0 = static_cast<uint32_t>(std::max(0.0f, a * static_cast<float>(sx0) + b));
            sx1 = static_cast<uint32_t>(std::max(0.0f, a * static_cast<float>(sx1) + b + 0.999f));
        }
        x0 = std::max(x0, sx0);
        y0 = std::max(y0, rs->scissor_y0);
        x1 = std::min(x1, sx1);
        y1 = std::min(y1, rs->scissor_y1);
    }
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    apply_scissor(1, x0, y0, x1, y1);
}

void apply_state(const Nv2aRenderState *rs, const Nv2aSurface *surf) {
    apply_masks(rs);
    apply_draw_clip(rs, surf, 1.0f, 0.0f);
    if (rs->blend_enable) {
        gl.glEnable(GL_BLEND);
        gl.glBlendFunc(rs->blend_src, rs->blend_dst);
        gl.glBlendEquation(rs->blend_eq ? rs->blend_eq : 0x8006u);
        gl.glBlendColor(((rs->blend_color >> 16) & 255) / 255.0f, ((rs->blend_color >> 8) & 255) / 255.0f,
                        (rs->blend_color & 255) / 255.0f, ((rs->blend_color >> 24) & 255) / 255.0f);
    } else {
        gl.glDisable(GL_BLEND);
    }
    if (rs->depth_test_enable && rs->zeta_va) {
        gl.glEnable(GL_DEPTH_TEST);
        gl.glDepthFunc(rs->depth_func);
    } else {
        gl.glDisable(GL_DEPTH_TEST);
    }
    if (rs->stencil_enable && rs->zeta_va) {
        gl.glEnable(GL_STENCIL_TEST);
        gl.glStencilFunc(rs->stencil_func, static_cast<GLint>(rs->stencil_ref), rs->stencil_func_mask);
        gl.glStencilOp(rs->stencil_fail, rs->stencil_zfail, rs->stencil_zpass);
    } else {
        gl.glDisable(GL_STENCIL_TEST);
    }
    if (rs->cull_enable) {
        gl.glEnable(GL_CULL_FACE);
        gl.glCullFace(rs->cull_face ? rs->cull_face : GL_BACK);
        // Guest rows map to GL rows unflipped, which mirrors winding.
        gl.glFrontFace(rs->front_face == GL_CW ? GL_CCW : GL_CW);
    } else {
        gl.glDisable(GL_CULL_FACE);
    }
    s.ubo.fi[1] = rs->alpha_test_enable ? static_cast<int32_t>(rs->alpha_func - 0x1FF) : 0;
    s.ubo.ff[0] = rs->alpha_ref / 255.0f;
    const float range = rs->depth_max > rs->depth_min ? rs->depth_max - rs->depth_min : 16777215.0f;
    s.ubo.ff[1] = 1.0f / range;
}

void set_texsize(uint32_t w, uint32_t h) {
    s.ubo.surf[2] = static_cast<float>(w);
    s.ubo.surf[3] = static_cast<float>(h);
}

// SET_TEXTURE_FILTER MIN (bits 16-23), as xemu maps it: 1 nearest, 2 linear,
// 3-6 the four mipmap modes, 7 convolution (linear). Mip modes need a chain.
GLenum min_filter(uint32_t filter, uint32_t mips) {
    const uint32_t m = (filter >> 16) & 0xFF;
    if (mips > 1) {
        switch (m) {
        case 3: return 0x2700;   // GL_NEAREST_MIPMAP_NEAREST
        case 4: return 0x2701;   // GL_LINEAR_MIPMAP_NEAREST
        case 5: return 0x2702;   // GL_NEAREST_MIPMAP_LINEAR
        case 6: return 0x2703;   // GL_LINEAR_MIPMAP_LINEAR
        default: break;
        }
    }
    return (m == 1 || m == 3 || m == 5) ? GL_NEAREST : GL_LINEAR;
}

GLenum wrap_mode(uint32_t nv) {
    switch (nv) {
    case 1: return GL_REPEAT;
    case 2: return GL_MIRRORED_REPEAT;
    default: return GL_CLAMP_TO_EDGE;
    }
}

// 64-bit multiply-xor hash over guest memory. Four independent lanes over
// 32-byte blocks (each lane's multiply chain no longer waits on the others),
// then the tail word by word: the per-flip rehash of every bound texture was
// a seventh of the GPU thread at the at-bat with one serial chain.
uint64_t hash_guest(uint32_t va, uint32_t bytes) {
    // Stay inside the 64 MB contiguous window the textures live in.
    if (va >= 0x80000000u && va < 0x84000000u && va + static_cast<uint64_t>(bytes) > 0x84000000u)
        bytes = 0x84000000u - va;
    const uint8_t *p = guest_ptr(va);
    constexpr uint64_t K = 0x100000001B3ull;
    uint64_t h0 = 0x9E3779B97F4A7C15ull ^ bytes, h1 = h0 ^ 0xC2B2AE3D27D4EB4Full,
             h2 = h0 ^ 0x165667B19E3779F9ull, h3 = h0 ^ 0x27D4EB2F165667C5ull;
    const uint32_t blocks = bytes / 32;
    for (uint32_t i = 0; i < blocks; ++i, p += 32) {
        uint64_t w[4];
        std::memcpy(w, p, 32);
        h0 = (h0 ^ w[0]) * K; h0 ^= h0 >> 29;
        h1 = (h1 ^ w[1]) * K; h1 ^= h1 >> 29;
        h2 = (h2 ^ w[2]) * K; h2 ^= h2 >> 29;
        h3 = (h3 ^ w[3]) * K; h3 ^= h3 >> 29;
    }
    uint64_t h = ((h0 * K) ^ h1) * K;
    h = ((h ^ h2) * K ^ h3) * K;
    for (uint32_t i = 0; i < (bytes % 32) / 8; ++i, p += 8) {
        uint64_t w;
        std::memcpy(&w, p, 8);
        h = (h ^ w) * K;
        h ^= h >> 29;
    }
    return h;
}

// Guest bytes of a texture's level 0 (NV097 colour formats): DXT1 8 and
// DXT3/5 16 bytes per 4x4 block, 1/2/4 bytes per texel otherwise; a linear
// texture's pitch can exceed width * texel size.
uint32_t texture_bytes(const Nv2aTexture *tex) {
    const uint32_t w = tex->width, h = tex->height;
    switch (tex->color) {
    case 0x0C: return ((w + 3) / 4) * ((h + 3) / 4) * 8;
    case 0x0E: case 0x0F: return ((w + 3) / 4) * ((h + 3) / 4) * 16;
    default: break;
    }
    uint32_t texel = 4;
    switch (tex->color) {
    case 0x00: case 0x01: case 0x0B: case 0x13: case 0x19: case 0x1B: case 0x1F: texel = 1; break;
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x10: case 0x11: case 0x1C: case 0x1D:
        texel = 2; break;
    default: break;
    }
    // The pitch register is stale for swizzled formats; only linear ones
    // (LU_* codes, 0x10 and up except the swizzled 0x19/0x1A) use it.
    const bool linear = tex->color >= 0x10 && tex->color != 0x19 && tex->color != 0x1A;
    return (linear ? std::max(w * texel, tex->pitch) : w * texel) * h;
}

// Whether guest memory under a target still holds its last readback (no CPU
// write since): hashed once per generation, as textures are, not at every
// bind of the target as a texture.
bool rt_memory_unchanged(uint32_t va, Target &t) {
    if (!t.has_readback) return false;
    if (t.rb_check_gen != s.tex_generation || t.rb_check_seq != s.rb_seq) {
        t.rb_check_ok = hash_guest(va, t.pitch * t.height) == t.readback_hash;
        t.rb_check_gen = s.tex_generation;
        t.rb_check_seq = s.rb_seq;
    }
    return t.rb_check_ok;
}

// Decoded once per generation (bumped at each flip), so a texture
// the title rewrites or renders into is picked up within a frame.
// Whether a texture at a target's address can be sampled from the target's
// GPU copy: it fits inside the target, or it is a linear view of the same
// surface (same pitch) that is larger than the part ever drawn -- a target
// covers the surface only up to the far edge of its clip, and texels beyond
// that were never rendered (Tiger Woods PGA TOUR 2005 composites its
// 576x448-clipped golfer surface as a 640x480 texture).
bool rt_covers(const Nv2aTexture *tex, const Target &t) {
    if (tex->width <= t.width && tex->height <= t.height) return true;
    return tex->pitch && tex->pitch == t.pitch && t.bpp &&
           tex->width <= t.pitch / t.bpp;
}

bool bind_texture(const Nv2aTexture *tex) {
    if (!tex || !tex->width || !tex->height || tex->width > 4096 || tex->height > 4096) return false;
    // Reading the target being drawn (feedback: a menu transition's fade
    // over the back buffer) does not make it an off-screen texture.
    if (auto rt = s.targets.find(tex->offset); rt != s.targets.end() && tex->offset != s.current_va) {
        rt->second.sampled = true;
        rt->second.sampled_flip = s.flip_no;
    }
    // A texture at one of our render targets is that target's pixels: sample
    // the GPU copy instead of decoding guest memory (render-to-texture).
    if (auto rt = s.targets.find(tex->offset);
        rt != s.targets.end() && rt->second.fbo && rt->first != s.current_va &&
        // GPU copy is current: drawn since its readback, or guest memory
        // unchanged since then (nothing on the CPU wrote over it).
        (rt->second.dirty || rt_memory_unchanged(rt->first, rt->second)) &&
        rt_covers(tex, rt->second)) {
        gl.glActiveTexture(GL_TEXTURE0);
        gl.glBindTexture(GL_TEXTURE_2D, rt->second.color);
        s.bound_tex = rt->second.color;
        const bool point = ((tex->filter >> 16) & 0xFF) == 1;
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(point ? GL_NEAREST : GL_LINEAR));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(point ? GL_NEAREST : GL_LINEAR));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(wrap_mode(tex->addr_u)));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(wrap_mode(tex->addr_v)));
        // UVs are in the texture's texels; the target may be larger.
        set_texsize(rt->second.width, rt->second.height);
        ++s.st_rt_samples;
        s.last_bind = "rendertarget";
        return true;
    }
    // Sampling the surface being drawn (MLB 2K5 does once a frame): copy its
    // GPU pixels and sample the copy. Guest memory would be a frame stale.
    if (auto rt = s.targets.find(tex->offset);
        rt != s.targets.end() && rt->second.fbo && rt->first == s.current_va &&
        rt_covers(tex, rt->second)) {
        const Target &t = rt->second;
        gl.glActiveTexture(GL_TEXTURE0);
        if (!s.feedback_tex) gl.glGenTextures(1, &s.feedback_tex);
        gl.glBindTexture(GL_TEXTURE_2D, s.feedback_tex);
        s.bound_tex = s.feedback_tex;
        if (s.feedback_w != t.sw || s.feedback_h != t.sh) {
            gl.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA8), static_cast<GLsizei>(t.sw),
                            static_cast<GLsizei>(t.sh), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            s.feedback_w = t.sw;
            s.feedback_h = t.sh;
        }
        // Only the texels this draw can read, when its UVs are known (an
        // executor-transformed batch on stage 0: fb_uv): they interpolate
        // inside the vertices' range, so that rectangle plus a texel for the
        // filter is all that has to be current. TW05 draws ~30 such quads a
        // frame over a strip of the frame; a whole-surface copy each is
        // ~1 GB/s at 4K. Wrapped coordinates outside the texture, or a
        // program batch, copy everything.
        GLint cx = 0, cy = 0;
        GLsizei cw = static_cast<GLsizei>(t.sw), ch = static_cast<GLsizei>(t.sh);
        // TW05_GFX_FB_FULL=1: whole-surface copies (for comparison).
        static const bool fb_full = [] {
            const char *v = std::getenv("TW05_GFX_FB_FULL");
            return v && *v == '1';
        }();
        if (s.fb_uv.valid && !fb_full && t.width && t.height) {
            float u0 = s.fb_uv.u0, u1 = s.fb_uv.u1, v0 = s.fb_uv.v0, v1 = s.fb_uv.v1;
            const float tw = static_cast<float>(t.width), th = static_cast<float>(t.height);
            const bool cu = wrap_mode(tex->addr_u) == GL_CLAMP_TO_EDGE, cv = wrap_mode(tex->addr_v) == GL_CLAMP_TO_EDGE;
            if (cu) { u0 = std::clamp(u0, 0.0f, tw); u1 = std::clamp(u1, 0.0f, tw); }
            if (cv) { v0 = std::clamp(v0, 0.0f, th); v1 = std::clamp(v1, 0.0f, th); }
            if (u0 >= 0.0f && u1 <= tw && v0 >= 0.0f && v1 <= th) {
                const float sx = static_cast<float>(t.sw) / tw, sy = static_cast<float>(t.sh) / th;
                const int x0 = std::max(0, static_cast<int>(std::floor(u0 * sx)) - 2);
                const int y0 = std::max(0, static_cast<int>(std::floor(v0 * sy)) - 2);
                const int x1 = std::min(static_cast<int>(t.sw), static_cast<int>(std::ceil(u1 * sx)) + 2);
                const int y1 = std::min(static_cast<int>(t.sh), static_cast<int>(std::ceil(v1 * sy)) + 2);
                cx = x0; cy = y0;
                cw = std::max(0, x1 - x0); ch = std::max(0, y1 - y0);
                ++s.st_fb_partial;
            }
        }
        // The scissor clips this copy too; lift it.
        const bool scissor = gl.glIsEnabled(GL_SCISSOR_TEST) != 0;
        if (scissor) gl.glDisable(GL_SCISSOR_TEST);
        if (cw > 0 && ch > 0) gl.glCopyTexSubImage2D(GL_TEXTURE_2D, 0, cx, cy, cx, cy, cw, ch);
        s.st_fb_pixels += static_cast<uint64_t>(cw) * static_cast<uint64_t>(ch);
        if (scissor) gl.glEnable(GL_SCISSOR_TEST);
        const bool point = ((tex->filter >> 16) & 0xFF) == 1;
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(point ? GL_NEAREST : GL_LINEAR));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(point ? GL_NEAREST : GL_LINEAR));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(wrap_mode(tex->addr_u)));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(wrap_mode(tex->addr_v)));
        set_texsize(t.width, t.height);
        ++s.st_rt_samples;
        s.last_bind = "feedback";
        return true;
    }
    const uint64_t key = (static_cast<uint64_t>(tex->offset) << 32) ^
                         (static_cast<uint64_t>(tex->width) << 20) ^
                         (static_cast<uint64_t>(tex->height) << 8) ^ tex->color ^
                         (static_cast<uint64_t>(tex->palette) << 7);
    TexEntry &e = s.textures[key];
    if (!e.tex) {
        gl.glGenTextures(1, &e.tex);
        e.generation = 0;
    }
    gl.glActiveTexture(GL_TEXTURE0);
    gl.glBindTexture(GL_TEXTURE_2D, e.tex);
    s.bound_tex = e.tex;
    const uint32_t bytes = texture_bytes(tex);
    // Guest memory is read below: bring any other target it overlaps up to
    // date first (readbacks are deferred).
    for (auto &[va, t] : s.targets)
        if ((t.dirty || t.pending) && va != s.current_va && va < tex->offset + bytes &&
            tex->offset < va + t.pitch * t.height) {
            const uint32_t keep = s.current_va;
            readback(va);
            bind_fbo(keep);
        }
    // Checked this frame already: only a readback over its bytes since then
    // can have changed it.
    if (e.generation == s.tex_generation && e.rb_seq != s.rb_seq) {
        for (const auto &r : s.rb_log)
            if (r.seq > e.rb_seq && r.begin < tex->offset + bytes && tex->offset < r.end) {
                e.generation = 0;
                break;
            }
    }
    e.rb_seq = s.rb_seq;
    // A prompt-style switch re-uploads (replacement in or out).
    const int style = tw_tex_style();
    // Nor does the upload outlive a change of upscaler, mods or buttons.
    const int look = style | tw_ui_upscale_factor() << 4 | (tw_mods_on() ? 256 : 0) | (tw_input_pad_revision() & 0xFFFF) << 9;
    if (e.style != look) e.generation = 0;
    // Re-decode only when the guest bytes changed since the last decode (level
    // 0 is hashed; a span that also covers a neighbour only costs a decode).
    if (e.generation != s.tex_generation) {
        uint64_t h = hash_guest(tex->offset, bytes);
        if (tex->palette)   // palette fades change colours, not indices
            h ^= hash_guest(tex->palette, 256u * 4u) * 0x9E3779B97F4A7C15ull;
        static const bool reuse = [] {
            const char *v = std::getenv("TW05_GFX_TEXCACHE");
            return !(v && v[0] == '0');
        }();
        // A 2D texture that settled after changing (a palette fade) decodes
        // once more, now to be upscaled.
        const bool settle = e.want_up && s.bind_2d && s.flip_no + 1 - e.dec_flip >= 10;
        if (reuse && e.hash == h && e.style == look && (e.decoded || e.failed) && !settle) {
            e.generation = s.tex_generation;
        } else {
            e.hash = h;
            e.style = look;
            e.decoded = e.failed = false;
        }
    }
    if (e.failed) { s.last_bind = "decode-failed(cached)"; return false; }   // draw untextured
    if (e.generation != s.tex_generation) {
        const size_t n = static_cast<size_t>(tex->width) * tex->height;
        s.argb.resize(n);
        const auto t_dec = std::chrono::steady_clock::now();
        ++s.st_decodes;
        ++s.fc.decodes;
        // NV2A stores DXT blocks unswizzled, as S3TC does: upload them as is.
        const GLenum dxt = tex->color == 0x0C ? GL_COMPRESSED_RGBA_S3TC_DXT1
                         : tex->color == 0x0E ? GL_COMPRESSED_RGBA_S3TC_DXT3
                         : tex->color == 0x0F ? GL_COMPRESSED_RGBA_S3TC_DXT5 : 0;
        // UI upscale (ui_upscale.h): single-level textures up to 512 drawn
        // in screen space -- menus, lettering, HUD icons. Not mipmapped
        // world textures, render targets (bound before this), movies, or
        // mod replacements (below); nor one that keeps changing (a decode
        // less than 10 flips after the last, twice running), which is
        // upscaled once it settles.
        e.burst = e.dec_flip && s.flip_no + 1 - e.dec_flip < 10 ? e.burst + 1 : 0;
        e.dec_flip = s.flip_no + 1;
        e.scaled = false;
        const int uf = tw_ui_upscale_factor();
        const bool ui = uf && s.bind_2d && tex->levels <= 1 && tex->width >= 8 && tex->height >= 8 &&
                        std::max(tex->width, tex->height) <= 512;
        const bool up = ui && e.burst < 2;
        e.want_up = ui && !up;
        if (tw_tex_dump_enabled() && dxt && s.s3tc && nv2a_backend_decode_texture(tex, s.argb.data()))
            tw_tex_dump(e.hash, tex->offset, tex->width, tex->height, tex->color, s.argb.data());
        if (const TexReplacement *r = tw_tex_replacement(e.hash, style, tex->width, tex->height)) {
            const bool have = (r->overlay || tw_tex_dump_enabled()) && nv2a_backend_decode_texture(tex, s.argb.data());
            if (have && tw_tex_dump_enabled() && !(dxt && s.s3tc))
                tw_tex_dump(e.hash, tex->offset, tex->width, tex->height, tex->color, s.argb.data());
            const bool sharp = up && r->upscale_key;
            const std::vector<uint8_t> &px =
                sharp ? tw_ui_upscale(r->upscale_key, r->rgba.data(), r->w, r->h, uf)
                      : tw_tex_compose(*r, have ? s.argb.data() : nullptr, tex->width, tex->height);
            const uint32_t by = sharp ? static_cast<uint32_t>(uf) : 1u;
            gl.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA8), static_cast<GLsizei>(r->w * by),
                            static_cast<GLsizei>(r->h * by), 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            // The object may last have held a single-level texture (the original,
            // before its replacement matched): levels past its old MAX_LEVEL are
            // not generated, and once it is raised below the texture is
            // incomplete and samples black (Greek Isles' beach on hole 1).
            gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
            gl.glGenerateMipmap(GL_TEXTURE_2D);
            uint32_t m = 1, d = std::max(r->w, r->h);
            while (d > 1) { d >>= 1; ++m; }
            // A mod texture keeps its whole chain (and so anisotropic
            // filtering) even where the original had a single level;
            // min_filter still follows the title's filter mode.
            e.mips = r->mod ? m : (tex->levels > 1 ? m : 1);
            e.generation = s.tex_generation;
            e.decoded = true;
            s.last_bind = "replaced";
        } else if (dxt && s.s3tc && !up) {
            // The title's own mip chain follows level 0, each level whole
            // 4x4 blocks (MIPMAP_LEVELS in the format word).
            const uint32_t block = tex->color == 0x0C ? 8u : 16u;
            uint32_t w = tex->width, h = tex->height, off = tex->offset, lv = 0;
            const uint32_t want = std::max<uint32_t>(1, std::min<uint32_t>(tex->levels, 13));
            for (; lv < want; ++lv) {
                const uint32_t sz = std::max(1u, (w + 3) / 4) * std::max(1u, (h + 3) / 4) * block;
                gl.glCompressedTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(lv), dxt, static_cast<GLsizei>(w),
                                          static_cast<GLsizei>(h), 0, static_cast<GLsizei>(sz), guest_ptr(off));
                off += sz;
                if (w == 1 && h == 1) { ++lv; break; }
                w = std::max(1u, w / 2);
                h = std::max(1u, h / 2);
            }
            e.mips = lv;
            e.generation = s.tex_generation;
            e.decoded = true;
            s.last_bind = "compressed";
            { const double dms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_dec).count(); s.st_decode_ms += dms; s.fc.decode_ms += dms; }
        } else if (!nv2a_backend_decode_texture(tex, s.argb.data())) {
            e.failed = true;
            e.generation = s.tex_generation;
            s.last_bind = "decode-failed";
            return false;
        } else {
            if (tw_tex_dump_enabled())
                tw_tex_dump(e.hash, tex->offset, tex->width, tex->height, tex->color, s.argb.data());
            s.rgba.resize(n * 4);
            for (size_t i = 0; i < n; ++i) {
                const uint32_t p = s.argb[i];
                s.rgba[i * 4 + 0] = static_cast<uint8_t>(p >> 16);
                s.rgba[i * 4 + 1] = static_cast<uint8_t>(p >> 8);
                s.rgba[i * 4 + 2] = static_cast<uint8_t>(p);
                s.rgba[i * 4 + 3] = static_cast<uint8_t>(p >> 24);
            }
            if (up) {
                const std::vector<uint8_t> &px = tw_ui_upscale(e.hash, s.rgba.data(), tex->width, tex->height, uf);
                gl.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA8),
                                static_cast<GLsizei>(tex->width * static_cast<uint32_t>(uf)),
                                static_cast<GLsizei>(tex->height * static_cast<uint32_t>(uf)), 0, GL_RGBA,
                                GL_UNSIGNED_BYTE, px.data());
                e.scaled = true;
            } else {
                gl.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA8), static_cast<GLsizei>(tex->width),
                                static_cast<GLsizei>(tex->height), 0, GL_RGBA, GL_UNSIGNED_BYTE, s.rgba.data());
            }
            // A mipmapped texture minifies through its chain (built here from
            // level 0): sampling level 0 alone turned small text on a
            // distant video board into sparkle.
            e.mips = 1;
            if (!up && tex->levels > 1 && !tex->pitch) {
                gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);   // as above
                gl.glGenerateMipmap(GL_TEXTURE_2D);
                uint32_t m = 1, d = std::max(tex->width, tex->height);
                while (d > 1) { d >>= 1; ++m; }
                e.mips = m;
            }
            e.generation = s.tex_generation;
            e.decoded = true;
            s.last_bind = "decoded";
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_dec).count();
            s.st_decode_ms += ms;
            s.fc.decode_ms += ms;
            if (s.stats > 1)   // TW05_GFX_STATS=2: name every decode
                std::fprintf(stderr, "[GFXDEC] @%08X %ux%u fmt 0x%02X %s pal %08X %.2f ms\n", tex->offset,
                             tex->width, tex->height, tex->color, tex->pitch ? "linear" : "swizzled",
                             tex->palette, ms);
        }
    }
    const bool point = ((tex->filter >> 16) & 0xFF) == 1;
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(e.mips - 1));
    // An upscaled texture filters linearly: its edges are already shaped.
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                       static_cast<GLint>(e.scaled ? GL_LINEAR : min_filter(tex->filter, e.mips)));
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(point && !e.scaled ? GL_NEAREST : GL_LINEAR));
    if (s.aniso_max > 1)   // TEXTURE_MAX_ANISOTROPY: mipmapped, filtered textures only
        gl.glTexParameteri(GL_TEXTURE_2D, 0x84FE, e.mips > 1 && !point ? s.aniso : 1);
    // A movie frame clamps: its quad overhangs the safe area by a fraction of
    // a texel, and wrapping pulled the far edge's colours in (a white line
    // along the top of the title movie, a red spot at the EA intro's right).
    // A 2D quad showing its texture once clamps too: above 480p its last row
    // of pixels samples so near the edge that wrapping blended in the first
    // row (a line under the aim marker, its top border).
    const bool once = tex == s.bind_once;
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S,
                       static_cast<GLint>(s.bind_movie || (once && s.once_u) ? GL_CLAMP_TO_EDGE : wrap_mode(tex->addr_u)));
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T,
                       static_cast<GLint>(s.bind_movie || (once && s.once_v) ? GL_CLAMP_TO_EDGE : wrap_mode(tex->addr_v)));
    set_texsize(tex->width, tex->height);
    return true;
}

// A CUBEMAP stage: six faces `stride` bytes apart, each decoded like a 2D
// texture (level 0; the title's mips are not needed for a lighting map) and
// bound to `unit`. Re-decoded when the guest bytes change.
bool bind_cube(const Nv2aTexture *tex, uint32_t stride, GLenum unit) {
    if (!tex || !stride || !tex->width || tex->width != tex->height || tex->width > 2048) return false;
    const uint64_t key = (static_cast<uint64_t>(tex->offset) << 32) ^
                         (static_cast<uint64_t>(tex->width) << 20) ^ tex->color;
    TexEntry &e = s.cubes[key];
    if (!e.tex) gl.glGenTextures(1, &e.tex);
    gl.glActiveTexture(unit);
    gl.glBindTexture(GL_TEXTURE_CUBE_MAP, e.tex);
    if (e.generation != s.tex_generation) {
        e.generation = s.tex_generation;
        const uint64_t h = hash_guest(tex->offset, stride * 6u);
        if (h != e.hash || !(e.decoded || e.failed)) {
            e.hash = h;
            e.decoded = e.failed = false;
            const size_t n = static_cast<size_t>(tex->width) * tex->height;
            s.argb.resize(n);
            s.rgba.resize(n * 4);
            Nv2aTexture face = *tex;
            for (uint32_t f = 0; f < 6 && !e.failed; ++f) {
                face.offset = tex->offset + f * stride;
                if (!nv2a_backend_decode_texture(&face, s.argb.data())) { e.failed = true; break; }
                for (size_t i = 0; i < n; ++i) {
                    const uint32_t p = s.argb[i];
                    s.rgba[i * 4 + 0] = static_cast<uint8_t>(p >> 16);
                    s.rgba[i * 4 + 1] = static_cast<uint8_t>(p >> 8);
                    s.rgba[i * 4 + 2] = static_cast<uint8_t>(p);
                    s.rgba[i * 4 + 3] = static_cast<uint8_t>(p >> 24);
                }
                gl.glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, static_cast<GLint>(GL_RGBA8),
                                static_cast<GLsizei>(tex->width), static_cast<GLsizei>(tex->height), 0,
                                GL_RGBA, GL_UNSIGNED_BYTE, s.rgba.data());
            }
            e.decoded = !e.failed;
            if (s.stats > 1)
                std::fprintf(stderr, "[GFXDEC] cube @%08X %ux%u fmt 0x%02X stride %u %s\n", tex->offset,
                             tex->width, tex->height, tex->color, stride, e.failed ? "failed" : "ok");
            gl.glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAX_LEVEL, 0);
            gl.glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_LINEAR));
            gl.glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_LINEAR));
            gl.glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, static_cast<GLint>(GL_CLAMP_TO_EDGE));
            gl.glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, static_cast<GLint>(GL_CLAMP_TO_EDGE));
        }
    }
    gl.glActiveTexture(GL_TEXTURE0);
    return e.decoded;
}

// ---------------------------------------------------------------------------
// Back-end callbacks (executor thread).
// ---------------------------------------------------------------------------
void flush_line();   // the held letters of a line (LineQueue)

void be_clear(const Nv2aSurface *surf, const Nv2aRenderState *rs, uint32_t flags, uint32_t argb,
              uint32_t zstencil) {
    flush_line();
    ++s.render_seq;
    if (s.trace_active)
        std::fprintf(stderr, "[GFXTRACE] clear %02X surf %08X %ux%u pitch %u fmt %u argb %08X zeta %08X rect %u %u,%u-%u,%u\n",
                     flags, surf->color_va, surf->width, surf->height, surf->pitch, surf->bytes_per_pixel, argb, rs->zeta_va,
                     rs->clear_rect_enable, rs->clear_x0, rs->clear_y0, rs->clear_x1, rs->clear_y1);
    Target *t = bind_target(surf, rs->zeta_va);
    if (!t) return;
    // CLEAR_SURFACE covers the clear rectangle (the baserunner inset's
    // backdrop and depth), not the whole surface.
    apply_scissor(rs->clear_rect_enable, rs->clear_x0, rs->clear_y0, rs->clear_x1, rs->clear_y1);
    apply_masks(rs);
    GLbitfield bits = 0;
    if (flags & 0xF0u) {
        // NV097_CLEAR_SURFACE colour bits: R 0x10, G 0x20, B 0x40, A 0x80.
        gl.glColorMask((flags & 0x10u) != 0, (flags & 0x20u) != 0, (flags & 0x40u) != 0,
                       (flags & 0x80u) != 0);
        gl.glClearColor(((argb >> 16) & 255) / 255.0f, ((argb >> 8) & 255) / 255.0f,
                        (argb & 255) / 255.0f, ((argb >> 24) & 255) / 255.0f);
        bits |= GL_COLOR_BUFFER_BIT;
    }
    if ((flags & 0x1u) && rs->zeta_va) {
        gl.glDepthMask(1);
        const float depth = static_cast<float>(zstencil >> 8) / 16777215.0f;
        if (gl_clear_depthf) gl_clear_depthf(depth);           // ES 3.0 / GL 4.1
        else if (gl_clear_depth) gl_clear_depth(depth);        // GL 3.3
        bits |= GL_DEPTH_BUFFER_BIT;
    }
    if ((flags & 0x2u) && rs->zeta_va) {
        gl.glStencilMask(0xFF);
        gl.glClearStencil(static_cast<GLint>(zstencil & 0xFF));
        bits |= GL_STENCIL_BUFFER_BIT;
    }
    if (bits) gl.glClear(bits);
    t->dirty = true;
}

void unpack_argb(uint32_t c, float o[4]) {
    o[0] = static_cast<float>((c >> 16) & 0xFF) / 255.0f;
    o[1] = static_cast<float>((c >> 8) & 0xFF) / 255.0f;
    o[2] = static_cast<float>(c & 0xFF) / 255.0f;
    o[3] = static_cast<float>(c >> 24) / 255.0f;
}

// Upload the batch's register combiners. A batch with no texture while the
// combiners read stage 0 (no texture coordinates, or a texture the decoder
// rejects) keeps the texel * diffuse stand-in rather than reading black t0.
void apply_combiner(const Nv2aBatch *b, bool textured) {
    const Nv2aCombiner *rc = b->combiner;
    const bool t0_on = rc && (rc->stage_program & 0x1F) != 0;
    if (!rc || (t0_on && !textured)) {
        s.ubo.fi[2] = -1;
        return;
    }
    s.ubo.fi[2] = static_cast<int32_t>(std::min<uint32_t>(rc->control & 0xFF, 8));
    const uint32_t t0_flag = t0_on ? 1u : 0u;
    if (s.rc_valid && s.rc_last_fog == b->fog_color && s.rc_last_t0 == t0_flag &&
        std::memcmp(&s.rc_last, rc, sizeof *rc) == 0)
        return;
    for (int i = 0; i < 8; ++i) {
        s.ubo.rc[i][0] = rc->color_icw[i];
        s.ubo.rc[i][1] = rc->alpha_icw[i];
        s.ubo.rc[i][2] = rc->color_ocw[i];
        s.ubo.rc[i][3] = rc->alpha_ocw[i];
        unpack_argb(rc->factor0[i], s.ubo.rc_c0[i]);
        unpack_argb(rc->factor1[i], s.ubo.rc_c1[i]);
    }
    s.ubo.rc_misc[0] = rc->final0;
    s.ubo.rc_misc[1] = rc->final1;
    s.ubo.rc_misc[2] = rc->control >> 8;
    s.ubo.rc_misc[3] = t0_flag;
    unpack_argb(rc->final_c0, s.ubo.rc_fc0);
    unpack_argb(rc->final_c1, s.ubo.rc_fc1);
    unpack_argb(b->fog_color, s.ubo.fog_color);
    s.rc_last = *rc;
    s.rc_last_fog = b->fog_color;
    s.rc_last_t0 = t0_flag;
    s.rc_valid = true;
}

// 16:9 without the title's help. TW05 never reads the console's widescreen
// flag and always projects for 4:3, so the window would stretch everything
// 4/3 wide. A perspective vertex (clip w != 1; screen-space and 2D draws
// arrive with w = 1) has its clip x scaled by ws_x (3/4 for a whole 4:3
// frame, less for TW05's cropped 576x448 one; see present_crop) about the
// surface centre: the frame comes out anamorphic, as a 16:9 console title
// draws it, and the window's stretch gives the 3D scene true proportions
// with a wider view.
// Only on 4:3 colour surfaces (the frame and its downsampled copies), not on
// square shadow or reflection maps another pass projects back into the scene.
// Screen-space batches: ws_scale_cpu. ponytail: a vertex program's 2D
// (w = 1) stays wide; the title culls to its own 4:3 frustum, so an object
// just past the old edge can pop in late.
}  // namespace

// Whether a course has been drawn in the last half second (a world behind
// the 2D: ws_world). input_sdl.cpp maps PlayStation buttons by it, since
// the PS2 release puts some functions on other buttons in play than in the
// menus. Set at each present; read from the input thread.
std::atomic<bool> g_in_world{false};
extern "C" int tw_gfx_in_world(void) { return g_in_world.load(std::memory_order_relaxed); }

// The frame's width for its height. 21:9 is 3440x1440's 43:18, and only while
// the course is up: the menus' 2D is laid out for 16:9 at most. A close-up on
// the course draws too little 3D to count as one, so the course is over only
// once neither test sees it.
uint32_t frame_width(uint32_t h, bool wide, bool course) {
    if (!wide) return (h * 4u + 1u) / 3u;
    return course ? (h * 43u + 9u) / 18u : (h * 16u + 8u) / 9u;
}
bool ultrawide_now() {
    const bool was = s.out_h && s.out_w > s.out_h * 2u;
    return s.ultrawide && (g_in_world.load(std::memory_order_relaxed) || (was && s.ws_world));
}

// How much wider than the title's 4:3 view the window shows: 1 / ws_x while
// reframing (title_glue.cpp widens the game's culling by it).
extern "C" float tw_gfx_view_widen(void) {
    const float x = s.ws_x;
    return s.widescreen && x > 0.1f && x < 1.0f ? 1.0f / x : 1.0f;
}

namespace {

float ws_scale_for(const Nv2aSurface *surf) {
    if (!s.widescreen || !surf->height) return 1.0f;
    const float aspect = static_cast<float>(surf->width) / static_cast<float>(surf->height);
    return aspect > 1.25f && aspect < 1.42f ? s.ws_x : 1.0f;
}

// The 16:9 transform of one screen-space (executor-transformed) batch, as
// x' = a x + b in target pixels. The 3D is narrowed about the centre
// (ws_scale_for), and the 2D drawn over it has to be narrowed too, or every
// icon, bar and letter is 4/3 wide: TW05's HUD and menus are designed for a
// 4:3 screen. Each 2D element keeps its 4:3 width and is anchored to the
// edge of the 16:9 window it belongs to: a panel left of the centre keeps
// its distance from the crop's left edge (TW05's safe area, x 32), one right
// of it from the right edge (608), so the HUD sits in the window's corners
// and the menus along its sides. What crosses the centre, or sits within
// 44 px of it, stays centred (dialogs, "22ft" over the aim point, PRESS
// START). A strip from one edge of the safe area to the other (a menu's
// title rule), or a bar at least four times as wide as it is tall that
// crosses the centre and reaches an edge (the menu's bottom bar, which
// carries on from the left-anchored EA logo piece), is stretched between
// them. A header tab on a centred panel's top edge (USER SELECT, SCORECARD)
// goes with the panel even where it hangs past the panel's corner.
// Groups move together: text and icons inside a panel (or a header sitting
// on a centred dialog) take the panel's anchor, from this frame's panels or,
// for one drawn after its contents, last frame's; a border stacked on an
// element of the same width takes that element's anchor. A string drawn a glyph
// per draw keeps its first glyph's anchor, chosen from the whole string's
// extent as last frame drew it (a centred line whose first letters lie left
// of the centre band stays centred).
// What stays wide is what should fill the 16:9 frame: backdrops (a quad a
// third of the clip or more each way: the menu's 224x224 background tiles
// and swirls; over a course, only one that reaches an edge, since the Money
// Breakdown's panel is as large) and composites of a render target (the menu
// golfer's pass, already narrowed when it was drawn). A movie (the EA player's
// Y/Cb/Cr planes on stages 0-2) is narrowed about the centre whatever its
// size: 4:3 between pillars rather than stretched.
struct WsXform { float a = 1.0f, b = 0.0f; };

// The EA player's frame: its two chroma planes on stages 0 and 1 (320x224) and
// the luma plane on stage 2 (640x448), all linear and of one format. Textures
// merely left on stages 1 and 2 do not make a movie: the sun's glare drawn
// with such leftovers had its box cleared to black as a movie's pillars are.
// The format says linear, not the pitch: compressed textures carry one too
// (the glare is a 32x32 DXT with pitch 2560), and leftovers of its own format
// and size passed for planes.
bool video_tex(const Nv2aTexture *x) {
    return x && x->pitch && x->color >= 0x10 && x->color != 0x19 && x->color != 0x1A && x->width >= 128;
}
bool movie_planes(const Nv2aBatch *b) {
    const Nv2aTexture *c0 = b->texture, *c1 = b->stage_tex[1], *y = b->stage_tex[2];
    return video_tex(c0) && video_tex(c1) && video_tex(y) && c0->color == c1->color && c0->color == y->color &&
           c0->width == c1->width && c0->height == c1->height && c0->offset != c1->offset &&
           y->width > c0->width && y->height >= c0->height;
}

WsXform ws_scale_cpu(const Nv2aSurface *surf, const Nv2aBatch *b, bool rt_sampled, float tw) {
    const float k = ws_scale_for(surf);
    const int open = s.ws_open;
    s.ws_open = -1;
    if (k == 1.0f) return {};
    // A visibility test's quads lie over a point of the 3D picture (the sun).
    if (s.vis_query) return {k, tw * 0.5f * (1.0f - k)};
    float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f;
    uint32_t alpha = 0;
    for (uint32_t i = 0; i < b->count; ++i) {
        const Nv2aVertex &v = b->vertices[i];
        alpha |= v.diffuse >> 24;
        if (v.rhw != 1.0f) {   // perspective: about the target's centre, as the GPU path does
            ++s.ws_3d;
            const float c = tw * 0.5f;
            return {k, c * (1.0f - k)};
        }
        x0 = std::min(x0, v.x); x1 = std::max(x1, v.x);
        y0 = std::min(y0, v.y); y1 = std::max(y1, v.y);
    }
    // Faded out but still drawn (a Gamebreaker panel under the pause menu): it
    // holds nothing that shows. The menu's row ends went right with it.
    const bool ghost = !alpha && b->state->blend_enable && b->state->blend_src == 0x302;
    auto hidden = [&](const State::WsElem &q) { return q.ghost && !ghost; };
    // The crop's edges (the whole target before the first crop) and centre.
    const float el = s.ws_r > s.ws_l ? s.ws_l : 0.0f;
    const float er = s.ws_r > s.ws_l ? s.ws_r : tw;
    const float cx = (el + er) * 0.5f;
    const WsXform centre{k, cx * (1.0f - k)};
    if (movie_planes(b)) return centre;   // a movie
    if (rt_sampled) return {};
    const float cw = static_cast<float>(surf->width - surf->clip_x);
    const float ch = static_cast<float>(surf->height - surf->clip_y);
    const bool big = x1 - x0 >= cw / 3.0f && y1 - y0 >= ch / 3.0f;
    if (big && b->texture && !s.ws_3d) s.ws_backdrop = true;
    const float top = static_cast<float>(surf->clip_y), sh = ch;
    // The tab rows under the title (GameFace's pages have two, to 16.4%): a
    // row's dark bar and highlight rules come in halves, from a safe edge (or
    // past it) to the centre. On the Xbox they cover the whole visible strip,
    // so each half's outer end goes to the window's edge and its inner end
    // stays with the centred tabs; centred whole, they stopped at the 4:3
    // edges and the outer tabs sat on the lighter stripe.
    auto tab_row = [&]() -> WsXform {
        const float c0 = centre.a * x0 + centre.b, c1 = centre.a * x1 + centre.b;
        if (x1 > x0 + 1.0f && x0 <= el + 12.0f && x1 >= cx - 40.0f && x1 <= cx + 12.0f) {
            const float a = (c1 - el) / (x1 - x0);
            return {a, el - a * x0};
        }
        if (x1 > x0 + 1.0f && x1 >= er - 12.0f && x0 >= cx - 12.0f && x0 <= cx + 40.0f) {
            const float a = (er - c0) / (x1 - x0);
            return {a, c0 - a * x0};
        }
        return centre;
    };
    // Not the rule over a list's first row (the main menu's PLAY NOW), which
    // reaches up into the band: it goes with the row it is stacked on.
    const bool row_rule = std::any_of(s.ws_cur.begin(), s.ws_cur.end(), [&](const State::WsElem &q) {
        return !hidden(q) && (q.mode == 0 || q.mode == 2) && q.y1 > top + 0.17f * sh && std::fabs(q.x0 - x0) < 2.0f &&
               std::fabs(q.x1 - x1) < 2.0f && y1 >= q.y0 - 4.0f && y0 <= q.y1 + 4.0f;
    });
    const bool in_tab_row = y0 >= top + 0.06f * sh && y1 <= top + 0.17f * sh && !row_rule;
    // Over a course too (the Tiger Proofing editor): its strip reaches well
    // past both edges, as nothing of the HUD does.
    if (s.ws_world && in_tab_row) {
        if (x0 < el - 100.0f && x1 > er + 100.0f) {
            s.ws_tabs = true;
            return {};
        }
        if (s.ws_tabs || s.ws_tabs_prev) return tab_row();
    }
    // Parked past the screen's edge (the HUD's panels before they slide in,
    // the Hall of Legends' "CENTER TEXT" placeholders): it stays out there.
    // Pinned to the edge, 4:3 wide, its end came into view.
    if (s.ws_world && (x1 <= el || x0 >= er)) return {};
    // Along a whole side of the picture: a shade over it, not a piece of the
    // HUD. Tiger Vision darkens the screen with four; the bottom one, narrowed
    // as a panel, left the corners lit and took the caddy's tip inwards.
    if (s.ws_world && (x0 <= el + 2.0f) + (x1 >= er - 2.0f) + (y0 <= top + 2.0f) + (y1 >= top + sh - 2.0f) >= 3) return {};
    bool menu_side = false;   // a one-sided menu's middle: nothing stays centred
    // A menu's footer: its prompts are a row from the right, so anything not
    // by the left edge (the EA logo's corner) goes right with them -- decided
    // once per line by its first glyph ("BACK" split into "BAC" and "K").
    bool footer_row = false;
    // No world behind it (a menu or loading screen): the whole 2D layer is
    // one 4:3 picture, centred over the wide backdrop. Pinning its pieces to
    // the edges split panels built from several quads (the calendar's last
    // columns, the records panels, the tab strips, the loading dots). The
    // backdrop is what is drawn before the first other piece (its tiles and
    // swirls), and anything from one edge to the other (a fade); a
    // large piece among the menu's own (the course picture, its panel)
    // stays with the menu.
    // The menu's header (its title and the rule under it) and footer (the EA
    // logo, the swoosh it sits in, the button prompts and the bar under
    // them) reach for the window's edges as the play HUD
    // does (below); the band between, where the panels are, stays centred.
    if (!s.ws_world) {
        // A backdrop texture stays one: the main menu's swirls are rotating
        // quads whose box crosses the size test as they turn, and switched
        // between wide and centred from frame to frame (flicker).
        const uint32_t btex = b->texture ? b->texture->offset : 0;
        auto &bg = s.ws_bg_tex;
        const bool known = btex && std::find(bg.begin(), bg.end(), btex) != bg.end();
        if (big && !s.ws_ui_seen && btex && !known) {
            if (bg.size() >= 32) bg.erase(bg.begin());
            bg.push_back(btex);
        }
        if ((x0 <= el + 8.0f && x1 >= er - 8.0f) || ((big || known) && !s.ws_ui_seen)) return {};
        s.ws_ui_seen = true;
        if (in_tab_row) return tab_row();
        // Not the tab row under the title (y 8-12%): its tabs and their
        // highlights pinned one by one came apart. Not a panel's lower
        // corner or rows either (they reach below 70%): only what starts
        // below 83%, or reaches the bottom at a side edge (the logo swoosh).
        const bool header = y1 <= top + 0.08f * sh;
        // 80%: the online menu's status pill starts at 82.8%, above its dots.
        const bool footer = y0 >= top + 0.80f * sh ||
                            (y0 >= top + 0.70f * sh && y1 >= top + sh - 4.0f &&
                             (x0 <= el + 8.0f || x1 >= er - 8.0f));
        // Above the footer's bar (94%) and prompts (91.5%): a panel's last rows
        // (the calendar's "Selected Day", "7 of 7 Completed", the store's
        // PURCHASE) or a bar of its own (the storage location). Taken for
        // prompts, their text went to the right without them.
        const bool low = y0 >= top + 0.80f * sh && y1 <= top + 0.90f * sh;
        // GameFace (its title is the only one ending in "II"): the options
        // and the store go to the left edge, away from the golfer, like the
        // main menu's list. Its pop-ups and summaries, which start further
        // in, stay centred.
        if (header && y0 >= top + 0.03f * sh && x0 > cx && s.ws_title.size() < 64) s.ws_title.push_back(x1 - x0);
        if (const size_t n = s.ws_title.size();
            !header && n >= 10 && s.ws_title[n - 1] < 6.5f && s.ws_title[n - 2] < 6.5f && s.ws_title[n - 3] > 10.0f) {
            if (x0 <= el + 85.0f && x1 - x0 >= 60.0f && y1 - y0 >= 30.0f && y1 <= top + 0.90f * sh) {
                s.ws_side.x1 = std::max(s.ws_side.x1, x1);
                s.ws_side.y0 = std::min(s.ws_side.y0, y0);
                s.ws_side.y1 = std::max(s.ws_side.y1, y1);
            }
            if (s.ws_side.holds(x0, y0, y1) || s.ws_side_prev.holds(x0, y0, y1)) return {k, el * (1.0f - k)};
        }
        auto over = [&](const std::vector<std::array<float, 4>> &v) {
            // With a margin: a panel's rounded lower corner is its own quad,
            // under the panel's body and only touching it (it was pulled to
            // the left edge, splitting Game Modes' and Xbox Live's panels).
            constexpr float m = 8.0f;
            for (const auto &r : v)
                if (x0 < r[1] + m && x1 > r[0] - m && y0 < r[3] + m && y1 > r[2] - m) return true;
            return false;
        };
        const bool low_bar = low && x0 < cx - 8.0f && x1 > cx + 8.0f && x1 - x0 >= 100.0f &&
                             std::fabs((x0 + x1) * 0.5f - cx) < 0.12f * (er - el);
        if ((!header && !footer) || low_bar || (low && (over(s.ws_cross) || over(s.ws_cross_prev)))) {
            // The middle: what crosses the centre is a panel and stays
            // centred, and so does anything over one (its rows, the Legend
            // Pursuit portraits on their ring). What stands free to one
            // side (the main menu's list) goes to its edge as the HUD does,
            // classified below, so a line keeps its first glyph's anchor.
            // A row that starts off the surface, just left of its panel (Par 5
            // Eagles' list): 4:3 crops the excess, 16:9 showed it. Trim it.
            if (x0 < 0.0f && x1 > x0 + 1.0f && y1 - y0 >= 20.0f) {
                for (const auto *v : {&s.ws_cross, &s.ws_cross_prev})
                    for (const auto &r : *v)   // x0, x1, y0, y1
                        if (r[0] > x0 && r[0] < x0 + 16.0f && y0 >= r[2] - 4.0f && y0 < r[3]) {
                            const float a = k * (x1 - r[0]) / (x1 - x0);
                            return {a, k * r[0] + centre.b - a * x0};
                        }
            }
            // A panel (tall) across the centre: the middle of this screen is
            // one centred block. A row bar across it (the highlighted main
            // menu row) is not a panel.
            // Centred, it is a panel whatever its height (the short "Loading...
            // Please Wait" box): a highlighted row leans to its list's side.
            if (x0 < cx - 8.0f && x1 > cx + 8.0f &&
                (y1 - y0 >= 0.15f * sh || std::fabs((x0 + x1) * 0.5f - cx) < 0.12f * (er - el))) {
                if (s.ws_cross.size() < 256) s.ws_cross.push_back({x0, x1, y0, y1});
                return centre;
            }
            if (!s.ws_cross.empty() || !s.ws_cross_prev.empty()) {
                // Its corner, a quad of its own, holds its rows' first letters.
                if (x1 - x0 >= 60.0f && y1 - y0 >= 30.0f && s.ws_cross.size() < 256 && over(s.ws_cross))
                    s.ws_cross.push_back({x0, x1, y0, y1});
                return centre;
            }
            // Only a one-sided layout is pinned: with free pieces on both
            // sides last frame (GameFace's logo rows, the online menu beside
            // the Messenger panel) the middle stays one centred block.
            // Glyphs do not count: a long line's letters past the centre made
            // the main menu look two-sided.
            if (x1 - x0 >= 20.0f && y1 - y0 >= 20.0f) s.ws_sides |= (x0 + x1) * 0.5f < cx ? 1u : 2u;
            if (s.ws_sides_prev == 3u) return centre;
            menu_side = true;
        }
        // The footer's prompts are a row from the right: anything not by the
        // left edge (the EA logo's corner) goes with them. BACK sat in the
        // centre band and stayed centred, apart from the rest.
        footer_row = footer;
    } else if (big && (b->state->blend_dst == 1 || x0 <= el + 8.0f || x1 >= er - 8.0f || y0 < top || y1 > top + sh)) {
        return {};   // a backdrop, or the sun's glare (additive)
    } else {
        // The prompts along the bottom, as a menu's: the editor's second row
        // stayed in the centre under a first one at the right.
        footer_row = y0 >= top + 0.90f * sh;
    }
    const WsXform left{k, el * (1.0f - k)}, right{k, er * (1.0f - k)};
    const float band = 44.0f * (er - el) / 576.0f;   // the centre band's half width
    const uint32_t tex = b->texture ? b->texture->offset : 0;
    const float h = y1 - y0, w = x1 - x0;
    int mode = -1;   // 0 left, 1 centre, 2 right, 3 stretched between the edges
    WsXform stretch;   // mode 3's mapping
    // The next glyph of a string, or its button icon: same row, starting where
    // the run ends. The run the last draw extended first, then this frame's
    // latest runs, since another draw can come between two pieces of a line
    // (the blinking PRESS START splits the title's copyright line in two).
    auto extends = [&](int i) {
        if (i < 0 || i >= static_cast<int>(s.ws_cur.size())) return false;
        State::WsElem &r = s.ws_cur[static_cast<size_t>(i)];
        if (r.ghost != ghost) return false;
        const float rh = r.y1 - r.y0;
        const float ov = std::min(y1, r.y1) - std::max(y0, r.y0);
        // The overlap allowed follows the taller of the two: a '.' is 4 px
        // tall and overlaps the letter before it by more than 2 px (the
        // title's copyright line broke at "Inc.").
        const float lh = std::max(h, rh);
        if (!(ov > 0.5f * std::min(h, rh) && x0 >= r.x1 - 0.5f * lh && x0 <= r.x1 + 1.5f * h &&
              (tex == r.tex || w <= 4.0f * h)))
            return false;
        // A box is neither a button icon nor followed by one (28 px tall at
        // most, about twice the letters): the elevation bubble passing the
        // HUD's top row went left with it, away from its own text.
        if (tex != r.tex && (rh > 28.0f || h > 2.2f * rh)) return false;
        // Of one texture too: Skillzone's panel (111 px) continued the bubble's
        // arrow (16 px) whenever the aim brought that level with it, and
        // popped in from the right edge.
        if (h > 28.0f && h > 2.2f * rh) return false;
        // Nor does what lies in a panel the line started left of: with the aim
        // bubble level with Longest Drive's second row, that row's name went on
        // from the bubble's text and sat beside its panel.
        for (const State::WsElem &q : s.ws_cur)
            if (!hidden(q) && q.y1 - q.y0 > 28.0f && r.x0 < q.x0 - 2.0f && x0 >= q.x0 && x1 <= q.x1 && (y0 + y1) * 0.5f >= q.y0 &&
                (y0 + y1) * 0.5f <= q.y1)
                return false;
        // Nor does what lies in a panel drawn since belong to the line.
        for (size_t j = static_cast<size_t>(i) + 1; j < s.ws_cur.size(); ++j) {
            const State::WsElem &q = s.ws_cur[j];
            if (!hidden(q) && q.tex != tex && q.x1 - q.x0 >= 2.0f * w && x0 >= q.x0 && x1 <= q.x1 && y0 >= q.y0 && y1 <= q.y1)
                return false;
        }
        r.x1 = std::max(r.x1, x1);
        r.y0 = std::min(r.y0, y0);
        r.y1 = std::max(r.y1, y1);
        s.ws_open = i;
        mode = r.mode;
        stretch = {r.sa, r.sb};
        return true;
    };
    if (!extends(open))
        for (int i = static_cast<int>(s.ws_cur.size()) - 1, n = 0; i >= 0 && n < 32; --i, ++n)
            if (i != open && extends(i)) break;
    if (mode < 0) {
        // The extent to classify by: the whole string, if last frame drew one
        // starting here.
        float fx0 = x0, fx1 = x1;
        auto same = [&](const State::WsElem &p) {
            return p.tex == tex && std::fabs(p.kx - x0) < 0.75f && std::fabs(p.ky - y0) < 0.75f;
        };
        for (const auto &p : s.ws_prev)
            if (same(p)) {
                fx1 = std::max(fx1, p.x1);
                break;
            }
        fx1 = std::max(fx1, s.ws_run_x1);
        // The smallest panel holding this element (its centre inside, or the
        // element on its top or bottom edge within its width): this frame's
        // first, then last frame's.
        const float mx = (x0 + x1) * 0.5f, my = (y0 + y1) * 0.5f;
        auto holder = [&](const std::vector<State::WsElem> &v, size_t n) {
            const State::WsElem *best = nullptr;
            for (size_t i = 0; i < n; ++i) {
                const State::WsElem &p = v[i];
                const float pw = p.x1 - p.x0, ph = p.y1 - p.y0;
                // Not a run of the same texture: a string's shadow and the
                // string itself would hold each other frame to frame and
                // keep whatever anchor they once had. A panel of this frame
                // may: the scorecard's tab has its body's texture.
                if (pw < 2.0f * w || pw < 24.0f || p.mode < 0 || hidden(p)) continue;
                if (p.tex == tex && (&v != &s.ws_cur || ph <= 28.0f)) continue;
                const bool inside = mx >= p.x0 && mx <= p.x1 && my >= p.y0 && my <= p.y1;
                const bool on_edge = std::min(x1, p.x1) - std::max(x0, p.x0) >= 0.25f * w &&
                                     ((y1 >= p.y0 - 12.0f && y1 <= p.y0 + 0.5f * ph) ||
                                      (y0 <= p.y1 + 12.0f && y0 >= p.y1 - 0.5f * ph));
                if ((inside || (on_edge && p.mode == 1)) && (!best || pw * ph < (best->x1 - best->x0) * (best->y1 - best->y0)))
                    best = &p;
            }
            return best;
        };
        // A border or rule stacked on an element of the same width (the
        // menu tab's top and bottom lines) goes with it: this frame's only,
        // since a tab and last frame's borders would keep each other on a
        // stale anchor (GAME PAUSED stayed left after the scorecard).
        auto stacked = [&](const std::vector<State::WsElem> &v) {
            const State::WsElem *best = nullptr;
            for (const auto &q : v)
                if (q.mode >= 0 && !hidden(q) && !same(q) && std::fabs(q.x0 - x0) < 2.0f && std::fabs(q.x1 - x1) < 2.0f &&
                    y1 >= q.y0 - 4.0f && y0 <= q.y1 + 4.0f)
                    best = &q;
            return best;
        };
        // A panel's rounded corner beside its bottom strip: the same rows,
        // edge to edge. The body that would hold it is drawn after both (the
        // scenario scorecard's lower left corner went to the window's edge).
        auto beside = [&](const std::vector<State::WsElem> &v) {
            const State::WsElem *best = nullptr;
            for (const auto &q : v)
                if (q.mode >= 0 && q.mode <= 2 && !hidden(q) && !same(q) && w >= 16.0f && h >= 16.0f && std::fabs(y0 - q.y0) < 1.0f &&
                    std::fabs(y1 - q.y1) < 1.0f && (std::fabs(x1 - q.x0) < 1.0f || std::fabs(x0 - q.x1) < 1.0f))
                    best = &q;
            return best;
        };
        const State::WsElem *p = stacked(s.ws_cur);
        if (!p) p = beside(s.ws_cur);
        if (!p) p = holder(s.ws_cur, s.ws_cur.size());
        if (!p) p = holder(s.ws_prev, s.ws_prev.size());
        // A caption centred under a menu's panel (Course Select's Tiger Proofed
        // page) comes a frame before the panel: it is no button prompt, nor
        // part of the EA logo's corner its first letter lies in.
        const bool caption = footer_row && !s.ws_world && y1 <= top + 0.90f * sh && fx0 < cx - 8.0f && fx1 > cx + 8.0f &&
                             std::fabs((fx0 + fx1) * 0.5f - cx) < 0.03f * (er - el);
        if (caption) {
            mode = 1;
        } else if (footer_row && fx0 > el + 0.25f * (er - el) && x1 - x0 < 0.5f * (er - el)) {
            mode = 2;   // a footer prompt, by its line's first glyph (the bar itself stretches)
        } else if (p) {
            mode = p->mode == 3 ? (mx < cx - band ? 0 : mx > cx + band ? 2 : 1) : p->mode;
        } else if ((fx0 <= el + 8.0f && fx1 >= er - 8.0f) ||
                   (fx0 < cx - 8.0f && fx1 > cx + 8.0f && (fx0 <= el + 8.0f || fx1 >= er - 8.0f) &&
                    fx1 - fx0 >= 4.0f * h)) {
            mode = 3;
        } else if (fx0 < cx - 8.0f && fx1 > cx + 8.0f &&
                   (!menu_side || std::fabs((fx0 + fx1) * 0.5f - cx) < 0.03f * (er - el))) {
            // A menu's lone line about the centre too (Skillzone Select's LOCKED).
            mode = 1;
        } else {
            const float fm = (fx0 + fx1) * 0.5f;
            mode = menu_side ? (fm < cx ? 0 : 2) : fm < cx - band ? 0 : fm > cx + band ? 2 : 1;
        }
        if (mode == 3) {
            // Between the edges over the whole run (last frame's extent), so
            // a string's first glyph is not stretched to the string's width.
            float l = left.a * fx0 + left.b, rr = right.a * fx1 + right.b;
            // From the very edge of the piece it carries on from (the EA
            // logo's corner): they overlap by a tenth of a pixel, and both
            // being translucent, a notch showed where one column got both.
            for (const auto *v : {&s.ws_cur, &s.ws_prev})
                for (const auto &q : *v)
                    if (q.mode == 0 && !hidden(q) && !same(q) && std::fabs(q.x1 - fx0) < 0.75f && y0 < q.y1 && y1 > q.y0)
                        l = left.a * q.x1 + left.b;
            stretch.a = fx1 > fx0 ? (rr - l) / (fx1 - fx0) : k;
            stretch.b = l - stretch.a * fx0;
        }
        if (s.ws_cur.size() < 4096) {
            s.ws_cur.push_back({x0, x1, y0, y1, tex, mode, x0, y0, stretch.a, stretch.b, ghost});
            s.ws_open = static_cast<int>(s.ws_cur.size()) - 1;
        }
    }
    if (mode == 0 || mode == 2) {
        const WsXform &pin = mode == 0 ? left : right;
        s.ws_pin_seq = s.draw_seq;
        s.ws_pin_a = pin.a;
        s.ws_pin_b = pin.b;
    }
    switch (mode) {
    case 0: return left;
    case 2: return right;
    case 3: return stretch;
    default: return centre;
    }
}

void draw_batch(const Nv2aSurface *surf, const Nv2aBatch *b) {
    if (!b->count) return;
    const auto t_draw = std::chrono::steady_clock::now();
    ++s.draw_seq;
    ++s.render_seq;
    ++s.st_draws;
    ++s.fc.draws;
    s.st_tris += (b->indices ? b->index_count : b->count) / 3;
    Target *t = bind_target(surf, b->state->zeta_va);
    if (!t) return;
    gl.glUseProgram(s.program);
    gl.glBindVertexArray(s.vao);
    apply_state(b->state, surf);
    s.ubo.surf[0] = static_cast<float>(t->width);
    s.ubo.surf[1] = static_cast<float>(t->height);
    note_draw_clip(*t, surf);
    // Stages 1-3 (2D only here): each vertex carries texel coordinates, so
    // the scale is 1 / texture size. As in be_draw_program, each is bound on
    // unit 0 (bind_texture sets the texture size), moved to its own unit,
    // and stage 0 bound last.
    s.bind_2d = b->count && b->vertices[0].rhw == 1.0f;
    // The EA player draws its frame as one 2D quad over the whole safe
    // area from a linear texture, or as three planes.
    s.bind_movie = false;
    if (b->count && b->vertices[0].rhw == 1.0f && b->texture) {
        float mx0 = 1e30f, mx1 = -1e30f, my0 = 1e30f, my1 = -1e30f;
        for (uint32_t i = 0; i < b->count; ++i) {
            mx0 = std::min(mx0, b->vertices[i].x); mx1 = std::max(mx1, b->vertices[i].x);
            my0 = std::min(my0, b->vertices[i].y); my1 = std::max(my1, b->vertices[i].y);
        }
        s.bind_movie = movie_planes(b) ||
                       (video_tex(b->texture) && mx1 - mx0 >= 0.85f * (surf->width - 2 * surf->clip_x) &&
                        my1 - my0 >= 0.85f * (surf->height - 2 * surf->clip_y));
    }
    s.bind_2d = s.bind_2d && !s.bind_movie;
    s.bind_once = nullptr;
    if (s.bind_2d && b->texture && b->texture->width && b->texture->height) {
        float u0 = 1e30f, u1 = -1e30f, v0 = 1e30f, v1 = -1e30f;
        for (uint32_t i = 0; i < b->count; ++i) {
            u0 = std::min(u0, b->vertices[i].u); u1 = std::max(u1, b->vertices[i].u);
            v0 = std::min(v0, b->vertices[i].v); v1 = std::max(v1, b->vertices[i].v);
        }
        const float tw = static_cast<float>(b->texture->width), th = static_cast<float>(b->texture->height);
        s.once_u = u0 >= -0.01f && u1 <= tw + 0.01f;
        s.once_v = v0 >= -0.01f && v1 <= th + 0.01f;
        s.bind_once = b->texture;
    }
    for (int st = 1; st < 4; ++st) {
        float *m = s.ubo.tcm[st - 1];
        m[0] = m[1] = m[2] = 0.0f;
        if (!b->stage_tex[st] || !bind_texture(b->stage_tex[st])) continue;
        m[0] = 1.0f / s.ubo.surf[2];
        m[1] = 1.0f / s.ubo.surf[3];
        m[2] = 1.0f;
        gl.glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(st));
        gl.glBindTexture(GL_TEXTURE_2D, s.bound_tex);
        gl.glActiveTexture(GL_TEXTURE0);
    }
    s.ubo.tcm[0][3] = static_cast<float>(s.rcdbg);
    s.ubo.tcm[1][3] = 0.0f;
    s.last_bind = b->texture ? "cached" : "none";
    s.fb_uv.valid = b->count > 0 && b->texture && b->texture->offset == s.current_va;
    s.fb_uv.u0 = s.fb_uv.v0 = 1e30f;
    s.fb_uv.u1 = s.fb_uv.v1 = -1e30f;
    for (uint32_t i = 0; s.fb_uv.valid && i < b->count; ++i) {
        const Nv2aVertex &v = b->vertices[i];
        if (!(std::isfinite(v.u) && std::isfinite(v.v))) { s.fb_uv.valid = false; break; }
        s.fb_uv.u0 = std::min(s.fb_uv.u0, v.u); s.fb_uv.u1 = std::max(s.fb_uv.u1, v.u);
        s.fb_uv.v0 = std::min(s.fb_uv.v0, v.v); s.fb_uv.v1 = std::max(s.fb_uv.v1, v.v);
    }
    const bool textured = bind_texture(b->texture);
    s.fb_uv.valid = false;
    {
        const bool rt =std::strcmp(s.last_bind, "rendertarget") == 0 || std::strcmp(s.last_bind, "feedback") == 0;
        const float tw = static_cast<float>(t->width);
        const WsXform xf = ws_scale_cpu(surf, b, rt, tw);
        // A movie narrowed to 4:3 leaves the rest of its full-width quad
        // undrawn, and what was there stays: the EA intro starts before the
        // window turns 16:9, its red "A" sweeps across the full width, and
        // pieces of it flickered at the picture's right edge for the rest of
        // the movie (one buffer kept them). The quad's full box goes black
        // first, as the pillars around the picture.
        if (s.bind_movie && xf.a < 1.0f) {
            float bx0 = 1e30f, bx1 = -1e30f, by0 = 1e30f, by1 = -1e30f;
            for (uint32_t i = 0; i < b->count; ++i) {
                bx0 = std::min(bx0, b->vertices[i].x); bx1 = std::max(bx1, b->vertices[i].x);
                by0 = std::min(by0, b->vertices[i].y); by1 = std::max(by1, b->vertices[i].y);
            }
            apply_scissor(1, static_cast<uint32_t>(std::max(0.0f, bx0)), static_cast<uint32_t>(std::max(0.0f, by0)),
                          static_cast<uint32_t>(std::min(bx1 + 1.0f, static_cast<float>(surf->width))),
                          static_cast<uint32_t>(std::min(by1 + 1.0f, static_cast<float>(surf->height))));
            gl.glColorMask(1, 1, 1, 1);
            gl.glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            gl.glClear(GL_COLOR_BUFFER_BIT);
            apply_state(b->state, surf);   // the draw's own scissor and masks again
        }
        s.ubo.ff[3] = xf.a;
        // NDC offset of x' = a x + b with ndc = x / tw * 2 - 1.
        s.ubo.tcm[2][3] = xf.a - 1.0f + 2.0f * xf.b / tw;
        if (xf.a != 1.0f || xf.b != 0.0f) apply_draw_clip(b->state, surf, xf.a, xf.b);
    }
    if (s.trace_active) {
        const Nv2aRenderState *rs = b->state;
        const Nv2aTexture *tx = b->texture;
        const Nv2aVertex &v0 = b->vertices[0];
        std::fprintf(stderr,
                     "[GFXTRACE] #%u surf %08X %ux%u tris %u | tex %s",
                     s.trace_n++, surf->color_va, surf->width, surf->height, b->count / 3,
                     s.last_bind);
        if (tx)
            std::fprintf(stderr, " fmt 0x%02X %s %ux%u pitch %u levels %u addr %u/%u filt %08X @%08X",
                         tx->color, tx->pitch ? "linear" : "swizzled", tx->width, tx->height,
                         tx->pitch, tx->levels, tx->addr_u, tx->addr_v, tx->filter, tx->offset);
        std::fprintf(stderr,
                     " | blend %u %X/%X eq %X | alpha %u func %X ref %u | z %u func %X write %u"
                     " | cull %u | mask %08X | v0 diff %08X uv %.1f,%.1f xy %.0f,%.0f\n",
                     rs->blend_enable, rs->blend_src, rs->blend_dst, rs->blend_eq,
                     rs->alpha_test_enable, rs->alpha_func, rs->alpha_ref, rs->depth_test_enable,
                     rs->depth_func, rs->depth_write, rs->cull_enable, rs->color_mask, v0.diffuse,
                     v0.u, v0.v, v0.x, v0.y);
        float bx0 = 1e30f, bx1 = -1e30f, by0 = 1e30f, by1 = -1e30f, zmin = 1e30f, zmax = -1e30f;
        bool flat = true;
        for (uint32_t i = 0; i < b->count; ++i) {
            const Nv2aVertex &v = b->vertices[i];
            bx0 = std::min(bx0, v.x); bx1 = std::max(bx1, v.x);
            by0 = std::min(by0, v.y); by1 = std::max(by1, v.y);
            zmin = std::min(zmin, v.z); zmax = std::max(zmax, v.z);
            flat = flat && v.rhw == 1.0f;
        }
        std::fprintf(stderr, "[GFXTRACE]   box %.1f..%.1f x %.1f..%.1f z %g..%g %s stages %d%d%d ws %.3f %+.3f\n", bx0, bx1,
                     by0, by1, zmin, zmax, flat ? "2d" : "3d", b->stage_tex[1] != nullptr, b->stage_tex[2] != nullptr,
                     b->stage_tex[3] != nullptr, s.ubo.ff[3], s.ubo.tcm[2][3]);
        for (int st = 1; st < 4; ++st)
            if (const Nv2aTexture *x = b->stage_tex[st])
                std::fprintf(stderr, "[GFXTRACE]   stage %d @%08X %ux%u fmt 0x%02X pitch %u\n", st, x->offset, x->width,
                             x->height, x->color, x->pitch);
        // TW05_GFX_TRACE_PLANES=1: each linear texture of a traced draw is
        // written as it stands in guest memory (build/plane_<addr>_<w>x<h>.raw).
        static const bool planes = [] { const char *v = std::getenv("TW05_GFX_TRACE_PLANES"); return v && *v == '1'; }();
        for (int st = 0; planes && st < 4; ++st) {
            const Nv2aTexture *x = st ? b->stage_tex[st] : b->texture;
            if (!x || !x->pitch) continue;
            char path[96];
            std::snprintf(path, sizeof path, "build/plane_%llu_%08X_%ux%u_p%u.raw",
                          static_cast<unsigned long long>(s.flip_no), x->offset, x->width, x->height, x->pitch);
            if (std::FILE *f = std::fopen(path, "wb")) {
                std::fwrite(guest_ptr(x->offset), 1, static_cast<size_t>(x->pitch) * x->height, f);
                std::fclose(f);
            }
        }
        // TW05_GFX_TRACE_VERTS=<draw #>: also list that draw's vertices.
        static const char *tv = std::getenv("TW05_GFX_TRACE_VERTS");
        if (tv && std::strtoul(tv, nullptr, 0) == s.trace_n - 1)
            for (uint32_t i = 0; i < b->count; ++i)
                std::fprintf(stderr, "[GFXVERT] %u %.3f %.3f %.3f %g %08X %.2f %.2f\n", i,
                             b->vertices[i].x, b->vertices[i].y, b->vertices[i].z,
                             b->vertices[i].rhw, b->vertices[i].diffuse, b->vertices[i].u,
                             b->vertices[i].v);
    }
    if (s.vis_query) {   // GL pixels to a console pixel, and the test's whole size
        s.vis_per_pixel = static_cast<float>(t->sw) * static_cast<float>(t->sh) /
                          (static_cast<float>(t->width) * static_cast<float>(t->height)) * s.ubo.ff[3];
        for (uint32_t i = 0, n = b->indices ? b->index_count : b->count; i + 2 < n; i += 3) {
            auto at = [&](uint32_t j) -> const Nv2aVertex & { return b->vertices[b->indices ? b->indices[j] : j]; };
            const Nv2aVertex &p = at(i), &q = at(i + 1), &r = at(i + 2);
            s.vis_area += 0.5f * std::fabs((q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x));
        }
    }
    s.ubo.fi[0] = textured ? 1 : 0;
    apply_combiner(b, textured);
    {
        const GLuint prog = program_for(kFixedVsKey, [] { return std::string(kVertexSrc); });
        gl.glUseProgram(prog ? prog : s.program);
    }
    flush_state();
    // A 2D quad from the clip's corner starts 0.53125 guest pixels inside it
    // (D3D8's offset, 0.5 in the console's 1/16 steps). The console fills a
    // pixel whose centre is on a top or left edge; GL, its rows running the
    // other way, drops the top row, and above
    // 480p both leave a sliver: the scene showed over the letterbox bar and
    // beside the full-screen tints. Such an edge moves onto the clip's.
    const Nv2aVertex *verts = b->vertices;
    if (b->vertices[0].rhw == 1.0f && s.ubo.ff[3] > 0.0f && std::strcmp(s.last_bind, "rendertarget") != 0 &&
        std::strcmp(s.last_bind, "feedback") != 0) {
        const float ex = static_cast<float>(surf->clip_x), ey = static_cast<float>(surf->clip_y);
        auto on_edge = [](float v, float e) { return v > e && v < e + 0.5625f; };
        static std::vector<Nv2aVertex> snapped;
        for (uint32_t i = 0; i < b->count; ++i) {
            const Nv2aVertex &v = b->vertices[i];
            if (!on_edge(v.x, ex) && !on_edge(v.y, ey)) continue;
            if (verts == b->vertices) {
                snapped.assign(b->vertices, b->vertices + b->count);
                verts = snapped.data();
            }
            if (on_edge(v.x, ex)) snapped[i].x = ex;
            if (on_edge(v.y, ey)) snapped[i].y = ey;
        }
    }
    const size_t voff = ring_put(s.vring, verts, b->count * sizeof(Nv2aVertex), sizeof(Nv2aVertex));
    const uint32_t vfirst = static_cast<uint32_t>(voff / sizeof(Nv2aVertex));
    if (b->indices) {
        // Rebased here: glDrawElementsBaseVertex is not in GLES 3.0.
        static std::vector<uint32_t> idx;
        idx.resize(b->index_count);
        for (uint32_t i = 0; i < b->index_count; ++i) idx[i] = b->indices[i] + vfirst;
        const size_t ioff = ring_put(s.iring, idx.data(), idx.size() * 4u, 4);   // binds into vao
        gl.glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(b->index_count), GL_UNSIGNED_INT,
                          reinterpret_cast<const void *>(ioff));
    } else {
        gl.glDrawArrays(GL_TRIANGLES, static_cast<GLint>(vfirst), static_cast<GLsizei>(b->count));
    }
    t->dirty = true;
    { const double dms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_draw).count(); s.st_draw_ms += dms; s.fc.draw_ms += dms; }
}

// Reframing places a line of text by its whole extent, but the title draws it
// a letter per batch. Last frame's extent serves a line that was there already;
// a new or changing one (a caption's first frame, a payout being counted up)
// was placed by its first letter and jumped a frame later. So the letters of a
// line are held until something else is drawn, and go out knowing its end.
struct LineQueue {
    struct Item {
        Nv2aSurface surf;
        Nv2aBatch batch;
        Nv2aRenderState state;
        Nv2aCombiner combiner;
        Nv2aTexture tex[4];
        std::vector<Nv2aVertex> verts;
        std::vector<uint32_t> indices;
    };
    std::vector<Item> items;   // reused: n of them are held
    size_t n = 0;
    float x1 = 0.0f, y0 = 0.0f, y1 = 0.0f;

    void flush() {
        if (!n) return;
        const size_t held = n;
        n = 0;
        s.ws_run_x1 = x1;
        for (size_t i = 0; i < held; ++i) draw_batch(&items[i].surf, &items[i].batch);
        s.ws_run_x1 = -1e30f;
    }

    // Holds the batch if it is a letter (or a button icon in a line).
    bool hold(const Nv2aSurface *surf, const Nv2aBatch *b) {
        if (!b->texture || b->count < 3 || b->count > 6 || b->index_count > 6 || ws_scale_for(surf) == 1.0f) return false;
        float bx0 = 1e30f, bx1 = -1e30f, by0 = 1e30f, by1 = -1e30f;
        for (uint32_t i = 0; i < b->count; ++i) {
            const Nv2aVertex &v = b->vertices[i];
            if (v.rhw != 1.0f) return false;
            bx0 = std::min(bx0, v.x); bx1 = std::max(bx1, v.x);
            by0 = std::min(by0, v.y); by1 = std::max(by1, v.y);
        }
        const float h = by1 - by0, w = bx1 - bx0;
        if (!(h > 0.0f && h <= 28.0f && w <= 4.0f * std::max(h, 8.0f))) return false;
        if (n) {   // the next of the line held (as ws_scale_cpu's extends)?
            const float rh = y1 - y0, lh = std::max(h, rh);
            if (surf->color_va != items[0].surf.color_va || n >= 256 ||
                !(std::min(by1, y1) - std::max(by0, y0) > 0.5f * std::min(h, rh) && bx0 >= x1 - 0.5f * lh &&
                  bx0 <= x1 + 1.5f * h))
                flush();
        }
        if (!n) { x1 = bx1; y0 = by0; y1 = by1; }
        x1 = std::max(x1, bx1); y0 = std::min(y0, by0); y1 = std::max(y1, by1);
        if (items.empty()) items.resize(256);   // once: the batches point into their items
        Item &it = items[n++];
        it.surf = *surf;
        it.batch = *b;
        it.state = *b->state;
        it.batch.state = &it.state;
        if (b->combiner) { it.combiner = *b->combiner; it.batch.combiner = &it.combiner; }
        it.tex[0] = *b->texture;
        it.batch.texture = &it.tex[0];
        for (int st = 1; st < 4; ++st)
            if (b->stage_tex[st]) { it.tex[st] = *b->stage_tex[st]; it.batch.stage_tex[st] = &it.tex[st]; }
        it.verts.assign(b->vertices, b->vertices + b->count);
        it.batch.vertices = it.verts.data();
        if (b->indices) { it.indices.assign(b->indices, b->indices + b->index_count); it.batch.indices = it.indices.data(); }
        return true;
    }
} line_queue;
void flush_line() { line_queue.flush(); }

// Visibility tests (D3D's Begin/EndVisibilityTest), as GL occlusion queries.
// The title reads each answer some frames later, so none is waited for before
// the flip after next. GLES 3.0 only tells whether any pixel passed.
void vis_report(uint32_t report, uint32_t pixels) {
    static uint64_t stamp = 0;
    const uint32_t done = 0;
    stamp += 1000;
    uint8_t *at = guest_ptr(report);
    std::memcpy(at, &stamp, 8);
    std::memcpy(at + 8, &pixels, 4);
    std::memcpy(at + 12, &done, 4);
}

void be_visibility(int op, uint32_t report) {
    constexpr GLenum kSamplesPassed = 0x8914, kAnySamplesPassed = 0x8C2F;
    const GLenum target = gles_mode() ? kAnySamplesPassed : kSamplesPassed;
    line_queue.flush();
    auto stop = [&] {
        if (!s.vis_query) return;
        gl.glEndQuery(target);
        if (s.vis_done) s.vis_free.push_back(s.vis_done);
        s.vis_done = s.vis_query;
        s.vis_query = 0;
    };
    if (op == NV2A_VIS_BEGIN) {
        stop();
        if (s.vis_free.empty()) {
            GLuint q = 0;
            gl.glGenQueries(1, &q);
            s.vis_free.push_back(q);
        }
        s.vis_query = s.vis_free.back();
        s.vis_free.pop_back();
        s.vis_area = 0.0f;
        s.vis_per_pixel = 1.0f;
        gl.glBeginQuery(target, s.vis_query);
    } else if (op == NV2A_VIS_END) {
        stop();
    } else if (s.vis_done) {
        s.vis_pending.push_back({s.vis_done, report, s.vis_per_pixel, s.vis_area, s.flip_no});
        s.vis_done = 0;
    } else {
        vis_report(report, 0);
    }
}

void vis_collect() {
    constexpr GLenum kQueryResult = 0x8866, kQueryResultAvailable = 0x8867;
    size_t n = 0;
    for (; n < s.vis_pending.size(); ++n) {
        const State::VisTest &v = s.vis_pending[n];
        GLuint got = 0;
        if (s.flip_no < v.flip + 2) {
            gl.glGetQueryObjectuiv(v.query, kQueryResultAvailable, &got);
            if (!got) break;
        }
        gl.glGetQueryObjectuiv(v.query, kQueryResult, &got);
        const float pixels = gles_mode() ? (got ? v.area : 0.0f) : static_cast<float>(got) / std::max(v.per_pixel, 1e-3f);
        vis_report(v.report, static_cast<uint32_t>(std::min(pixels, v.area) + 0.5f));
        s.vis_free.push_back(v.query);
    }
    s.vis_pending.erase(s.vis_pending.begin(), s.vis_pending.begin() + static_cast<std::ptrdiff_t>(n));
}

void be_draw(const Nv2aSurface *surf, const Nv2aBatch *b) {
    if (line_queue.hold(surf, b)) return;
    line_queue.flush();
    draw_batch(surf, b);
}

void be_flip() {
    line_queue.flush();
    vis_collect();
    {
        if (s.stall_ms < 0) {
            const char *v = std::getenv("RECOMP_STALL_MS");
            s.stall_ms = v ? std::max(1.0, std::atof(v)) : 0.0;
        }
        const auto now = std::chrono::steady_clock::now();
        ++s.flip_no;
        if (s.stall_ms > 0 && s.last_flip.time_since_epoch().count() != 0) {
            const double gap = std::chrono::duration<double, std::milli>(now - s.last_flip).count();
            if (gap >= s.stall_ms) {
                const auto &c = s.fc;
                std::fprintf(stderr,
                             "[STALL] flip %llu came %.0f ms after the last | gpu side: draws %u (%.0f ms), "
                             "tex decodes %u (%.0f ms), vsh builds %u (%.0f ms), readbacks %u (%.0f ms), "
                             "swap %.0f ms\n",
                             static_cast<unsigned long long>(s.flip_no), gap, c.draws, c.draw_ms, c.decodes,
                             c.decode_ms, c.vsh_builds, c.vsh_ms, c.readbacks, c.readback_ms, c.present_ms);
            }
        }
        s.last_flip = now;
        s.fc = State::FrameCost{};
    }
    ++s.tex_generation;   // every texture is re-hashed before its next use
    s.rb_log.clear();
    if (s.trace_active) {
        std::fprintf(stderr, "[GFXTRACE] end of frame (%u draws)\n", s.trace_n);
        s.trace_active = false;
        if (s.trace_flag) std::remove(s.trace_flag);
    } else {
        if (!s.trace_flag) s.trace_flag = std::getenv("TW05_GFX_TRACE");
        if (s.trace_flag && *s.trace_flag) {
            if (std::FILE *f = std::fopen(s.trace_flag, "rb")) {
                std::fclose(f);
                s.trace_active = true;
                s.trace_n = 0;
                std::fprintf(stderr, "[GFXTRACE] frame begins\n");
            }
        }
    }
    // TW05_GFX_RCDBG=<file>: draws with 4+ combiner stages show one register
    // (file holds n: 1-16 R[n-1].rgb, 17-32 R[n-17].a; 0 off; +100*k picks
    // draws with exactly k stages instead), re-read
    // every 30 flips. Debug aid for comparing against TW05_GFX=soft.
    if (static const char *dbg = std::getenv("TW05_GFX_RCDBG"); dbg) {
        static unsigned tick = 0;
        if (tick++ % 30 == 0) {
            int v = 0;
            if (std::FILE *f = std::fopen(dbg, "rb")) {
                if (std::fscanf(f, "%d", &v) != 1) v = 0;
                std::fclose(f);
            }
            s.rcdbg = v;
        }
    }
    if (s.stats < 0) {
        const char *v = std::getenv("TW05_GFX_STATS");
        s.stats = v ? std::max(1, std::atoi(v)) : 0;
    }
    if (!s.stats) return;
    ++s.st_flips;
    const auto now = std::chrono::steady_clock::now();
    if (s.st_t0.time_since_epoch().count() == 0) s.st_t0 = now;
    const double el = std::chrono::duration<double>(now - s.st_t0).count();
    if (el < 1.0) return;
    std::fprintf(stderr,
                 "[GFXSTAT] %.1f flips/s | draws %llu tris %llu (%.0f ms in draw incl. decode) | "
                 "tex decodes %llu (%.0f ms) | rt samples %llu (feedback %llu partial, %.1f Mpx copied) | "
                 "readbacks %llu (%.0f ms) | vsh gpu draws %llu, built %llu (%zu cached) | per %.2fs\n",
                 s.st_flips / el, (unsigned long long)s.st_draws, (unsigned long long)s.st_tris,
                 s.st_draw_ms, (unsigned long long)s.st_decodes, s.st_decode_ms, (unsigned long long)s.st_rt_samples,
                 (unsigned long long)s.st_fb_partial, static_cast<double>(s.st_fb_pixels) / 1e6,
                 (unsigned long long)s.st_readbacks, s.st_readback_ms, (unsigned long long)s.st_vsh_draws,
                 (unsigned long long)s.st_vsh_builds, s.programs.size(), el);
    std::fprintf(stderr, "[GFXSTAT] shaders: %zu programs, %zu fragment specialisations, %llu fs built, "
                 "%llu programs from disk (total)\n", s.programs.size(), s.fs_shaders.size(),
                 (unsigned long long)s.st_fs_builds, (unsigned long long)s.st_bin_loads);
    s.st_draws = s.st_tris = s.st_decodes = s.st_readbacks = s.st_flips = s.st_rt_samples = 0;
    s.st_fb_partial = s.st_fb_pixels = 0;
    s.st_vsh_draws = s.st_vsh_builds = 0;
    s.st_decode_ms = s.st_readback_ms = s.st_draw_ms = 0;
    s.st_t0 = now;
}

// Settings changed while the game runs (settings.h), from the guest thread:
// the executor takes the frame's and the filter at a flip, the window thread
// its own between frames.
struct Live {
    std::mutex mu;
    bool frame = false, wide = false, full = false, ultra = false;   // frame: set since the last flip
    float scale = 1.0f;
    std::atomic<int> aniso{0};            // wanted level; 0: unchanged
    std::atomic<int> vsync{-1}, window{-1};
    std::atomic<bool> reshape{false};     // the window takes the frame's new aspect
    std::atomic<int> window_now{-1};      // -1: no window yet
    std::atomic<int> fps{-1};             // -1: TW05_FPS not read yet
} live;

void apply_live() {
    if (const int a = live.aniso.exchange(0)) s.aniso = std::max<GLint>(1, std::min<GLint>(a, s.aniso_max));
    float scale;
    bool wide, full, ultra;
    {
        std::lock_guard<std::mutex> lk(live.mu);
        if (!live.frame) return;
        live.frame = false;
        scale = live.scale;
        wide = live.wide;
        full = live.full;
        ultra = live.ultra;
    }
    if (scale != s.scale) {
        // Every target is remade at the new size on its next use, from its
        // pixels in guest memory.
        for (auto &[va, t] : s.targets) {
            if (t.dirty) readback(va);
            else if (t.pending) complete_readback(va, t);
        }
        for (auto &[va, t] : s.targets) {
            drop_pending(t);
            if (t.fbo) gl.glDeleteFramebuffers(1, &t.fbo);
            if (t.color) gl.glDeleteTextures(1, &t.color);
            if (t.depth) gl.glDeleteRenderbuffers(1, &t.depth);
            if (t.pbo) gl.glDeleteBuffers(1, &t.pbo);
        }
        s.targets.clear();
        for (auto &[va, z] : s.zetas)
            if (z.rb) gl.glDeleteRenderbuffers(1, &z.rb);
        s.zetas.clear();
        s.scale = scale;
    }
    const uint32_t h = static_cast<uint32_t>(480.0f * scale + 0.5f);
    s.ultrawide = wide && ultra;
    const uint32_t w = frame_width(h, wide, ultrawide_now());
    const bool reshape = static_cast<uint64_t>(w) * s.out_h * 100 / h / s.out_w != 100;
    {
        std::lock_guard<std::mutex> lk(s.win_mu);
        s.out_w = w;
        s.out_h = h;
    }
    s.widescreen = wide || full;
    if (!s.widescreen) {
        s.ws_x = 1.0f;
        s.ws_l = s.ws_r = 0.0f;
    }
    if (reshape) live.reshape = true;
    std::fprintf(stderr, "[GFX] internal resolution x%.2f, frame %ux%u\n", scale, w, h);
}

// Before the presenter snapshots guest memory: write the surface back.
// Readbacks are deferred to here (or to a texture that reads a target's
// memory), so every target drawn this frame is written back now.
void host_present(Target &t);

// The surface the flip shows. Not simply the last one bound: a title that
// renders to a texture may start its next frame's off-screen pass before it
// flips (Tiger Woods PGA TOUR 2005 draws its front-end golfer into a 640x480
// target, composites that and the 2D menu into the back buffer, then begins
// the next golfer pass and only then swaps), and presenting the last bound
// target showed the golfer alone, never cleared, without background or menu.
// The frame on screen is the last target drawn that is never sampled.
// A flip that drew no frame-sized surface (only a small off-screen pass, on
// the menus' screen transitions) keeps the last frame shown, as the display
// would: presenting that pass flashed black around a pixelated golfer and
// resized the picture for a frame.
// Lines of this frame's text that lie across one another (not a line and its
// shadow, nor one that is faded out).
int crossed_lines() {
    int n = 0;
    auto line = [](const State::WsElem &e) { return !e.ghost && e.y1 - e.y0 <= 20.0f && e.x1 - e.x0 >= 1.5f * (e.y1 - e.y0); };
    for (size_t i = 0; i < s.ws_cur.size(); ++i) {
        const State::WsElem &a = s.ws_cur[i];
        if (!line(a)) continue;
        for (size_t j = i + 1; j < s.ws_cur.size(); ++j) {
            const State::WsElem &b = s.ws_cur[j];
            if (b.tex != a.tex || !line(b)) continue;
            if (std::fabs(a.x0 - b.x0) < 4.0f && std::fabs(a.x1 - b.x1) < 4.0f) continue;
            n += std::min(a.x1, b.x1) - std::max(a.x0, b.x0) > 8.0f &&
                 std::min(a.y1, b.y1) - std::max(a.y0, b.y0) > 0.4f * std::min(a.y1 - a.y0, b.y1 - b.y0);
        }
    }
    return n;
}

uint32_t present_target() {
    static uint32_t last_frame = 0;
    auto frame_sized = [](uint32_t va) {
        const auto it = s.targets.find(va);
        return it != s.targets.end() && it->second.fbo && it->second.width * 4 >= 640u * 3 &&
               it->second.height * 4 >= 480u * 3;
    };
    // A flip with nothing drawn since the last one shows the last frame
    // again. The swap still rotated the back buffer, and presenting that
    // put up whatever it held: leaving the attract demo, the loading
    // screen flipped empty frames between its own, and the old demo course
    // (its textures already reused by the load) flashed every other frame.
    static uint64_t last_seq = 0;
    const bool drew = s.render_seq != last_seq;
    last_seq = s.render_seq;
    s.flip_repeats = !drew && last_frame && frame_sized(last_frame);
    if (s.flip_repeats) return last_frame;
    // A loading screen over a scene that is still drawn: leaving the demo,
    // the title kept rendering the course (its textures already reused by
    // the load, so a blue sky and a mosaic) into one buffer while the
    // loading screen went to the other, and the two alternated every flip.
    // A real cut never swaps 2D and 3D frames on every flip, so while they
    // alternate the 3D ones are dropped and the last 2D frame stays up.
    static uint32_t hist = 0, flat_frame = 0;
    const bool world = s.ws_3d >= 150;
    hist = (hist << 1) | (world ? 1u : 0u);
    const bool alternating = (hist & 0xFu) == 0xAu || (hist & 0xFu) == 0x5u;
    if (!world && frame_sized(s.present_va ? s.present_va : s.current_va))
        flat_frame = s.present_va ? s.present_va : s.current_va;
    s.flip_repeats = world && alternating && flat_frame && frame_sized(flat_frame);
    if (s.flip_repeats) return flat_frame;
    // One screen's text over another's: between the scorecard and the money
    // breakdown the title draws a frame with the new panel and both screens'
    // lines. The picture before it stays up instead, for that one frame
    // (some screens' own lines touch too: they only start a frame later).
    static bool was_crossed = false;
    static uint64_t held_flip = 0;
    const bool crossed = crossed_lines() >= 2;
    s.flip_repeats = crossed && !was_crossed && s.flip_no >= held_flip + 30 && last_frame && frame_sized(last_frame);
    if (s.flip_repeats) held_flip = s.flip_no;
    was_crossed = crossed;
    if (s.flip_repeats) return last_frame;
    uint32_t va = s.current_va;
    if (s.present_va) {
        const auto it = s.targets.find(s.present_va);
        if (it != s.targets.end() && it->second.fbo && !sampled_now(it->second)) va = s.present_va;
    }
    if (frame_sized(va)) last_frame = va;
    else if (last_frame && frame_sized(last_frame)) va = last_frame;
    return va;
}

void be_present_sync() {
    line_queue.flush();
    if (!s.ready) return;
    const uint32_t present_va = present_target();
    {   // TW05_GFX_PRESENT_LOG=1: log each change of the surface shown.
        static const bool plog = [] { const char *v = std::getenv("TW05_GFX_PRESENT_LOG"); return v && *v == '1'; }();
        static uint32_t last = 0;
        if (plog && present_va != last) {
            const auto it = s.targets.find(present_va);
            std::fprintf(stderr, "[GFX] flip %llu shows %08X %ux%u (last bound %08X)\n",
                         static_cast<unsigned long long>(s.flip_no), present_va,
                         it != s.targets.end() ? it->second.width : 0, it != s.targets.end() ? it->second.height : 0,
                         s.current_va);
            last = present_va;
        }
    }
    if (s.host_present) {
        // Straight to the window. Last frame's readbacks land in guest
        // memory now (their fences long passed); this frame's start.
        const auto cur = s.targets.find(present_va);
        if (s.trace_active)
            std::fprintf(stderr, "[GFXTRACE] present %08X (last bound %08X, %zu targets)\n", present_va,
                         s.current_va, s.targets.size());
        for (auto &[va, t] : s.targets)
            if (t.pending && !t.dirty) complete_readback(va, t);
        if (cur != s.targets.end() && cur->second.fbo) host_present(cur->second);
        for (auto &[va, t] : s.targets) {
            if (!t.dirty) continue;
            // A target redrawn every few frames is read back every eighth:
            // anything that needs its pixels in guest memory sooner asks
            // (readback), and one the title stops drawing follows at once.
            if (s.async_rb && s.flip_no - t.bind_flip < 4 && s.flip_no - t.rb_flip < 8) continue;
            t.rb_flip = s.flip_no;
            if (s.async_rb) readback_async(va, t);
            else readback(va);
        }
        apply_live();
        bind_fbo(s.current_va);
        return;
    }
    // At a raised resolution the window gets the presented surface's
    // full-size pixels, not the guest-sized readback.
    const auto cur = s.targets.find(present_va);
    const bool hd = s.scale != 1.0f && cur != s.targets.end() && cur->second.fbo &&
                    cur->second.dirty && cur->second.bpp == 4;
    for (auto &[va, t] : s.targets)
        if (t.dirty) readback(va);
    if (!hd) {
        xbox_FramebufferWindowSetHostFrame(0, nullptr, 0, 0);
        return;
    }
    const Target &t = cur->second;
    // Stretched to the window's frame here (the anamorphic surface to 16:9),
    // so the presenter only copies rows.
    uint32_t fw = t.sw, fh = t.sh;
    if (s.out_w && s.out_h) {
        fw = s.out_w;
        fh = s.out_h;
        bind_staging(s.out, fw, fh);
        blit_color(t.fbo, t.sw, t.sh, s.out.fbo, fw, fh);
    } else {
        gl.glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    }
    s.host_frame.resize(static_cast<size_t>(fw) * fh);
    if (s.bgra_read) {
        // BGRA bytes are XRGB words: what the presenter takes.
        gl.glReadPixels(0, 0, static_cast<GLsizei>(fw), static_cast<GLsizei>(fh), GL_BGRA,
                        GL_UNSIGNED_BYTE, s.host_frame.data());
    } else {
        gl.glReadPixels(0, 0, static_cast<GLsizei>(fw), static_cast<GLsizei>(fh), GL_RGBA,
                        GL_UNSIGNED_BYTE, s.host_frame.data());
        for (uint32_t &p : s.host_frame)
            p = (p & 0xFF00FF00u) | ((p & 0xFFu) << 16) | ((p >> 16) & 0xFFu);
    }
    bind_fbo(s.current_va);
    xbox_FramebufferWindowSetHostFrame(present_va, s.host_frame.data(), fw, fh);
}

// ---------------------------------------------------------------------------
// Host window (RECOMP_HOST_PRESENT): SDL3, every platform. The executor
// thread owns it, presents into it and pumps its events.
// ---------------------------------------------------------------------------
uint64_t now_ms() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

// SDL keycode -> Win32 virtual key, as keyboard.h's map expects; 0 if none.
int vk_of(SDL_Keycode k) {
    if (k >= SDLK_A && k <= SDLK_Z) return static_cast<int>(k - SDLK_A) + 'A';
    if (k >= SDLK_0 && k <= SDLK_9) return static_cast<int>(k - SDLK_0) + '0';
    if (k >= SDLK_F1 && k <= SDLK_F12) return 0x70 + static_cast<int>(k - SDLK_F1);
    if (k >= SDLK_KP_1 && k <= SDLK_KP_9) return 0x61 + static_cast<int>(k - SDLK_KP_1);
    switch (k) {
    case SDLK_KP_0: return 0x60;
    case SDLK_BACKSPACE: return 0x08;
    case SDLK_TAB: return 0x09;
    case SDLK_RETURN: case SDLK_KP_ENTER: return 0x0D;
    case SDLK_LSHIFT: case SDLK_RSHIFT: return 0x10;
    case SDLK_LCTRL: case SDLK_RCTRL: return 0x11;
    case SDLK_LALT: case SDLK_RALT: return 0x12;
    case SDLK_PAUSE: return 0x13;
    case SDLK_CAPSLOCK: return 0x14;
    case SDLK_ESCAPE: return 0x1B;
    case SDLK_SPACE: return 0x20;
    case SDLK_PAGEUP: return 0x21;
    case SDLK_PAGEDOWN: return 0x22;
    case SDLK_END: return 0x23;
    case SDLK_HOME: return 0x24;
    case SDLK_LEFT: return 0x25;
    case SDLK_UP: return 0x26;
    case SDLK_RIGHT: return 0x27;
    case SDLK_DOWN: return 0x28;
    case SDLK_INSERT: return 0x2D;
    case SDLK_DELETE: return 0x2E;
    case SDLK_KP_MULTIPLY: return 0x6A;
    case SDLK_KP_PLUS: return 0x6B;
    case SDLK_KP_MINUS: return 0x6D;
    case SDLK_KP_PERIOD: return 0x6E;
    case SDLK_KP_DIVIDE: return 0x6F;
    case SDLK_SEMICOLON: return 0xBA;
    case SDLK_EQUALS: return 0xBB;
    case SDLK_COMMA: return 0xBC;
    case SDLK_MINUS: return 0xBD;
    case SDLK_PERIOD: return 0xBE;
    case SDLK_SLASH: return 0xBF;
    case SDLK_GRAVE: return 0xC0;
    case SDLK_LEFTBRACKET: return 0xDB;
    case SDLK_BACKSLASH: return 0xDC;
    case SDLK_RIGHTBRACKET: return 0xDD;
    case SDLK_APOSTROPHE: return 0xDE;
    default: return 0;
    }
}

// The side-specific code of a modifier (VK_LSHIFT ...), or 0.
int side_vk_of(SDL_Keycode k) {
    switch (k) {
    case SDLK_LSHIFT: return 0xA0;
    case SDLK_RSHIFT: return 0xA1;
    case SDLK_LCTRL: return 0xA2;
    case SDLK_RCTRL: return 0xA3;
    case SDLK_LALT: return 0xA4;
    case SDLK_RALT: return 0xA5;
    default: return 0;
    }
}

// Borderless covers the desktop as it is; fullscreen asks for the display.
void set_window_mode(int mode) {
    if (mode != kTwWindowed) {
        const SDL_DisplayMode *dm = nullptr;
        if (mode == kTwFullscreen) dm = SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(s.window));
        SDL_SetWindowFullscreenMode(s.window, dm);
    }
    SDL_SetWindowFullscreen(s.window, mode != kTwWindowed);
    live.window_now = mode;
}

void live_window() {
    if (const int v = live.vsync.exchange(-1); v >= 0) {
        s.vsync = v;
        SDL_GL_SetSwapInterval(v);
    }
    if (SDL_GetWindowFlags(s.window) & SDL_WINDOW_MINIMIZED) return;   // it would keep its size
    if (const int m = live.window.exchange(-1); m >= 0) set_window_mode(m);
    if (live.reshape.exchange(false) && !(SDL_GetWindowFlags(s.window) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED))) {
        int w = 0, h = 0;
        SDL_GetWindowSize(s.window, &w, &h);
        w = static_cast<int>(static_cast<uint64_t>(h) * s.out_w / s.out_h);
        SDL_SetWindowSize(s.window, w, h);
    }
}

// The window thread: makes the game's window, then pumps its events -- keys
// into the keyboard pad, F11 / Alt+Enter fullscreen, closing the window ends
// the run (as the Win32 window does) -- and shows the executor's title text.
void host_window_main() {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "[GFX] SDL video init failed: %s\n", SDL_GetError());
    } else {
        set_gl_attributes();
        // 480-line steps of the frame's aspect times RECOMP_WINDOW_SCALE
        // (default 2), made smaller until it fits.
        const char *e = std::getenv("RECOMP_WINDOW_SCALE");
        int scale = e ? std::atoi(e) : 2;
        if (scale < 1 || scale > 8) scale = 2;
        const int bw = static_cast<int>((static_cast<uint64_t>(s.out_w) * 480u + s.out_h / 2) / s.out_h);
        SDL_Rect usable{0, 0, 1920, 1040};
        SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable);
        while (scale > 1 && (bw * scale > usable.w - 16 || 480 * scale > usable.h - 48)) --scale;
#if defined(__ANDROID__)
        // The activity's surface, landscape, the whole screen.
        (void)bw;
        SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
        s.window = SDL_CreateWindow("Tiger Woods PGA TOUR 2005", 0, 0,
                                    SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
#else
        s.window = SDL_CreateWindow("Tiger Woods PGA TOUR 2005", bw * scale, 480 * scale,
                                    SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
#endif
        // RECOMP_FULLSCREEN: 0, 1 (borderless) or exclusive.
        if (s.window) {
            const int m = tw_gfx_window_mode();
            if (m != kTwWindowed) set_window_mode(m);
            live.window_now = m;
        }
    }
    {
        std::lock_guard<std::mutex> lk(s.win_mu);
        s.win_done = true;
    }
    s.win_cv.notify_all();
    if (!s.window) return;
    {
        // RECOMP_VSYNC (default 1): swap on vertical blank; 0 never waits.
        const char *v = std::getenv("RECOMP_VSYNC");
        s.vsync = v && v[0] == '0' ? 0 : 1;
        // The game window's context: made here, lent (not current anywhere)
        // while the executor makes its own as a share of it (see init_gl),
        // then taken back for good.
        SDL_GLContext wc = SDL_GL_CreateContext(s.window);
        if (!wc) std::fprintf(stderr, "[GFX] window context failed: %s\n", SDL_GetError());
        if (wc) SDL_GL_MakeCurrent(s.window, nullptr);
        std::unique_lock<std::mutex> lk(s.win_mu);
        s.win_ctx = wc;
        s.share_ready = true;
        s.p_cv.notify_all();
        s.p_cv.wait(lk, [] { return s.win_ctx_ready; });   // GL entry points loaded
    }
    const bool can_draw = s.win_ctx && SDL_GL_MakeCurrent(s.window, s.win_ctx);
    GLuint prog = 0, vao = 0, touch_prog = 0;
    if (can_draw) {
        SDL_GL_SetSwapInterval(s.vsync);
        prog = window_program();
        touch_prog = touch_program();
        gl.glGenVertexArrays(1, &vao);
    }
    uint64_t seen = 0;
    bool redraw = false, logged = false;
    SDL_Event ev;
    for (;;) {
        // The newest published frame: wait for one up to 10 ms, then pump.
        int i = -1;
        {
            std::unique_lock<std::mutex> lk(s.win_mu);
            s.p_cv.wait_for(lk, std::chrono::milliseconds(10), [&] { return s.p_seq != seen; });
            if ((s.p_seq != seen || redraw) && s.p_latest >= 0) {
                i = s.p_latest;
                s.p_reading = i;
                seen = s.p_seq;
            }
        }
        redraw = false;
        if (i >= 0 && can_draw && prog) {
            State::PresentBuf &b = s.pbuf[i];
            if (b.ready) gl.glWaitSync(b.ready, 0, ~0ull);   // GL_TIMEOUT_IGNORED
            int ww = 0, wh = 0;
            SDL_GetWindowSizeInPixels(s.window, &ww, &wh);
            gl.glBindFramebuffer(GL_FRAMEBUFFER, 0);
            gl.glViewport(0, 0, ww, wh);
            gl.glClearColor(0, 0, 0, 1);
            gl.glClear(GL_COLOR_BUFFER_BIT);
            if (ww > 0 && wh > 0) {
                int w = ww, h = static_cast<int>(static_cast<int64_t>(ww) * b.ah / b.aw);
                if (h > wh) {
                    h = wh;
                    w = static_cast<int>(static_cast<int64_t>(wh) * b.aw / b.ah);
                }
                gl.glViewport((ww - w) / 2, (wh - h) / 2, w, h);
                gl.glUseProgram(prog);
                gl.glBindVertexArray(vao);
                gl.glActiveTexture(GL_TEXTURE0);
                gl.glBindTexture(GL_TEXTURE_2D, b.tex);
                gl.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                draw_touch_overlay(touch_prog, vao, ww, wh);
            }
            GLsync done = gl.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            gl.glFlush();
            static int drawn_n;
            if (!logged && ++drawn_n == 600) {
                logged = true;
                GLint samples = 0, sbuf = 0;
                gl.glGetIntegerv(GL_SAMPLES, &samples);
                gl.glGetIntegerv(GL_SAMPLE_BUFFERS, &sbuf);
                const GLenum err = gl.glGetError();
                uint8_t px[4] = {};
                gl.glReadPixels(ww / 2, wh / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
                std::fprintf(stderr, "[GFX] window surface: %dx%d px, sample buffers %d, samples %d, GL error 0x%X, "
                             "centre %02X%02X%02X (frame %d, tex %u)\n",
                             ww, wh, sbuf, samples, err, px[0], px[1], px[2], i, b.tex);
            }
            if (!SDL_GL_SwapWindow(s.window)) {
                static bool told;
                if (!told) std::fprintf(stderr, "[GFX] swap failed: %s\n", SDL_GetError());
                told = true;
            }
            std::lock_guard<std::mutex> lk(s.win_mu);
            if (b.done) gl.glDeleteSync(b.done);
            b.done = done;
            s.p_reading = -1;
        }
        live_window();
        if (s.win_title_dirty.exchange(false)) {
            std::string t;
            {
                std::lock_guard<std::mutex> lk(s.win_mu);
                t = s.win_title;
            }
            SDL_SetWindowTitle(s.window, t.c_str());
        }
        while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_EXPOSED:
            redraw = true;
            break;
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            std::fprintf(stderr, "[GFX] window closed: exiting\n");
            tw_settings_save();
            recomp_exit_hook_run("window");
            tw_async_log_drain();   // _Exit would lose the line above
            std::_Exit(0);
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            xbox_InputKeysClear();
            break;
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: {
            int fw = 0, fh = 0;
            SDL_GetWindowSizeInPixels(s.window, &fw, &fh);
            tw_touch_event(ev, fw, fh);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            // Only where a key binding names one. VK_LBUTTON ...: left, middle, right, X1, X2.
            static constexpr int kVk[] = {0, 0x01, 0x04, 0x02, 0x05, 0x06};
            if (ev.button.which != SDL_TOUCH_MOUSEID && ev.button.button < std::size(kVk))
                xbox_InputKeySet(kVk[ev.button.button], ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? 1 : 0);
            break;
        }
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            const bool down = ev.type == SDL_EVENT_KEY_DOWN;
            if (down && !ev.key.repeat &&
                (ev.key.key == SDLK_F11 || (ev.key.key == SDLK_RETURN && (ev.key.mod & SDL_KMOD_ALT)))) {
                set_window_mode(live.window_now == kTwWindowed ? kTwBorderless : kTwWindowed);
                break;
            }
            if (const int vk = vk_of(ev.key.key)) xbox_InputKeySet(vk, down ? 1 : 0);
            if (const int side = side_vk_of(ev.key.key)) xbox_InputKeySet(side, down ? 1 : 0);
            break;
        }
        default:
            break;
        }
        }
    }
}

// RECOMP_FB_DUMP with RECOMP_FB_WINDOW_DUMP_EVERY=<flips>: the frame as the
// window shows it (out_w x out_h) as a 24-bit BMP. A debug aid; reads back
// synchronously.
// The target stretched to w x h, read back (synchronously) and written to
// path as a 24-bit BMP.
bool write_target_bmp(const Target &t, State::Staging &st, uint32_t w, uint32_t h, const char *path) {
    bind_staging(st, w, h);
    blit_color(t.fbo, t.sw, t.sh, st.fbo, w, h);
    s.host_frame.resize(static_cast<size_t>(w) * h);
    gl.glReadPixels(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                    s.bgra_read ? GL_BGRA : GL_RGBA, GL_UNSIGNED_BYTE, s.host_frame.data());
    std::FILE *f = std::fopen(path, "wb");
    if (!f) return false;
    const uint32_t row = (w * 3u + 3u) & ~3u, img = row * h, total = 54u + img;
    uint8_t hdr[54] = {'B', 'M'};
    std::memcpy(hdr + 2, &total, 4);
    hdr[10] = 54;
    hdr[14] = 40;
    std::memcpy(hdr + 18, &w, 4);
    std::memcpy(hdr + 22, &h, 4);
    hdr[26] = 1;
    hdr[28] = 24;
    std::memcpy(hdr + 34, &img, 4);
    std::fwrite(hdr, 1, sizeof hdr, f);
    std::vector<uint8_t> line(row, 0);
    const int r = s.bgra_read ? 2 : 0, b = s.bgra_read ? 0 : 2;
    for (uint32_t y = h; y-- > 0;) {   // BMP rows bottom-up; GL row 0 is the top
        const auto *src = reinterpret_cast<const uint8_t *>(&s.host_frame[static_cast<size_t>(y) * w]);
        for (uint32_t x = 0; x < w; ++x, src += 4) {
            line[x * 3 + 0] = src[b];
            line[x * 3 + 1] = src[1];
            line[x * 3 + 2] = src[r];
        }
        std::fwrite(line.data(), 1, row, f);
    }
    std::fclose(f);
    return true;
}

void host_dump(const Target &t) {
    if (write_target_bmp(t, s.out, s.out_w, s.out_h, s.dump_path))
        std::fprintf(stderr, "[GFX] wrote %s (%ux%u)\n", s.dump_path, s.out_w, s.out_h);
}

// TW05_CAPTURE: the flag file is looked for every 15 flips, then every flip
// while capturing (so removing it stops the sequence on the next one).
void host_capture(const Target &t) {
    if (!s.cap_flag) return;
    if (!s.capturing && ++s.cap_tick % 15 != 0) return;
    std::FILE *f = std::fopen(s.cap_flag, "rb");
    s.capturing = f != nullptr;
    if (f) std::fclose(f);
    if (!s.capturing) return;
    char path[600];
    std::snprintf(path, sizeof path, "%s_%05u.bmp", s.cap_flag, s.cap_n);
    if (write_target_bmp(t, s.cap, 480, 270, path))
        std::fprintf(stderr, "[CAP] %u t=%llu ms\n", s.cap_n++, static_cast<unsigned long long>(now_ms()));
}

// Window present: the target as a textured quad. Not glBlitFramebuffer:
// a scaling blit into a multisampled window surface (a driver's forced
// antialiasing) is an error and the window stays black.
constexpr const char *kPresentVs = R"(
out vec2 v_pt;
uniform vec4 u_src;   // the part shown (present_crop): x0 y0 x1 y1, 0..1
uniform float u_xs;   // x scale about the centre (16:9 movie overlay); 1
void main() {
    vec2 p = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));
    v_pt = mix(u_src.xy, u_src.zw, vec2(p.x, 1.0 - p.y));   // guest row 0 (texture row 0) at the top
    gl_Position = vec4((p.x * 2.0 - 1.0) * u_xs, p.y * 2.0 - 1.0, 0.0, 1.0);
}
)";
constexpr const char *kPresentFs = R"(
in vec2 v_pt;
uniform sampler2D u_frame;
uniform vec4 u_src;
out vec4 o_color;
uniform float u_alpha;   // 0: opaque frame; 1: the overlay's own alpha
void main() {
    // Filter only inside the crop: its first row blended with the row
    // above the safe area, where a movie's quad overhangs (a white line
    // along the top of the window).
    vec2 ht = 0.5 / vec2(textureSize(u_frame, 0));
    vec2 lo = min(u_src.xy, u_src.zw) + ht, hi = max(u_src.xy, u_src.zw) - ht;
    vec4 c = texture(u_frame, clamp(v_pt, lo, hi));
    o_color = vec4(c.rgb, mix(1.0, c.a, u_alpha));
}
)";

constexpr const char *kWindowVs = R"(
out vec2 v_pt;
void main() {
    vec2 p = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));
    v_pt = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
constexpr const char *kWindowFs = R"(
in vec2 v_pt;
uniform sampler2D u_frame;
out vec4 o_color;
void main() { o_color = vec4(texture(u_frame, v_pt).rgb, 1.0); }
)";

// Touch overlay shapes (touch_pad.cpp): one quad per shape, a rounded
// rectangle (a circle when its radius is the half extent) by distance.
constexpr const char *kTouchVs = R"(
uniform vec4 u_rect;   // NDC x0 y0 x1 y1
out vec2 v_t;
void main() {
    vec2 p = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));
    v_t = p * 2.0 - 1.0;
    gl_Position = vec4(mix(u_rect.xy, u_rect.zw, p), 0.0, 1.0);
}
)";
constexpr const char *kTouchFs = R"(
in vec2 v_t;
uniform vec2 u_half;     // half extents in pixels (quad is 2 px larger)
uniform float u_radius;
uniform vec4 u_color;
out vec4 o_color;
void main() {
    vec2 q = abs(v_t * (u_half + 2.0)) - (u_half - vec2(u_radius));
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - u_radius;
    float fill = clamp(0.5 - d, 0.0, 1.0);
    float edge = clamp(1.5 - abs(d + 1.5), 0.0, 1.0);   // a 3 px rim
    o_color = vec4(mix(u_color.rgb, vec3(1.0), edge * 0.5),
                   fill * min(1.0, u_color.a + edge * 0.35));
}
)";

GLuint touch_program() {
    GLuint vs = compile(GL_VERTEX_SHADER, kTouchVs);
    GLuint fs = compile(GL_FRAGMENT_SHADER, kTouchFs);
    GLuint p = link_program(vs, fs);
    if (vs) gl.glDeleteShader(vs);
    if (fs) gl.glDeleteShader(fs);
    return p;
}

// Window thread: the overlay over the whole window (not the letterboxed
// frame), after the frame quad.
void draw_touch_overlay(GLuint prog, GLuint vao, int ww, int wh) {
    TouchShape sh[24];
    const int n = tw_touch_shapes(sh, 24, ww, wh);
    if (!n || !prog) return;
    gl.glViewport(0, 0, ww, wh);
    gl.glUseProgram(prog);
    gl.glBindVertexArray(vao);
    gl.glEnable(GL_BLEND);
    gl.glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    const GLint l_rect = gl.glGetUniformLocation(prog, "u_rect");
    const GLint l_half = gl.glGetUniformLocation(prog, "u_half");
    const GLint l_rad = gl.glGetUniformLocation(prog, "u_radius");
    const GLint l_col = gl.glGetUniformLocation(prog, "u_color");
    const float sx = 2.0f / static_cast<float>(ww), sy = 2.0f / static_cast<float>(wh);
    for (int i = 0; i < n; ++i) {
        const float hw = sh[i].hw + 2.0f, hh = sh[i].hh + 2.0f;
        const float r[4] = {(sh[i].cx - hw) * sx - 1.0f, 1.0f - (sh[i].cy + hh) * sy,
                            (sh[i].cx + hw) * sx - 1.0f, 1.0f - (sh[i].cy - hh) * sy};
        gl.glUniform4fv(l_rect, 1, r);
        gl.glUniform2f(l_half, sh[i].hw, sh[i].hh);
        gl.glUniform1f(l_rad, sh[i].radius);
        gl.glUniform4fv(l_col, 1, sh[i].rgba);
        gl.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    gl.glDisable(GL_BLEND);
}

// Built in the window thread's context (programs are shared, but this one
// keeps its uniforms to itself).
GLuint window_program() {
    GLuint vs = compile(GL_VERTEX_SHADER, kWindowVs);
    GLuint fs = compile(GL_FRAGMENT_SHADER, kWindowFs);
    GLuint p = link_program(vs, fs);
    if (vs) gl.glDeleteShader(vs);
    if (fs) gl.glDeleteShader(fs);
    if (p) {
        gl.glUseProgram(p);
        gl.glUniform1i(gl.glGetUniformLocation(p, "u_frame"), 0);
    }
    return p;
}

GLuint present_program() {
    if (s.present_prog) return s.present_prog;
    GLuint vs = compile(GL_VERTEX_SHADER, kPresentVs);
    GLuint fs = compile(GL_FRAGMENT_SHADER, kPresentFs);
    s.present_prog = link_program(vs, fs);
    if (vs) gl.glDeleteShader(vs);
    if (fs) gl.glDeleteShader(fs);
    if (s.present_prog) {
        gl.glUseProgram(s.present_prog);
        gl.glUniform1i(gl.glGetUniformLocation(s.present_prog, "u_frame"), 0);
    }
    return s.present_prog;
}

// The part of the flipped target the window shows. Whole, except in 16:9:
// there the frame is cropped to the clip most of this frame's draws used.
// TW05 draws its game screens inside a 576x448 TV-safe area at +32,+16 of a
// 640x480 buffer and leaves the rest black, which a TV's overscan hid; in a
// window those were black bars on every side. Only a margin is cropped (the
// clip covers at least 3/4 of the buffer each way), so a frame that drew
// one small inset is shown whole. The next frame's perspective scale
// follows the crop's aspect (ws_x), so the 3D keeps its proportions.
struct Crop { uint32_t x0, y0, x1, y1; };
Crop present_crop(Target &t) {
    static Crop shown{0, 0, 0, 0};
    static uint32_t shown_w = 0, shown_h = 0;
    if (s.flip_repeats && shown_w == t.width && shown_h == t.height) {
        // An earlier frame again: it keeps its crop, and the menu layout
        // keeps the last shown frame's panels. Rotating them here left the
        // next frame nothing to classify by (or, after a dropped 3D frame,
        // the in-play rules), so a loading screen's pieces jumped between
        // centred and pinned; 30 empty flips also took the crop off.
        s.ws_cur.clear();
        s.ws_open = -1;
        s.ws_3d = 0;
        s.ws_ui_seen = false;
        s.ws_cross.clear();
        s.ws_sides = 0;
        return shown;
    }
    Crop c{0, 0, t.width, t.height};
    const Target::DrawClip *top = nullptr;
    for (const auto &k : t.clips)
        if (k.draws && (!top || k.draws > top->draws)) top = &k;
    if (s.widescreen && top) {
        const uint32_t x1 = std::min(top->x1, t.width), y1 = std::min(top->y1, t.height);
        if (x1 > top->x0 && y1 > top->y0 && (x1 - top->x0) * 4 >= t.width * 3 &&
            (y1 - top->y0) * 4 >= t.height * 3)
            c = {top->x0, top->y0, x1, y1};
    }
    for (auto &k : t.clips) k = {};
    {   // Steady: a new crop takes over only once 30 frames in a row want it
        // (a menu transition's few full-screen frames made the picture jump).
        static Crop held{0, 0, 0, 0}, cand{0, 0, 0, 0};
        static uint32_t held_w = 0, held_h = 0, run = 0;
        auto same = [](const Crop &a, const Crop &b) { return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1; };
        if (held_w != t.width || held_h != t.height || held.x1 == 0) {
            held = c; held_w = t.width; held_h = t.height; run = 0;
        } else if (!same(c, held)) {
            run = same(c, cand) ? run + 1 : 1;
            cand = c;
            if (run >= 30) { held = c; run = 0; }
            else c = held;
        } else {
            run = 0;
        }
    }
    if (s.widescreen) {
        s.ws_l = static_cast<float>(c.x0);
        s.ws_r = static_cast<float>(c.x1);
        s.ws_prev.swap(s.ws_cur);
        s.ws_cur.clear();
        s.ws_open = -1;
    }
    {   // A course frame has hundreds of 3D draws; a menu's golfer or
        // spinning ball a few dozen.
        static uint64_t world_flip = 0;
        const bool course = s.ws_3d >= 150;
        // Fewer in a close-up (a Skillzone flag) or indoors (the Hall of
        // Legends: 27), where the HUD took menu rules and its money panel
        // jumped inwards. What tells them from a menu is the menu's backdrop.
        s.ws_world = course || (s.ws_3d >= 5 && !s.ws_backdrop);
        s.ws_3d = 0;
        s.ws_backdrop = false;
        s.ws_title.clear();
        s.ws_tabs_prev = s.ws_tabs;
        s.ws_tabs = false;
        s.ws_side_prev = s.ws_side;
        s.ws_side = State::WsBox{};
        s.ws_ui_seen = false;
        s.ws_cross_prev.swap(s.ws_cross);
        s.ws_cross.clear();
        s.ws_sides_prev = s.ws_sides;
        s.ws_sides = 0;
        if (course) world_flip = s.flip_no + 1;
        g_in_world.store(world_flip && s.flip_no + 1 - world_flip < 30, std::memory_order_relaxed);
    }
    if (s.widescreen) {   // the next frame's shape, and its 3D's
        if (s.ultrawide) {
            const uint32_t w = frame_width(s.out_h, true, ultrawide_now());
            std::lock_guard<std::mutex> lk(s.win_mu);
            s.out_w = w;
        }
        s.ws_x = static_cast<float>(c.x1 - c.x0) / static_cast<float>(c.y1 - c.y0) *
                 static_cast<float>(s.out_h) / static_cast<float>(s.out_w);
    }
    shown = c;
    shown_w = t.width;
    shown_h = t.height;
    return c;
}

// The flipped target, letterboxed into the window at the frame's aspect,
// then a swap. Draw state is set again by the next draw (apply_state).
void host_present(Target &t) {
    if (s.dump_path && s.dump_every && ++s.dump_n % s.dump_every == 0) host_dump(t);
    host_capture(t);
    const uint32_t aw = s.out_w, ah = s.out_h;   // this frame's; present_crop sets the next one's
    const Crop crop = present_crop(t);
    const uint32_t cw = scaled(crop.x1) - scaled(crop.x0), ch = scaled(crop.y1) - scaled(crop.y0);
    // A buffer the window thread is neither showing next nor drawing from.
    int bi = 0;
    {
        std::lock_guard<std::mutex> lk(s.win_mu);
        while (bi == s.p_latest || bi == s.p_reading) ++bi;
    }
    State::PresentBuf &pb = s.pbuf[bi];
    if (pb.done) {
        gl.glWaitSync(pb.done, 0, ~0ull);   // its last sampling, on the GPU
        gl.glDeleteSync(pb.done);
        pb.done = nullptr;
    }
    if (pb.ready) {
        gl.glDeleteSync(pb.ready);   // published but never shown
        pb.ready = nullptr;
    }
    if (pb.w != cw || pb.h != ch) {
        if (!pb.tex) gl.glGenTextures(1, &pb.tex);
        gl.glBindTexture(GL_TEXTURE_2D, pb.tex);
        gl.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA8), static_cast<GLsizei>(cw),
                        static_cast<GLsizei>(ch), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_LINEAR));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_LINEAR));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(GL_CLAMP_TO_EDGE));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(GL_CLAMP_TO_EDGE));
        if (!pb.fbo) gl.glGenFramebuffers(1, &pb.fbo);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, pb.fbo);
        gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pb.tex, 0);
        pb.w = cw;
        pb.h = ch;
    }
    const bool scissor = gl.glIsEnabled(GL_SCISSOR_TEST) != 0;
    if (scissor) gl.glDisable(GL_SCISSOR_TEST);
    gl.glColorMask(1, 1, 1, 1);
    gl.glBindFramebuffer(GL_FRAMEBUFFER, pb.fbo);
    gl.glViewport(0, 0, static_cast<GLsizei>(cw), static_cast<GLsizei>(ch));
    if (const GLuint prog = present_program()) {
        gl.glDisable(GL_BLEND);
        gl.glDisable(GL_DEPTH_TEST);
        gl.glDisable(GL_STENCIL_TEST);
        gl.glDisable(GL_CULL_FACE);
        gl.glUseProgram(prog);
        gl.glBindVertexArray(s.vao);
        gl.glActiveTexture(GL_TEXTURE0);
        gl.glBindTexture(GL_TEXTURE_2D, t.color);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_LINEAR));
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_LINEAR));
        const GLint alpha = gl.glGetUniformLocation(prog, "u_alpha");
        gl.glUniform1f(alpha, 0.0f);
        // The crop, as texture coordinates of the target (and of the
        // overlay below, which is in the same pixels).
        const float tw = static_cast<float>(t.width), th = static_cast<float>(t.height);
        const float src[4] = {crop.x0 / tw, crop.y0 / th, crop.x1 / tw, crop.y1 / th};
        gl.glUniform4fv(gl.glGetUniformLocation(prog, "u_src"), 1, src);
        gl.glUniform1f(gl.glGetUniformLocation(prog, "u_xs"), 1.0f);
        gl.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        // The video overlay (movies), in the flipped surface's pixels.
        s.ov_px.resize(static_cast<size_t>(t.width) * t.height);
        if (xbox_PvideoHostOverlay(s.ov_px.data(), t.width, t.height)) {
            s.rgba.resize(s.ov_px.size() * 4);
            for (size_t i = 0; i < s.ov_px.size(); ++i) {
                const uint32_t c = s.ov_px[i];
                s.rgba[i * 4 + 0] = static_cast<uint8_t>(c >> 16);
                s.rgba[i * 4 + 1] = static_cast<uint8_t>(c >> 8);
                s.rgba[i * 4 + 2] = static_cast<uint8_t>(c);
                s.rgba[i * 4 + 3] = static_cast<uint8_t>(c >> 24);
            }
            if (!s.ov_tex) gl.glGenTextures(1, &s.ov_tex);
            gl.glBindTexture(GL_TEXTURE_2D, s.ov_tex);
            if (s.ov_w != t.width || s.ov_h != t.height) {
                gl.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA8), static_cast<GLsizei>(t.width),
                                static_cast<GLsizei>(t.height), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_LINEAR));
                gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_LINEAR));
                gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(GL_CLAMP_TO_EDGE));
                gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(GL_CLAMP_TO_EDGE));
                s.ov_w = t.width;
                s.ov_h = t.height;
            }
            gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(t.width),
                               static_cast<GLsizei>(t.height), GL_RGBA, GL_UNSIGNED_BYTE, s.rgba.data());
            gl.glEnable(GL_BLEND);
            gl.glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            gl.glBlendEquation(0x8006u);   // GL_FUNC_ADD
            gl.glUniform1f(alpha, 1.0f);
            // 16:9: a movie is 4:3, pillarboxed, not stretched.
            gl.glUniform1f(gl.glGetUniformLocation(prog, "u_xs"), s.widescreen ? s.ws_x : 1.0f);
            gl.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            gl.glUniform1f(gl.glGetUniformLocation(prog, "u_xs"), 1.0f);
            gl.glDisable(GL_BLEND);
        }
        gl.glBindTexture(GL_TEXTURE_2D, s.bound_tex);
    }
    pb.ready = gl.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    gl.glFlush();   // the window thread's context waits on this fence
    {
        std::lock_guard<std::mutex> lk(s.win_mu);
        pb.aw = aw;
        pb.ah = ah;
        s.p_latest = bi;
        ++s.p_seq;
    }
    s.p_cv.notify_all();
    const uint32_t m = s.color_mask;
    gl.glColorMask((m & 0x00010000u) != 0, (m & 0x00000100u) != 0, (m & 0x00000001u) != 0,
                   (m & 0x01000000u) != 0);
    if (scissor) gl.glEnable(GL_SCISSOR_TEST);
    // Title bar: flips per second, as the Win32 window shows.
    ++s.win_flips;
    const uint64_t now = now_ms();
    if (!s.win_t0) s.win_t0 = now;
    if (now - s.win_t0 >= 1000) {
        if (live.fps < 0) {   // TW05_FPS=0: the bare name
            const char *v = std::getenv("TW05_FPS");
            live.fps = v && *v == '0' ? 0 : 1;
        }
        char tb[96] = "Tiger Woods PGA TOUR 2005";
        if (live.fps)
            std::snprintf(tb, sizeof tb, "Tiger Woods PGA TOUR 2005 | %ux%u | FPS: %.1f", t.sw, t.sh,
                          s.win_flips * 1000.0 / static_cast<double>(now - s.win_t0));
        {
            std::lock_guard<std::mutex> lk(s.win_mu);
            s.win_title = tb;
        }
        s.win_title_dirty = true;   // shown by the window thread
        s.win_flips = 0;
        s.win_t0 = now;
    }
}

// ---------------------------------------------------------------------------
// Vertex programs on the GPU: NV2A microcode -> GLSL.
//
// Each program (by content) and attribute layout gets its own vertex shader,
// linked with the shared fragment shader. The translation follows the
// executor's interpreter exactly: the same instruction fields, MAC and ILU
// both reading their sources before either writes, a paired ILU writing R1,
// out-of-range constant reads taking c[0], and the CPU path's epilogue
// (oPos.w = +0 drawn as 1, anti-aliasing scale, near-plane clip skipped for
// w = 1, colour clamp, fog factor).
// ---------------------------------------------------------------------------
uint32_t vsh_field(const uint32_t *w, int dw, int lo, int width) {
    return (w[dw] >> lo) & ((1u << width) - 1u);
}

const char *vsh_mask(uint32_t m) {
    static const char *const k[16] = {"",    ".w",   ".z",   ".zw",  ".y",  ".yw",
                                      ".yz", ".yzw", ".x",   ".xw",  ".xz", ".xzw",
                                      ".xy", ".xyw", ".xyz", ".xyzw"};
    return k[m & 15];
}

std::string vsh_src(const uint32_t *w, int which) {
    uint32_t neg, swz, mux, reg;
    if (which == 0) {
        neg = vsh_field(w, 1, 8, 1); swz = vsh_field(w, 1, 0, 8);
        mux = vsh_field(w, 2, 26, 2); reg = vsh_field(w, 2, 28, 4);
    } else if (which == 1) {
        neg = vsh_field(w, 2, 25, 1); swz = vsh_field(w, 2, 17, 8);
        mux = vsh_field(w, 2, 11, 2); reg = vsh_field(w, 2, 13, 4);
    } else {
        neg = vsh_field(w, 2, 10, 1); swz = vsh_field(w, 2, 2, 8);
        mux = vsh_field(w, 3, 28, 2);
        reg = (vsh_field(w, 2, 0, 2) << 2) | vsh_field(w, 3, 30, 2);
    }
    std::string r;
    if (mux == 1) {
        r = "R" + std::to_string(reg <= 12 ? reg : 0);   // 12 is oPos; 13..15 read R0
    } else if (mux == 2) {
        r = "v" + std::to_string(vsh_field(w, 1, 9, 4));
    } else {
        const uint32_t c = vsh_field(w, 1, 13, 8);
        if (vsh_field(w, 3, 1, 1))
            r = "c[ci(A0 + " + std::to_string(c) + ")]";
        else
            r = "c[" + std::to_string(c < 192 ? c : 0) + "]";
    }
    if (swz != 0x1B) {
        static const char sw[] = "xyzw";
        r += '.';
        r += sw[(swz >> 6) & 3];
        r += sw[(swz >> 4) & 3];
        r += sw[(swz >> 2) & 3];
        r += sw[swz & 3];
    }
    return neg ? "(-" + r + ")" : r;
}

// Attribute input kinds, part of the shader key.
enum : uint8_t { kAttrConst = 0, kAttrPlain = 1, kAttrColor = 2, kAttrCmp = 3 };

std::string vsh_translate(const uint32_t (*ins)[4], uint32_t n, const uint8_t kind[16], bool clip_dist) {
    std::string g;
    g.reserve(8192);
    g += "layout(std140) uniform Consts { vec4 c[192]; };\n";
    for (int k = 0; k < 16; ++k)
        g += "layout(location = " + std::to_string(k) + ") in " +
             (kind[k] == kAttrCmp ? "uint" : "vec4") + " a_v" + std::to_string(k) + ";\n";
    g += R"(out vec4 v_color;
out vec4 v_specular;
out vec3 v_uv;           // xy, q (PROJECT2D divides by q per pixel)
out vec4 v_uv1, v_uv2, v_uv3;
out float v_fog;
int ci(int i) { return (i < 0 || i >= 192) ? 0 : i; }
float rcc(float x) {
    float f = 1.0 / x;
    float a = clamp(abs(f), 5.42101e-20, 1.884467e19);
    return f < 0.0 ? -a : a;
}
vec4 vexp(float x) { float f = floor(x); return vec4(exp2(f), x - f, exp2(x), 1.0); }
vec4 vlog(float x) {
    float ax = abs(x);
    if (ax == 0.0) { float ni = uintBitsToFloat(0xFF800000u); return vec4(ni, 1.0, ni, 1.0); }
    float e = floor(log2(ax));
    return vec4(e, ax / exp2(e), log2(ax), 1.0);
}
vec4 vlit(vec4 s) {
    float nh = max(s.y, 0.0), p = clamp(s.w, -127.9961, 127.9961);
    float sp = s.x > 0.0 ? (nh > 0.0 ? pow(nh, p) : (p == 0.0 ? 1.0 : 0.0)) : 0.0;
    return vec4(1.0, max(s.x, 0.0), sp, 1.0);
}
vec4 cmp(uint u) {
    return vec4(float(int(u << 21u) >> 21) / 1023.0, float(int(u << 10u) >> 21) / 1023.0,
                float(int(u) >> 22) / 511.0, 1.0);
}
float fog_factor(float d) {
    int m = u_fi.w;
    if (m == 0) return 1.0;
    float px = u_fogp.x, py = u_fogp.y, f;
    if ((m & 3) == 2) f = px + exp2(d * py * 16.0) - 1.5;
    else if ((m & 3) == 3) f = px + exp2(-d * d * py * py * 32.0) - 1.5;
    else f = px + d * py - 1.0;
    if ((m & 4) != 0) f = abs(f);
    if (isnan(f)) f = 1.0;
    return clamp(f, 0.0, 1.0);
}
void main() {
)";
    for (int k = 0; k < 16; ++k) {
        const std::string a = "a_v" + std::to_string(k);
        g += "    vec4 v" + std::to_string(k) + " = " +
             (kind[k] == kAttrCmp ? "cmp(" + a + ")" : kind[k] == kAttrColor ? a + ".zyxw" : a) + ";\n";
    }
    g += "    vec4 R0 = vec4(0.0), R1 = R0, R2 = R0, R3 = R0, R4 = R0, R5 = R0, R6 = R0, R7 = R0,"
         " R8 = R0, R9 = R0, R10 = R0, R11 = R0, R12 = R0;\n"
         "    vec4 O1 = R0, O2 = R0, O3 = vec4(0.0, 0.0, 0.0, 1.0), O4 = O3, O5 = R0, O6 = R0,"
         " O7 = R0, O8 = R0, O9 = O3, O10 = O3, O11 = O3, O12 = O3;\n"
         "    int A0 = 0;\n";
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t *w = ins[i];
        const uint32_t mac = vsh_field(w, 1, 21, 4), ilu = vsh_field(w, 1, 25, 3);
        const uint32_t mac_mask = vsh_field(w, 3, 24, 4), ilu_mask = vsh_field(w, 3, 16, 4);
        const uint32_t tdst = vsh_field(w, 3, 20, 4);
        const uint32_t omask = vsh_field(w, 3, 12, 4), oaddr = vsh_field(w, 3, 3, 8);
        const bool to_o = vsh_field(w, 3, 11, 1) != 0, from_ilu = vsh_field(w, 3, 2, 1) != 0;
        const bool ra = mac != 0, rb = mac == 2 || (mac >= 4 && mac <= 12),
                   rc = mac == 3 || mac == 4 || ilu != 0;
        g += "    {\n";
        if (ra) g += "        vec4 A = " + vsh_src(w, 0) + ";\n";
        if (rb) g += "        vec4 B = " + vsh_src(w, 1) + ";\n";
        if (rc) g += "        vec4 C = " + vsh_src(w, 2) + ";\n";
        const char *m = "vec4(0.0)";
        switch (mac) {
        case 0: break;
        case 2: m = "A * B"; break;
        case 3: m = "A + C"; break;
        case 4: m = "A * B + C"; break;
        case 5: m = "vec4(dot(A.xyz, B.xyz))"; break;
        case 6: m = "vec4(dot(A.xyz, B.xyz) + B.w)"; break;
        case 7: m = "vec4(dot(A, B))"; break;
        case 8: m = "vec4(1.0, A.y * B.y, A.z, B.w)"; break;
        case 9: m = "min(A, B)"; break;
        case 10: m = "max(A, B)"; break;
        case 11: m = "vec4(lessThan(A, B))"; break;
        case 12: m = "vec4(greaterThanEqual(A, B))"; break;
        default: m = "A"; break;   // MOV, ARL, unknown
        }
        const char *il = "vec4(0.0)";
        switch (ilu) {
        case 0: break;
        case 2: il = "vec4(1.0 / C.x)"; break;
        case 3: il = "vec4(rcc(C.x))"; break;
        case 4: il = "vec4(inversesqrt(abs(C.x)))"; break;
        case 5: il = "vexp(C.x)"; break;
        case 6: il = "vlog(C.x)"; break;
        case 7: il = "vlit(C)"; break;
        default: il = "C"; break;  // MOV
        }
        g += std::string("        vec4 mr = ") + m + ", ir = " + il + ";\n";
        if (mac == 13) g += "        A0 = int(floor(A.x + 0.001));\n";
        if (mac && mac != 13 && mac_mask && tdst <= 12)
            g += "        R" + std::to_string(tdst) + vsh_mask(mac_mask) + " = mr" + vsh_mask(mac_mask) + ";\n";
        if (ilu && ilu_mask) {
            const uint32_t it = mac ? 1u : tdst;   // paired with a MAC op: R1
            if (it <= 12)
                g += "        R" + std::to_string(it) + vsh_mask(ilu_mask) + " = ir" + vsh_mask(ilu_mask) + ";\n";
        }
        if (omask && to_o && oaddr < 13) {
            const std::string dst = oaddr == 0 ? "R12" : "O" + std::to_string(oaddr);
            g += "        " + dst + vsh_mask(omask) + " = " + (from_ilu ? "ir" : "mr") + vsh_mask(omask) + ";\n";
        }
        g += "    }\n";
    }
    g += R"(    vec4 p = R12;
    if (floatBitsToUint(p.w) == 0u) p.w = 1.0;
    p.xy *= u_xf.zw;
    float w = p.w;
)";
    // Desktop GL: depth clamp (GL_DEPTH_CLAMP) plus a near-plane clip
    // distance. ES 3.0 has no depth clamp, and a vertex past the depth range
    // would be clipped (the title's 2D popup text and buttons are): z is
    // clamped per vertex instead, as the CPU vertex path's shader does. The
    // near plane must still clip -- the intro movie sits under a full-screen
    // quad parked in front of it -- through GL_EXT_clip_cull_distance where
    // the driver has it, else by moving such vertices outside the clip volume.
    if (clip_dist) {
        g += "    gl_Position = vec4((p.xy / u_surface * 2.0 - 1.0) * w, (p.z * u_zscale * 2.0 - 1.0) * w, w);\n"
             "    gl_ClipDistance[0] = w == 1.0 ? 1.0 : (p.z - u_near_z) * w;\n";
    } else {
        g += "    gl_Position = vec4((p.xy / u_surface * 2.0 - 1.0) * w,"
             " (clamp(p.z * u_zscale, 0.0, 1.0) * 2.0 - 1.0) * w, w);\n";
        if (s.es_clip)
            g += "    gl_ClipDistance[0] = w == 1.0 ? 1.0 : (p.z - u_near_z) * w;\n";
        else
            g += "    if (w != 1.0 && p.z < u_near_z) gl_Position.z = -2.0 * abs(w);\n";
    }
    // Perspective only (see ws_scale_for); the offset moves a 3D HUD piece
    // with the 2D element it sits on (ws_follow_2d).
    g += R"(    if (w != 1.0) gl_Position.x = gl_Position.x * u_ws_x + u_tcm[2].w * w;
    v_color = clamp(O3, 0.0, 1.0);
    v_specular = clamp(O4, 0.0, 1.0);
    v_uv = vec3(O9.xy * u_xf.xy / u_texsize, O9.w);
    v_uv1 = u_tcm[0].z >= 2.0 ? O10 : vec4(O10.xy * u_tcm[0].xy, 0.0, O10.w);
    v_uv2 = u_tcm[1].z >= 2.0 ? O11 : vec4(O11.xy * u_tcm[1].xy, 0.0, O11.w);
    v_uv3 = u_tcm[2].z >= 2.0 ? O12 : vec4(O12.xy * u_tcm[2].xy, 0.0, O12.w);
    v_fog = fog_factor(O5.x);
}
)";
    return g;
}

uint64_t fnv64(const void *p, size_t n, uint64_t h = 1469598103934665603ull) {
    const auto *b = static_cast<const uint8_t *>(p);
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

// The key of this batch's vertex program and attribute layout.
uint64_t vsh_key(const Nv2aProgramBatch *pb, const uint8_t kind[16]) {
    if (pb->program != s.vsh_last_ptr || pb->program_rev != s.vsh_last_rev ||
        pb->program_len != s.vsh_last_len) {
        s.vsh_last_hash = fnv64(pb->program, pb->program_len * 16u);
        s.vsh_last_ptr = pb->program;
        s.vsh_last_rev = pb->program_rev;
        s.vsh_last_len = pb->program_len;
    }
    return fnv64(kind, 16, s.vsh_last_hash) | 1u;   // odd: never kFixedVsKey
}

// Its vertex shader source (only built when the program is neither cached
// in memory nor on disk).
std::string vsh_source(const Nv2aProgramBatch *pb, const uint8_t kind[16]) {
    std::string src = vsh_translate(pb->program, pb->program_len, kind, s.clip_dist);
    ++s.st_vsh_builds;
    ++s.fc.vsh_builds;
    if (std::getenv("TW05_GFX_VSH_DUMP"))
        std::fprintf(stderr, "[GFX] vertex program %016llX (%u instructions):\n%s\n",
                     static_cast<unsigned long long>(s.vsh_last_hash), pb->program_len, src.c_str());
    return src;
}

// Upload the batch's attribute arrays (each overlapping set of arrays once,
// as it sits in memory) and point the program's inputs at them.
void vsh_bind_attributes(const Nv2aProgramBatch *pb) {
    struct Span { uintptr_t lo, hi; int attr; };
    Span sp[16];
    int ns = 0;
    for (int k = 0; k < 16; ++k) {
        const Nv2aProgramAttr &a = pb->attr[k];
        if (!a.data) continue;
        const auto d = reinterpret_cast<uintptr_t>(a.data);
        sp[ns++] = {d & ~uintptr_t(3), d + a.bytes, k};
    }
    std::sort(sp, sp + ns, [](const Span &x, const Span &y) { return x.lo < y.lo; });
    uintptr_t off[16] = {};
    s.vstage.clear();
    for (int i = 0; i < ns;) {
        uintptr_t lo = sp[i].lo, hi = sp[i].hi;
        int j = i + 1;
        while (j < ns && sp[j].lo <= hi) hi = std::max(hi, sp[j++].hi);
        const size_t base = (s.vstage.size() + 3) & ~size_t(3);
        s.vstage.resize(base + (hi - lo));
        std::memcpy(s.vstage.data() + base, reinterpret_cast<const void *>(lo), hi - lo);
        for (; i < j; ++i)
            off[sp[i].attr] = base + (reinterpret_cast<uintptr_t>(pb->attr[sp[i].attr].data) - lo);
    }
    size_t vbase = 0;
    if (!s.vstage.empty())
        vbase = ring_put(s.vring, s.vstage.data(), s.vstage.size(), 4);
    else
        gl.glBindBuffer(GL_ARRAY_BUFFER, s.vring.buf);
    for (GLuint k = 0; k < 16; ++k) {
        const Nv2aProgramAttr &a = pb->attr[k];
        if (!a.data) {
            gl.glDisableVertexAttribArray(k);
            gl.glVertexAttrib4fv(k, a.value);
            continue;
        }
        gl.glEnableVertexAttribArray(k);
        const auto *ptr = reinterpret_cast<const void *>(vbase + off[k]);
        const auto stride = static_cast<GLsizei>(a.stride);
        const auto n = static_cast<GLint>(a.size);
        switch (a.type) {
        case 0: gl.glVertexAttribPointer(k, 4, GL_UNSIGNED_BYTE, 1, stride, ptr); break;  // D3DCOLOR
        case 1: gl.glVertexAttribPointer(k, n, GL_SHORT, 1, stride, ptr); break;
        case 4: gl.glVertexAttribPointer(k, n, GL_UNSIGNED_BYTE, 1, stride, ptr); break;
        case 5: gl.glVertexAttribPointer(k, n, GL_SHORT, 0, stride, ptr); break;
        case 6: gl.glVertexAttribIPointer(k, 1, GL_UNSIGNED_INT, stride, ptr); break;  // packed normal
        default: gl.glVertexAttribPointer(k, n, GL_FLOAT, 0, stride, ptr); break;
        }
    }
}

int be_draw_program(const Nv2aSurface *surf, const Nv2aBatch *b) {
    line_queue.flush();
    const Nv2aProgramBatch *pb = b->program;
    if (!pb || !s.vsh_gpu || !init_gl()) return 0;
    s.bind_2d = s.bind_movie = false;
    s.bind_once = nullptr;
    uint8_t kind[16];
    for (int k = 0; k < 16; ++k) {
        const Nv2aProgramAttr &a = pb->attr[k];
        kind[k] = !a.data ? kAttrConst : a.type == 0 ? kAttrColor : a.type == 6 ? kAttrCmp : kAttrPlain;
    }
    const uint64_t vkey = vsh_key(pb, kind);
    if (s.vsh_failed.count(vkey)) return 0;
    const auto t_draw = std::chrono::steady_clock::now();
    Target *t = bind_target(surf, b->state->zeta_va);
    if (!t) return 0;
    // ws_follow_2d: right after a 2D element pinned to an edge, a program
    // draw is a 3D piece of it (the spin arrow over the ball icon) and is
    // narrowed about that edge, not the centre, so the two stay together.
    // Successive program draws carry the pin on.
    const uint64_t seq = ++s.draw_seq;
    ++s.render_seq;
    const bool follow = s.ws_pin_seq != ~0ull && seq == s.ws_pin_seq + 1;
    if (follow) s.ws_pin_seq = seq;
    ++s.st_draws;
    ++s.fc.draws;
    ++s.st_vsh_draws;
    s.st_tris += pb->index_count / 3;
    gl.glBindVertexArray(s.pvao);
    apply_state(b->state, surf);
    s.ubo.surf[0] = static_cast<float>(t->width);
    s.ubo.surf[1] = static_cast<float>(t->height);
    s.ubo.ff[3] = ws_scale_for(surf);
    ++s.ws_3d;
    note_draw_clip(*t, surf);
    // Stages 1-3 first: bind_texture works on unit 0 and the stage 0 texture
    // size, so each is bound there, moved to its own unit, and stage 0 last.
    char stages[160] = "";
    for (int st = 1; st < 4; ++st) {
        float *m = s.ubo.tcm[st - 1];
        m[0] = m[1] = m[2] = 0.0f;
        const uint32_t mode = pb->stage_mode[st];
        if (mode == 0x11) { m[2] = 3.0f; continue; }   // DOT_PRODUCT
        if (b->stage_tex[st] && pb->stage_cube_stride[st]) {
            if (bind_cube(b->stage_tex[st], pb->stage_cube_stride[st], GL_TEXTURE0 + 3 + static_cast<GLenum>(st)))
                m[2] = mode == 0x0B ? 4.0f : (mode == 0x0C || mode == 0x12) ? 5.0f : 2.0f;
            if (s.trace_active)
                std::snprintf(stages + std::strlen(stages), sizeof stages - std::strlen(stages), " t%d %08X cube%s",
                              st, b->stage_tex[st]->offset, m[2] != 0.0f ? "" : "(failed)");
            continue;
        }
        if (!b->stage_tex[st]) continue;
        const bool bound = bind_texture(b->stage_tex[st]);
        if (s.trace_active)
            std::snprintf(stages + std::strlen(stages), sizeof stages - std::strlen(stages), " t%d %08X %ux%u %s",
                          st, b->stage_tex[st]->offset, b->stage_tex[st]->width, b->stage_tex[st]->height,
                          bound ? s.last_bind : "unbound");
        if (!bound) continue;
        m[0] = pb->stage_tc_scale[st][0] / s.ubo.surf[2];
        m[1] = pb->stage_tc_scale[st][1] / s.ubo.surf[3];
        m[2] = 1.0f;
        gl.glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(st));
        gl.glBindTexture(GL_TEXTURE_2D, s.bound_tex);
        gl.glActiveTexture(GL_TEXTURE0);
    }
    s.ubo.tcm[0][3] = static_cast<float>(s.rcdbg);
    s.ubo.tcm[1][3] = static_cast<float>(pb->dot_map & 0xFFFu);
    // NDC offset of the pinned element's x' = a x + b (0 about the centre).
    s.ubo.tcm[2][3] = follow && s.ubo.ff[3] != 1.0f
                          ? s.ws_pin_a - 1.0f + 2.0f * s.ws_pin_b / static_cast<float>(t->width)
                          : 0.0f;
    s.last_bind = b->texture ? "cached" : "none";
    const bool textured = bind_texture(b->texture);
    s.ubo.fi[0] = textured ? 1 : 0;
    apply_combiner(b, textured);
    s.ubo.ff[2] = pb->near_z;
    s.ubo.xf[0] = pb->tc_scale[0];
    s.ubo.xf[1] = pb->tc_scale[1];
    s.ubo.xf[2] = pb->aa_scale[0];
    s.ubo.xf[3] = pb->aa_scale[1];
    {
        const uint32_t m = pb->fog_mode;
        int code = (m == 0x800 || m == 0x802) ? 2 : (m == 0x801 || m == 0x803) ? 3 : 1;
        if (m == 0x802 || m == 0x803 || m == 0x804) code |= 4;
        s.ubo.fi[3] = pb->fog_enable ? code : 0;
        s.ubo.fogp[0] = pb->fog_param[0];
        s.ubo.fogp[1] = pb->fog_param[1];
    }
    {
        const GLuint prog = program_for(vkey, [&] { return vsh_source(pb, kind); });
        if (!prog) {
            std::fprintf(stderr, "[GFX] vertex program %016llX not built; it stays on the CPU\n",
                         static_cast<unsigned long long>(vkey));
            s.vsh_failed[vkey] = true;
            return 0;
        }
        gl.glUseProgram(prog);
    }
    flush_state();
    // Re-sent when the ring has wrapped since (see flush_state): the title
    // can keep one set of constants for minutes (the intro movie does).
    if (!s.const_valid || s.const_rev != pb->constants_rev || s.const_lap != s.uring.laps) {
        const size_t coff = ring_put(s.uring, pb->constants, kConstBytes, s.ubo_align);
        gl.glBindBufferRange(GL_UNIFORM_BUFFER, 1, s.uring.buf, static_cast<GLintptr>(coff), kConstBytes);
        s.const_lap = s.uring.laps;
        s.const_rev = pb->constants_rev;
        s.const_valid = true;
    }
    vsh_bind_attributes(pb);
    const size_t ioff = ring_put(s.iring, pb->indices, pb->index_count * 4u, 4);   // binds into pvao
    if (s.trace_active)
        std::fprintf(stderr, "[GFXTRACE] #%u surf %08X %ux%u tris %u | vsh %016llX | tex %s |%s\n", s.trace_n++,
                     surf->color_va, surf->width, surf->height, pb->index_count / 3,
                     static_cast<unsigned long long>(s.vsh_last_hash), s.last_bind, stages);
    if (s.clip_dist) {
        gl.glEnable(GL_DEPTH_CLAMP);
        gl.glEnable(GL_CLIP_DISTANCE0);
    } else if (s.es_clip) {
        gl.glEnable(GL_CLIP_DISTANCE0);   // GL_CLIP_DISTANCE0_EXT, same enum
    }
    gl.glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(pb->index_count), GL_UNSIGNED_INT,
                      reinterpret_cast<const void *>(ioff));
    if (s.clip_dist) {
        gl.glDisable(GL_DEPTH_CLAMP);
        gl.glDisable(GL_CLIP_DISTANCE0);
    } else if (s.es_clip) {
        gl.glDisable(GL_CLIP_DISTANCE0);
    }
    t->dirty = true;
    { const double dms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_draw).count(); s.st_draw_ms += dms; s.fc.draw_ms += dms; }
    return 1;
}

const Nv2aBackend kBackend = {be_clear, be_draw, be_flip, be_draw_program, be_visibility};

}  // namespace

// Android: SDL's main thread (main) parks here. It makes the window, pumps
// events and presents once the GPU back end asks for the window (init_gl), and
// never returns: the process ends on a quit event or when the guest returns.
// Elsewhere the window has a thread of its own and this is not called.
extern "C" void tw_gfx_main_thread(void) {
    {
        std::unique_lock<std::mutex> lk(s.win_mu);
        s.win_cv.wait(lk, [] { return s.win_request; });
    }
    host_window_main();
    for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));   // no window: stay up
}

float tw_gfx_parse_scale(const char *rs) {
    if (!rs || !*rs) return 1.0f;
    static const struct { const char *name; float scale; } kNamed[] = {
        {"native", 1.0f}, {"720p", 1.5f}, {"1080p", 2.25f}, {"1440p", 3.0f}, {"4k", 4.5f}, {"2160p", 4.5f}};
    for (const auto &n : kNamed)
        if (SDL_strcasecmp(rs, n.name) == 0) return n.scale;
    const float scale = static_cast<float>(std::atof(rs));
    return scale >= 1.0f ? std::min(scale, 6.0f) : 1.0f;
}

void tw_gfx_set_frame(float scale, bool wide, bool full_frame, bool ultrawide) {
    std::lock_guard<std::mutex> lk(live.mu);
    live.scale = scale;
    live.wide = wide;
    live.full = full_frame;
    live.ultra = ultrawide;
    live.frame = true;
}
void tw_gfx_set_aniso(int level) { live.aniso = std::max(1, level); }
void tw_gfx_set_vsync(bool on) { live.vsync = on ? 1 : 0; }
void tw_gfx_set_window_mode(int mode) {
    live.window_now = mode;
    live.window = mode;
}
int tw_gfx_window_mode() {
    if (const int m = live.window_now; m >= 0) return m;
    const char *v = std::getenv("RECOMP_FULLSCREEN");
    if (!v || !*v || *v == '0') return kTwWindowed;
    return SDL_strcasecmp(v, "exclusive") == 0 ? kTwFullscreen : kTwBorderless;
}
void tw_gfx_set_fps_title(bool on) { live.fps = on ? 1 : 0; }

extern "C" void tw_gfx_init(void) {
    const char *mode = std::getenv("TW05_GFX");
    if (mode && std::strcmp(mode, "soft") == 0) {
        std::fprintf(stderr, "[GFX] TW05_GFX=soft: CPU rasteriser\n");
        return;
    }
    // RECOMP_RES_SCALE: internal resolution, as a factor of the guest's
    // 480 lines or a name (native, 720p, 1080p, 1440p, 4k).
    const float scale = tw_gfx_parse_scale(std::getenv("RECOMP_RES_SCALE"));
    s.scale = scale;
    {
        const char *ws = std::getenv("RECOMP_WIDESCREEN");
        s.out_h = static_cast<uint32_t>(480.0f * scale + 0.5f);
        s.out_w = (ws && *ws && *ws != '0') ? (s.out_h * 16u + 8u) / 9u : (s.out_h * 4u + 1u) / 3u;
        // RECOMP_ULTRAWIDE=1 (with RECOMP_WIDESCREEN=1): 21:9 on the course.
        const char *uw = std::getenv("RECOMP_ULTRAWIDE");
        s.ultrawide = ws && *ws && *ws != '0' && uw && *uw && *uw != '0';
        // RECOMP_FULL_FRAME=0: a 4:3 window shows the whole 640x480 buffer,
        // the TV-safe border's black margins included.
        const char *ff = std::getenv("RECOMP_FULL_FRAME");
        if ((ws && *ws && *ws != '0') || !(ff && *ff == '0')) {
            s.widescreen = true;
            s.ws_x = (4.0f / 3.0f) * static_cast<float>(s.out_h) / static_cast<float>(s.out_w);
        }
        // RECOMP_HOST_PRESENT=1 (main.cpp's default for a windowed run): this
        // back end owns the window. Not with the toolkit's window asked for.
        const char *hp = std::getenv("RECOMP_HOST_PRESENT");
        const char *fw = std::getenv("RECOMP_FB_WINDOW");
        s.host_present = hp && *hp && *hp != '0' && !(fw && *fw && *fw != '0');
        const char *ar = std::getenv("RECOMP_ASYNC_READBACK");
        s.async_rb = !(ar && ar[0] == '0');
        s.dump_path = std::getenv("RECOMP_FB_DUMP");
        s.cap_flag = std::getenv("TW05_CAPTURE");
        if (const char *de = std::getenv("RECOMP_FB_WINDOW_DUMP_EVERY")) s.dump_every = static_cast<uint32_t>(std::max(0, std::atoi(de)));
        if (s.host_present)
            std::fprintf(stderr, "[GFX] host window: frame %ux%u, %s readback\n", s.out_w, s.out_h,
                         s.async_rb ? "async" : "sync");
    }
    if (scale != 1.0f && !s.host_present) {
        // The window's frame follows: 480 lines times the scale (1080, 2160).
        const std::string h = std::to_string(static_cast<int>(480.0f * scale + 0.5f));
        // The C runtime's environment: the presenter reads it with getenv.
        if (!std::getenv("RECOMP_FB_HEIGHT")) {
#if defined(_WIN32)
            _putenv_s("RECOMP_FB_HEIGHT", h.c_str());
#else
            setenv("RECOMP_FB_HEIGHT", h.c_str(), 0);
#endif
        }
        // The frame as fb_present.c sizes it (its height may be set by hand).
        const int fh = std::atoi(std::getenv("RECOMP_FB_HEIGHT"));
        const char *ws = std::getenv("RECOMP_WIDESCREEN");
        if (fh >= 480 && fh <= 4320) {
            s.out_h = static_cast<uint32_t>(fh);
            s.out_w = (ws && *ws && *ws != '0') ? (s.out_h * 16u + 8u) / 9u : (s.out_h * 4u + 1u) / 3u;
        }
        std::fprintf(stderr, "[GFX] internal resolution x%.2f, frame %ux%u\n", scale, s.out_w, s.out_h);
    }
    nv2a_backend_register_with_present_sync(&kBackend, be_present_sync);
}
