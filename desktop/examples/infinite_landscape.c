/* infinite_landscape.c — Infinite Stylized Landscape (rolling hills, layered terrain, grass, flowers & atmospheric fade). */
#include "showcase_app.h"

static float rngf(mu_pcg32 *r, float lo, float hi)
{
    return lo + ((float)mu_pcg32_next_u32(r) * (1.0f / 4294967296.0f)) * (hi - lo);
}

static float hill_height(float x, float z)
{
    float h = 0.0f;
    h += sinf(x * 0.065f) * cosf(z * 0.055f) * 3.8f;
    h += sinf(x * 0.14f + 1.1f) * sinf(z * 0.12f - 0.6f) * 1.45f;
    h += cosf((x + z) * 0.032f) * 4.5f;
    /* Gentle foreground valley bowl so camera has a sweeping vista */
    float r = sqrtf(x * x + z * z);
    float ridge = fmaxf(0.0f, (r - 18.0f) * 0.14f);
    h += ridge * (0.65f + 0.35f * sinf(x * 0.09f - z * 0.08f));
    return h - 1.2f;
}

int main(int argc, char **argv)
{
    enum { M_TERRAIN, M_TRUNK, M_CANOPY, M_GRASS, M_FLOWER, M_ROCK, M_COUNT };
    mu_shape shapes[M_COUNT];

    /* 180x180 rolling terrain stretching toward the atmospheric horizon */
    shapes[M_TERRAIN] = mu_shape_plane(136, 136, 180.0f, 180.0f);
    for (uint32_t i = 0; i < shapes[M_TERRAIN].npoints; ++i) {
        float *p = shapes[M_TERRAIN].verts[i].p;
        p[1] = hill_height(p[0], p[2]);
    }
    mu_shape_compute_normals(&shapes[M_TERRAIN]);

    shapes[M_TRUNK] = mu_shape_rounded_cylinder(0.24f, 1.8f, 0.08f, 14, 3);
    mu_shape_translate(&shapes[M_TRUNK], (mu_vec3){ 0.0f, 0.9f, 0.0f });
    shapes[M_CANOPY] = mu_shape_canopy(7, 1.35f, 42u);
    mu_shape_taubin_smooth(&shapes[M_CANOPY], 5, 0.5f, -0.53f);

    /* Multi-blade stylized grass tuft */
    shapes[M_GRASS] = mu_shape_empty();
    for (int b = 0; b < 3; ++b) {
        mu_shape blade = mu_shape_cone(6, 2, 0.11f, 0.62f + 0.14f * (float)b);
        mu_shape_translate(&blade, (mu_vec3){ 0.0f, 0.31f, 0.0f });
        mu_shape_rotate(&blade, (mu_vec3){ 0.3f, (float)b * 2.1f, 0.25f }, 0.22f);
        mu_shape_translate(&blade, (mu_vec3){ cosf((float)b * 2.1f) * 0.12f, 0.0f, sinf((float)b * 2.1f) * 0.12f });
        mu_shape_merge(&shapes[M_GRASS], &blade);
        mu_shape_free(&blade);
    }

    /* Stylized wildflower cluster */
    shapes[M_FLOWER] = mu_shape_sphere(12, 8, 0.22f);
    mu_shape_scale(&shapes[M_FLOWER], (mu_vec3){ 1.0f, 0.55f, 1.0f });
    mu_shape_translate(&shapes[M_FLOWER], (mu_vec3){ 0.0f, 0.32f, 0.0f });

    shapes[M_ROCK] = mu_shape_rock(2, 0.95f, 0.24f, 91u);
    mu_shape_taubin_smooth(&shapes[M_ROCK], 4, 0.5f, -0.53f);

    ScObj objs[256];
    uint32_t n = 0;

    /* Infinite rolling terrain */
    objs[n++] = (ScObj){ M_TERRAIN, {0,0,0}, {0,0,0}, {1,1,1},
        {0.34f,0.74f,0.38f}, {0.58f,0.52f,0.46f}, MAT_GRASS_TERRAIN, 0.15f, 0.0f, 1.0f, 0,0, false };

    /* Scattered storybook trees across foreground & mid-ground hills */
    mu_pcg32 rng;
    mu_pcg32_init(&rng, 1337u, 7u);
    for (int i = 0; i < 24 && n < 240; ++i) {
        float ang = rngf(&rng, 0.0f, 6.28318f);
        float rad = rngf(&rng, 6.5f, 38.0f);
        float tx = cosf(ang) * rad;
        float tz = sinf(ang) * rad;
        float ty = hill_height(tx, tz);
        float sc = rngf(&rng, 0.85f, 1.55f);
        objs[n++] = (ScObj){ M_TRUNK, {tx, ty - 0.1f, tz}, {0, ang, 0}, {sc, sc, sc},
            {0.54f,0.38f,0.28f}, {0.34f,0.24f,0.22f}, MAT_SOLID, 0.12f, 0.0f, 0.95f, 0,0, false };
        float g_shift = rngf(&rng, -0.06f, 0.08f);
        objs[n++] = (ScObj){ M_CANOPY, {tx, ty + 1.85f * sc, tz}, {0, ang * 1.7f, 0}, {sc, sc * 0.95f, sc},
            {0.28f + g_shift, 0.72f + g_shift, 0.36f}, {0.16f, 0.44f, 0.34f}, MAT_FOLIAGE, 0.2f, 0.0f, 1.0f, 0,0, false };
    }

    /* Grass tufts & colorful wildflowers dotting the valley */
    static const float flower_cols[4][3] = {
        { 1.00f, 0.48f, 0.62f }, /* Rose */
        { 1.00f, 0.86f, 0.32f }, /* Buttercup */
        { 0.56f, 0.82f, 1.00f }, /* Skybell */
        { 0.82f, 0.64f, 1.00f }, /* Lavender */
    };
    for (int i = 0; i < 80 && n < 252; ++i) {
        float gx = rngf(&rng, -24.0f, 24.0f);
        float gz = rngf(&rng, -24.0f, 24.0f);
        float gy = hill_height(gx, gz);
        float sc = rngf(&rng, 0.75f, 1.35f);
        objs[n++] = (ScObj){ M_GRASS, {gx, gy - 0.04f, gz}, {0, rngf(&rng, 0, 6.28f), 0}, {sc, sc, sc},
            {0.36f,0.78f,0.34f}, {0.20f,0.48f,0.30f}, MAT_FOLIAGE, 0.15f, 0.0f, 1.0f, 0,0, false };
        if ((i % 2) == 0 && n < 254) {
            const float *fc = flower_cols[(i / 2) & 3];
            objs[n++] = (ScObj){ M_FLOWER, {gx + 0.18f, gy, gz - 0.14f}, {0, 0, 0}, {sc, sc, sc},
                {fc[0], fc[1], fc[2]}, {fc[0] * 0.65f, fc[1] * 0.55f, fc[2] * 0.75f},
                MAT_FLOWER, 0.25f, 0.0f, 1.0f, 0,0, false };
        }
    }

    /* A few mossy meadow boulders */
    for (int i = 0; i < 8 && n < 256; ++i) {
        float rx = rngf(&rng, -16.0f, 16.0f);
        float rz = rngf(&rng, -16.0f, 16.0f);
        float ry = hill_height(rx, rz);
        float sc = rngf(&rng, 0.65f, 1.25f);
        objs[n++] = (ScObj){ M_ROCK, {rx, ry + 0.15f, rz}, {0, (float)i, 0}, {sc, sc * 0.7f, sc},
            {0.72f,0.76f,0.72f}, {0.42f,0.48f,0.52f}, MAT_LEDGE, 0.12f, 0.0f, 0.95f, 0,0, false };
    }

    ShowcaseConfig cfg = {
        .title = "mugfx: Infinite Stylized Landscape", .style_id = STYLE_NATURE,
        .orbit_deg = 24.0f, .elev_deg = 16.0f, .distance = 22.0f, .target_y = 2.2f, .shadow_reach = 26.0f,
        .sun_dir = { 0.62f, 0.68f, -0.52f }, .sun_color = { 1.12f, 1.02f, 0.86f }, .sky_color = { 0.64f, 0.84f, 0.98f },
        .zenith = { 0.32f, 0.58f, 0.92f }, .mid_sky = { 0.74f, 0.88f, 0.98f }, .horizon = { 0.98f, 0.92f, 0.82f },
        .fog_color = { 0.88f, 0.92f, 0.94f }, .fog_density = 0.015f,
        .ink_color = { 0,0,0, 0.0f }, .edge_thresh = { 1, 0.1f, 0.4f, 0.2f },
        .grade = { 1.04f, 0.22f, 1.06f, 0.36f }, .paper_strength = 0.0f, .bloom_threshold = 0.98f,
        .dof = { 22.0f, 9.0f, 24.0f, 4.0f },
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
