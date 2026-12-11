/* painterly_fantasy.c — Painterly Fantasy (Ori and the Will of the Wisp). */
#include "showcase_app.h"

int main(int argc, char **argv)
{
    enum { M_GROUND, M_TREE, M_CANOPY, M_MUSH, M_ROCK, M_WISP, M_COUNT };
    mu_shape shapes[M_COUNT];
    shapes[M_GROUND] = mu_shape_rounded_cylinder(9.5f, 1.4f, 0.45f, 36, 4);
    mu_shape_translate(&shapes[M_GROUND], (mu_vec3){ 0, -1.4f, 0 });
    static const mu_lsystem_config SPIRIT_TREE = {
        .axiom = "FFA", .iterations = 3, .slices = 8, .radius = 0.34f,
        .length = 0.72f, .angle = 28.0f, .radius_shrink = 0.68f, .seed = 7u
    };
    static const char *const SPIRIT_RULES[] = { "A=[&+FA][&-FA][/FA]" };
    shapes[M_TREE]   = mu_shape_lsystem(&SPIRIT_TREE, SPIRIT_RULES, 1);
    shapes[M_CANOPY] = mu_shape_canopy(8, 2.1f, 108u);
    mu_shape_taubin_smooth(&shapes[M_CANOPY], 3, 0.5f, -0.52f);
    shapes[M_MUSH]   = mu_shape_mushroom(0.55f, 0.14f, 0.95f, 16);
    shapes[M_ROCK]   = mu_shape_facet_rock(2, 1.1f, 515u, 10);
    shapes[M_WISP]   = mu_shape_icosphere(2, 0.20f);

    ScObj objs[32];
    uint32_t n = 0;
    /* Mossy twilight forest floor */
    objs[n++] = (ScObj){ M_GROUND, {0,0,0}, {0,0,0}, {1,1,1}, {0.10f,0.22f,0.28f}, {0.06f,0.08f,0.20f}, MAT_SOLID, 0.15f, 0.0f, 1.0f, 0,0, false };
    /* Ancient Spirit Tree */
    objs[n++] = (ScObj){ M_TREE, {0,0,-0.8f}, {0,0.4f,0}, {1.2f,1.2f,1.2f}, {0.26f,0.24f,0.34f}, {0.10f,0.10f,0.24f}, MAT_SOLID, 0.2f, 0.0f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_CANOPY, {0,3.6f,-0.8f}, {0,0,0}, {1.35f,0.95f,1.2f}, {0.22f,0.88f,0.98f}, {0.12f,0.32f,0.58f}, MAT_GLOW, 1.35f, 0.0f, 1.0f, 0,0, false };

    /* Bioluminescent mushrooms */
    const float mp[7][4] = { {-2.4f,0,1.2f,1.1f}, {-1.9f,0,1.8f,0.75f}, {2.2f,0,1.1f,1.2f}, {2.8f,0,1.6f,0.7f}, {-3.5f,0,-1.4f,0.9f}, {3.3f,0,-1.5f,0.95f}, {0.3f,0,2.4f,0.85f} };
    for (int i = 0; i < 7; ++i)
        objs[n++] = (ScObj){ M_MUSH, {mp[i][0],mp[i][1],mp[i][2]}, {0,0.7f*i,0.08f*((i%3)-1)}, {mp[i][3],mp[i][3],mp[i][3]},
                             {0.30f,0.92f,1.0f}, {0.12f,0.22f,0.48f}, MAT_GLOW, 1.6f, 0.0f, 1.0f, 0,0, false };

    /* Mossy stones */
    objs[n++] = (ScObj){ M_ROCK, {-4.2f,0.2f,0.6f}, {0,0.5f,0}, {1.2f,0.8f,1.0f}, {0.16f,0.24f,0.34f}, {0.06f,0.08f,0.18f}, MAT_SOLID, 0.1f, 0,1, 0,0, false };
    objs[n++] = (ScObj){ M_ROCK, { 4.4f,0.2f,0.4f}, {0,1.8f,0}, {1.1f,0.9f,1.1f}, {0.16f,0.24f,0.34f}, {0.06f,0.08f,0.18f}, MAT_SOLID, 0.1f, 0,1, 0,0, false };

    /* Floating spirit wisps */
    const float wp[6][3] = { {-1.2f,2.0f,1.4f}, {1.5f,2.4f,1.0f}, {-2.8f,1.8f,0.2f}, {2.9f,2.2f,-0.3f}, {0.0f,1.5f,2.8f}, {0.6f,4.4f,0.4f} };
    for (int i = 0; i < 6; ++i)
        objs[n++] = (ScObj){ M_WISP, {wp[i][0],wp[i][1],wp[i][2]}, {0,0,0}, {1,1,1},
                             {0.75f,0.98f,1.0f}, {1,1,1}, MAT_GLOW, 3.6f, 0,1, 0.25f, (float)i * 1.3f, false };

    ShowcaseConfig cfg = {
        .title = "mu_lib: Painterly Fantasy", .style_id = STYLE_PAINTERLY,
        .orbit_deg = -10.0f, .elev_deg = 16.0f, .distance = 14.5f, .target_y = 2.0f, .shadow_reach = 11.0f,
        .sun_dir = { -0.45f, 0.80f, 0.45f }, .sun_color = { 0.85f, 0.96f, 1.25f }, .sky_color = { 0.28f, 0.62f, 0.92f },
        .zenith = { 0.04f, 0.06f, 0.16f }, .mid_sky = { 0.08f, 0.14f, 0.30f }, .horizon = { 0.16f, 0.32f, 0.48f },
        .fog_color = { 0.10f, 0.18f, 0.34f }, .fog_density = 0.022f,
        .ink_color = { 0,0,0, 0.0f }, .edge_thresh = { 1, 0.1f, 0.4f, 0.2f },
        .grade = { 1.08f, 0.68f, 1.10f, 0.44f }, .paper_strength = 0.015f, .bloom_threshold = 0.78f,
        .dof = { 14.5f, 4.5f, 11.0f, 8.0f },
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
