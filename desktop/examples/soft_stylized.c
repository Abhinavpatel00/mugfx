/* soft_stylized.c — Soft Stylized 3D (smooth gradients, soft shadows, rounded geometry). */
#include "showcase_app.h"

int main(int argc, char **argv)
{
    enum { M_STAGE, M_RBOX, M_RCYL, M_DROP, M_TORUS, M_CANOPY, M_COUNT };
    mu_shape shapes[M_COUNT];
    shapes[M_STAGE]  = mu_shape_rounded_cylinder(7.5f, 1.2f, 0.55f, 40, 5);
    mu_shape_translate(&shapes[M_STAGE], (mu_vec3){ 0, -1.2f, 0 });
    shapes[M_RBOX]   = mu_shape_rounded_box_extents(2.2f, 1.8f, 1.6f, 0.45f, 6);
    shapes[M_RCYL]   = mu_shape_rounded_cylinder(0.85f, 2.2f, 0.35f, 32, 5);
    shapes[M_DROP]   = mu_shape_teardrop(0.95f, 1.6f, 28, 16);
    shapes[M_TORUS]  = mu_shape_torus(36, 20, 1.15f, 0.38f);
    shapes[M_CANOPY] = mu_shape_canopy(6, 1.1f, 21u);
    mu_shape_taubin_smooth(&shapes[M_CANOPY], 6, 0.5f, -0.53f);

    ScObj objs[16];
    uint32_t n = 0;
    /* Dreamy pastel studio stage */
    objs[n++] = (ScObj){ M_STAGE, {0,0,0}, {0,0,0}, {1,1,1}, {0.95f,0.90f,0.88f}, {0.62f,0.58f,0.72f}, MAT_SOLID, 0.2f, 0.0f, 1.0f, 0,0, false };
    /* Rounded sculptural forms */
    objs[n++] = (ScObj){ M_RBOX,   {-2.4f,0.9f,-0.8f}, {0.0f,0.35f,0.0f}, {1,1,1}, {0.98f,0.58f,0.54f}, {0.68f,0.42f,0.58f}, MAT_SOLID, 0.45f, 0,1, 0,0, false };
    objs[n++] = (ScObj){ M_RCYL,   { 2.3f,0.0f,-1.0f}, {0,0,0}, {1,1,1}, {0.46f,0.82f,0.88f}, {0.36f,0.56f,0.74f}, MAT_SOLID, 0.45f, 0,1, 0,0, false };
    objs[n++] = (ScObj){ M_DROP,   { 0.0f,0.0f, 1.2f}, {0,0,0}, {1.1f,1.1f,1.1f}, {1.0f,0.82f,0.46f}, {0.72f,0.48f,0.42f}, MAT_SOLID, 0.55f, 0,1, 0.15f, 0.0f, false };
    objs[n++] = (ScObj){ M_TORUS,  { 0.0f,2.7f,-0.6f}, {0.4f,0.2f,0.3f}, {1,1,1}, {0.74f,0.62f,0.96f}, {0.48f,0.42f,0.76f}, MAT_SOLID, 0.55f, 0,1, 0.12f, 1.8f, false };
    objs[n++] = (ScObj){ M_CANOPY, {-3.8f,0.8f, 1.6f}, {0,0,0}, {0.9f,0.9f,0.9f}, {0.58f,0.90f,0.68f}, {0.42f,0.64f,0.62f}, MAT_SOLID, 0.25f, 0,1, 0,0, false };
    objs[n++] = (ScObj){ M_CANOPY, { 3.6f,0.7f, 1.8f}, {0,1.2f,0}, {0.8f,0.8f,0.8f}, {0.98f,0.74f,0.84f}, {0.66f,0.50f,0.70f}, MAT_SOLID, 0.25f, 0,1, 0,0, false };

    ShowcaseConfig cfg = {
        .title = "mu_lib: Soft Stylized 3D", .style_id = STYLE_SOFT3D,
        .orbit_deg = 16.0f, .elev_deg = 18.0f, .distance = 13.5f, .target_y = 1.3f, .shadow_reach = 9.0f,
        .sun_dir = { 0.6f, 0.85f, 0.65f }, .sun_color = { 1.05f, 0.98f, 0.92f }, .sky_color = { 0.72f, 0.82f, 0.98f },
        .zenith = { 0.52f, 0.68f, 0.94f }, .mid_sky = { 0.82f, 0.84f, 0.96f }, .horizon = { 0.98f, 0.88f, 0.86f },
        .fog_color = { 0.92f, 0.88f, 0.92f }, .fog_density = 0.008f,
        .ink_color = { 0,0,0, 0.0f }, .edge_thresh = { 1, 0.1f, 0.4f, 0.2f },
        .grade = { 1.02f, 0.22f, 1.04f, 0.48f }, .paper_strength = 0.0f, .bloom_threshold = 1.0f,
        .dof = { 13.5f, 3.8f, 9.0f, 8.5f },
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
