/*
 * mu.h — a mobile GPU API that is PROCEDURAL.
 *
 * The rule, and the whole of the design:
 *
 *   THE FRAME IS A STRAIGHT-LINE PROGRAM. Every verb executes where it is
 *   written, in the order it is written, and either costs one documented
 *   driver call or nothing at all. Nothing is stored to be interpreted later,
 *   because "interpreted later" is where the bugs live.
 *
 * This is the answer to mg's declarativeness. mg declared passes, pipes and
 * states once at startup and deferred the frame to a sort; the headers drifted
 * from the implementations in three places in one session (blend modes that all
 * behaved as ALPHA, an indices_u32 flag that was accepted and ignored, a pass
 * width honoured at creation and ignored at record time). Every one of those
 * was invisible at the call site. Here there is no later interpretation point
 * for a declaration to drift from.
 *
 * What is NOT given up — the measured mobile optimisations, all of them:
 *
 *   - indexed draws submitted by the CPU (121 FPS / 2.02 W against 84 / 3.84 W
 *     for the GPU-driven path, Qualcomm 2026)
 *   - no multi-draw indirect (drawCount == 1 on all pre-G710 hardware)
 *   - no bindless: a material is 4 textures
 *   - pre-created, cached pipelines; never compiled inside a frame
 *   - an 8-byte push carrying an arena offset, never data
 *   - params in a 16-byte-slot ring
 *   - one arena bound per mesh, per-draw vertexOffset, fixed-function fetch
 *   - separate position and attribute streams
 *   - load/store chosen per pass AT THE CALL SITE, including NONE vs DONT_CARE
 *   - MSAA resolved in-pass, never stored
 *   - packed depth-stencil as a unit
 *   - AFBC-legal usage flags, enforced at creation
 *   - pass boundaries that allow overlap, never BOTTOM_OF_PIPE/TOP_OF_PIPE
 *   - pre-rotation folded into geometry
 *   - streaming geometry with deferred frees
 *   - mip chains and real samplers
 *
 * Two things carry the performance that declarativeness used to provide, and
 * both are ordinary function calls you can read:
 *
 *   mu_sortable_begin/end   -- the ONLY region where draw order may change.
 *                              Written where the reordering happens, so the
 *                              win survives and the surprise does not.
 *   mu_pipe                 -- compiles the object, on the line that creates it.
 *
 * Cost classes, documented per verb so the call site tells you the price:
 *   CPU     pure host work, no driver call
 *   BIND    one state-setting driver call, deduplicated against the last one
 *   DRAW    one draw call
 *   SUBMIT  one queue submission
 *
 * Every verb that can be given a stale or wrong handle takes a MuSite so the
 * error names YOUR file and line, not mu's. That is the mechanism that turns
 * mg's invisible drift into a fault at the call that caused it.
 */

#ifndef MU_H
#define MU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ============================================================
// 0. LIMITS
// ============================================================

#define MU_TEXSET_SLOTS         4    // exactly four: the shader ABI says so
#define MU_MAX_SAMPLERS        32    // sampler handles, created up front
#define MU_SORTABLE_MAX      4096    // draws in one sortable region
#define MU_FRAMES_IN_FLIGHT     2    // latency and memory, not throughput
#define MU_PUSH_BYTES           8    // maxPushConstantsSize is 128 on phones
#define MU_PARAM_SLOT          16    // ring slot, one cache-line pair per two
#define MU_PARAM_SLOTS       4096    // per frame in flight
#define MU_MAX_COLOR_ATTACH     4    // tile memory budget, not 8

// ============================================================
// 1. IDENTITY
// ============================================================

// A call site, so a bad handle blames the line that passed it.
typedef struct MuSite { const char *file; int line; } MuSite;
#define MU_HERE ((MuSite){ __FILE__, __LINE__ })

#define MU_HANDLE(T) typedef struct T { uint32_t index, gen; } T
MU_HANDLE(MuTex);
MU_HANDLE(MuTexSet);
MU_HANDLE(MuPipe);
MU_HANDLE(MuMesh);
MU_HANDLE(MuSampler);

#define MU_NONE (uint32_t)0
#define MU_OK(h)   ((h).index != 0)
#define MU_NULL(T) ((T){ 0, 0 })

typedef enum MuCost {
    MU_CPU = 0, MU_BIND, MU_DRAW, MU_SUBMIT
} MuCost;

// ============================================================
// 2. THE PIPELINE IS THE STATE
// ============================================================
//
// This was wrong the first time and the correction is worth recording, because
// the mistake was subtle and it cost four moving parts.
//
// mg had state as a handle into a closed set of 16, declared at startup: you
// could not invent a blend mode while prototyping without editing a table. The
// first fix here was to pass 8 bytes of state BY VALUE at the bind site and
// resolve the pipeline variant from a cache on first use. That removed the
// table and then quietly put four new things in its place:
//
//     a hidden compile inside a frame, a cache of compiled variants that had to
//     be seeded, mu_prewarm() to seed it, and a MuStats field to prove it worked.
//
// Four moving parts, to avoid a cost that is avoidable anyway by creating the
// pipeline earlier. So state is a FIELD OF THE PIPELINE, as it is in Metal, in
// D3D12 and in Vulkan. A pipeline is the whole immutable object -- shaders,
// vertex layout, formats, blend, depth, cull, write mask -- and:
//
//   - mu_pipe() compiles it NOW, on the line you called it. There is no cache,
//     no variant, and no compile that can happen later, because there is no
//     later. The cost sits where you wrote it, which is the whole rule.
//   - mu_prewarm() no longer exists. Loading resources is where you load
//     resources; there is nothing to pre-warm.
//   - binding a pipeline is one handle compare, and it still deduplicates.
//
// The trade, stated plainly: varying blend or depth at runtime now means two
// pipes instead of two state values. Create both at load, pick with an `if` at
// the draw. That is one more object and one fewer concept, and the concept it
// deletes is "when does the driver compile" -- which was never the caller's
// business until this API made it so.

typedef enum MuBlend {
    MU_BLEND_NONE = 0, MU_BLEND_ALPHA, MU_BLEND_PREMUL, MU_BLEND_ADD, MU_BLEND_MUL
} MuBlend;

typedef enum MuDepthTest {
    MU_DEPTH_NONE = 0, MU_DEPTH_READ, MU_DEPTH_READ_WRITE, MU_DEPTH_EQUAL
} MuDepthTest;

typedef enum MuCmp { MU_CMP_LESS, MU_CMP_GREATER, MU_CMP_GEQUAL } MuCmp;
typedef enum MuCull { MU_CULL_NONE, MU_CULL_BACK, MU_CULL_FRONT } MuCull;

// ============================================================
// 3. LOAD / STORE, AT THE CALL SITE
// ============================================================
//
// The words that decide whether a tile is ever fetched or written. In mg they
// were baked into a pass declared at startup, so "clear only on the first frame
// after a resize" could not be expressed. Here they are arguments.

typedef enum MuLoad {
    MU_LOAD_CLEAR = 0,   // first use: do not read the tile
    MU_LOAD_KEEP,        // the algorithm needs the previous contents
    MU_LOAD_DONT_CARE,   // contents are garbage; do not fetch
} MuLoad;

typedef enum MuStore {
    MU_STORE = 0,        // write it back
    MU_STORE_NONE,       // transient: discard the tile
    MU_STORE_READONLY,   // nothing wrote here: no writeback, do not invalidate
} MuStore;

// ============================================================
// 4. FORMATS AND RESOURCES
// ============================================================

typedef enum MuFmt {
    MU_FMT_NONE = 0,
    MU_RGBA8, MU_RGBA8_SRGB, MU_BGRA8, MU_R8, MU_R8G8, MU_RGBA8_SNORM,
    MU_R11G11B10, MU_RGBA16F, MU_R16F, MU_R32F, MU_RGB10A2, MU_A2B10G10R10,
    MU_D16, MU_D24S8, MU_D32F,
    MU_ASTC_4x4, MU_ASTC_6x6, MU_ETC2_RGB, MU_ETC2_RGBA,
    MU_SWAPCHAIN
} MuFmt;

typedef enum MuFilter { MU_NEAREST, MU_LINEAR, MU_ANISO_2, MU_ANISO_4 } MuFilter;
typedef enum MuWrap   { MU_WRAP_REPEAT, MU_WRAP_CLAMP, MU_WRAP_MIRROR } MuWrap;

typedef struct MuSamplerDesc {
    MuFilter filter;
    MuWrap   wrap;
    float    max_lod;    // 0 = every level the texture has
} MuSamplerDesc;

typedef enum MuTexFlags {
    MU_TEX_RENDER  = 1u << 0,
    MU_TEX_SRGB    = 1u << 1,
    MU_TEX_ARRAY   = 1u << 2,
    MU_TEX_STORAGE = 1u << 3,   // never with MU_TEX_RENDER: it costs AFBC
} MuTexFlags;

typedef struct MuTexDesc {
    uint32_t width, height, layers;
    uint32_t mips;       // 0 = full chain, 1 = none, N = N
    MuFmt    format;
    uint32_t flags;
} MuTexDesc;

typedef struct MuShader { const uint32_t *spirv; uint32_t words; } MuShader;

typedef struct MuPipeDesc {
    MuShader vs, fs;
    uint8_t  streams;    // 0 generated, 1 positions, 2 positions + attributes
    MuFmt    color[MU_MAX_COLOR_ATTACH];
    uint8_t  color_count;
    MuFmt    depth;      // the FORMAT
    uint8_t  samples;
    bool     alpha_to_coverage;
    bool     pull;       // opt out of fixed-function fetch: never for CPU geometry

    // Fixed-function state. Was a separate 8-byte value compared at the bind
    // site, with a cache of compiled variants behind it. It is one field of the
    // object that actually gets compiled, so it belongs here.
    MuBlend     blend;
    MuDepthTest depth_test;
    MuCmp       cmp;
    MuCull      cull;
    uint8_t     write_mask;          // 0 = all four channels
} MuPipeDesc;

// A mesh is two ranges in two arenas, plus its index range. Separate streams
// always: binning reads positions only, and an interleaved vertex doubles the
// tiler's read traffic.
typedef struct MuMeshDesc {
    const void *positions;          // R32G32B32
    uint32_t    vertex_count;
    const void *attributes;
    uint32_t    attribute_stride;   // 8 in the pipeline
    const void *indices;            // uint16, local to this mesh
    uint32_t    index_count;
} MuMeshDesc;

// ============================================================
// 5. DEVICE  (creation is the only place that allocates)
// ============================================================

typedef struct MuDesc {
    const char *name;
    bool        vsync;
    uint64_t    arena_bytes;        // geometry + param ring, one mapping
    uint32_t    frames_in_flight;
} MuDesc;

typedef struct MuCaps {
    bool     store_op_none;   // STORE_NONE vs DONT_CARE is real
    bool     pre_rotate;      // the swapchain can be IDENTITY: the DPU path
    bool     astc;
    bool     aniso;
    uint32_t push_bytes;
    uint32_t indirect_max;    // 1 on pre-Mali-G710: never rely on >1
} MuCaps;

typedef struct MuDevice MuDevice;
typedef struct MuFrame  MuFrame;

MuDevice *mu_open(const MuDesc *desc);
void      mu_close(MuDevice *d);
MuCaps    mu_caps(const MuDevice *d);

bool mu_surface(MuDevice *d, void *native_window);
void mu_surface_lost(MuDevice *d);
uint32_t mu_rotate(const MuDevice *d);   // degrees to fold into your projection

// Creation verbs. Each takes a MuSite so a bad argument names your line.
// A render target is a texture with MU_TEX_RENDER set. There is no second type,
// no second handle and no second release: the thing the pass draws into and the
// thing the next pass samples are the same object, because they are the same
// image.
MuTex     mu_tex(MuSite, MuDevice*, const MuTexDesc*, const void *data, uint64_t bytes);
MuSampler mu_sampler(MuSite, MuDevice*, const MuSamplerDesc*);
MuTexSet  mu_texset(MuSite, MuDevice*, const MuTex tex[MU_TEXSET_SLOTS],
                    const MuSampler smp[MU_TEXSET_SLOTS], uint32_t slots);
MuPipe    mu_pipe(MuSite, MuDevice*, const MuPipeDesc*);
MuMesh    mu_mesh(MuSite, MuDevice*, const MuMeshDesc*);

void mu_tex_release(MuDevice*, MuTex);
void mu_texset_release(MuDevice*, MuTexSet);
void mu_mesh_release(MuDevice*, MuMesh);

// Call-site wrappers. The verbs take a MuSite first; you write the uppercase
// form and the fault names your file and line.
//
// They are variadic on purpose. A designated initializer at the call site
// -- &(MuPassOpen){ .depth = MU_D24S8, .samples = 4 } -- contains commas that
// no parentheses protect, so a fixed-arity macro would split it into arguments.
// __VA_ARGS__ captures the tail whole, which is what lets the call site stay
// self-documenting instead of forcing an extra pair of parens on every call.
#define MU_TEX(d, ...)          mu_tex(MU_HERE, (d), __VA_ARGS__)
#define MU_SAMPLER(d, ...)      mu_sampler(MU_HERE, (d), __VA_ARGS__)
#define MU_TEXSET(d, ...)       mu_texset(MU_HERE, (d), __VA_ARGS__)
#define MU_PIPE(d, ...)         mu_pipe(MU_HERE, (d), __VA_ARGS__)
#define MU_MESH(d, ...)         mu_mesh(MU_HERE, (d), __VA_ARGS__)

// ============================================================
// 6. THE FRAME  (a straight-line program)
// ============================================================

bool mu_frame_begin(MuDevice *d, MuFrame **out);   // SUBMIT: acquire + begin
void mu_frame_end(MuDevice *d, MuFrame *f);        // SUBMIT: 1 submit, 1 present

// Passes are opened with every parameter at the call site, then hashed to a
// cached render pass + framebuffer. First use compiles; afterwards it is a hash
// lookup. This is what lets a pass be conditional, resized, or prototyped
// without a declaration anywhere else in the program.
typedef struct MuPassOpen {
    MuTex    color[MU_MAX_COLOR_ATTACH];  // the images this pass writes
    uint8_t  color_count;            // 0, or [0] == MU_NULL(MuTex) -> swapchain
    MuLoad   load[MU_MAX_COLOR_ATTACH];
    MuStore  store[MU_MAX_COLOR_ATTACH];
    bool     transient[MU_MAX_COLOR_ATTACH];   // LAZILY_ALLOCATED
    MuFmt    depth;
    MuLoad   depth_load;
    MuStore  depth_store;
    uint8_t  samples;                // 4 = MSAA
    bool     resolve;                // resolved in-pass, never stored

    uint32_t width, height;          // 0 = the target's size
    MuTex    resolve_to;             // where the resolve lands
} MuPassOpen;

void mu_pass_begin(MuSite, MuFrame*, const MuPassOpen*);   // BIND: cache hit
void mu_pass_end(MuSite, MuFrame*);                        // BIND: 1 barrier

#define MU_PASS_BEGIN(f, ...)   mu_pass_begin(MU_HERE, (f), __VA_ARGS__)
#define MU_PASS_END(f)          mu_pass_end(MU_HERE, (f))

// Binding verbs. Each deduplicates against what is already bound, so binding
// the same pipe twice costs nothing and putting the same call in a loop is free.
void mu_pipe_bind(MuSite, MuFrame*, MuPipe);        // BIND
void mu_texset_bind(MuSite, MuFrame*, MuTexSet);    // BIND
void mu_mesh_bind(MuSite, MuFrame*, MuMesh);        // BIND: arenas + indices, once

// Per-draw data. mu_param is CPU only: it writes 16 bytes into the ring and
// hands back an offset. mu_push sends 8 bytes; it carries the offset, never data.
uint32_t mu_param(MuFrame*, const void *data, uint32_t bytes);   // CPU
void     mu_push(MuSite, MuFrame*, uint32_t param_off, uint32_t flags);  // BIND

// One draw. Indexed, always: the cheapest measured mobile configuration.
void mu_draw_(MuSite, MuFrame*, uint32_t index_count, uint32_t first_index,
              int32_t vertex_offset, uint32_t instances);        // DRAW
void mu_draw_mesh_(MuSite, MuFrame*, MuMesh);                    // DRAW: whole mesh

#define MU_DRAW(f, ...)         mu_draw_(MU_HERE, (f), __VA_ARGS__)
#define MU_DRAW_MESH(f, ...)    mu_draw_mesh_(MU_HERE, (f), __VA_ARGS__)
#define MU_PIPE_BIND(f, p)                mu_pipe_bind(MU_HERE, (f), (p))
#define MU_TEXSET_BIND(f, t)              mu_texset_bind(MU_HERE, (f), (t))
#define MU_MESH_BIND(f, m)                mu_mesh_bind(MU_HERE, (f), (m))
#define MU_PUSH(f, off, flags)            mu_push(MU_HERE, (f), (off), (flags))

// The ONE region where draw order may change. Everything between these two
// calls is order-independent by contract; at mu_sort_end the API sorts it by
// (pipe, texset) and records it, which is where the 10 000-draws-to-8-binds win
// comes from. State is not in the key because state is now part of the pipe.
//
// NOT YET IN THE KEY: per-draw depth. Sorting opaque draws front-to-back is what
// feeds Mali's Forward Pixel Kill and Adreno's LRZ, and Arm explicitly prefers it
// to a Z-prepass (a prepass doubles vertex + tile-list traffic). A sort key is a
// scope, not a declaration, so this can be added without touching the design --
// but it needs a depth argument at the draw, and that is a call-site change, so
// it is not being made blind. Omit both calls and nothing is reordered: the CPU cost
// of the sort is real, so the API never pays it on your behalf.
void mu_sort_begin(MuSite, MuFrame*);   // CPU: start recording a region
void mu_sort_end(MuSite, MuFrame*);     // CPU + BIND: sort, then record

#define MU_SORT_BEGIN(f)  mu_sort_begin(MU_HERE, (f))
#define MU_SORT_END(f)    mu_sort_end(MU_HERE, (f))

// Streaming geometry: rewrite a mesh's ranges. Allocates a fresh range so a
// submission in flight never sees a half-written mesh; the old one retires after
// MU_FRAMES_IN_FLIGHT frames. The one creation verb that can fail at runtime.
bool mu_mesh_rewrite_(MuSite, MuFrame*, MuMesh, const MuMeshDesc*);
#define MU_MESH_REWRITE(f, ...) mu_mesh_rewrite_(MU_HERE, (f), __VA_ARGS__)
void mu_mesh_reserve(const MuDevice *d, uint32_t *free_verts, uint32_t *free_idx);

// ============================================================
// 7. THE SHADER ABI  (fixed, and identical to mg's: this did not need changing)
// ============================================================
//
//   set 0, binding 0   uniform   per-frame constants, <= 256 B
//   set 0, binding 1   storage   the param ring
//   set 1, binding 0   sampler2D [4]   the texture set: 4 samplers, immutable
//   push constant, 8 B:  uint const_off;  uint flags;
//
// The push carries an index into the arena, which is why it fits in 8 bytes.
// Geometry offsets are draw-command arguments: firstIndex and vertexOffset,
// which the hardware's fetch unit adds itself.

typedef struct MuPush {
    uint32_t const_off;
    uint32_t flags;
} MuPush;

_Static_assert(sizeof(MuPush) == MU_PUSH_BYTES, "the push block is exactly 8 bytes");

void mu_frame_const(MuFrame*, const void *data, uint32_t bytes);   // CPU

// ============================================================
// 8. MEASURING
// ============================================================

typedef struct MuStats {
    uint32_t draws, passes;
    uint32_t pipe_binds, texset_binds;            // emitted, after dedup
    uint32_t sort_regions, sort_us;               // paid only where you asked
    uint32_t pipes_compiled;                      // at mu_pipe, never mid-frame
    uint64_t cmd_bytes;
    double   cpu_ms, gpu_ms;
} MuStats;

const MuStats *mu_stats(const MuDevice *d);

#endif // MU_H
