/* mushroom_diorama.c — Soft Stylized 3D Mushroom Diorama (tilt-shift DoF). */
#include "showcase_app.h"

int main(int argc, char **argv)
{
    enum {
        M_SEA, M_LEDGE_W, M_LEDGE_R, M_MOSS, M_HILL, M_MUSH,
        M_HERO, M_EAR, M_EYE, M_TREE, M_POD, M_YLW_TOP, M_TRUNK, M_MOTE, M_COUNT
    };
    mu_shape shapes[M_COUNT];
    shapes[M_SEA]     = mu_shape_disk(30.0f, 48, 8);
    shapes[M_LEDGE_W] = mu_shape_rounded_box_extents(4.6f, 1.3f, 3.0f, 0.28f, 5);
    shapes[M_LEDGE_R] = mu_shape_rounded_cylinder(1.5f, 1.2f, 0.28f, 32, 4);
    shapes[M_MOSS]    = mu_shape_rounded_cylinder(1.6f, 0.24f, 0.10f, 28, 3);
    shapes[M_HILL]    = mu_shape_hemisphere(24, 12, 3.6f);
    mu_shape_taubin_smooth(&shapes[M_HILL], 2, 0.45f, -0.47f);
    shapes[M_MUSH]    = mu_shape_mushroom(0.68f, 0.22f, 1.0f, 24);
    shapes[M_HERO]    = mu_shape_teardrop(0.42f, 0.95f, 24, 14);
    shapes[M_EAR]     = mu_shape_rounded_cylinder(0.10f, 0.26f, 0.08f, 12, 3);
    shapes[M_EYE]     = mu_shape_icosphere(1, 0.045f);
    static const mu_lsystem_config TREE_CFG = {
        .axiom = "FFA", .iterations = 3, .slices = 7, .radius = 0.22f,
        .length = 0.56f, .angle = 30.0f, .radius_shrink = 0.68f, .seed = 19u
    };
    static const char *const TREE_RULES[] = { "A=[&+FA][&-FA][/FA]" };
    shapes[M_TREE]    = mu_shape_lsystem(&TREE_CFG, TREE_RULES, 1);
    shapes[M_POD]     = mu_shape_facet_rock(2, 1.0f, 21u, 10);
    shapes[M_YLW_TOP] = mu_shape_teardrop(0.62f, 1.15f, 18, 10);
    shapes[M_TRUNK]   = mu_shape_rounded_cylinder(0.11f, 1.6f, 0.04f, 10, 2);
    shapes[M_MOTE]    = mu_shape_icosphere(1, 0.055f);

    ScObj objs[64];
    uint32_t n = 0;

    /* 1. Turquoise-mint lagoon */
    objs[n++] = (ScObj){ M_SEA, {0,-0.32f,0}, {0,0,0}, {1,1,1}, {0.42f,0.88f,0.82f}, {0.26f,0.72f,0.70f}, MAT_LAGOON, 0.2f, 0,1, 0,0, true };

    /* 2. Stepped cream/sage stone ledges + mossy grass pads */
    objs[n++] = (ScObj){ M_LEDGE_W, { 0.4f,-0.45f, 0.6f}, {0, 0.08f,0}, {1.25f,1.0f,1.15f}, {0.92f,0.89f,0.78f}, {0.58f,0.78f,0.66f}, MAT_LEDGE, 0.1f,0,1, 0,0, false };
    objs[n++] = (ScObj){ M_LEDGE_W, {-3.4f,-0.40f, 0.8f}, {0,-0.12f,0}, {0.85f,1.1f,0.95f}, {0.92f,0.89f,0.78f}, {0.58f,0.78f,0.66f}, MAT_LEDGE, 0.1f,0,1, 0,0, false };
    objs[n++] = (ScObj){ M_LEDGE_R, { 3.8f,-0.50f, 1.4f}, {0,0,0}, {1.6f,1.0f,1.4f},      {0.92f,0.89f,0.78f}, {0.58f,0.78f,0.66f}, MAT_LEDGE, 0.1f,0,1, 0,0, false };
    objs[n++] = (ScObj){ M_LEDGE_R, {-0.6f,-0.90f, 4.0f}, {0,0,0}, {0.62f,0.65f,0.55f},   {0.92f,0.89f,0.78f}, {0.58f,0.78f,0.66f}, MAT_LEDGE, 0.1f,0,1, 0,0, false };
    objs[n++] = (ScObj){ M_LEDGE_R, { 2.9f, 0.15f,-4.8f}, {0,0,0}, {1.35f,1.65f,1.15f},   {0.66f,0.82f,0.66f}, {0.42f,0.64f,0.54f}, MAT_LEDGE, 0.1f,0,1, 0,0, false };

    /* Grass pads on top of ledges */
    objs[n++] = (ScObj){ M_MOSS, { 2.1f, 0.10f, 0.6f}, {0,0,0}, {1.2f,1.0f,0.8f},  {0.56f,0.78f,0.34f}, {0.36f,0.54f,0.28f}, MAT_SOLID, 0.1f,0,0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_MOSS, {-3.5f, 0.22f, 0.8f}, {0,0,0}, {0.75f,1.0f,0.65f},{0.56f,0.78f,0.34f}, {0.36f,0.54f,0.28f}, MAT_SOLID, 0.1f,0,0.95f, 0,0, false };

    /* 3. Background & framing rolling mint hills */
    objs[n++] = (ScObj){ M_HILL, { 0.0f,-0.2f,-7.2f}, {0,0.3f,0},  {1.45f,1.10f,1.1f}, {0.34f,0.72f,0.48f}, {0.20f,0.48f,0.38f}, MAT_SOLID, 0.1f,0,0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_HILL, { 5.4f,-0.2f,-2.8f}, {0,-0.4f,0}, {1.15f,0.95f,1.0f}, {0.36f,0.74f,0.50f}, {0.22f,0.50f,0.40f}, MAT_SOLID, 0.1f,0,0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_HILL, {-5.8f,-0.3f,-3.2f}, {0,0.6f,0},  {1.15f,0.88f,1.0f}, {0.34f,0.72f,0.48f}, {0.20f,0.48f,0.38f}, MAT_SOLID, 0.1f,0,0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_HILL, {-7.2f,-0.6f, 2.5f}, {0,0.2f,0},  {0.95f,0.78f,0.95f},{0.32f,0.68f,0.44f}, {0.18f,0.44f,0.36f}, MAT_SOLID, 0.1f,0,0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_HILL, { 6.6f,-0.5f, 1.8f}, {0,-0.3f,0}, {0.90f,0.82f,0.90f},{0.34f,0.70f,0.46f}, {0.20f,0.46f,0.38f}, MAT_SOLID, 0.1f,0,0.95f, 0,0, false };

    /* 4. Hero cream creature (center-focus) */
    objs[n++] = (ScObj){ M_HERO, {-0.6f,0.20f, 1.3f}, {0,0.15f,0}, {1.0f,1.0f,1.0f}, {0.96f,0.94f,0.84f}, {0.68f,0.70f,0.64f}, MAT_SOLID, 0.25f,0,1.0f, 0.03f,0.0f, false };
    objs[n++] = (ScObj){ M_EAR,  {-0.76f,1.06f,1.35f},{0,0, 0.25f}, {1,1,1},         {0.96f,0.80f,0.26f}, {0.68f,0.52f,0.22f}, MAT_SOLID, 0.25f,0,1.0f, 0.03f,0.0f, false };
    objs[n++] = (ScObj){ M_EAR,  {-0.44f,1.06f,1.35f},{0,0,-0.25f}, {1,1,1},         {0.96f,0.80f,0.26f}, {0.68f,0.52f,0.22f}, MAT_SOLID, 0.25f,0,1.0f, 0.03f,0.0f, false };
    objs[n++] = (ScObj){ M_EYE,  {-0.70f,0.88f,1.66f},{0,0,0},      {1,1,1},         {0.18f,0.18f,0.20f}, {0.10f,0.10f,0.12f}, MAT_SOLID, 0.5f, 0,1.0f, 0.03f,0.0f, false };
    objs[n++] = (ScObj){ M_EYE,  {-0.50f,0.88f,1.66f},{0,0,0},      {1,1,1},         {0.18f,0.18f,0.20f}, {0.10f,0.10f,0.12f}, MAT_SOLID, 0.5f, 0,1.0f, 0.03f,0.0f, false };

    /* 5. Spotted mushrooms (midground, islet, foreground bokeh, hilltop) */
    /* Left ledge: red & yellow */
    objs[n++] = (ScObj){ M_MUSH, {-4.4f,0.32f, 1.3f}, {0,0.4f,0},  {0.85f,0.95f,0.85f}, {0.88f,0.28f,0.34f}, {0.52f,0.20f,0.32f}, MAT_SPOTTED, 0.25f,0,0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_MUSH, {-2.7f,0.32f, 1.3f}, {0,1.1f,0},  {0.92f,1.05f,0.92f}, {0.92f,0.78f,0.22f}, {0.58f,0.48f,0.22f}, MAT_SPOTTED, 0.25f,0,0.95f, 0,0, false };
    /* Right of hero: pale pink, coral-orange, small red */
    objs[n++] = (ScObj){ M_MUSH, { 0.45f,0.20f, 0.9f}, {0,0.8f,0}, {0.82f,0.92f,0.82f}, {0.96f,0.80f,0.78f}, {0.66f,0.54f,0.58f}, MAT_SPOTTED, 0.25f,0,0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_MUSH, { 2.20f,0.26f, 0.7f}, {0,2.1f,0}, {1.35f,1.45f,1.35f}, {0.92f,0.42f,0.30f}, {0.56f,0.24f,0.28f}, MAT_SPOTTED, 0.25f,0,0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_MUSH, { 1.15f,0.24f, 1.1f}, {0,0.2f,0}, {0.42f,0.48f,0.42f}, {0.88f,0.28f,0.30f}, {0.52f,0.20f,0.28f}, MAT_SPOTTED, 0.25f,0,0.95f, 0,0, false };
    /* Foreground islet pair */
    objs[n++] = (ScObj){ M_MUSH, {-0.45f,-0.12f,3.9f}, {0,0.5f,0}, {0.60f,0.65f,0.60f}, {0.94f,0.82f,0.26f}, {0.58f,0.48f,0.22f}, MAT_SPOTTED, 0.25f,0,0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_MUSH, {-0.85f,-0.12f,4.1f}, {0,1.9f,0}, {0.42f,0.48f,0.42f}, {0.90f,0.34f,0.36f}, {0.54f,0.22f,0.32f}, MAT_SPOTTED, 0.25f,0,0.95f, 0,0, false };
    /* Giant hilltop coral mushroom (background) */
    objs[n++] = (ScObj){ M_MUSH, {-0.2f,3.45f,-6.5f}, {0,0.6f,0}, {2.1f,2.1f,2.1f},    {0.96f,0.52f,0.48f}, {0.62f,0.34f,0.42f}, MAT_SPOTTED, 0.25f,0,0.95f, 0,0, false };
    /* Foreground bottom-left bokeh mushroom */
    objs[n++] = (ScObj){ M_MUSH, {-3.6f,-0.55f,8.2f}, {0,0.9f,0}, {1.9f,2.0f,1.9f},    {0.88f,0.26f,0.30f}, {0.52f,0.18f,0.28f}, MAT_SPOTTED, 0.25f,0,0.95f, 0,0, false };

    /* 6. Trees: Left peach blossom tree, background yellow trees, foreground right bokeh yellow tree */
    objs[n++] = (ScObj){ M_TREE, {-4.6f,-0.20f,-1.6f},{0,0.5f,0},  {1.25f,1.45f,1.25f}, {0.22f,0.14f,0.12f}, {0.12f,0.08f,0.08f}, MAT_SOLID, 0.1f,0,0.95f, 0,0, false };
    objs[n++] = (ScObj){ M_POD,  {-5.1f,3.95f,-1.6f}, {0.2f,0.4f,0}, {1.45f,1.10f,1.25f},{0.94f,0.64f,0.48f},{0.64f,0.42f,0.46f}, MAT_SOLID, 0.15f,0,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_POD,  {-3.6f,3.35f,-1.1f}, {0,1.2f,0.2f}, {0.98f,0.80f,0.95f},{0.96f,0.74f,0.54f},{0.68f,0.48f,0.50f}, MAT_SOLID, 0.15f,0,1.0f, 0,0, false };

    /* Background yellow trees on sage bluff */
    objs[n++] = (ScObj){ M_TRUNK,   {2.3f,1.8f,-4.8f}, {0,0,0}, {1,1,1}, {0.34f,0.22f,0.16f}, {0.20f,0.14f,0.14f}, MAT_SOLID, 0.1f,0,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_YLW_TOP, {2.3f,3.0f,-4.8f}, {0,0,0}, {1.1f,1.2f,1.1f}, {0.92f,0.84f,0.20f}, {0.60f,0.52f,0.20f}, MAT_SOLID, 0.2f,0,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_TRUNK,   {3.4f,1.8f,-5.1f}, {0,0,0}, {1,1,1}, {0.34f,0.22f,0.16f}, {0.20f,0.14f,0.14f}, MAT_SOLID, 0.1f,0,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_YLW_TOP, {3.4f,3.1f,-5.1f}, {0,0.6f,0}, {1.2f,1.3f,1.2f}, {0.94f,0.86f,0.24f}, {0.62f,0.54f,0.22f}, MAT_SOLID, 0.2f,0,1.0f, 0,0, false };

    /* Foreground right bokeh yellow tree (clustered pods) */
    objs[n++] = (ScObj){ M_TREE, {5.0f,-0.4f,5.6f},  {0,-0.6f,0}, {1.3f,1.4f,1.3f}, {0.20f,0.13f,0.11f}, {0.12f,0.08f,0.08f}, MAT_SOLID, 0.1f,0,0.9f, 0,0, false };
    objs[n++] = (ScObj){ M_POD,  {4.6f,3.0f,5.4f},   {0,0.8f,0},  {1.35f,1.15f,1.25f},{0.90f,0.80f,0.22f},{0.58f,0.50f,0.22f}, MAT_SOLID, 0.15f,0,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_POD,  {5.6f,2.3f,5.2f},   {0.3f,1.5f,0},{1.05f,0.95f,1.05f},{0.88f,0.78f,0.20f},{0.56f,0.48f,0.20f}, MAT_SOLID, 0.15f,0,1.0f, 0,0, false };

    /* 7. Floating luminous dust motes */
    const float motes[6][3] = { {-1.8f,2.6f,0.5f}, {1.4f,3.1f,-0.8f}, {-0.3f,4.2f,-2.5f}, {2.8f,2.4f,1.2f}, {-2.9f,3.4f,-1.8f}, {0.6f,1.9f,2.1f} };
    for (int i = 0; i < 6; ++i)
        objs[n++] = (ScObj){ M_MOTE, {motes[i][0],motes[i][1],motes[i][2]}, {0,0,0}, {1,1,1},
                             {1.0f,0.98f,0.88f}, {1,1,1}, MAT_GLOW, 2.8f, 0,1, 0.16f, (float)i * 1.2f, false };

    ShowcaseConfig cfg = {
        .title = "mu_lib: Mushroom Diorama", .style_id = STYLE_MUSHROOM,
        .orbit_deg = 0.0f, .elev_deg = 12.0f, .distance = 14.5f, .target_y = 1.45f, .shadow_reach = 12.0f,
        .sun_dir = { 0.55f, 0.88f, 0.45f }, .sun_color = { 1.08f, 1.04f, 0.94f }, .sky_color = { 0.80f, 0.92f, 0.88f },
        .zenith = { 0.64f, 0.80f, 0.76f }, .mid_sky = { 0.78f, 0.88f, 0.84f }, .horizon = { 0.86f, 0.90f, 0.84f },
        .fog_color = { 0.78f, 0.88f, 0.84f }, .fog_density = 0.011f,
        .ink_color = { 0,0,0, 0.0f }, .edge_thresh = { 1, 0.1f, 0.4f, 0.2f },
        .grade = { 1.00f, 0.24f, 1.08f, 0.48f }, .paper_strength = 0.0f, .bloom_threshold = 0.95f,
        .dof = { 13.8f, 2.2f, 6.0f, 11.0f },
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
