/* snow_world.c — Stylized Snow World (soft snow shading, procedural snow accumulation, sparkles & wind-driven snow). */
#include "showcase_app.h"

static float rngf(mu_pcg32 *r, float lo, float hi)
{
    return lo + ((float)mu_pcg32_next_u32(r) * (1.0f / 4294967296.0f)) * (hi - lo);
}

static float snow_height(float x, float z)
{
    float r = sqrtf(x * x + z * z);
    float pond = expf(-(r * r) / 36.0f) * -1.45f;
    float drifts = sinf(x * 0.11f) * cosf(z * 0.10f) * 1.65f
                 + cosf((x - z) * 0.06f) * 1.4f;
    float rim = fmaxf(0.0f, (r - 16.0f) * 0.12f);
    return pond + drifts + rim - 0.3f;
}

typedef struct SnowFlakeState {
    uint32_t first_flake;
    uint32_t flake_count;
    float    phase[96];
    float    speed[96];
} SnowFlakeState;

static void snow_tick(float dt, float t_sec, ScObj *objs, uint32_t obj_count, void *user)
{
    SnowFlakeState *st = (SnowFlakeState *)user;
    uint32_t end = st->first_flake + st->flake_count;
    if (end > obj_count) end = obj_count;
    for (uint32_t i = st->first_flake; i < end; ++i) {
        uint32_t k = i - st->first_flake;
        float ph = st->phase[k];
        float sp = st->speed[k];
        /* Wind-driven drift (+X/+Z breeze + gentle swirl) */
        objs[i].pos[0] += (1.85f + 0.55f * sinf(t_sec * 1.7f + ph)) * dt;
        objs[i].pos[2] += (0.75f + 0.45f * cosf(t_sec * 1.3f + ph * 1.3f)) * dt;
        objs[i].pos[1] -= sp * dt;
        if (objs[i].pos[1] < -0.5f) objs[i].pos[1] += 13.0f;
        if (objs[i].pos[0] > 16.0f) objs[i].pos[0] -= 32.0f;
        if (objs[i].pos[2] > 16.0f) objs[i].pos[2] -= 32.0f;
    }
}

int main(int argc, char **argv)
{
    enum { M_TERRAIN, M_ICE, M_TRUNK, M_PINE, M_ROCK, M_POST, M_LANTERN, M_FLAKE, M_COUNT };
    mu_shape shapes[M_COUNT];

    shapes[M_TERRAIN] = mu_shape_plane(120, 120, 140.0f, 140.0f);
    for (uint32_t i = 0; i < shapes[M_TERRAIN].npoints; ++i) {
        float *p = shapes[M_TERRAIN].verts[i].p;
        p[1] = snow_height(p[0], p[2]);
    }
    mu_shape_compute_normals(&shapes[M_TERRAIN]);

    shapes[M_ICE] = mu_shape_disk(6.2f, 40, 6);
    mu_shape_translate(&shapes[M_ICE], (mu_vec3){ 0.0f, -0.58f, 0.0f });

    shapes[M_TRUNK] = mu_shape_rounded_cylinder(0.22f, 1.4f, 0.06f, 12, 2);
    mu_shape_translate(&shapes[M_TRUNK], (mu_vec3){ 0.0f, 0.7f, 0.0f });

    /* Layered evergreen pine tree (3 stacked cones) */
    shapes[M_PINE] = mu_shape_empty();
    for (int t = 0; t < 3; ++t) {
        float r = 1.45f - (float)t * 0.34f;
        float h = 1.65f - (float)t * 0.22f;
        mu_shape tier = mu_shape_cone(14, 3, r, h);
        mu_shape_translate(&tier, (mu_vec3){ 0.0f, 1.15f + (float)t * 0.92f + h * 0.5f, 0.0f });
        mu_shape_merge(&shapes[M_PINE], &tier);
        mu_shape_free(&tier);
    }

    shapes[M_ROCK] = mu_shape_rock(2, 1.1f, 0.22f, 55u);
    mu_shape_taubin_smooth(&shapes[M_ROCK], 4, 0.5f, -0.53f);

    shapes[M_POST]    = mu_shape_rounded_cylinder(0.14f, 2.2f, 0.04f, 12, 2);
    mu_shape_translate(&shapes[M_POST], (mu_vec3){ 0.0f, 1.1f, 0.0f });
    shapes[M_LANTERN] = mu_shape_sphere(14, 10, 0.26f);
    shapes[M_FLAKE]   = mu_shape_icosahedron(0.065f);

    ScObj objs[192];
    uint32_t n = 0;

    /* Snow terrain + central frozen crystal pond */
    objs[n++] = (ScObj){ M_TERRAIN, {0,0,0}, {0,0,0}, {1,1,1},
        {0.96f,0.97f,1.00f}, {0.56f,0.68f,0.90f}, MAT_SNOW, 0.25f, 0.0f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_ICE, {0,0,0}, {0,0,0}, {1,1,1},
        {0.66f,0.88f,0.98f}, {0.36f,0.58f,0.84f}, MAT_ICE, 0.85f, 0.0f, 1.0f, 0,0, false };

    /* Warm glowing lantern beside the frozen pond */
    float lx = 4.6f, lz = 2.8f, ly = snow_height(lx, lz);
    objs[n++] = (ScObj){ M_POST, {lx, ly - 0.1f, lz}, {0,0,0}, {1,1,1},
        {0.46f,0.34f,0.28f}, {0.28f,0.20f,0.24f}, MAT_SOLID, 0.15f, 0.0f, 0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_LANTERN, {lx, ly + 2.25f, lz}, {0,0,0}, {1,1,1},
        {1.0f,0.78f,0.38f}, {1.0f,0.62f,0.24f}, MAT_GLOW, 2.4f, 0.0f, 1.0f, 0,0, false };

    /* Snow-laden pine forest ring */
    mu_pcg32 rng;
    mu_pcg32_init(&rng, 2026u, 11u);
    for (int i = 0; i < 22 && n < 80; ++i) {
        float ang = ((float)i / 22.0f) * 6.28318f + rngf(&rng, -0.12f, 0.12f);
        float rad = rngf(&rng, 7.2f, 24.0f);
        float px = cosf(ang) * rad;
        float pz = sinf(ang) * rad;
        float py = snow_height(px, pz);
        float sc = rngf(&rng, 0.85f, 1.45f);
        objs[n++] = (ScObj){ M_TRUNK, {px, py - 0.15f, pz}, {0, ang, 0}, {sc, sc, sc},
            {0.44f,0.32f,0.26f}, {0.26f,0.20f,0.24f}, MAT_SOLID, 0.1f, 0.0f, 0.95f, 0,0, false };
        objs[n++] = (ScObj){ M_PINE, {px, py - 0.15f, pz}, {0, ang, 0}, {sc, sc, sc},
            {0.18f,0.44f,0.38f}, {0.10f,0.24f,0.32f}, MAT_SNOW_PINE, 0.18f, 0.0f, 1.0f, 0,0, false };
    }

    /* Snow-dusted boulders */
    for (int i = 0; i < 6 && n < 92; ++i) {
        float ang = (float)i * 1.05f + 0.4f;
        float rad = 6.8f + (float)(i & 1) * 2.5f;
        float rx = cosf(ang) * rad, rz = sinf(ang) * rad;
        float ry = snow_height(rx, rz);
        objs[n++] = (ScObj){ M_ROCK, {rx, ry + 0.12f, rz}, {0, ang, 0}, {1.0f, 0.7f, 1.0f},
            {0.94f,0.96f,1.0f}, {0.54f,0.66f,0.88f}, MAT_SNOW, 0.2f, 0.0f, 0.95f, 0,0, false };
    }

    /* 84 Wind-driven snowflakes */
    SnowFlakeState flakes;
    flakes.first_flake = n;
    flakes.flake_count = 84;
    for (uint32_t i = 0; i < flakes.flake_count && n < 192; ++i) {
        float fx = rngf(&rng, -16.0f, 16.0f);
        float fy = rngf(&rng, 0.0f, 12.5f);
        float fz = rngf(&rng, -16.0f, 16.0f);
        float sc = rngf(&rng, 0.7f, 1.55f);
        flakes.phase[i] = rngf(&rng, 0.0f, 6.28318f);
        flakes.speed[i] = rngf(&rng, 1.1f, 2.2f);
        objs[n++] = (ScObj){ M_FLAKE, {fx, fy, fz}, {0,0,0}, {sc, sc, sc},
            {1.0f,1.0f,1.0f}, {0.82f,0.90f,1.0f}, MAT_GLOW, 1.35f, 0.0f, 1.0f, 0,0, false };
    }

    ShowcaseConfig cfg = {
        .title = "mugfx: Stylized Snow World", .style_id = STYLE_SOFT3D,
        .orbit_deg = 22.0f, .elev_deg = 18.0f, .distance = 17.5f, .target_y = 1.4f, .shadow_reach = 22.0f,
        .sun_dir = { -0.58f, 0.56f, -0.60f }, .sun_color = { 1.12f, 0.98f, 0.88f }, .sky_color = { 0.66f, 0.80f, 0.98f },
        .zenith = { 0.30f, 0.48f, 0.82f }, .mid_sky = { 0.68f, 0.80f, 0.96f }, .horizon = { 0.98f, 0.86f, 0.84f },
        .fog_color = { 0.84f, 0.88f, 0.96f }, .fog_density = 0.014f,
        .ink_color = { 0,0,0, 0.0f }, .edge_thresh = { 1, 0.1f, 0.4f, 0.2f },
        .grade = { 1.04f, 0.28f, 1.04f, 0.38f }, .paper_strength = 0.0f, .bloom_threshold = 0.92f,
        .dof = { 17.5f, 7.0f, 18.0f, 4.5f },
        .tick = snow_tick, .tick_user = &flakes,
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
