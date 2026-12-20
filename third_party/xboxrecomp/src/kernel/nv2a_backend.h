/*
 * NV2A render back-end interface.
 *
 * The pushbuffer executor (nv2a_pb_exec.c) decodes what a title asks the GPU
 * to do. By default it carries that out itself, on the CPU, into guest memory.
 * A game project can instead register a back end -- a D3D11 renderer, say --
 * and the executor hands it the work in already-decoded form:
 *
 *   surface state + clears, triangles (transformed to surface pixels, with
 *   per-vertex colour and texel-space UVs), the texture each batch samples,
 *   and the flip that ends a frame.
 *
 * Everything is called on the NV2A poll thread, one call at a time, so a back
 * end may create its window and device lazily on the first call and pump its
 * window messages from flip().
 *
 * Fixed-function, pre-transformed and vertex-program batches all arrive the
 * same way (unless the back end has draw_program, below): the executor transforms fixed-function vertices itself, runs
 * vertex programs on the CPU (nv2a_vsh_interp.c) and clips at the near plane,
 * so a back end only ever sees surface pixels. Blend, depth, alpha, cull and
 * stencil state arrive in Nv2aRenderState.
 *
 * Register-combiner state arrives in Nv2aBatch.combiner, with each vertex's
 * specular colour and fog factor, so a back end can evaluate the title's
 * pixel pipeline.
 *
 * ponytail: texture stages 1-3 are not passed on: a back end sees stage 0
 * only. Extend Nv2aBatch when that matters rather than adding callbacks.
 */
#ifndef NV2A_BACKEND_H
#define NV2A_BACKEND_H

#include <stdint.h>

#include "nv2a_combiner.h"

/* The colour surface being drawn into, in real (anti-aliased) pixels.
 * aa_sx/aa_sy give the anti-aliasing factor, so width/aa_sx is the logical
 * size the title thinks it renders at (e.g. 640x480). */
typedef struct {
    uint32_t color_va;          /* guest address of pixel (0,0) */
    uint32_t width, height;     /* clip rectangle size, real pixels */
    uint32_t pitch;             /* bytes per row */
    uint32_t bytes_per_pixel;   /* 2 or 4 */
    uint32_t aa_sx, aa_sy;      /* 1 or 2 each */
    /* Where the clip starts, real pixels (width/height above are its far
     * edges): a title that draws inside a TV-safe area leaves the rest. */
    uint32_t clip_x, clip_y;
} Nv2aSurface;

/* A texture as the title programmed it. uv in Nv2aVertex are in texels. */
typedef struct {
    uint32_t offset;            /* guest address of texel (0,0) */
    uint32_t width, height;
    uint32_t pitch;             /* linear formats only */
    uint32_t color;             /* NV097 colour-format code */
    uint32_t addr_u, addr_v;    /* NV097 wrap mode per axis (1 wrap, 3 clamp) */
    /* Mip levels stored after level 0 (the format word's MIPMAP_LEVELS; 1 for
     * a linear texture) and the raw SET_TEXTURE_FILTER word (MIN in bits
     * 16-23). A back end that ignores them samples level 0. */
    uint32_t levels, filter;
    /* Guest address of the 256-entry A8R8G8B8 palette for palettised formats
     * (SZ_I8_A8R8G8B8, 0x0B), from SET_TEXTURE_PALETTE; 0 when none. */
    uint32_t palette;
} Nv2aTexture;

typedef struct {
    float    x, y, z;           /* surface pixels; z as the title produced it */
    float    rhw;               /* 1/w, 1 for pre-transformed batches */
    uint32_t diffuse;           /* 0xAARRGGBB */
    float    u, v;              /* texels */
    uint32_t specular;          /* 0xAARRGGBB, combiner register v1 */
    float    fog;               /* fog factor 0..1 (1: no fog), fog.a */
    /* Stages 1-3 (index st - 1): texture coordinates in texels, as u, v for
     * stage 0. Sampled into t1-t3 when the batch carries stage_tex[st]. */
    float    tc[3][2];
} Nv2aVertex;

/* Render state as the title set it, in NV2A's own (OpenGL) enum values:
 * blend factors GL_ZERO/GL_ONE/0x300..0x308/0x8001..0x8004, equations
 * GL_FUNC_ADD 0x8006 etc., compare functions GL_NEVER 0x200 .. GL_ALWAYS 0x207.
 * color_mask uses NV2A's bytes: A 0x01000000, R 0x00010000, G 0x100, B 0x1. */
typedef struct {
    uint32_t blend_enable, blend_src, blend_dst, blend_eq, blend_color;
    uint32_t alpha_test_enable, alpha_func, alpha_ref;   /* ref 0..255 */
    uint32_t depth_test_enable, depth_func, depth_write;
    uint32_t color_mask;
    uint32_t cull_enable, cull_face, front_face;
    uint32_t zeta_va;                                    /* 0: no depth surface */
    float    depth_min, depth_max;                       /* SET_CLIP_MIN/MAX */
    /* SET_STENCIL_*: compare function as above; ops GL_KEEP 0x1E00, GL_ZERO 0,
     * GL_REPLACE 0x1E01, GL_INCR 0x1E02, GL_DECR 0x1E03, GL_INVERT 0x150A,
     * GL_INCR_WRAP 0x8507, GL_DECR_WRAP 0x8508. Reset values GL_ALWAYS, masks
     * 0xFF, GL_KEEP. A title can confine a pass to the pixels an earlier pass
     * marked (a full-screen quad that only marked pixels pass); a back end
     * that ignores these draws that pass over the whole surface. */
    uint32_t stencil_enable, stencil_func, stencil_ref, stencil_func_mask;
    uint32_t stencil_write_mask, stencil_fail, stencil_zfail, stencil_zpass;
    /* Window clip (SET_WINDOW_CLIP_*, inclusive type): the bounding box of
     * its regions in real surface pixels, x0/y0 inclusive, x1/y1 exclusive.
     * D3D's viewport sets it; MLB 2K5 draws its baserunner inset through a
     * vertex program whose geometry spans the whole screen and relies on it.
     * scissor_enable 0: draw the whole surface. */
    uint32_t scissor_enable, scissor_x0, scissor_y0, scissor_x1, scissor_y1;
    /* SET_CLEAR_RECT_* in real surface pixels, as above: the area
     * CLEAR_SURFACE covers. clear_rect_enable 0: the whole surface. */
    uint32_t clear_rect_enable, clear_x0, clear_y0, clear_x1, clear_y1;
} Nv2aRenderState;

/* A vertex-program batch, untransformed, for a back end that runs the
 * title's vertex program itself (Nv2aBackend.draw_program). */
typedef struct {
    uint32_t type, size, stride;  /* NV097 array format; size 0: no array */
    const uint8_t *data;          /* host address of vertex `first`'s element */
    uint32_t bytes;               /* readable from data: all vertex_count elements */
    float value[4];               /* no array: what every vertex reads */
} Nv2aProgramAttr;

typedef struct {
    const uint32_t (*program)[4]; /* start slot through the FINAL instruction */
    uint32_t program_len, program_rev;      /* rev changes with any upload */
    const float (*constants)[4];  /* c[0..191] */
    uint32_t constants_rev;
    Nv2aProgramAttr attr[16];     /* v0..v15 */
    const uint32_t *indices;      /* triangle list, vertex - first */
    uint32_t index_count, first, vertex_count;
    /* What the CPU path applies after the program: the anti-aliasing scale
     * of oPos.xy, the near plane (screen z = near_z, skipped for w = 1),
     * texel scale of stage 0 coordinates (width/height for normalised
     * formats, 1 for linear ones) and fog (SET_FOG_* as sent). */
    float aa_scale[2], near_z, tc_scale[2];
    uint32_t fog_enable, fog_mode;
    float fog_param[2];
    /* Texel scale of stages 1-3 (index 1..3), as tc_scale for stage 0. */
    float stage_tc_scale[4][2];
    /* Stages 1-3 in CUBEMAP mode: bytes between the six faces of
     * stage_tex[st] (each face a width x height texture with its mips);
     * 0 for a 2D stage. Cube stages sample with the unscaled oT.xyz. */
    uint32_t stage_cube_stride[4];
    /* SHADER_STAGE_PROGRAM mode of each stage (index 1..3) a back end may
     * implement beyond 2D/cube: DOT_PRODUCT 0x11 (no texture), and the
     * cube-sampling DOT_REFLECT_DIFFUSE 0x0B / DOT_REFLECT_SPECULAR 0x0C
     * (and _CONST 0x12), whose stage_tex is the cube map. dot_map is
     * SET_DOT_RGBMAPPING (stage n's mapping in bits 4(n-1)..+2); dot
     * products read the stage 0 texel. */
    uint32_t stage_mode[4];
    uint32_t dot_map;
} Nv2aProgramBatch;

typedef struct {
    const Nv2aVertex  *vertices;    /* a triangle list (count a multiple of 3)... */
    uint32_t           count;
    const uint32_t    *indices;     /* ...or, when set, the vertices this list of */
    uint32_t           index_count; /* triangles picks from (some may be unused) */
    const Nv2aTexture *texture;     /* NULL: untextured */
    const Nv2aRenderState *state;
    /* The title's register combiners, or NULL before it programmed any (then
     * stage 0 texel * diffuse stands in). Registers t1-t3 come from
     * stage_tex[1..3] (draw: at each vertex's tc[st - 1]); a stage without
     * one reads (0,0,0,1). fog_color is the D3DCOLOR the combiners' fog
     * register holds. */
    const Nv2aCombiner *combiner;
    uint32_t           fog_color;
    /* draw_program only: the batch untransformed (vertices/count unused). */
    const Nv2aProgramBatch *program;
    /* The textures of stages 1-3 (index 1..3) whose SHADER_STAGE_PROGRAM
     * mode is PROJECT2D/3D (draw_program: also cube modes), sampled into
     * combiner registers t1-t3 -- draw_program at the program's oT1-oT3,
     * draw at each vertex's tc[st - 1]; NULL for a stage that is off.
     * Index 0 is unused (stage 0 is `texture`). */
    const Nv2aTexture *stage_tex[4];
} Nv2aBatch;

typedef struct {
    /* flags: CLEAR_SURFACE bits (Z 0x1, stencil 0x2, colour 0xF0).
     * zstencil: SET_ZSTENCIL_CLEAR_VALUE (depth in the top 24 bits for Z24S8). */
    void (*clear)(const Nv2aSurface *s, const Nv2aRenderState *rs,
                  uint32_t flags, uint32_t argb, uint32_t zstencil);
    void (*draw)(const Nv2aSurface *s, const Nv2aBatch *b);
    void (*flip)(void);
    /* Optional: draw a vertex-program batch by running the program itself.
     * Returns 0 to decline; the executor then transforms it on the CPU and
     * calls draw. */
    int (*draw_program)(const Nv2aSurface *s, const Nv2aBatch *b);
    /* Optional: visibility tests (D3D's Begin/EndVisibilityTest), which only
     * the back end can count when it rasterises. BEGIN counts from zero the
     * pixels that pass the depth test, END stops, REPORT wants the count at
     * guest address `report` -- a 64-bit time stamp, the count, then 0 for
     * "done" -- now or some frames later. */
    void (*visibility)(int op, uint32_t report);
} Nv2aBackend;

enum { NV2A_VIS_BEGIN, NV2A_VIS_END, NV2A_VIS_REPORT };

/* Register (or, with NULL, remove) the back end. Call before the title starts
 * submitting work; the executor must also be enabled (RECOMP_PB_EXEC). */
void nv2a_backend_register(const Nv2aBackend *backend);

/* Register a back end that must synchronize a surface into guest memory
 * before the flip's window snapshot or framebuffer dump. present_sync runs
 * synchronously on the executor thread and must complete pending GPU work and
 * readback before returning; it must not present a window. flip still runs
 * after the snapshot and dump. A NULL present_sync disables synchronization;
 * a NULL backend removes both registrations. A later nv2a_backend_register
 * call replaces both registrations. */
void nv2a_backend_register_with_present_sync(const Nv2aBackend *backend,
                                             void (*present_sync)(void));

/* Decode a whole texture to 0xAARRGGBB, row-major, width*height entries.
 * Handles every format the executor can sample (swizzled, linear, DXT).
 * Returns 0 if the format is not supported. */
int nv2a_backend_decode_texture(const Nv2aTexture *tex, uint32_t *argb_out);

/* Whether a back end may write `bytes` of surface at guest address `base`
 * back to guest memory (its readbacks): 0 when the span overlaps the loaded
 * image or a thread stack, or is not guest memory -- the surfaces the
 * executor's own software path refuses to write. */
int nv2a_pb_surface_writable(uint32_t base, uint32_t bytes);

/* Where BACK_END_WRITE_SEMAPHORE_RELEASE (0x1D70) values land: the guest VA
 * of the semaphore the title reads GPU progress from (for XDK D3D, the
 * pointer at device+0x30). The executor writes each release there once it
 * has executed everything before it -- which is
 * what lets D3D's fence waits and ring-space checks see real progress.
 *
 * ponytail: the title supplies the address instead of the executor resolving
 * the semaphore context DMA object through RAMIN. */
void nv2a_pb_set_semaphore_target(uint32_t guest_va);

/* Called on the executor thread for every non-zero NO_OPERATION (0x0100) on
 * the 3D class: one of D3D's software methods, which the console's GPU traps
 * to the title's interrupt handler. kelvin_regs is the 3D class register file
 * (index = method / 4) as latched up to this command; D3D passes a software
 * method's operands through spare methods written just before it. NULL
 * removes the hook. Requires RECOMP_PB_EXEC or RECOMP_PB_SCAN. */
void nv2a_pb_set_software_method_hook(void (*hook)(uint32_t param,
                                                   const uint32_t *kelvin_regs));

#endif /* NV2A_BACKEND_H */
