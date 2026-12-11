/* stylized_fantasy.c — Stylized 3D Fantasy (Slime Rancher reference). */
#include "showcase_app.h"

int main(int argc, char **argv)
{
    enum { M_GROUND, M_HILL, M_SLIME, M_CRYSTAL, M_CANOPY, M_TRUNK, M_ROCK, M_COUNT };
    mu_shape shapes[M_COUNT];
    shapes[M_GROUND]  = mu_shape_rounded_cylinder(9.5f, 1.4f, 0.45f, 36, 4);
    mu_shape_translate(&shapes[M_GROUND], (mu_vec3){ 0, -1.4f, 0 });
    shapes[M_HILL]    = mu_shape_hemisphere(24, 12, 2.8f);
    shapes[M_SLIME]   = mu_shape_teardrop(0.65f, 0.95f, 24, 14);
    shapes[M_CRYSTAL] = mu_shape_crystal(0.45f, 1.6f, 6, 11u);
    shapes[M_CANOPY]  = mu_shape_canopy(7, 1.35f, 42u);
    mu_shape_taubin_smooth(&shapes[M_CANOPY], 3, 0.5f, -0.52f);
    shapes[M_TRUNK]   = mu_shape_rounded_cylinder(0.24f, 1.8f, 0.08f, 12, 2);
    shapes[M_ROCK]    = mu_shape_facet_rock(2, 0.9f, 77u, 10);

    ScObj objs[32];
    uint32_t n = 0;
    /* Meadow base + rolling hills */
    objs[n++] = (ScObj){ M_GROUND, {0,0,0}, {0,0,0}, {1,1,1}, {0.36f,0.82f,0.34f}, {0.20f,0.52f,0.38f}, MAT_SOLID, 0.1f, 0.6f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_HILL, {-4.2f,-0.2f,-3.0f}, {0,0,0}, {1.2f,0.55f,1.1f}, {0.42f,0.86f,0.36f}, {0.22f,0.55f,0.40f}, MAT_SOLID, 0.1f, 0.6f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_HILL, {4.5f,-0.3f,-2.5f}, {0,0,0}, {1.0f,0.48f,1.0f}, {0.34f,0.80f,0.40f}, {0.20f,0.50f,0.42f}, MAT_SOLID, 0.1f, 0.6f, 1.0f, 0,0, false };

    /* Bouncy glossy slimes! */
    const float slime_pos[6][3] = { {0.0f,0.0f,1.4f}, {-1.8f,0.0f,2.2f}, {2.0f,0.0f,1.6f}, {-0.8f,0.0f,-0.6f}, {1.3f,0.0f,-1.0f}, {3.1f,0.0f,0.2f} };
    const float slime_col[6][3] = { {1.0f,0.35f,0.62f}, {0.20f,0.82f,0.98f}, {1.0f,0.78f,0.16f}, {0.64f,0.42f,0.98f}, {0.30f,0.94f,0.55f}, {1.0f,0.48f,0.22f} };
    const float slime_in[6][3]  = { {1.0f,0.72f,0.88f}, {0.65f,0.98f,1.0f}, {1.0f,0.96f,0.60f}, {0.88f,0.72f,1.0f}, {0.72f,1.0f,0.82f}, {1.0f,0.82f,0.58f} };
    for (int i = 0; i < 6; ++i)
        objs[n++] = (ScObj){ M_SLIME, {slime_pos[i][0],slime_pos[i][1],slime_pos[i][2]}, {0,0.4f*(float)i,0}, {1.0f,0.9f,1.0f},
                             {slime_col[i][0],slime_col[i][1],slime_col[i][2]}, {slime_in[i][0],slime_in[i][1],slime_in[i][2]},
                             MAT_JELLY, 1.0f, 0.8f, 1.0f, 0.18f, (float)i * 1.1f, false };

    /* Glowing crystal clusters */
    const float cr_pos[4][3] = { {-3.6f,0.0f,1.2f}, {-4.2f,0.0f,1.8f}, {3.8f,0.0f,-1.6f}, {4.3f,0.0f,-1.1f} };
    for (int i = 0; i < 4; ++i)
        objs[n++] = (ScObj){ M_CRYSTAL, {cr_pos[i][0],cr_pos[i][1],cr_pos[i][2]}, {0.1f*(i-1),0.7f*i,0.12f}, {1.0f,0.9f+0.25f*(i%2),1.0f},
                             {0.25f,0.92f,1.0f}, {0.1f,0.3f,0.6f}, MAT_GLOW, 1.8f, 0.6f, 1.0f, 0,0, false };

    /* Cheerful trees */
    const float tr_pos[3][3] = { {-4.8f,0.6f,-3.4f}, {4.6f,0.5f,-2.8f}, {0.2f,0.0f,-4.8f} };
    for (int i = 0; i < 3; ++i)
    {
        objs[n++] = (ScObj){ M_TRUNK, {tr_pos[i][0],tr_pos[i][1],tr_pos[i][2]}, {0,0,0}, {1,1,1}, {0.58f,0.34f,0.22f}, {0.35f,0.20f,0.26f}, MAT_SOLID, 0.1f, 0.7f, 1.0f, 0,0, false };
        objs[n++] = (ScObj){ M_CANOPY, {tr_pos[i][0],tr_pos[i][1]+2.1f,tr_pos[i][2]}, {0,0.9f*i,0}, {1,1,1},
                             {0.28f,0.84f,0.44f}, {0.18f,0.52f,0.46f}, MAT_FOLIAGE, 0.2f, 0.6f, 1.0f, 0,0, false };
    }
    objs[n++] = (ScObj){ M_ROCK, {-2.5f,0.3f,-1.4f}, {0.2f,0.8f,0}, {0.9f,0.7f,0.9f}, {0.68f,0.66f,0.76f}, {0.42f,0.40f,0.58f}, MAT_SOLID, 0.1f, 0.7f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_ROCK, {2.9f,0.2f,2.6f}, {0,1.4f,0.1f}, {0.7f,0.6f,0.7f}, {0.68f,0.66f,0.76f}, {0.42f,0.40f,0.58f}, MAT_SOLID, 0.1f, 0.7f, 1.0f, 0,0, false };

    ShowcaseConfig cfg = {
        .title = "mu_lib: Stylized 3D Fantasy", .style_id = STYLE_FANTASY,
        .orbit_deg = 22.0f, .elev_deg = 18.0f, .distance = 15.5f, .target_y = 0.9f, .shadow_reach = 11.0f,
        .sun_dir = { 0.65f, 0.85f, 0.55f }, .sun_color = { 1.15f, 1.06f, 0.92f }, .sky_color = { 0.45f, 0.78f, 1.0f },
        .zenith = { 0.14f, 0.48f, 0.92f }, .mid_sky = { 0.45f, 0.80f, 0.98f }, .horizon = { 0.88f, 0.96f, 0.86f },
        .fog_color = { 0.78f, 0.92f, 0.98f }, .fog_density = 0.008f,
        .ink_color = { 0.18f, 0.14f, 0.24f, 0.35f }, .edge_thresh = { 1.0f, 0.10f, 0.40f, 0.20f },
        .grade = { 1.05f, 0.38f, 1.12f, 0.48f }, .paper_strength = 0.0f, .bloom_threshold = 0.95f,
        .dof = { 15.5f, 4.5f, 11.0f, 6.5f },
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
