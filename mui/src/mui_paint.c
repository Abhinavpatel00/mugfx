/* mui_paint.c -- atlas shelf packer, canvas primitives, paint-list build.
 *
 * The paint list is rebuilt top-down from order[] when dirty[PAINT]: shadow,
 * background, gradient, border, then the class's on_paint (or generic text),
 * then children. Runs close whenever (image, blend, clip, radii) change, so
 * painter's order is preserved and alpha composites correctly.
 */
#include "internal/mui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --------------------------------------------------------------- atlas --- */

static void atlas_init(MuiCtx *ui) {
    MuiRenderState *rs = &ui->render;
    if (rs->pages) return;
    uint32_t n = ui->cfg.text_pages + ui->cfg.emoji_pages + ui->cfg.icon_pages;
    uint32_t size = ui->cfg.atlas_page_size ? ui->cfg.atlas_page_size : 1024;
    rs->pages = calloc(n, sizeof(MuiAtlasPage));
    if (!rs->pages) abort();
    rs->page_count = n;
    for (uint32_t i = 0; i < n; ++i) {
        MuiAtlasPage *p = &rs->pages[i];
        uint32_t base = ui->cfg.text_pages;
        uint32_t base2 = base + ui->cfg.emoji_pages;
        p->kind = i < base ? 0 : (i < base2 ? 1 : 2);
        p->channels = p->kind == 1 ? 4 : 1;   /* emoji = RGBA8 */
        p->size = size;
        p->cpu = calloc((size_t)size * size, p->channels);
        if (!p->cpu) abort();
        p->img = (Image){ 0 };               /* created on first upload */
        p->shelf_y = 0;
        p->shelf_h = 1;
    }
}

/* invalidate every glyph loc pointing at `page` (parallel key/loc arrays) */
static void atlas_invalidate_page(MuiCtx *ui, uint32_t page) {
    MuiTextState *t = &ui->text;
    uint32_t cap = ui->cfg.shape_cache_size;
    for (uint32_t i = 0; i < cap; ++i)
        if (t->glyph_locs[i].page == page && t->glyph_keys[i].glyph)
            memset(&t->glyph_keys[i], 0, sizeof(MuiGlyphKey));
}

static bool shelf_try(MuiAtlasPage *p, uint32_t w, uint32_t h,
                      uint16_t *ox, uint16_t *oy) {
    uint32_t aw = w + 1, ah = h + 1;          /* 1 px gutter against bleed */
    if (aw > p->size || ah > p->size) return false;
    if (p->shelf_x + aw <= p->size && p->shelf_y + ah <= p->size) {
        *ox = (uint16_t)p->shelf_x;
        *oy = (uint16_t)p->shelf_y;
        p->shelf_x = (uint16_t)(p->shelf_x + aw);
        if (p->shelf_h < ah) p->shelf_h = (uint16_t)ah;
        p->used_px += w * h;
        return true;
    }
    uint32_t ny = p->shelf_y + p->shelf_h;
    if (ny + ah > p->size) return false;
    p->shelf_y = (uint16_t)ny;
    p->shelf_x = (uint16_t)aw;
    p->shelf_h = (uint16_t)ah;
    *ox = 0;
    *oy = (uint16_t)ny;
    p->used_px += w * h;
    return true;
}

uint32_t mui_atlas_alloc(MuiCtx *ui, uint32_t kind, uint32_t w, uint32_t h,
                         uint16_t *out_x, uint16_t *out_y) {
    atlas_init(ui);
    MuiRenderState *rs = &ui->render;
    uint32_t base = ui->cfg.text_pages;
    uint32_t base2 = base + ui->cfg.emoji_pages;
    uint32_t lo = kind == 0 ? 0 : (kind == 1 ? base : base2);
    uint32_t hi = kind == 0 ? base : (kind == 1 ? base2 : rs->page_count);

    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t i = lo; i < hi; ++i) {
            MuiAtlasPage *p = &rs->pages[i];
            if (shelf_try(p, w, h, out_x, out_y)) {
                p->dirty = 1;
                p->last_use = ui->stats.paint_builds;
                return i;
            }
        }
        /* full: evict the least-recently-used page of this kind */
        uint32_t victim = UINT32_MAX;
        uint64_t best = UINT64_MAX;
        uint64_t frame = ui->stats.paint_builds;
        for (uint32_t i = lo; i < hi; ++i) {
            MuiAtlasPage *p = &rs->pages[i];
            uint64_t age = frame - p->last_use;
            if (age >= best && p->used_px) { best = age; victim = i; }
            else if (victim == UINT32_MAX) { best = age; victim = i; }
        }
        if (victim == UINT32_MAX) break;
        MuiAtlasPage *p = &rs->pages[victim];
        atlas_invalidate_page(ui, victim);
        memset(p->cpu, 0, (size_t)p->size * p->size * p->channels);
        p->shelf_x = 0;
        p->shelf_y = 0;
        p->shelf_h = 1;
        p->used_px = 0;
        p->dirty = 1;
        p->last_use = frame;
    }
    return UINT32_MAX;
}

void mui_atlas_release_rect(MuiCtx *ui, uint32_t page, uint32_t x,
                            uint32_t y, uint32_t w, uint32_t h) {
    (void)ui; (void)page; (void)x; (void)y; (void)w; (void)h;
    /* v1: no intra-page reuse; LRU page eviction reclaims wholesale. */
}

/* --------------------------------------------------------- list growth --- */

static void list_ensure(MuiPaintList *l, uint32_t add_v, uint32_t add_i) {
    if (l->vert_count + add_v > l->vert_cap) {
        uint32_t cap = l->vert_cap ? l->vert_cap * 2 : 4096;
        while (cap < l->vert_count + add_v) cap *= 2;
        l->pos = realloc(l->pos, (size_t)cap * sizeof(MuiVertPos));
        l->attr = realloc(l->attr, (size_t)cap * sizeof(MuiVertAttr));
        if (!l->pos || !l->attr) abort();
        l->vert_cap = cap;
    }
    if (l->idx_count + add_i > l->idx_cap) {
        uint32_t cap = l->idx_cap ? l->idx_cap * 2 : 6144;
        while (cap < l->idx_count + add_i) cap *= 2;
        /* always stored as uint32 (MUI_PL_U32 set from the first build) */
        l->idx = realloc(l->idx, (size_t)cap * sizeof(uint32_t));
        if (!l->idx) abort();
        l->idx_cap = cap;
    }
}

static uint32_t *idx_u32(MuiPaintList *l) { return (uint32_t *)(void *)l->idx; }

static void run_close(MuiPaintList *l) { l->open_run = UINT32_MAX; }

static void run_touch(MuiPaint *p) {
    MuiPaintList *l = p->list;
    if (l->open_run != UINT32_MAX) {
        MuiRun *r = &l->runs[l->open_run];
        if (r->image_slot == p->image_slot && r->blend == p->blend &&
            r->pipe_slot == 0 &&
            memcmp(&r->scissor, &p->clip, sizeof(MuiRect)) == 0 &&
            memcmp(r->radii, p->radii, sizeof r->radii) == 0 &&
            r->clip_mode == p->clip_mode)
            return;
        run_close(l);
    }
    if (l->run_count >= l->run_cap) {
        uint32_t cap = l->run_cap ? l->run_cap * 2 : 256;
        l->runs = realloc(l->runs, (size_t)cap * sizeof(MuiRun));
        if (!l->runs) abort();
        l->run_cap = cap;
    }
    MuiRun *r = &l->runs[l->run_count++];
    memset(r, 0, sizeof *r);
    r->first_index = l->idx_count;
    r->index_count = 0;
    r->image_slot = p->image_slot;
    r->scissor = p->clip;
    memcpy(r->radii, p->radii, sizeof r->radii);
    r->clip_mode = p->clip_mode;
    r->blend = p->blend;
    r->pipe_slot = 0;
    l->open_run = l->run_count - 1;
}

static uint32_t pack_premul(MuiColor c, MuiColor tint) {
    float r = (c.r / 255.0f) * (tint.r / 255.0f);
    float g = (c.g / 255.0f) * (tint.g / 255.0f);
    float b = (c.b / 255.0f) * (tint.b / 255.0f);
    float a = (c.a / 255.0f) * (tint.a / 255.0f);
    r *= a; g *= a; b *= a;                       /* premultiply */
    uint32_t R = (uint32_t)(r * 255.0f + 0.5f);
    uint32_t G = (uint32_t)(g * 255.0f + 0.5f);
    uint32_t B = (uint32_t)(b * 255.0f + 0.5f);
    uint32_t A = (uint32_t)(a * 255.0f + 0.5f);
    return R | (G << 8) | (B << 16) | (A << 24);
}

void mui_emit_quad(MuiPaint *p, MuiRect r, const float uv[4], MuiColor c) {
    MuiPaintList *l = p->list;
    run_touch(p);
    list_ensure(l, 4, 6);
    uint32_t v = l->vert_count;
    uint32_t col = pack_premul(c, p->tint);

    l->pos[v + 0] = (MuiVertPos){ r.x, r.y };
    l->pos[v + 1] = (MuiVertPos){ r.x + r.w, r.y };
    l->pos[v + 2] = (MuiVertPos){ r.x + r.w, r.y + r.h };
    l->pos[v + 3] = (MuiVertPos){ r.x, r.y + r.h };
    l->attr[v + 0] = (MuiVertAttr){ uv[0], uv[1], col };
    l->attr[v + 1] = (MuiVertAttr){ uv[2], uv[1], col };
    l->attr[v + 2] = (MuiVertAttr){ uv[2], uv[3], col };
    l->attr[v + 3] = (MuiVertAttr){ uv[0], uv[3], col };

    uint32_t *ix = idx_u32(l);
    ix[l->idx_count + 0] = v;
    ix[l->idx_count + 1] = v + 1;
    ix[l->idx_count + 2] = v + 2;
    ix[l->idx_count + 3] = v;
    ix[l->idx_count + 4] = v + 2;
    ix[l->idx_count + 5] = v + 3;
    l->vert_count += 4;
    l->idx_count += 6;
    if (l->open_run != UINT32_MAX)
        l->runs[l->open_run].index_count += 6;
}

void mui_emit_run_break(MuiPaint *p, uint32_t image_slot, uint8_t blend) {
    p->image_slot = image_slot;
    p->blend = blend;
    run_close(p->list);
}

void mui_paint_push_clip(MuiPaint *p, MuiRect rect, const float radii[4]) {
    if (p->clip_depth < MUI_CLIP_STACK_MAX) {
        MuiClipFrame *cf = &p->clip_stack[p->clip_depth++];
        cf->clip = p->clip;
        memcpy(cf->radii, p->radii, sizeof cf->radii);
        cf->clip_mode = p->clip_mode;
    }
    /* intersect with the current clip */
    MuiRect c = p->clip;
    float x0 = rect.x > c.x ? rect.x : c.x;
    float y0 = rect.y > c.y ? rect.y : c.y;
    float x1 = (rect.x + rect.w) < (c.x + c.w) ? (rect.x + rect.w)
                                               : (c.x + c.w);
    float y1 = (rect.y + rect.h) < (c.y + c.h) ? (rect.y + rect.h)
                                               : (c.y + c.h);
    p->clip.x = x0;
    p->clip.y = y0;
    p->clip.w = x1 > x0 ? x1 - x0 : 0;
    p->clip.h = y1 > y0 ? y1 - y0 : 0;
    if (radii) {
        memcpy(p->radii, radii, sizeof p->radii);
        p->clip_mode = 1;
    }
    run_close(p->list);              /* next emit opens with the new clip */
}

void mui_paint_pop_clip(MuiPaint *p) {
    if (p->clip_depth > 0) {
        MuiClipFrame *cf = &p->clip_stack[--p->clip_depth];
        p->clip = cf->clip;
        memcpy(p->radii, cf->radii, sizeof p->radii);
        p->clip_mode = cf->clip_mode;
    } else {
        p->clip_mode = 0;
        memset(p->radii, 0, sizeof p->radii);
    }
    run_close(p->list);
}

void mui_paint_push_clip_rect(MuiPaint *p, MuiRect r) {
    mui_paint_push_clip(p, r, NULL);
}

void mui_paint_pop_clip_rect(MuiPaint *p) {
    mui_paint_pop_clip(p);
}

/* ------------------------------------------------------------ geometry --- */

static const float UV_FULL[4] = { 0, 0, 1, 1 };

void mui_paint_rect(MuiPaint *p, MuiRect r, MuiColor c) {
    if (c.a == 0) return;
    mui_emit_quad(p, r, UV_FULL, c);
}

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static MuiColor eval_grad(const MuiGradient *grad, MuiRect r, float x, float y) {
    if (!grad || grad->kind == MUI_GRAD_NONE || grad->stop_count < 2)
        return (MuiColor){ 255, 255, 255, 255 };
    float ang = grad->angle * 3.14159265f / 180.0f;
    float dx = cosf(ang), dy = sinf(ang);
    float nx = r.w > 0 ? (x - r.x) / r.w - 0.5f : 0.0f;
    float ny = r.h > 0 ? (y - r.y) / r.h - 0.5f : 0.0f;
    float span = fabsf(dx) + fabsf(dy);
    float t = (span > 1e-4f) ? ((nx * dx + ny * dy) / span + 0.5f) : 0.5f;
    t = clampf(t, 0.0f, 1.0f);

    uint32_t sc = grad->stop_count;
    if (sc > MUI_MAX_GRAD_STOPS) sc = MUI_MAX_GRAD_STOPS;
    if (t <= grad->stop_pos[0]) return grad->stop_color[0];
    for (uint32_t i = 0; i + 1 < sc; ++i) {
        float p0 = grad->stop_pos[i], p1 = grad->stop_pos[i + 1];
        if (t <= p1 || i + 2 == sc) {
            float lt = (p1 > p0) ? clampf((t - p0) / (p1 - p0), 0.0f, 1.0f) : 0.0f;
            MuiColor a = grad->stop_color[i], b = grad->stop_color[i + 1];
            return (MuiColor){
                (uint8_t)(a.r + (b.r - a.r) * lt + 0.5f),
                (uint8_t)(a.g + (b.g - a.g) * lt + 0.5f),
                (uint8_t)(a.b + (b.b - a.b) * lt + 0.5f),
                (uint8_t)(a.a + (b.a - a.a) * lt + 0.5f),
            };
        }
    }
    return grad->stop_color[sc - 1];
}

/* Build clockwise perimeter + mitered outward normals for a rounded rect. */
static int build_rounded_perim(MuiRect r, const float rad[4],
                               float px[96], float py[96],
                               float nx[96], float ny[96]) {
    float max_r = fminf(r.w, r.h) * 0.5f;
    float r0 = clampf(rad[0], 0, max_r);
    float r1 = clampf(rad[1], 0, max_r);
    float r2 = clampf(rad[2], 0, max_r);
    float r3 = clampf(rad[3], 0, max_r);
    struct { float cx, cy, rad, a0, a1; } corners[4] = {
        { r.x + r0,       r.y + r0,       r0, 180, 270 },
        { r.x + r.w - r1, r.y + r1,       r1, 270, 360 },
        { r.x + r.w - r2, r.y + r.h - r2, r2,   0,  90 },
        { r.x + r3,       r.y + r.h - r3, r3,  90, 180 },
    };
    int n = 0;
    for (int ci = 0; ci < 4; ++ci) {
        float rr = corners[ci].rad;
        if (rr < 0.5f) {
            if (n < 96) {
                px[n] = corners[ci].cx + ((ci == 0 || ci == 3) ? -rr : rr);
                py[n] = corners[ci].cy + ((ci == 0 || ci == 1) ? -rr : rr);
                n++;
            }
            continue;
        }
        int steps = (int)(rr * 0.65f) + 4;
        if (steps > 18) steps = 18;
        for (int s = 0; s <= steps && n < 96; ++s) {
            float t = corners[ci].a0 +
                      (corners[ci].a1 - corners[ci].a0) * ((float)s / steps);
            float a = t * 3.14159265f / 180.0f;
            float x = corners[ci].cx + cosf(a) * rr;
            float y = corners[ci].cy + sinf(a) * rr;
            if (n > 0 && fabsf(x - px[n - 1]) < 0.05f && fabsf(y - py[n - 1]) < 0.05f)
                continue;
            px[n] = x;
            py[n] = y;
            n++;
        }
    }
    if (n > 2 && fabsf(px[n - 1] - px[0]) < 0.05f && fabsf(py[n - 1] - py[0]) < 0.05f)
        n--;
    for (int i = 0; i < n; ++i) {
        int prev = (i + n - 1) % n;
        int next = (i + 1) % n;
        float dx0 = px[i] - px[prev], dy0 = py[i] - py[prev];
        float l0 = sqrtf(dx0 * dx0 + dy0 * dy0);
        float ex0 = l0 > 1e-4f ? dy0 / l0 : 0.0f;
        float ey0 = l0 > 1e-4f ? -dx0 / l0 : 0.0f;

        float dx1 = px[next] - px[i], dy1 = py[next] - py[i];
        float l1 = sqrtf(dx1 * dx1 + dy1 * dy1);
        float ex1 = l1 > 1e-4f ? dy1 / l1 : 0.0f;
        float ey1 = l1 > 1e-4f ? -dx1 / l1 : 0.0f;

        float mx = ex0 + ex1, my = ey0 + ey1;
        float ml = sqrtf(mx * mx + my * my);
        if (ml > 1e-4f) {
            mx /= ml; my /= ml;
            float d = mx * ex0 + my * ey0;
            float miter = d > 0.5f ? (1.0f / d) : 1.414f;
            if (miter > 1.5f) miter = 1.5f;
            nx[i] = mx * miter;
            ny[i] = my * miter;
        } else {
            nx[i] = ex0;
            ny[i] = ey0;
        }
    }
    return n;
}

/* Anti-aliased filled rounded rect (supports optional linear gradient). */
static void fan_rounded_grad(MuiPaint *p, MuiRect r, const float rad[4],
                             MuiColor c, const MuiGradient *grad) {
    bool has_grad = grad && grad->kind != MUI_GRAD_NONE && grad->stop_count >= 2;
    if ((!has_grad && c.a == 0) || r.w <= 0 || r.h <= 0) return;

    float px[96], py[96], nx[96], ny[96];
    int n = build_rounded_perim(r, rad, px, py, nx, ny);
    if (n < 3) { mui_emit_quad(p, r, UV_FULL, c); return; }

    const float aa_in = 0.35f, aa_out = 0.65f;
    MuiPaintList *l = p->list;
    run_touch(p);
    list_ensure(l, 1u + (uint32_t)n * 2u, (uint32_t)n * 9u);

    uint32_t v0 = l->vert_count;
    float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
    MuiColor cc = has_grad ? eval_grad(grad, r, cx, cy) : c;
    l->pos[v0] = (MuiVertPos){ cx, cy };
    l->attr[v0] = (MuiVertAttr){ 0.5f, 0.5f, pack_premul(cc, p->tint) };

    for (int i = 0; i < n; ++i) {
        MuiColor vc = has_grad ? eval_grad(grad, r, px[i], py[i]) : c;
        MuiColor vz = (MuiColor){ vc.r, vc.g, vc.b, 0 };
        uint32_t col_in = pack_premul(vc, p->tint);
        uint32_t col_out = pack_premul(vz, p->tint);
        float ix = px[i] - nx[i] * aa_in;
        float iy = py[i] - ny[i] * aa_in;
        float ox = px[i] + nx[i] * aa_out;
        float oy = py[i] + ny[i] * aa_out;
        float u = r.w > 0 ? (px[i] - r.x) / r.w : 0.5f;
        float v = r.h > 0 ? (py[i] - r.y) / r.h : 0.5f;

        uint32_t vi = v0 + 1u + (uint32_t)i * 2u;
        l->pos[vi]     = (MuiVertPos){ ix, iy };
        l->attr[vi]    = (MuiVertAttr){ u, v, col_in };
        l->pos[vi + 1] = (MuiVertPos){ ox, oy };
        l->attr[vi + 1] = (MuiVertAttr){ u, v, col_out };
    }

    uint32_t *ix = idx_u32(l);
    for (int i = 0; i < n; ++i) {
        int j = (i + 1) % n;
        uint32_t ai = v0 + 1u + (uint32_t)i * 2u;
        uint32_t ao = ai + 1u;
        uint32_t bi = v0 + 1u + (uint32_t)j * 2u;
        uint32_t bo = bi + 1u;
        ix[l->idx_count++] = v0;
        ix[l->idx_count++] = ai;
        ix[l->idx_count++] = bi;
        ix[l->idx_count++] = ai;
        ix[l->idx_count++] = ao;
        ix[l->idx_count++] = bo;
        ix[l->idx_count++] = ai;
        ix[l->idx_count++] = bo;
        ix[l->idx_count++] = bi;
    }
    l->vert_count += 1u + (uint32_t)n * 2u;
    if (l->open_run != UINT32_MAX)
        l->runs[l->open_run].index_count = l->idx_count -
                                           l->runs[l->open_run].first_index;
}

static void fan_rounded(MuiPaint *p, MuiRect r, const float rad[4],
                        MuiColor c) {
    fan_rounded_grad(p, r, rad, c, NULL);
}

/* Feathered soft shadow: core fill + 2 smooth perimeter falloff rings. */
static void paint_soft_shadow(MuiPaint *p, MuiRect r, const float rad[4],
                              float blur, float spread, MuiColor c) {
    if (c.a == 0) return;
    MuiRect base = { r.x - spread, r.y - spread,
                     r.w + spread * 2.0f, r.h + spread * 2.0f };
    float brad[4] = {
        rad[0] > 0 ? rad[0] + spread : 0,
        rad[1] > 0 ? rad[1] + spread : 0,
        rad[2] > 0 ? rad[2] + spread : 0,
        rad[3] > 0 ? rad[3] + spread : 0,
    };
    if (blur <= 0.75f) {
        fan_rounded(p, base, brad, c);
        return;
    }
    float px[96], py[96], nx[96], ny[96];
    int n = build_rounded_perim(base, brad, px, py, nx, ny);
    if (n < 3) return;

    float inset = fminf(blur * 0.35f, fminf(base.w, base.h) * 0.25f);
    float mid_d = blur * 0.42f;
    float out_d = blur * 1.15f;

    MuiColor c_core = c;
    MuiColor c_mid = { c.r, c.g, c.b, (uint8_t)(c.a * 0.34f) };
    MuiColor c_zero = { c.r, c.g, c.b, 0 };
    uint32_t col_core = pack_premul(c_core, p->tint);
    uint32_t col_mid  = pack_premul(c_mid,  p->tint);
    uint32_t col_zero = pack_premul(c_zero, p->tint);

    MuiPaintList *l = p->list;
    run_touch(p);
    list_ensure(l, 1u + (uint32_t)n * 3u, (uint32_t)n * 15u);

    uint32_t v0 = l->vert_count;
    l->pos[v0] = (MuiVertPos){ base.x + base.w * 0.5f, base.y + base.h * 0.5f };
    l->attr[v0] = (MuiVertAttr){ 0.5f, 0.5f, col_core };

    for (int i = 0; i < n; ++i) {
        uint32_t vi = v0 + 1u + (uint32_t)i * 3u;
        l->pos[vi + 0] = (MuiVertPos){ px[i] - nx[i] * inset, py[i] - ny[i] * inset };
        l->attr[vi + 0] = (MuiVertAttr){ 0, 0, col_core };
        l->pos[vi + 1] = (MuiVertPos){ px[i] + nx[i] * mid_d, py[i] + ny[i] * mid_d };
        l->attr[vi + 1] = (MuiVertAttr){ 0, 0, col_mid };
        l->pos[vi + 2] = (MuiVertPos){ px[i] + nx[i] * out_d, py[i] + ny[i] * out_d };
        l->attr[vi + 2] = (MuiVertAttr){ 0, 0, col_zero };
    }

    uint32_t *ix = idx_u32(l);
    for (int i = 0; i < n; ++i) {
        int j = (i + 1) % n;
        uint32_t a0 = v0 + 1u + (uint32_t)i * 3u;
        uint32_t b0 = v0 + 1u + (uint32_t)j * 3u;
        ix[l->idx_count++] = v0; ix[l->idx_count++] = a0; ix[l->idx_count++] = b0;
        for (uint32_t r_idx = 0; r_idx < 2; ++r_idx) {
            uint32_t ai = a0 + r_idx, ao = ai + 1u;
            uint32_t bi = b0 + r_idx, bo = bi + 1u;
            ix[l->idx_count++] = ai; ix[l->idx_count++] = ao; ix[l->idx_count++] = bo;
            ix[l->idx_count++] = ai; ix[l->idx_count++] = bo; ix[l->idx_count++] = bi;
        }
    }
    l->vert_count += 1u + (uint32_t)n * 3u;
    if (l->open_run != UINT32_MAX)
        l->runs[l->open_run].index_count = l->idx_count -
                                           l->runs[l->open_run].first_index;
}

/* Anti-aliased ring sector (with optional rounded endcaps). */
static void ring_sector_aa(MuiPaint *p, float cx, float cy, float r0, float r1,
                           float a0_deg, float a1_deg, MuiColor c, bool caps) {
    if (c.a == 0 || r1 <= 0) return;
    float sweep = a1_deg - a0_deg;
    if (sweep <= 0.1f) return;
    if (sweep > 360.0f) sweep = 360.0f;
    int steps = (int)(sweep / 5.0f) + 3;
    if (steps > 72) steps = 72;
    if (r0 < 0.0f) r0 = 0.0f;

    float thick = r1 - r0;
    float aa = 0.7f;
    float ri0 = r0 - aa, ri1 = r0 + (thick > 1.5f ? 0.3f : 0.0f);
    float ro0 = r1 - (thick > 1.5f ? 0.3f : 0.0f), ro1 = r1 + aa;
    if (ri0 < 0.0f) ri0 = 0.0f;

    MuiPaintList *l = p->list;
    run_touch(p);
    uint32_t need_v = (uint32_t)(steps + 1) * 4u;
    uint32_t need_i = (uint32_t)steps * 18u;
    list_ensure(l, need_v, need_i);

    uint32_t v0 = l->vert_count;
    uint32_t col_solid = pack_premul(c, p->tint);
    uint32_t col_zero  = pack_premul((MuiColor){ c.r, c.g, c.b, 0 }, p->tint);

    for (int i = 0; i <= steps; ++i) {
        float t = a0_deg + sweep * ((float)i / steps);
        float a = t * 3.14159265f / 180.0f;
        float ca = cosf(a), sa = sinf(a);
        uint32_t b = v0 + (uint32_t)i * 4u;
        l->pos[b + 0] = (MuiVertPos){ cx + ca * ri0, cy + sa * ri0 };
        l->pos[b + 1] = (MuiVertPos){ cx + ca * ri1, cy + sa * ri1 };
        l->pos[b + 2] = (MuiVertPos){ cx + ca * ro0, cy + sa * ro0 };
        l->pos[b + 3] = (MuiVertPos){ cx + ca * ro1, cy + sa * ro1 };
        l->attr[b + 0] = (MuiVertAttr){ 0, 0, col_zero };
        l->attr[b + 1] = (MuiVertAttr){ 0, 0, col_solid };
        l->attr[b + 2] = (MuiVertAttr){ 1, 1, col_solid };
        l->attr[b + 3] = (MuiVertAttr){ 1, 1, col_zero };
    }
    uint32_t *ix = idx_u32(l);
    for (int i = 0; i < steps; ++i) {
        uint32_t a = v0 + (uint32_t)i * 4u;
        uint32_t b = a + 4u;
        for (uint32_t k = 0; k < 3; ++k) {
            ix[l->idx_count++] = a + k;
            ix[l->idx_count++] = a + k + 1;
            ix[l->idx_count++] = b + k;
            ix[l->idx_count++] = a + k + 1;
            ix[l->idx_count++] = b + k + 1;
            ix[l->idx_count++] = b + k;
        }
    }
    l->vert_count += need_v;
    if (l->open_run != UINT32_MAX)
        l->runs[l->open_run].index_count = l->idx_count -
                                           l->runs[l->open_run].first_index;

    if (caps && sweep < 359.5f && thick > 2.0f) {
        float cr = thick * 0.5f;
        float rm = (r0 + r1) * 0.5f;
        float rad0 = a0_deg * 3.14159265f / 180.0f;
        float rad1 = (a0_deg + sweep) * 3.14159265f / 180.0f;
        mui_paint_circle(p, (MuiVec2){ cx + cosf(rad0) * rm, cy + sinf(rad0) * rm }, cr, c);
        mui_paint_circle(p, (MuiVec2){ cx + cosf(rad1) * rm, cy + sinf(rad1) * rm }, cr, c);
    }
}

void mui_paint_rounded_rect(MuiPaint *p, MuiRect r, const float radius[4],
                            MuiColor c) {
    fan_rounded(p, r, radius, c);
}

void mui_paint_border(MuiPaint *p, MuiRect r, const float radius[4],
                      float width, MuiColor c) {
    if (c.a == 0 || width <= 0 || r.w <= 0 || r.h <= 0) return;
    float w = clampf(width, 0.5f, fminf(r.w, r.h) * 0.5f);
    float px[96], py[96], nx[96], ny[96];
    int n = build_rounded_perim(r, radius, px, py, nx, ny);
    if (n < 3) return;

    float aa = 0.6f;
    float d_in0  = -w - aa;
    float d_in1  = -w + (w > 1.5f ? 0.25f : 0.0f);
    float d_out0 = (w > 1.5f ? -0.25f : 0.0f);
    float d_out1 = aa;

    MuiPaintList *l = p->list;
    run_touch(p);
    list_ensure(l, (uint32_t)n * 4u, (uint32_t)n * 18u);

    uint32_t v0 = l->vert_count;
    uint32_t col_solid = pack_premul(c, p->tint);
    uint32_t col_zero  = pack_premul((MuiColor){ c.r, c.g, c.b, 0 }, p->tint);

    for (int i = 0; i < n; ++i) {
        uint32_t b = v0 + (uint32_t)i * 4u;
        l->pos[b + 0] = (MuiVertPos){ px[i] + nx[i] * d_in0,  py[i] + ny[i] * d_in0 };
        l->pos[b + 1] = (MuiVertPos){ px[i] + nx[i] * d_in1,  py[i] + ny[i] * d_in1 };
        l->pos[b + 2] = (MuiVertPos){ px[i] + nx[i] * d_out0, py[i] + ny[i] * d_out0 };
        l->pos[b + 3] = (MuiVertPos){ px[i] + nx[i] * d_out1, py[i] + ny[i] * d_out1 };
        l->attr[b + 0] = (MuiVertAttr){ 0, 0, col_zero };
        l->attr[b + 1] = (MuiVertAttr){ 0, 0, col_solid };
        l->attr[b + 2] = (MuiVertAttr){ 1, 1, col_solid };
        l->attr[b + 3] = (MuiVertAttr){ 1, 1, col_zero };
    }
    uint32_t *ix = idx_u32(l);
    for (int i = 0; i < n; ++i) {
        int j = (i + 1) % n;
        uint32_t a = v0 + (uint32_t)i * 4u;
        uint32_t b = v0 + (uint32_t)j * 4u;
        for (uint32_t k = 0; k < 3; ++k) {
            ix[l->idx_count++] = a + k;
            ix[l->idx_count++] = a + k + 1;
            ix[l->idx_count++] = b + k;
            ix[l->idx_count++] = a + k + 1;
            ix[l->idx_count++] = b + k + 1;
            ix[l->idx_count++] = b + k;
        }
    }
    l->vert_count += (uint32_t)n * 4u;
    if (l->open_run != UINT32_MAX)
        l->runs[l->open_run].index_count = l->idx_count -
                                           l->runs[l->open_run].first_index;
}

void mui_paint_circle(MuiPaint *p, MuiVec2 center, float radius, MuiColor c) {
    if (c.a == 0 || radius <= 0.05f) return;
    int steps = (int)(radius * 1.2f) + 12;
    if (steps < 14) steps = 14;
    if (steps > 48) steps = 48;

    float r_in = radius > 0.5f ? radius - 0.35f : 0.0f;
    float r_out = radius + 0.65f;

    MuiPaintList *l = p->list;
    run_touch(p);
    list_ensure(l, 1u + (uint32_t)steps * 2u, (uint32_t)steps * 9u);

    uint32_t v0 = l->vert_count;
    uint32_t col_solid = pack_premul(c, p->tint);
    uint32_t col_zero  = pack_premul((MuiColor){ c.r, c.g, c.b, 0 }, p->tint);

    l->pos[v0] = (MuiVertPos){ center.x, center.y };
    l->attr[v0] = (MuiVertAttr){ 0.5f, 0.5f, col_solid };
    for (int i = 0; i < steps; ++i) {
        float a = (float)i * (6.2831853f / (float)steps);
        float ca = cosf(a), sa = sinf(a);
        uint32_t vi = v0 + 1u + (uint32_t)i * 2u;
        l->pos[vi + 0] = (MuiVertPos){ center.x + ca * r_in,  center.y + sa * r_in };
        l->pos[vi + 1] = (MuiVertPos){ center.x + ca * r_out, center.y + sa * r_out };
        l->attr[vi + 0] = (MuiVertAttr){ 0.5f, 0.5f, col_solid };
        l->attr[vi + 1] = (MuiVertAttr){ 0.5f, 0.5f, col_zero };
    }
    uint32_t *ix = idx_u32(l);
    for (int i = 0; i < steps; ++i) {
        int j = (i + 1) % steps;
        uint32_t ai = v0 + 1u + (uint32_t)i * 2u;
        uint32_t ao = ai + 1u;
        uint32_t bi = v0 + 1u + (uint32_t)j * 2u;
        uint32_t bo = bi + 1u;
        ix[l->idx_count++] = v0; ix[l->idx_count++] = ai; ix[l->idx_count++] = bi;
        ix[l->idx_count++] = ai; ix[l->idx_count++] = ao; ix[l->idx_count++] = bo;
        ix[l->idx_count++] = ai; ix[l->idx_count++] = bo; ix[l->idx_count++] = bi;
    }
    l->vert_count += 1u + (uint32_t)steps * 2u;
    if (l->open_run != UINT32_MAX)
        l->runs[l->open_run].index_count = l->idx_count -
                                           l->runs[l->open_run].first_index;
}

void mui_paint_line(MuiPaint *p, MuiVec2 a, MuiVec2 b, float width,
                    MuiColor c) {
    if (c.a == 0 || width <= 0) return;
    MuiVec2 pts[2] = { a, b };
    mui_paint_polyline(p, pts, 2, width, c);
}

void mui_paint_polyline(MuiPaint *p, const MuiVec2 *pts, uint32_t count,
                        float width, MuiColor c) {
    if (!pts || count < 2 || c.a == 0 || width <= 0.0f) return;

    float hw = width * 0.5f;
    float aa = 0.7f;
    float d_in = hw > 0.6f ? hw - 0.25f : hw * 0.5f;
    float d_out = hw + aa;

    MuiPaintList *l = p->list;
    run_touch(p);
    list_ensure(l, count * 4u, (count - 1u) * 18u);

    uint32_t v0 = l->vert_count;
    uint32_t col_solid = pack_premul(c, p->tint);
    uint32_t col_zero  = pack_premul((MuiColor){ c.r, c.g, c.b, 0 }, p->tint);

    for (uint32_t i = 0; i < count; ++i) {
        float nx0 = 0, ny0 = -1, nx1 = 0, ny1 = -1;
        if (i > 0) {
            float dx = pts[i].x - pts[i - 1].x;
            float dy = pts[i].y - pts[i - 1].y;
            float len = sqrtf(dx * dx + dy * dy);
            if (len > 1e-4f) { nx0 = -dy / len; ny0 = dx / len; }
        }
        if (i + 1 < count) {
            float dx = pts[i + 1].x - pts[i].x;
            float dy = pts[i + 1].y - pts[i].y;
            float len = sqrtf(dx * dx + dy * dy);
            if (len > 1e-4f) { nx1 = -dy / len; ny1 = dx / len; }
        }
        float mx, my;
        if (i == 0) { mx = nx1; my = ny1; }
        else if (i + 1 == count) { mx = nx0; my = ny0; }
        else {
            mx = nx0 + nx1; my = ny0 + ny1;
            float ml = sqrtf(mx * mx + my * my);
            if (ml > 1e-4f) {
                mx /= ml; my /= ml;
                float d = mx * nx0 + my * ny0;
                float miter = d > 0.45f ? (1.0f / d) : 1.5f;
                if (miter > 1.75f) miter = 1.75f;
                mx *= miter; my *= miter;
            } else { mx = nx0; my = ny0; }
        }

        uint32_t b = v0 + i * 4u;
        l->pos[b + 0] = (MuiVertPos){ pts[i].x + mx * d_out, pts[i].y + my * d_out };
        l->pos[b + 1] = (MuiVertPos){ pts[i].x + mx * d_in,  pts[i].y + my * d_in };
        l->pos[b + 2] = (MuiVertPos){ pts[i].x - mx * d_in,  pts[i].y - my * d_in };
        l->pos[b + 3] = (MuiVertPos){ pts[i].x - mx * d_out, pts[i].y - my * d_out };
        l->attr[b + 0] = (MuiVertAttr){ 0, 0, col_zero };
        l->attr[b + 1] = (MuiVertAttr){ 0, 0, col_solid };
        l->attr[b + 2] = (MuiVertAttr){ 0, 0, col_solid };
        l->attr[b + 3] = (MuiVertAttr){ 0, 0, col_zero };
    }

    uint32_t *ix = idx_u32(l);
    for (uint32_t i = 0; i + 1 < count; ++i) {
        uint32_t a = v0 + i * 4u;
        uint32_t b = a + 4u;
        for (uint32_t k = 0; k < 3; ++k) {
            ix[l->idx_count++] = a + k;
            ix[l->idx_count++] = a + k + 1;
            ix[l->idx_count++] = b + k;
            ix[l->idx_count++] = a + k + 1;
            ix[l->idx_count++] = b + k + 1;
            ix[l->idx_count++] = b + k;
        }
    }
    l->vert_count += count * 4u;
    if (l->open_run != UINT32_MAX)
        l->runs[l->open_run].index_count = l->idx_count -
                                           l->runs[l->open_run].first_index;
}

void mui_paint_area(MuiPaint *p, const MuiVec2 *pts, uint32_t count,
                    float baseline_y, MuiColor top_c, MuiColor bot_c) {
    if (!pts || count < 2 || (top_c.a == 0 && bot_c.a == 0)) return;
    MuiPaintList *l = p->list;
    run_touch(p);
    list_ensure(l, count * 2u, (count - 1u) * 6u);

    uint32_t v0 = l->vert_count;
    uint32_t c_top = pack_premul(top_c, p->tint);
    uint32_t c_bot = pack_premul(bot_c, p->tint);

    for (uint32_t i = 0; i < count; ++i) {
        float y = pts[i].y < baseline_y ? pts[i].y : baseline_y;
        uint32_t b = v0 + i * 2u;
        l->pos[b + 0] = (MuiVertPos){ pts[i].x, y };
        l->pos[b + 1] = (MuiVertPos){ pts[i].x, baseline_y };
        l->attr[b + 0] = (MuiVertAttr){ 0, 0, c_top };
        l->attr[b + 1] = (MuiVertAttr){ 0, 1, c_bot };
    }
    uint32_t *ix = idx_u32(l);
    for (uint32_t i = 0; i + 1 < count; ++i) {
        uint32_t a = v0 + i * 2u;
        uint32_t b = a + 2u;
        ix[l->idx_count++] = a;
        ix[l->idx_count++] = b;
        ix[l->idx_count++] = b + 1;
        ix[l->idx_count++] = a;
        ix[l->idx_count++] = b + 1;
        ix[l->idx_count++] = a + 1;
    }
    l->vert_count += count * 2u;
    if (l->open_run != UINT32_MAX)
        l->runs[l->open_run].index_count = l->idx_count -
                                           l->runs[l->open_run].first_index;
}

void mui_paint_arc(MuiPaint *p, MuiRect r, float t01, float a0, float a1,
                   MuiColor c, float width) {
    if (t01 <= 0.001f || a1 <= a0) return;
    if (t01 > 1.0f) t01 = 1.0f;
    float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
    float radius = fminf(r.w, r.h) * 0.5f;
    float r1 = radius;
    float r0 = radius - width;
    if (r0 < 0) r0 = 0;
    float deg0 = a0 * 57.2957795f;
    float deg1 = (a0 + (a1 - a0) * t01) * 57.2957795f;
    if (deg1 <= deg0 + 0.1f) return;
    ring_sector_aa(p, cx, cy, r0, r1, deg0, deg1, c, true);
}

void mui_paint_image(MuiPaint *p, MuiRect r, MuiImage image, MuiColor tint) {
    MuiCtx *ui = p->ui;
    if (!ui || !image.index || image.index >= ui->render.images.cap) return;
    MuiImageSlot *is = &ui->render.images.slots[image.index];
    if (!(is->gen & 1) || image.gen != is->gen) return;
    MuiColor save = p->tint;
    p->tint.r = (uint8_t)(p->tint.r * tint.r / 255);
    p->tint.g = (uint8_t)(p->tint.g * tint.g / 255);
    p->tint.b = (uint8_t)(p->tint.b * tint.b / 255);
    p->tint.a = (uint8_t)(p->tint.a * tint.a / 255);
    uint32_t save_slot = p->image_slot;
    p->image_slot = MUI_CONTENT_SLOT(image.index);
    mui_emit_quad(p, r, UV_FULL, (MuiColor){ 255, 255, 255, 255 });
    p->image_slot = save_slot;
    p->tint = save;
}

/* -------------------------------------------------------------- text --- */

static float emit_text_internal(MuiCtx *ui, MuiPaint *p, MuiRect r,
                                const char *utf8, uint32_t len,
                                uint32_t str_gen, uint16_t font,
                                float size_dp, uint16_t weight,
                                MuiColor color, uint8_t align) {
    if (!ui || !utf8 || !len) return 0.0f;
    float scale = ui->scale > 0 ? ui->scale : 1.0f;
    float sd = size_dp > 0 ? size_dp : 16.0f;
    float size_px = sd * scale;
    const MuiShapedRun *run = mui_text_shape(ui, font, sd, weight, utf8, len,
                                             str_gen);
    if (!run || !run->glyph_count) return 0.0f;

    float w = run->width * scale;
    float x = r.x;
    if (align == MUI_TEXT_CENTER) x += (r.w - w) * 0.5f;
    else if (align == MUI_TEXT_RIGHT) x += r.w - w;
    float baseline = r.y + r.h * 0.5f + size_px * 0.35f;

    for (uint32_t g = 0; g < run->glyph_count; ++g) {
        const MuiShapedGlyph *sg = &run->glyphs[g];
        if (!sg->glyph) continue;
        const MuiGlyphLoc *loc = mui_text_glyph(ui, run, g, size_px);
        if (loc && loc->w && loc->h) {
            MuiRect gr = { x + (float)loc->bearing_x,
                           baseline - (float)loc->bearing_y,
                           (float)loc->w, (float)loc->h };
            float uv[4] = { loc->u0, loc->v0, loc->u1, loc->v1 };
            uint32_t save_slot = p->image_slot;
            p->image_slot = MUI_ATLAS_SLOT(loc->page);
            mui_emit_quad(p, gr, uv, color);
            p->image_slot = save_slot;
        }
        x += sg->advance * scale;
    }
    return w;
}

float mui_paint_text_span(MuiCtx *ui, MuiPaint *p, MuiRect r,
                          const char *utf8, uint32_t len, uint32_t str_gen,
                          float size_dp, MuiColor color, uint8_t align) {
    return emit_text_internal(ui, p, r, utf8, len, str_gen, 0, size_dp, 400,
                              color, align);
}

float mui_paint_text(MuiCtx *ui, MuiPaint *p, MuiRect r, const char *utf8,
                     uint16_t font, float size_dp, uint16_t weight,
                     MuiColor color, uint8_t align) {
    if (!ui || !utf8 || !*utf8) return 0.0f;
    return emit_text_internal(ui, p, r, utf8, (uint32_t)strlen(utf8),
                              ui->text.str_gen, font, size_dp, weight, color,
                              align);
}

static void paint_text(MuiCtx *ui, uint32_t s, const MuiRect *box,
                       const MuiStyle *st, MuiPaint *p) {
    if (!ui->text_ptr[s]) return;
    float scale = ui->scale > 0 ? ui->scale : 1.0f;
    float size_dp = st->type.size > 0 ? st->type.size : 16;
    float line_mult = st->type.line_height > 0 ? st->type.line_height : 1.35f;
    float line_h_dp = size_dp * line_mult;
    float size_px = size_dp * scale;
    float line_h_px = line_h_dp * scale;

    const MuiShapedRun *run = mui_text_shape(
        ui, st->type.font, size_dp, st->type.weight, ui->text_ptr[s],
        ui->text_len[s], ui->text_gen[s]);
    if (!run || !run->glyph_count) return;

    MuiLayout *L = &ui->layout[s];
    float pad_l = L->padding[3] * scale, pad_r = L->padding[1] * scale;
    float pad_t = L->padding[0] * scale, pad_b = L->padding[2] * scale;
    float avail_px = box->w - pad_l - pad_r;
    if (avail_px < 1.0f) avail_px = 1.0f;
    float avail_dp = avail_px / scale;

    uint32_t lines = 1;
    const uint32_t *starts = mui_text_lines(ui, run, avail_dp, &lines);

    MuiColor fg = st->fg;
    if (fg.a == 0) fg = (MuiColor){ 0, 0, 0, 255 };

    float inner_h = box->h - pad_t - pad_b;
    float total_h = (float)lines * line_h_px;
    float y = box->y + pad_t;
    if (inner_h > total_h)
        y += (inner_h - total_h) * 0.5f;

    for (uint32_t li = 0; li < lines; ++li) {
        uint32_t a = starts ? starts[li] : 0;
        uint32_t b = (li + 1 < lines && starts) ? starts[li + 1]
                                                : run->glyph_count;
        float w = 0;
        for (uint32_t g = a; g < b; ++g) w += run->glyphs[g].advance * scale;
        float x = box->x + pad_l;
        if (st->type.align == MUI_TEXT_CENTER)
            x += (avail_px - w) * 0.5f;
        else if (st->type.align == MUI_TEXT_RIGHT)
            x += avail_px - w;

        float baseline = y + line_h_px * 0.5f + size_px * 0.35f;
        for (uint32_t g = a; g < b; ++g) {
            const MuiShapedGlyph *sg = &run->glyphs[g];
            if (!sg->glyph) {             /* newline marker */
                x = box->x + pad_l;
                continue;
            }
            const MuiGlyphLoc *loc = mui_text_glyph(ui, run, g, size_px);
            if (loc && loc->w && loc->h) {
                MuiRect gr = { x + (float)loc->bearing_x,
                               baseline - (float)loc->bearing_y,
                               (float)loc->w, (float)loc->h };
                float uv[4] = { loc->u0, loc->v0, loc->u1, loc->v1 };
                uint32_t save_slot = p->image_slot;
                p->image_slot = MUI_ATLAS_SLOT(loc->page);
                mui_emit_quad(p, gr, uv, fg);
                p->image_slot = save_slot;
            }
            x += sg->advance * scale;
        }
        y += line_h_px;
    }
}

/* ------------------------------------------------------------ walker --- */

static MuiRect rect_intersect(MuiRect a, MuiRect b) {
    float x0 = a.x > b.x ? a.x : b.x;
    float y0 = a.y > b.y ? a.y : b.y;
    float x1 = (a.x + a.w) < (b.x + b.w) ? (a.x + a.w) : (b.x + b.w);
    float y1 = (a.y + a.h) < (b.y + b.h) ? (a.y + a.h) : (b.y + b.h);
    MuiRect r = { x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0 };
    return r;
}

static void walk(MuiCtx *ui, uint32_t s, MuiRect clip, MuiColor tint,
                 int depth) {
    if (depth > 128) return;
    if (!(ui->flags[s] & MUI_FLAG_VISIBLE)) return;

    float sc = ui->scale > 0.0f ? ui->scale : 1.0f;
    uint16_t sidx = ui->style_idx[s];
    MuiStyle st;
    if (sidx && sidx != 0xFFFF) st = ui->style_pool[sidx - 1];
    else {
        memset(&st, 0, sizeof st);
        st.opacity = 1.0f;
        st.type.size = 16;
    }
    float op = st.opacity > 0.0f ? st.opacity : 1.0f;
    if (op <= 0.002f) op = 0.0f;
    tint.a = (uint8_t)((float)tint.a * op + 0.5f);
    if (tint.a == 0) return;

    MuiRect box = { ui->box_x[s], ui->box_y[s], ui->box_w[s], ui->box_h[s] };
    MuiRect clip2 = clip;
    if (ui->flags[s] & MUI_FLAG_CLIP_CHILD) clip2 = rect_intersect(clip, box);

    MuiPaint *p = &ui->paint;
    p->clip = clip2;
    memset(p->radii, 0, sizeof p->radii);
    p->clip_mode = 0;
    p->clip_depth = 0;
    p->image_slot = MUI_IMG_NONE;
    p->blend = 0;
    p->tint = tint;

    float rad_px[4] = {
        st.radius[0] * sc, st.radius[1] * sc,
        st.radius[2] * sc, st.radius[3] * sc,
    };

    const MuiWidgetClass *cls = ui->cls[s];
    ui->stats.visible_nodes++;

    if (st.blur > 0.0f && ui->paint.list && ui->paint.list->blur_run == UINT32_MAX) {
        MuiPaintList *l = ui->paint.list;
        l->open_run = UINT32_MAX;
        l->blur_run = l->run_count;
        l->blur_rect = rect_intersect(clip, box);
        memcpy(l->blur_radii, rad_px, sizeof rad_px);
        l->blur_dp = st.blur;
    }

    if (cls && cls->on_paint) {
        /* Custom widget owns its sub-element geometry (track, thumb, indicator). */
        MuiBox mbox = { box.x, box.y, box.w, box.h };
        cls->on_paint(ui, (MuiId){ s, ui->gen[s] }, &mbox, &st,
                      mui_data(ui, s), p);
        p->image_slot = MUI_IMG_NONE;
    } else {
        bool pressed_hit = (ui->flags[s] & MUI_FLAG_HIT) && (ui->state[s] & MUI_STATE_PRESSED);
        if (pressed_hit) {
            box.y += 1.5f * sc;
            st.shadow_y *= 0.35f;
            if (st.bg.a) {
                st.bg.r = (uint8_t)((float)st.bg.r * 0.86f);
                st.bg.g = (uint8_t)((float)st.bg.g * 0.86f);
                st.bg.b = (uint8_t)((float)st.bg.b * 0.86f);
            }
            if (st.gradient.kind != MUI_GRAD_NONE && st.gradient.stop_count >= 2) {
                for (uint8_t gi = 0; gi < st.gradient.stop_count && gi < MUI_MAX_GRAD_STOPS; ++gi) {
                    st.gradient.stop_color[gi].r = (uint8_t)((float)st.gradient.stop_color[gi].r * 0.86f);
                    st.gradient.stop_color[gi].g = (uint8_t)((float)st.gradient.stop_color[gi].g * 0.86f);
                    st.gradient.stop_color[gi].b = (uint8_t)((float)st.gradient.stop_color[gi].b * 0.86f);
                }
            }
        }
        /* soft feathered shadow */
        if (st.shadow_color.a && (st.shadow_blur > 0 || st.shadow_x || st.shadow_y)) {
            MuiRect sr = { box.x + st.shadow_x * sc, box.y + st.shadow_y * sc,
                           box.w, box.h };
            paint_soft_shadow(p, sr, rad_px, st.shadow_blur * sc,
                              st.shadow_spread * sc, st.shadow_color);
            p->image_slot = MUI_IMG_NONE;
        }

        /* background or rounded linear gradient */
        if (st.gradient.kind != MUI_GRAD_NONE && st.gradient.stop_count >= 2) {
            fan_rounded_grad(p, box, rad_px, st.bg, &st.gradient);
            p->image_slot = MUI_IMG_NONE;
        } else if (st.bg.a) {
            fan_rounded(p, box, rad_px, st.bg);
            p->image_slot = MUI_IMG_NONE;
        }

        /* border */
        if (st.border_width > 0 && st.border_color.a) {
            mui_paint_border(p, box, rad_px, st.border_width * sc, st.border_color);
            p->image_slot = MUI_IMG_NONE;
        }

        if (ui->text_ptr[s]) {
            paint_text(ui, s, &box, &st, p);
            p->image_slot = MUI_IMG_NONE;
        }
    }

    /* children in stored (paint) order */
    for (uint32_t c = ui->first_child[s]; c; c = ui->next_sibling[c])
        walk(ui, c, clip2, tint, depth + 1);
}

void mui_paint_build(MuiCtx *ui) {
    MuiPaintList *l = &ui->render.list;
    l->vert_count = 0;
    l->idx_count = 0;
    l->run_count = 0;
    l->open_run = UINT32_MAX;
    l->blur_run = UINT32_MAX;
    l->blur_dp = 0.0f;
    l->flags |= MUI_PL_U32;
    list_ensure(l, 4096, 6144);
    ui->stats.visible_nodes = 0;

    MuiPaint *p = &ui->paint;
    p->ui = ui;
    p->list = l;
    p->clip = (MuiRect){ 0, 0,
                         ui->box_w[ui->root_id.index],
                         ui->box_h[ui->root_id.index] };
    p->clip_mode = 0;
    memset(p->radii, 0, sizeof p->radii);
    p->tint = (MuiColor){ 255, 255, 255, 255 };
    p->image_slot = MUI_IMG_NONE;
    p->blend = 0;

    if (ui->root_id.index && mui_slot_live(ui, ui->root_id.index))
        walk(ui, ui->root_id.index, p->clip, p->tint, 0);

    run_close(l);
}

/* ----------------------------------------------------- image cache --- */

static uint32_t image_alloc_slot(MuiCtx *ui) {
    MuiImageCache *ic = &ui->render.images;
    if (!ic->slots) {
        uint32_t cap = ui->cfg.max_images + 1;   /* index 0 reserved */
        ic->slots = calloc(cap, sizeof(MuiImageSlot));
        if (!ic->slots) abort();
        ic->cap = cap;
        ic->free_head = 1;
        for (uint32_t i = 1; i + 1 < cap; ++i) {
            ic->slots[i].gen = 0;                /* even = free */
            ic->slots[i].next_free = i + 1;
        }
        ic->slots[cap - 1].next_free = 0;
    }
    uint32_t head = ic->free_head;
    if (!head) return 0;
    ic->free_head = ic->slots[head].next_free;
    ic->slots[head].gen += 1;                    /* even -> odd = live */
    if (!(ic->slots[head].gen & 1)) ic->slots[head].gen += 1;
    ic->live_count++;
    return head;
}

static void image_free_slot(MuiCtx *ui, uint32_t idx) {
    MuiImageCache *ic = &ui->render.images;
    if (!ic->slots || !idx || idx >= ic->cap) return;
    MuiImageSlot *is = &ic->slots[idx];
    if (is->staging) { free(is->staging); is->staging = NULL; }
    if (HANDLE_VALID(is->gpu)) {
        if (is->owned) image_destroy(ui->gpu, is->gpu);
        else (void)image_release_hardware_buffer(ui->gpu, is->gpu);
        is->gpu = IMAGE_NIL;
    }
    is->gen += 1;                                /* odd -> even = dead */
    is->next_free = ic->free_head;
    ic->free_head = idx;
    ic->live_count--;
}

MuiImage mui_image_from_bytes(MuiCtx *ui, uint32_t w, uint32_t h,
                              const void *rgba, const char *name) {
    (void)name;
    if (!rgba || !w || !h) return (MuiImage){ 0, 0 };
    uint32_t idx = image_alloc_slot(ui);
    if (!idx) { fprintf(stderr, "mui: image cache full\n"); abort(); }
    MuiImageSlot *is = &ui->render.images.slots[idx];
    is->w = (uint16_t)w;
    is->h = (uint16_t)h;
    is->owned = 1;
    size_t n = (size_t)w * h * 4;
    void *copy = malloc(n);
    if (!copy) abort();
    memcpy(copy, rgba, n);
    is->gpu = IMAGE_NIL;
    is->staging = copy;                          /* uploaded in mui_render */
    return (MuiImage){ idx, is->gen };
}

MuiImage mui_image_from_ahb(MuiCtx *ui, void *ahb, int acquire_fence_fd) {
    if (!ahb) return (MuiImage){ 0, 0 };
    Image gpu = image_from_hardware_buffer_fenced(ui->gpu, ahb, "mui_ahb",
                                                  acquire_fence_fd);
    if (!HANDLE_VALID(gpu)) return (MuiImage){ 0, 0 };
    uint32_t idx = image_alloc_slot(ui);
    if (!idx) { fprintf(stderr, "mui: image cache full\n"); abort(); }
    MuiImageSlot *is = &ui->render.images.slots[idx];
    is->gpu = gpu;
    is->w = 0;
    is->h = 0;
    is->owned = 0;
    is->staging = NULL;
    return (MuiImage){ idx, is->gen };
}

void mui_image_release(MuiCtx *ui, MuiImage image) {
    if (!image.index || image.index >= ui->render.images.cap) return;
    if (ui->render.images.slots[image.index].gen != image.gen) return;
    image_free_slot(ui, image.index);
}
