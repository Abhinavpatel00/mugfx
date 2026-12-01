/* mui_render_internal.h -- paint list, atlas pages, batch recording state.
 *
 * Internal only; never installed. Included by mui_paint.c, mui_render.c,
 * mui_text.c and mui_internal.h.
 */
#ifndef MUI_RENDER_INTERNAL_H
#define MUI_RENDER_INTERNAL_H

#include "mui/mui.h"
#include "mui/mui_types.h"

#include "vk_mobile.h"

/* --------------------------------------------------------- paint list --- */

/* IDVS streams: stream 0 positions, stream 1 attributes. */
typedef struct MuiVertPos { float x, y; } MuiVertPos;

typedef struct MuiVertAttr {
    float    u, v;
    uint32_t rgba;          /* premultiplied, packed 0xAABBGGRR */
} MuiVertAttr;

/* A run of adjacent compatible draws: (pipe, blend variant, atlas page,
 * clip state) equal across the run. Runs are emitted in painter's order --
 * never globally sorted, so alpha stays correct. */
typedef struct MuiRun {
    uint32_t first_index;
    uint32_t index_count;
    uint32_t image_slot;    /* atlas page slot, 0 = untextured */
    MuiRect  scissor;       /* px, intersected clip rect */
    float    radii[4];      /* rounded-clip radii, px */
    uint8_t  clip_mode;     /* 0 = scissor only, 1 = rounded mask in push */
    uint8_t  blend;         /* 0 = premul alpha, 1 = opaque */
    uint16_t pipe_slot;     /* 0 = ui_main, 1 = ui_composite */
} MuiRun;

typedef struct MuiPaintList {
    MuiVertPos  *pos;
    MuiVertAttr *attr;
    uint16_t    *idx;       /* upgraded to u32 indices past 64k (see flags) */
    MuiRun      *runs;
    uint32_t     vert_count, vert_cap;
    uint32_t     idx_count, idx_cap;
    uint32_t     run_count, run_cap;
    uint32_t     open_run;  /* run currently appended to, UINT32_MAX = none */
    uint32_t     flags;     /* MUI_PL_* */
    uint32_t     blur_run;  /* first run from a backdrop-blurred node, UINT32_MAX = none */
    MuiRect      blur_rect;
    float        blur_radii[4];
    float        blur_dp;
} MuiPaintList;

enum {
    MUI_PL_U32 = 1u << 0    /* indices widened to 32-bit */
};

#define MUI_CLIP_STACK_MAX 16

typedef struct MuiClipFrame {
    MuiRect clip;
    float   radii[4];
    uint8_t clip_mode;
} MuiClipFrame;

/* Painter handle given to canvas / on_paint callbacks. */
struct MuiPaint {
    struct MuiCtx *ui;      /* set by mui_paint_build for callbacks */
    MuiPaintList *list;
    MuiRect       clip;     /* current clip rect, px */
    float         radii[4]; /* current rounded clip */
    uint8_t       clip_mode;
    uint8_t       blend;    /* 0 = premul alpha, 1 = opaque */
    MuiColor      tint;     /* multiplied into emitted vertex colors */
    uint32_t      image_slot;
    MuiClipFrame  clip_stack[MUI_CLIP_STACK_MAX];
    uint32_t      clip_depth;
};

/* ------------------------------------------------------------- atlases --- */

typedef struct MuiAtlasPage {
    Image      img;         /* vk_mobile handle, IMAGE_NIL until created */
    uint8_t   *cpu;         /* staging bitmap: R8 or RGBA8, size*size */
    uint32_t   size;
    uint16_t   shelf_x, shelf_y, shelf_h;   /* shelf packer cursor */
    uint32_t   used_px;
    uint64_t   last_use;    /* frame counter for LRU */
    uint8_t    channels;    /* 1 = R8, 4 = RGBA8 */
    uint8_t    dirty;       /* cpu changed this frame -> whole-page upload */
    uint8_t    kind;        /* 0 = text, 1 = emoji, 2 = icon */
    uint8_t    _pad;
} MuiAtlasPage;

/* Shelf-pack a (w,h) rect into pages of `kind`; returns page index or
 * UINT32_MAX when full (caller evicts LRU glyphs and retries). Marks dirty. */
uint32_t mui_atlas_alloc(MuiCtx *ui, uint32_t kind, uint32_t w, uint32_t h,
                         uint16_t *out_x, uint16_t *out_y);
void     mui_atlas_release_rect(MuiCtx *ui, uint32_t page, uint32_t x,
                                uint32_t y, uint32_t w, uint32_t h);

/* -------------------------------------------------------- image cache --- */

typedef struct MuiImageSlot {
    Image    gpu;            /* IMAGE_NIL when unused */
    uint32_t gen;            /* odd = live, bumps by 2 per alloc (ABA-safe) */
    uint32_t next_free;      /* free-list link when gen is even */
    uint16_t w, h;
    uint8_t  owned;          /* false = borrowed AHB import */
    uint8_t  _pad;
    void    *staging;        /* RGBA8 copy pending GPU upload, freed after */
} MuiImageSlot;

typedef struct MuiImageCache {
    MuiImageSlot *slots;     /* cfg.max_images + 1 (index 0 reserved) */
    uint32_t      cap;
    uint32_t      free_head;
    uint32_t      live_count;
} MuiImageCache;

/* -------------------------------------------------------- render state --- */

typedef struct MuiRenderState {
    ShaderId vs, fs;
    Pipe     pipe_main;
    Pipe     pipe_offscreen;    /* FMT_RGBA8_UNORM offscreen UI/blur pass */
    Pipe     pipe_composite;    /* damage-mode blit, 0 until used */
    Sampler  sampler;
    Image    white_img;         /* 1x1 white RGBA8 fallback for untextured runs */
    Image    blur_img[3];       /* 1/2, 1/4, 1/8 res backdrop blur chain */
    uint32_t blur_w, blur_h;
    Format   cached_format;     /* frame_format() at pipe creation */
    bool     pipes_ready;

    MuiAtlasPage *pages;        /* text + emoji + icon, contiguous */
    uint32_t      page_count;

    MuiImageCache images;       /* content images (photos, icons > atlas) */

    /* Host-visible geometry ring: 3 slots, each geometry_budget bytes.
     * Slot reuse is safe because frame_begin waited on that frame's fence. */
    Buffer vb;                  /* positions + attributes + indices */
    uint64_t slot_stride;       /* aligned bytes per slot */
    uint32_t frame_slot;        /* 0..2, == vk_mobile frame slot */

    MuiPaintList list;          /* rebuilt by mui_paint, read by mui_render */

    /* damage mode (MUI_RENDER_DAMAGE) */
    Image   target;             /* persistent RGBA8 UI target */
    MuiRect damage;             /* union of dirty rects this frame */
    bool    damage_valid;

    uint32_t binds_this_pass;   /* debug budget: <= 64 sampled binds/pass */
} MuiRenderState;

/* Called by mui_render inside an active frame: uploads dirty pages, ensures
 * pipes for frame_format(), builds PassDesc, replays runs. */
void mui_render_pass(MuiCtx *ui, Gpu *gpu);

/* Rebuild the paint list from order[] (mui_paint.c). */
void mui_paint_build(MuiCtx *ui);

/* image_slot encoding inside MuiRun:
 *   0                  = untextured
 *   1 .. page_count    = atlas page (page = slot - 1)
 *   0x8000_0000 | i+1  = content image cache entry i */
#define MUI_IMG_NONE       0u
#define MUI_ATLAS_SLOT(p)      ((uint32_t)(p) + 1u)
#define MUI_ATLAS_SLOT_PAGE(s) ((uint32_t)(s) - 1u)
#define MUI_CONTENT_SLOT(i)    (0x80000000u | ((uint32_t)(i) + 1u))
#define MUI_CONTENT_SLOT_IDX(s) (((s) & 0x7FFFFFFFu) - 1u)

/* Emit helpers shared by paint.c and widget on_paint callbacks. */
void mui_emit_quad(MuiPaint *p, MuiRect r, const float uv[4], MuiColor c);
void mui_emit_run_break(MuiPaint *p, uint32_t image_slot, uint8_t blend);
float mui_paint_text_span(MuiCtx *ui, MuiPaint *p, MuiRect r,
                          const char *utf8, uint32_t len, uint32_t str_gen,
                          float size_dp, MuiColor color, uint8_t align);

#endif /* MUI_RENDER_INTERNAL_H */
