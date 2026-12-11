/* ligne_claire.c — Mobius / Ligne Claire & Paper Style. */
#include "showcase_app.h"

int main(int argc, char **argv)
{
    enum { M_GROUND, M_ARCH, M_MONOLITH, M_SPHERE, M_ROCK, M_TOWER, M_COUNT };
    mu_shape shapes[M_COUNT];
    shapes[M_GROUND]   = mu_shape_disk(18.0f, 48, 6);
    shapes[M_ARCH]     = mu_shape_arch(4.6f, 5.4f, 1.0f, 0.75f, 20);
    mu_shape_normals_crease(&shapes[M_ARCH], 0.55f);
    shapes[M_MONOLITH] = mu_shape_rounded_box_extents(1.4f, 5.0f, 1.0f, 0.08f, 3);
    shapes[M_SPHERE]   = mu_shape_icosphere(3, 1.15f);
    shapes[M_ROCK]     = mu_shape_facet_rock(2, 1.5f, 808u, 12);
    shapes[M_TOWER]    = mu_shape_rounded_cylinder(0.65f, 4.2f, 0.06f, 20, 2);

    ScObj objs[20];
    uint32_t n = 0;
    /* Warm ochre desert plateau */
    objs[n++] = (ScObj){ M_GROUND, {0,0,0}, {0,0,0}, {1,1,1}, {0.86f,0.64f,0.42f}, {0.52f,0.36f,0.48f}, MAT_SOLID, 0,0.75f,1, 0,0, false };
    /* Sci-fi desert arches & monoliths */
    objs[n++] = (ScObj){ M_ARCH,     {0,0,-1.2f}, {0,0.25f,0}, {1.15f,1.15f,1.15f}, {0.88f,0.44f,0.34f}, {0.42f,0.28f,0.48f}, MAT_SOLID, 0,0.95f,1, 0,0, false };
    objs[n++] = (ScObj){ M_MONOLITH, {-3.4f,2.5f,-0.4f}, {0,0.4f,0}, {1,1,1}, {0.26f,0.58f,0.78f}, {0.16f,0.30f,0.54f}, MAT_SOLID, 0,0.95f,1, 0,0, false };
    objs[n++] = (ScObj){ M_TOWER,    { 3.5f,0.0f,-0.8f}, {0,0,0}, {1,1,1}, {0.94f,0.84f,0.62f}, {0.52f,0.44f,0.54f}, MAT_SOLID, 0,0.95f,1, 0,0, false };
    objs[n++] = (ScObj){ M_SPHERE,   { 0.0f,3.8f, 0.8f}, {0,0,0}, {1,1,1}, {0.98f,0.78f,0.30f}, {0.56f,0.36f,0.44f}, MAT_SOLID, 0,0.95f,1, 0.15f, 0.0f, false };
    objs[n++] = (ScObj){ M_ROCK,     {-4.6f,0.6f, 2.2f}, {0,0.5f,0}, {1.2f,0.8f,1.0f}, {0.80f,0.52f,0.40f}, {0.42f,0.28f,0.44f}, MAT_SOLID, 0,0.90f,1, 0,0, false };
    objs[n++] = (ScObj){ M_ROCK,     { 4.8f,0.5f, 2.4f}, {0,1.7f,0}, {1.1f,0.7f,1.1f}, {0.80f,0.52f,0.40f}, {0.42f,0.28f,0.44f}, MAT_SOLID, 0,0.90f,1, 0,0, false };

    ShowcaseConfig cfg = {
        .title = "mu_lib: Mobius / Ligne Claire & Paper", .style_id = STYLE_LIGNE,
        .orbit_deg = -16.0f, .elev_deg = 14.0f, .distance = 16.5f, .target_y = 2.2f, .shadow_reach = 12.0f,
        .sun_dir = { 0.72f, 0.68f, 0.42f }, .sun_color = { 1.05f, 0.98f, 0.88f }, .sky_color = { 0.52f, 0.76f, 0.90f },
        .zenith = { 0.24f, 0.56f, 0.78f }, .mid_sky = { 0.62f, 0.80f, 0.86f }, .horizon = { 0.96f, 0.86f, 0.72f },
        .fog_color = { 0.94f, 0.84f, 0.72f }, .fog_density = 0.003f,
        .ink_color = { 0.10f, 0.08f, 0.12f, 0.92f }, .edge_thresh = { 1.05f, 0.08f, 0.32f, 0.15f },
        .grade = { 1.00f, 0.14f, 1.02f, 0.48f }, .paper_strength = 0.06f, .bloom_threshold = 1.2f,
        .dof = { 16.5f, 6.5f, 15.0f, 5.0f },
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
