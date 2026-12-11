/* atmospheric_minimalism.c — Atmospheric Minimalism (Sky: Children of the Light). */
#include "showcase_app.h"

int main(int argc, char **argv)
{
    enum { M_PLINTH, M_ARCH, M_PILLAR, M_CLOAK, M_LANTERN, M_CLOUD, M_COUNT };
    mu_shape shapes[M_COUNT];
    shapes[M_PLINTH]  = mu_shape_rounded_box_extents(9.0f, 1.0f, 9.0f, 0.18f, 4);
    mu_shape_translate(&shapes[M_PLINTH], (mu_vec3){ 0, -0.5f, 0 });
    shapes[M_ARCH]    = mu_shape_arch(4.2f, 5.2f, 0.8f, 0.65f, 20);
    mu_shape_normals_crease(&shapes[M_ARCH], 0.55f);
    shapes[M_PILLAR]  = mu_shape_rounded_cylinder(0.35f, 3.6f, 0.08f, 16, 2);
    shapes[M_CLOAK]   = mu_shape_cone(18, 8, 0.42f, 1.25f);
    shapes[M_LANTERN] = mu_shape_octahedron(0.26f);
    shapes[M_CLOUD]   = mu_shape_canopy(6, 2.4f, 99u);
    mu_shape_taubin_smooth(&shapes[M_CLOUD], 4, 0.5f, -0.52f);

    ScObj objs[28];
    uint32_t n = 0;
    /* Temple terrace + steps */
    objs[n++] = (ScObj){ M_PLINTH, {0,0,0}, {0,0,0}, {1.2f,1.0f,1.2f}, {0.72f,0.68f,0.74f}, {0.35f,0.34f,0.48f}, MAT_SOLID, 0.1f, 0.0f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_PLINTH, {0,0.4f,-1.8f}, {0,0,0}, {0.65f,0.6f,0.65f}, {0.78f,0.74f,0.78f}, {0.38f,0.36f,0.50f}, MAT_SOLID, 0.1f, 0.0f, 1.0f, 0,0, false };
    /* Soaring temple arches framing the sun */
    objs[n++] = (ScObj){ M_ARCH, {0,0.7f,-2.2f}, {0,0,0}, {1.1f,1.15f,1.0f}, {0.82f,0.76f,0.80f}, {0.36f,0.34f,0.50f}, MAT_SOLID, 0.1f, 0.0f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_ARCH, {-3.6f,0.0f,0.2f}, {0,0.38f,0}, {0.75f,0.85f,0.85f}, {0.74f,0.68f,0.76f}, {0.32f,0.30f,0.46f}, MAT_SOLID, 0.1f, 0.0f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_ARCH, { 3.6f,0.0f,0.2f}, {0,-0.38f,0}, {0.75f,0.85f,0.85f}, {0.74f,0.68f,0.76f}, {0.32f,0.30f,0.46f}, MAT_SOLID, 0.1f, 0.0f, 1.0f, 0,0, false };
    /* Distant ruin pillars */
    objs[n++] = (ScObj){ M_PILLAR, {-7.0f,-2.0f,-10.0f}, {0,0,0.05f}, {1.2f,1.8f,1.2f}, {0.55f,0.50f,0.65f}, {0.28f,0.26f,0.42f}, MAT_SOLID, 0,0,1, 0,0, false };
    objs[n++] = (ScObj){ M_PILLAR, { 7.5f,-2.5f,-12.0f}, {0,0,-0.04f}, {1.3f,2.1f,1.3f}, {0.55f,0.50f,0.65f}, {0.28f,0.26f,0.42f}, MAT_SOLID, 0,0,1, 0,0, false };

    /* Two silhouetted travelers looking toward the horizon */
    objs[n++] = (ScObj){ M_CLOAK, {-0.45f,0.7f,0.4f}, {0,0,0}, {1,1,1}, {0.18f,0.16f,0.24f}, {0.10f,0.09f,0.16f}, MAT_SOLID, 0.2f, 0.0f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_CLOAK, { 0.45f,0.7f,0.6f}, {0,0,0}, {0.88f,0.88f,0.88f}, {0.88f,0.36f,0.28f}, {0.42f,0.18f,0.22f}, MAT_SOLID, 0.2f, 0.0f, 1.0f, 0,0, false };

    /* Floating golden light lanterns */
    const float lp[5][3] = { {0,3.2f,-1.6f}, {-1.8f,2.6f,-0.8f}, {1.9f,2.8f,-0.6f}, {-0.9f,4.5f,-3.2f}, {1.1f,4.2f,-3.0f} };
    for (int i = 0; i < 5; ++i)
        objs[n++] = (ScObj){ M_LANTERN, {lp[i][0],lp[i][1],lp[i][2]}, {0,0.6f*i,0}, {1,1.3f,1},
                             {1.0f,0.86f,0.48f}, {1,1,1}, MAT_GLOW, 3.2f, 0.0f, 1.0f, 0.22f, (float)i * 1.4f, false };

    /* Sea of clouds below */
    objs[n++] = (ScObj){ M_CLOUD, {-9.0f,-4.5f,-9.0f}, {0,0.3f,0}, {2.2f,0.8f,1.8f}, {0.96f,0.82f,0.78f}, {0.65f,0.58f,0.74f}, MAT_SOLID, 0,0,1, 0,0, false };
    objs[n++] = (ScObj){ M_CLOUD, { 9.5f,-5.0f,-11.0f}, {0,-0.5f,0}, {2.5f,0.8f,2.0f}, {0.96f,0.82f,0.78f}, {0.65f,0.58f,0.74f}, MAT_SOLID, 0,0,1, 0,0, false };

    ShowcaseConfig cfg = {
        .title = "mu_lib: Atmospheric Minimalism", .style_id = STYLE_ATMOS,
        .orbit_deg = 4.0f, .elev_deg = 10.0f, .distance = 14.0f, .target_y = 2.4f, .shadow_reach = 14.0f,
        .sun_dir = { 0.12f, 0.24f, -0.96f }, .sun_color = { 1.35f, 0.92f, 0.62f }, .sky_color = { 0.48f, 0.56f, 0.85f },
        .zenith = { 0.14f, 0.26f, 0.58f }, .mid_sky = { 0.58f, 0.52f, 0.72f }, .horizon = { 1.0f, 0.72f, 0.52f },
        .fog_color = { 0.96f, 0.72f, 0.60f }, .fog_density = 0.024f,
        .ink_color = { 0,0,0, 0.0f }, .edge_thresh = { 1, 0.1f, 0.4f, 0.2f },
        .grade = { 1.05f, 0.62f, 1.05f, 0.44f }, .paper_strength = 0.0f, .bloom_threshold = 0.85f,
        .dof = { 14.0f, 5.0f, 12.0f, 8.0f },
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
