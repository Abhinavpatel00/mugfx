/* geometric_diorama.c — Geometric Diorama (Monument Valley reference). */
#include "showcase_app.h"

int main(int argc, char **argv)
{
    enum { M_BOX, M_ARCH, M_CYL, M_CONE, M_SPHERE, M_COUNT };
    mu_shape shapes[M_COUNT];
    shapes[M_BOX]    = mu_shape_rounded_box_extents(2.0f, 2.0f, 2.0f, 0.06f, 3);
    shapes[M_ARCH]   = mu_shape_arch(2.4f, 3.0f, 0.9f, 0.45f, 18);
    mu_shape_normals_crease(&shapes[M_ARCH], 0.55f);
    shapes[M_CYL]    = mu_shape_rounded_cylinder(0.8f, 2.0f, 0.06f, 24, 2);
    shapes[M_CONE]   = mu_shape_cone(24, 2, 0.9f, 1.6f);
    shapes[M_SPHERE] = mu_shape_icosphere(3, 0.55f);

    ScObj objs[32];
    uint32_t n = 0;
    /* Stepped architectural plinths */
    objs[n++] = (ScObj){ M_BOX, {0,-0.6f,0}, {0,0,0}, {4.2f,0.6f,4.2f}, {0.95f,0.68f,0.62f}, {0.52f,0.34f,0.44f}, MAT_SOLID, 0,0.45f,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_BOX, {0,0.4f,0},  {0,0,0}, {2.6f,0.6f,2.6f}, {0.96f,0.78f,0.70f}, {0.56f,0.40f,0.48f}, MAT_SOLID, 0,0.45f,1.0f, 0,0, false };
    /* Central pavilion with crossed arches */
    objs[n++] = (ScObj){ M_ARCH, {0,1.0f,0}, {0,0,0}, {1.2f,1.2f,1.2f}, {0.98f,0.88f,0.82f}, {0.58f,0.46f,0.56f}, MAT_SOLID, 0,0.5f,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_ARCH, {0,1.0f,0}, {0,MU_PI*0.5f,0}, {1.2f,1.2f,1.2f}, {0.98f,0.88f,0.82f}, {0.58f,0.46f,0.56f}, MAT_SOLID, 0,0.5f,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_CONE, {0,4.6f,0}, {0,0,0}, {1.3f,1.1f,1.3f}, {0.24f,0.64f,0.72f}, {0.14f,0.36f,0.52f}, MAT_SOLID, 0,0.5f,1.0f, 0,0, false };

    /* Side towers */
    objs[n++] = (ScObj){ M_CYL, {-3.0f,0.0f,1.8f}, {0,0,0}, {0.9f,1.6f,0.9f}, {0.36f,0.74f,0.76f}, {0.20f,0.42f,0.54f}, MAT_SOLID, 0,0.5f,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_CONE, {-3.0f,3.2f,1.8f}, {0,0,0}, {0.9f,0.9f,0.9f}, {0.98f,0.52f,0.44f}, {0.58f,0.28f,0.38f}, MAT_SOLID, 0,0.5f,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_CYL, { 3.0f,0.0f,-1.8f}, {0,0,0}, {0.9f,1.9f,0.9f}, {0.36f,0.74f,0.76f}, {0.20f,0.42f,0.54f}, MAT_SOLID, 0,0.5f,1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_CONE, { 3.0f,3.8f,-1.8f}, {0,0,0}, {0.9f,0.9f,0.9f}, {0.98f,0.52f,0.44f}, {0.58f,0.28f,0.38f}, MAT_SOLID, 0,0.5f,1.0f, 0,0, false };

    /* Staircase steps climbing the front */
    for (int i = 0; i < 6; ++i)
    {
        float t = (float)i;
        objs[n++] = (ScObj){ M_BOX, {-1.2f + t * 0.45f, -0.1f + t * 0.22f, 2.8f - t * 0.32f}, {0,0,0},
                             {0.4f, 0.14f, 0.35f}, {0.98f,0.92f,0.86f}, {0.62f,0.52f,0.62f}, MAT_SOLID, 0,0.4f,0.95f, 0,0, false };
    }
    /* Floating geometric orb */
    objs[n++] = (ScObj){ M_SPHERE, {0,6.6f,0}, {0,0,0}, {1,1,1}, {1.0f,0.86f,0.42f}, {1,1,1}, MAT_GLOW, 1.8f, 0,1, 0.2f, 0.0f, false };

    ShowcaseConfig cfg = {
        .title = "mu_lib: Geometric Diorama", .style_id = STYLE_DIORAMA,
        .orbit_deg = 45.0f, .elev_deg = 28.0f, .distance = 17.5f, .target_y = 2.0f, .shadow_reach = 12.0f,
        .sun_dir = { 0.55f, 0.85f, 0.35f }, .sun_color = { 1.05f, 1.00f, 0.95f }, .sky_color = { 0.72f, 0.84f, 0.92f },
        .zenith = { 0.18f, 0.36f, 0.56f }, .mid_sky = { 0.48f, 0.68f, 0.80f }, .horizon = { 0.96f, 0.84f, 0.78f },
        .fog_color = { 0.88f, 0.84f, 0.82f }, .fog_density = 0.008f,
        .ink_color = { 0.22f, 0.16f, 0.26f, 0.22f }, .edge_thresh = { 1.0f, 0.10f, 0.45f, 0.20f },
        .grade = { 1.02f, 0.28f, 1.04f, 0.46f }, .paper_strength = 0.02f, .bloom_threshold = 1.0f,
        .dof = { 17.5f, 5.5f, 12.0f, 6.0f },
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
