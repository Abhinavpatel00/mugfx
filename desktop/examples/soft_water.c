/* soft_water.c — Soft Stylized Water Demo (Gerstner ripples, caustics, depth gradient, foam & sun glints). */
#include "showcase_app.h"

static void water_tick(float dt, float t_sec, ScObj *objs, uint32_t obj_count, void *user)
{
    (void)dt; (void)user;
    for (uint32_t i = 0; i < obj_count; ++i) {
        if (objs[i].bob_amp <= 0.0f) continue;
        float x = objs[i].pos[0], z = objs[i].pos[2];
        float wave = sinf(x * 1.15f + t_sec * 1.8f + z * 0.45f) * 0.09f
                   + cosf(z * 1.45f - t_sec * 1.45f + x * 0.65f) * 0.06f;
        objs[i].rot[0] = cosf(x * 1.15f + t_sec * 1.8f) * 0.08f;
        objs[i].rot[2] = sinf(z * 1.45f - t_sec * 1.45f) * 0.08f;
        objs[i].pos[1] = 0.04f + wave;
    }
}

int main(int argc, char **argv)
{
    enum { M_WATER, M_ISLAND, M_ROCK, M_POST, M_ARCH, M_LOTUS, M_FLOWER, M_LANTERN, M_COUNT };
    mu_shape shapes[M_COUNT];
    shapes[M_WATER]   = mu_shape_plane(84, 84, 96.0f, 96.0f);
    shapes[M_ISLAND]  = mu_shape_rounded_cylinder(3.4f, 1.4f, 0.55f, 36, 5);
    mu_shape_translate(&shapes[M_ISLAND], (mu_vec3){ 0.0f, -0.75f, 0.0f });
    shapes[M_ROCK]    = mu_shape_rock(2, 1.4f, 0.28f, 17u);
    mu_shape_taubin_smooth(&shapes[M_ROCK], 5, 0.5f, -0.53f);
    shapes[M_POST]    = mu_shape_rounded_cylinder(0.28f, 1.8f, 0.10f, 18, 3);
    shapes[M_ARCH]    = mu_shape_arch(3.2f, 2.4f, 0.65f, 0.45f, 18);
    shapes[M_LOTUS]   = mu_shape_rounded_cylinder(0.68f, 0.14f, 0.06f, 24, 2);
    shapes[M_FLOWER]  = mu_shape_teardrop(0.24f, 0.36f, 14, 10);
    shapes[M_LANTERN] = mu_shape_sphere(16, 12, 0.34f);

    ScObj objs[48];
    uint32_t n = 0;

    /* Sunlit stylized ocean surface */
    objs[n++] = (ScObj){ M_WATER, {0,0,0}, {0,0,0}, {1,1,1},
        {0.22f,0.84f,0.82f}, {0.06f,0.32f,0.56f}, MAT_SOFT_WATER, 0.85f, 0.0f, 1.0f, 0,0, false };

    /* Central coastal sandbar & arch sanctuary */
    objs[n++] = (ScObj){ M_ISLAND, { 0.0f, 0.0f,  0.0f}, {0,0,0}, {1.35f,1.0f,1.15f},
        {0.96f,0.90f,0.76f}, {0.58f,0.68f,0.54f}, MAT_LEDGE, 0.15f, 0.0f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_ARCH,   { 0.0f, 0.5f, -1.2f}, {0,0.22f,0}, {1.0f,1.0f,1.0f},
        {0.95f,0.86f,0.78f}, {0.64f,0.56f,0.68f}, MAT_SOLID, 0.25f, 0.0f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_LANTERN,{ 0.0f, 1.65f,-1.15f},{0,0,0}, {1,1,1},
        {1.0f,0.82f,0.44f}, {1.0f,0.68f,0.28f}, MAT_GLOW, 2.2f, 0.0f, 1.0f, 0.08f, 0.0f, false };

    /* Coastal rocks & stepping stones */
    static const float rocks[7][4] = {
        { -3.8f, 0.0f,  1.6f, 1.15f },
        { -5.2f,-0.2f, -1.4f, 0.90f },
        {  4.2f, 0.0f,  1.4f, 1.05f },
        {  5.6f,-0.1f, -2.0f, 1.25f },
        { -2.0f,-0.1f,  3.8f, 0.72f },
        {  2.4f,-0.1f,  4.2f, 0.65f },
        {  0.2f,-0.2f, -5.8f, 1.35f },
    };
    for (int i = 0; i < 7; ++i) {
        objs[n++] = (ScObj){ M_ROCK, {rocks[i][0], rocks[i][1], rocks[i][2]}, {0, (float)i * 0.9f, 0},
            {rocks[i][3], rocks[i][3] * 0.72f, rocks[i][3]},
            {0.82f,0.78f,0.76f}, {0.48f,0.52f,0.60f}, MAT_LEDGE, 0.15f, 0.0f, 0.95f, 0,0, false };
    }

    /* Pier posts along left cove */
    for (int i = 0; i < 4; ++i) {
        float px = -6.8f + (float)i * 1.15f;
        float pz = 3.2f - (float)i * 0.45f;
        objs[n++] = (ScObj){ M_POST, {px, -0.35f, pz}, {0,0,0}, {1,1,1},
            {0.68f,0.48f,0.36f}, {0.42f,0.28f,0.26f}, MAT_SOLID, 0.2f, 0.0f, 0.95f, 0,0, false };
    }

    /* Floating lotus pads + blossoms riding the waves */
    static const float pads[6][2] = {
        { -2.6f, 5.2f }, { -1.3f, 6.0f }, { 2.8f, 5.6f },
        {  4.5f, 3.8f }, { -4.6f, 4.2f }, { 0.8f, 6.6f },
    };
    for (int i = 0; i < 6; ++i) {
        objs[n++] = (ScObj){ M_LOTUS, {pads[i][0], 0.04f, pads[i][1]}, {0, (float)i, 0}, {1,1,1},
            {0.34f,0.78f,0.48f}, {0.18f,0.48f,0.34f}, MAT_FOLIAGE, 0.25f, 0.0f, 1.0f, 0.05f, (float)i, false };
        objs[n++] = (ScObj){ M_FLOWER, {pads[i][0] + 0.12f, 0.12f, pads[i][1] - 0.08f}, {0,0,0}, {1,1,1},
            {1.0f,0.68f,0.78f}, {0.72f,0.38f,0.52f}, MAT_FLOWER, 0.3f, 0.0f, 1.0f, 0.05f, (float)i, false };
    }

    ShowcaseConfig cfg = {
        .title = "mugfx: Soft Stylized Water", .style_id = STYLE_SOFT3D,
        .orbit_deg = 18.0f, .elev_deg = 22.0f, .distance = 14.5f, .target_y = 0.6f, .shadow_reach = 14.0f,
        .sun_dir = { 0.55f, 0.72f, -0.65f }, .sun_color = { 1.12f, 1.02f, 0.90f }, .sky_color = { 0.62f, 0.84f, 0.98f },
        .zenith = { 0.34f, 0.62f, 0.94f }, .mid_sky = { 0.72f, 0.88f, 0.98f }, .horizon = { 0.98f, 0.90f, 0.84f },
        .fog_color = { 0.80f, 0.90f, 0.96f }, .fog_density = 0.012f,
        .ink_color = { 0,0,0, 0.0f }, .edge_thresh = { 1, 0.1f, 0.4f, 0.2f },
        .grade = { 1.04f, 0.24f, 1.08f, 0.42f }, .paper_strength = 0.0f, .bloom_threshold = 0.95f,
        .dof = { 14.5f, 5.5f, 14.0f, 5.5f },
        .tick = water_tick, .tick_user = NULL,
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
