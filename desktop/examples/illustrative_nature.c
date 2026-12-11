/* illustrative_nature.c — Illustrative Nature (Alba: A Wildlife Adventure). */
#include "showcase_app.h"

int main(int argc, char **argv)
{
    enum { M_SEA, M_CLIFF, M_ROCK, M_TRUNK, M_PINE, M_TOWER, M_ROOF, M_COUNT };
    mu_shape shapes[M_COUNT];
    shapes[M_SEA]   = mu_shape_disk(26.0f, 48, 8);
    shapes[M_CLIFF] = mu_shape_rounded_cylinder(5.8f, 2.2f, 0.55f, 28, 4);
    mu_shape_translate(&shapes[M_CLIFF], (mu_vec3){ 0, -1.6f, 0 });
    shapes[M_ROCK]  = mu_shape_facet_rock(2, 1.2f, 303u, 11);
    shapes[M_TRUNK] = mu_shape_cylinder(10, 2, 0.18f, 2.8f);
    shapes[M_PINE]  = mu_shape_canopy(6, 1.45f, 55u);
    mu_shape_scale(&shapes[M_PINE], (mu_vec3){ 1.2f, 0.55f, 1.2f });
    shapes[M_TOWER] = mu_shape_rounded_cylinder(0.85f, 3.6f, 0.12f, 20, 3);
    shapes[M_ROOF]  = mu_shape_cone(20, 2, 1.05f, 0.9f);

    ScObj objs[28];
    uint32_t n = 0;
    /* Turquoise Mediterranean sea + sunny limestone cove */
    objs[n++] = (ScObj){ M_SEA, {0,-0.45f,0}, {0,0,0}, {1,1,1}, {0.14f,0.78f,0.82f}, {0.04f,0.32f,0.58f}, MAT_WATER, 0.9f, 0.0f, 1.0f, 0,0, true };
    objs[n++] = (ScObj){ M_CLIFF, {0,0,0}, {0,0,0}, {1.0f,1.0f,0.85f}, {0.56f,0.78f,0.38f}, {0.36f,0.54f,0.36f}, MAT_SOLID, 0.1f, 0.45f, 1.0f, 0,0, false };

    /* Coastal limestone boulders */
    const float rk[5][4] = { {-4.4f,-0.1f,2.6f,1.1f}, {4.2f,-0.2f,2.8f,1.3f}, {5.4f,-0.3f,-1.5f,1.0f}, {-5.2f,-0.3f,-1.2f,1.2f}, {1.6f,0.5f,4.1f,0.65f} };
    for (int i = 0; i < 5; ++i)
        objs[n++] = (ScObj){ M_ROCK, {rk[i][0],rk[i][1],rk[i][2]}, {0.1f*i,0.8f*i,0}, {rk[i][3],rk[i][3]*0.75f,rk[i][3]},
                             {0.92f,0.86f,0.76f}, {0.55f,0.56f,0.64f}, MAT_SOLID, 0.1f, 0.55f, 1.0f, 0,0, false };

    /* Whitewashed lookout / lighthouse */
    objs[n++] = (ScObj){ M_TOWER, {1.8f,0.55f,-1.4f}, {0,0,0}, {1,1,1}, {0.98f,0.96f,0.92f}, {0.62f,0.66f,0.78f}, MAT_SOLID, 0.1f, 0.55f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_ROOF, {1.8f,4.15f,-1.4f}, {0,0,0}, {1,1,1}, {0.92f,0.38f,0.26f}, {0.52f,0.24f,0.32f}, MAT_SOLID, 0.2f, 0.55f, 1.0f, 0,0, false };

    /* Mediterranean umbrella pines */
    const float tr[4][3] = { {-2.6f,0.5f,-1.6f}, {-3.8f,0.4f,0.5f}, {3.4f,0.4f,0.6f}, {-0.6f,0.5f,-3.0f} };
    for (int i = 0; i < 4; ++i)
    {
        objs[n++] = (ScObj){ M_TRUNK, {tr[i][0],tr[i][1],tr[i][2]}, {0,0,0.05f*(i-1)}, {1,1,1}, {0.60f,0.42f,0.28f}, {0.36f,0.26f,0.24f}, MAT_SOLID, 0.05f, 0.5f, 1.0f, 0,0, false };
        objs[n++] = (ScObj){ M_PINE, {tr[i][0],tr[i][1]+2.7f,tr[i][2]}, {0,1.2f*i,0}, {1,1,1}, {0.26f,0.68f,0.34f}, {0.22f,0.44f,0.42f}, MAT_FOLIAGE, 0.1f, 0.45f, 1.0f, 0,0, false };
    }

    ShowcaseConfig cfg = {
        .title = "mu_lib: Illustrative Nature", .style_id = STYLE_NATURE,
        .orbit_deg = -18.0f, .elev_deg = 22.0f, .distance = 16.5f, .target_y = 1.4f, .shadow_reach = 12.0f,
        .sun_dir = { 0.7f, 0.9f, 0.4f }, .sun_color = { 1.15f, 1.08f, 0.92f }, .sky_color = { 0.45f, 0.78f, 0.98f },
        .zenith = { 0.16f, 0.52f, 0.92f }, .mid_sky = { 0.48f, 0.80f, 0.98f }, .horizon = { 0.88f, 0.95f, 0.96f },
        .fog_color = { 0.78f, 0.92f, 0.98f }, .fog_density = 0.010f,
        .ink_color = { 0.18f, 0.22f, 0.26f, 0.28f }, .edge_thresh = { 1.0f, 0.10f, 0.42f, 0.22f },
        .grade = { 1.02f, 0.24f, 1.06f, 0.48f }, .paper_strength = 0.02f, .bloom_threshold = 1.05f,
        .dof = { 16.5f, 6.0f, 14.0f, 6.0f },
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
