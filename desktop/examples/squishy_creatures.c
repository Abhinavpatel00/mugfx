/* squishy_creatures.c — Living Soft-Body Squishy Creatures (sub-stepped physics, squash/stretch/wobble, collisions & expressive faces). */
#include "showcase_app.h"

#define CREATURE_COUNT 9
#define PARTS_PER_CREATURE 8 /* body + 2 sclera + 2 pupils + 2 cheeks + mouth */

typedef struct SquishyBody {
    float x, y, z;
    float vx, vy, vz;
    float r;
    float sy, sy_v;
    float yaw;
    float hop_t;
    float blink_t;
    float blink_dur;
    float react_t;
    uint32_t obj_base;
} SquishyBody;

typedef struct SquishyWorld {
    SquishyBody b[CREATURE_COUNT];
    mu_pcg32 rng;
} SquishyWorld;

static float rngf(mu_pcg32 *r, float lo, float hi)
{
    return lo + ((float)mu_pcg32_next_u32(r) * (1.0f / 4294967296.0f)) * (hi - lo);
}

static void squishy_tick(float dt, float t_sec, ScObj *objs, uint32_t obj_count, void *user)
{
    SquishyWorld *w = (SquishyWorld *)user;
    (void)obj_count;
    const int SUBSTEPS = 4;
    float sdt = dt / (float)SUBSTEPS;
    const float ARENA_R = 4.9f;

    for (int i = 0; i < CREATURE_COUNT; ++i) {
        SquishyBody *c = &w->b[i];
        c->hop_t -= dt;
        if (c->hop_t <= 0.0f && c->y <= c->r + 0.05f) {
            c->hop_t = rngf(&w->rng, 0.9f, 2.3f);
            float ang = rngf(&w->rng, 0.0f, 6.28318f);
            float spd = rngf(&w->rng, 2.2f, 4.4f);
            /* Bias hops slightly toward arena center so creatures play together */
            c->vx += cosf(ang) * spd - c->x * 0.35f;
            c->vz += sinf(ang) * spd - c->z * 0.35f;
            c->vy = rngf(&w->rng, 4.8f, 7.6f);
            c->sy_v += 4.2f; /* energetic stretch on jump */
        }
        c->blink_t -= dt;
        if (c->blink_t <= -c->blink_dur) {
            c->blink_t = rngf(&w->rng, 1.8f, 4.6f);
            c->blink_dur = 0.14f;
        }
        if (c->react_t > 0.0f) c->react_t = fmaxf(0.0f, c->react_t - dt);
    }

    for (int step = 0; step < SUBSTEPS; ++step) {
        for (int i = 0; i < CREATURE_COUNT; ++i) {
            SquishyBody *c = &w->b[i];
            c->vy -= 16.0f * sdt;
            c->x += c->vx * sdt;
            c->y += c->vy * sdt;
            c->z += c->vz * sdt;

            /* Soft-body vertical spring-damper (underdamped jelly wobble) */
            float rest_sy = 1.0f + 0.03f * sinf(t_sec * 3.2f + (float)i * 1.1f);
            float stretch_vel = (c->vy > 0.5f) ? fminf(0.22f, c->vy * 0.025f) : 0.0f;
            float acc_sy = 210.0f * ((rest_sy + stretch_vel) - c->sy) - 8.5f * c->sy_v;
            c->sy_v += acc_sy * sdt;
            c->sy = MU_CLAMP(c->sy + c->sy_v * sdt, 0.52f, 1.48f);

            /* Floor bounce + natural squash */
            float floor_y = c->r * c->sy;
            if (c->y < floor_y) {
                c->y = floor_y;
                if (c->vy < -0.6f) {
                    float imp = -c->vy;
                    c->sy = MU_CLAMP(c->sy - imp * 0.045f, 0.54f, 1.2f);
                    c->sy_v -= imp * 1.35f;
                    c->vy = imp * 0.62f;
                    if (imp > 3.2f) c->react_t = fmaxf(c->react_t, 0.25f);
                } else {
                    c->vy = 0.0f;
                }
                c->vx *= (1.0f - 2.6f * sdt);
                c->vz *= (1.0f - 2.6f * sdt);
            }

            /* Circular studio arena containment */
            float hr = sqrtf(c->x * c->x + c->z * c->z);
            float max_hr = ARENA_R - c->r;
            if (hr > max_hr && hr > 1e-4f) {
                float nx = c->x / hr, nz = c->z / hr;
                c->x = nx * max_hr;
                c->z = nz * max_hr;
                float vn = c->vx * nx + c->vz * nz;
                if (vn > 0.0f) {
                    c->vx -= 1.75f * vn * nx;
                    c->vz -= 1.75f * vn * nz;
                    c->sy_v += vn * 0.9f;
                }
            }
        }

        /* Creature-to-creature soft-body elastic collisions */
        for (int i = 0; i < CREATURE_COUNT; ++i) {
            for (int j = i + 1; j < CREATURE_COUNT; ++j) {
                SquishyBody *a = &w->b[i];
                SquishyBody *b = &w->b[j];
                float dx = b->x - a->x, dy = b->y - a->y, dz = b->z - a->z;
                float d2 = dx * dx + dy * dy + dz * dz;
                float min_d = a->r + b->r;
                if (d2 < min_d * min_d && d2 > 1e-6f) {
                    float d = sqrtf(d2);
                    float nx = dx / d, ny = dy / d, nz = dz / d;
                    float pen = min_d - d;
                    float inv_m_a = 1.0f / (a->r * a->r * a->r);
                    float inv_m_b = 1.0f / (b->r * b->r * b->r);
                    float inv_sum = inv_m_a + inv_m_b;

                    /* Soft position separation */
                    a->x -= nx * pen * (inv_m_a / inv_sum) * 0.85f;
                    a->y -= ny * pen * (inv_m_a / inv_sum) * 0.85f;
                    a->z -= nz * pen * (inv_m_a / inv_sum) * 0.85f;
                    b->x += nx * pen * (inv_m_b / inv_sum) * 0.85f;
                    b->y += ny * pen * (inv_m_b / inv_sum) * 0.85f;
                    b->z += nz * pen * (inv_m_b / inv_sum) * 0.85f;

                    float rvx = b->vx - a->vx, rvy = b->vy - a->vy, rvz = b->vz - a->vz;
                    float vn = rvx * nx + rvy * ny + rvz * nz;
                    if (vn < 0.0f) {
                        float e = 0.82f;
                        float jimp = -(1.0f + e) * vn / inv_sum;
                        a->vx -= jimp * inv_m_a * nx;
                        a->vy -= jimp * inv_m_a * ny;
                        a->vz -= jimp * inv_m_a * nz;
                        b->vx += jimp * inv_m_b * nx;
                        b->vy += jimp * inv_m_b * ny;
                        b->vz += jimp * inv_m_b * nz;

                        /* Mutual jelly wobble on collision */
                        float sq = fminf(4.5f, -vn * 0.9f);
                        a->sy_v += (fabsf(ny) > 0.5f ? -sq : sq);
                        b->sy_v += (fabsf(ny) > 0.5f ? -sq : sq);
                        a->react_t = 0.35f;
                        b->react_t = 0.35f;
                    }
                }
            }
        }
    }

    /* Update ScObj transforms for each creature body + expressive eyes/cheeks/mouth */
    for (int i = 0; i < CREATURE_COUNT; ++i) {
        SquishyBody *c = &w->b[i];
        float hspd2 = c->vx * c->vx + c->vz * c->vz;
        if (hspd2 > 0.08f) {
            float target_yaw = atan2f(c->vx, c->vz);
            float diff = target_yaw - c->yaw;
            while (diff >  MU_PI) diff -= 2.0f * MU_PI;
            while (diff < -MU_PI) diff += 2.0f * MU_PI;
            c->yaw += diff * fminf(1.0f, dt * 8.0f);
        }
        float sy = c->sy;
        float sx = 1.0f / sqrtf(sy); /* volume-preserving horizontal squash/stretch */
        float tilt = MU_CLAMP(sqrtf(hspd2) * 0.045f, 0.0f, 0.22f);
        float cy = cosf(c->yaw), siny = sinf(c->yaw);

        uint32_t base = c->obj_base;
        /* 0: Jelly Body */
        objs[base + 0].pos[0] = c->x; objs[base + 0].pos[1] = c->y; objs[base + 0].pos[2] = c->z;
        objs[base + 0].rot[0] = tilt * cy; objs[base + 0].rot[1] = c->yaw; objs[base + 0].rot[2] = -tilt * siny;
        objs[base + 0].scale[0] = c->r * sx; objs[base + 0].scale[1] = c->r * sy; objs[base + 0].scale[2] = c->r * sx;

        /* Facial parts follow body squash/stretch & orientation */
        bool blinking = (c->blink_t < 0.0f);
        float eye_sy = blinking ? 0.14f : (c->react_t > 0.0f ? 1.22f : 1.0f);
        float mouth_sy = (c->react_t > 0.0f || c->vy > 2.0f) ? 1.45f : 0.65f;

        static const float face_local[7][3] = {
            { -0.30f,  0.14f, 0.88f }, /* sclera L */
            {  0.30f,  0.14f, 0.88f }, /* sclera R */
            { -0.30f,  0.15f, 0.94f }, /* pupil L */
            {  0.30f,  0.15f, 0.94f }, /* pupil R */
            { -0.46f, -0.06f, 0.84f }, /* cheek L */
            {  0.46f, -0.06f, 0.84f }, /* cheek R */
            {  0.00f, -0.14f, 0.92f }, /* mouth */
        };
        for (int p = 0; p < 7; ++p) {
            float lx = face_local[p][0] * c->r * sx;
            float ly = face_local[p][1] * c->r * sy;
            float lz = face_local[p][2] * c->r * sx;
            float wx = c->x + lx * cy + lz * siny;
            float wz = c->z - lx * siny + lz * cy;
            float wy = c->y + ly;
            ScObj *po = &objs[base + 1 + p];
            po->pos[0] = wx; po->pos[1] = wy; po->pos[2] = wz;
            po->rot[1] = c->yaw;
            float fsc = c->r * 0.95f;
            if (p < 4) {
                po->scale[0] = fsc;
                po->scale[1] = fsc * eye_sy * sy;
                po->scale[2] = fsc;
            } else if (p == 6) {
                po->scale[0] = fsc * (c->react_t > 0.0f ? 0.85f : 1.15f);
                po->scale[1] = fsc * mouth_sy * sy;
                po->scale[2] = fsc;
            } else {
                po->scale[0] = fsc; po->scale[1] = fsc * sy; po->scale[2] = fsc;
            }
        }
    }
}

int main(int argc, char **argv)
{
    enum { M_STAGE, M_RIM, M_BODY, M_SCLERA, M_PUPIL, M_CHEEK, M_MOUTH, M_COUNT };
    mu_shape shapes[M_COUNT];
    shapes[M_STAGE]  = mu_shape_rounded_cylinder(5.8f, 1.0f, 0.45f, 44, 5);
    mu_shape_translate(&shapes[M_STAGE], (mu_vec3){ 0.0f, -0.5f, 0.0f });
    shapes[M_RIM]    = mu_shape_torus(44, 16, 5.2f, 0.28f);
    shapes[M_BODY]   = mu_shape_sphere(28, 18, 1.0f);
    shapes[M_SCLERA] = mu_shape_sphere(14, 10, 0.16f);
    shapes[M_PUPIL]  = mu_shape_sphere(12, 8,  0.105f);
    shapes[M_CHEEK]  = mu_shape_sphere(12, 8,  0.12f);
    shapes[M_MOUTH]  = mu_shape_sphere(12, 8,  0.10f);

    ScObj objs[96];
    uint32_t n = 0;

    /* Cozy pastel studio stage + low containment rim */
    objs[n++] = (ScObj){ M_STAGE, {0,0,0}, {0,0,0}, {1,1,1},
        {0.96f,0.92f,0.88f}, {0.66f,0.60f,0.74f}, MAT_SOLID, 0.22f, 0.0f, 1.0f, 0,0, false };
    objs[n++] = (ScObj){ M_RIM, {0,0.12f,0}, {0,0,0}, {1,1,1},
        {0.88f,0.82f,0.94f}, {0.58f,0.52f,0.70f}, MAT_SOLID, 0.28f, 0.0f, 1.0f, 0,0, false };

    static const float colors[CREATURE_COUNT][6] = {
        { 1.00f, 0.46f, 0.58f,  0.72f, 0.20f, 0.36f }, /* Strawberry */
        { 0.42f, 0.92f, 0.72f,  0.16f, 0.56f, 0.46f }, /* Mint */
        { 0.46f, 0.80f, 1.00f,  0.18f, 0.46f, 0.78f }, /* Sky */
        { 1.00f, 0.84f, 0.36f,  0.78f, 0.52f, 0.14f }, /* Lemon */
        { 0.78f, 0.62f, 1.00f,  0.46f, 0.28f, 0.72f }, /* Lavender */
        { 1.00f, 0.66f, 0.46f,  0.74f, 0.36f, 0.24f }, /* Peach */
        { 0.98f, 0.54f, 0.84f,  0.66f, 0.24f, 0.56f }, /* Berry */
        { 0.98f, 0.94f, 0.82f,  0.74f, 0.64f, 0.54f }, /* Cream Mochi */
        { 0.36f, 0.88f, 0.88f,  0.14f, 0.50f, 0.62f }, /* Lagoon */
    };

    SquishyWorld world;
    mu_pcg32_init(&world.rng, 777u, 19u);

    for (int i = 0; i < CREATURE_COUNT; ++i) {
        SquishyBody *c = &world.b[i];
        float ang = ((float)i / (float)CREATURE_COUNT) * 6.28318f;
        float rad = (i == 0) ? 0.0f : 2.6f;
        c->r = (i == 0) ? 0.86f : rngf(&world.rng, 0.58f, 0.78f);
        c->x = cosf(ang) * rad;
        c->z = sinf(ang) * rad;
        c->y = c->r + 1.2f + (float)(i % 3) * 0.9f;
        c->vx = -sinf(ang) * 1.4f;
        c->vz =  cosf(ang) * 1.4f;
        c->vy = 0.0f;
        c->sy = 1.0f;
        c->sy_v = 0.0f;
        c->yaw = -ang;
        c->hop_t = rngf(&world.rng, 0.2f, 1.4f);
        c->blink_t = rngf(&world.rng, 0.5f, 3.0f);
        c->blink_dur = 0.14f;
        c->react_t = 0.0f;
        c->obj_base = n;

        const float *col = colors[i];
        /* Jelly body */
        objs[n++] = (ScObj){ M_BODY, {c->x, c->y, c->z}, {0,0,0}, {c->r, c->r, c->r},
            {col[0], col[1], col[2]}, {col[3], col[4], col[5]}, MAT_JELLY, 0.92f, 0.0f, 1.0f, 0,0, false };
        /* 2 Sclera + 2 Pupils + 2 Cheeks + 1 Mouth */
        for (int p = 0; p < 2; ++p)
            objs[n++] = (ScObj){ M_SCLERA, {0,0,0}, {0,0,0}, {1,1,1},
                {0.99f,0.99f,1.0f}, {0.82f,0.84f,0.92f}, MAT_SOLID, 0.6f, 0.0f, 1.0f, 0,0, false };
        for (int p = 0; p < 2; ++p)
            objs[n++] = (ScObj){ M_PUPIL, {0,0,0}, {0,0,0}, {1,1,1},
                {0.12f,0.10f,0.18f}, {0.06f,0.05f,0.10f}, MAT_SOLID, 0.9f, 0.0f, 1.0f, 0,0, false };
        for (int p = 0; p < 2; ++p)
            objs[n++] = (ScObj){ M_CHEEK, {0,0,0}, {0,0,0}, {1,1,1},
                {1.0f,0.58f,0.68f}, {0.84f,0.40f,0.52f}, MAT_SOLID, 0.2f, 0.0f, 1.0f, 0,0, false };
        objs[n++] = (ScObj){ M_MOUTH, {0,0,0}, {0,0,0}, {1,1,1},
            {0.42f,0.14f,0.22f}, {0.26f,0.08f,0.14f}, MAT_SOLID, 0.3f, 0.0f, 1.0f, 0,0, false };
    }

    squishy_tick(1.0f / 60.0f, 0.0f, objs, n, &world);

    ShowcaseConfig cfg = {
        .title = "mugfx: Living Soft-Body Squishy Creatures", .style_id = STYLE_FANTASY,
        .orbit_deg = 22.0f, .elev_deg = 22.0f, .distance = 11.5f, .target_y = 0.85f, .shadow_reach = 8.5f,
        .sun_dir = { 0.55f, 0.85f, 0.65f }, .sun_color = { 1.08f, 1.00f, 0.94f }, .sky_color = { 0.70f, 0.84f, 0.98f },
        .zenith = { 0.44f, 0.66f, 0.96f }, .mid_sky = { 0.78f, 0.86f, 0.98f }, .horizon = { 0.99f, 0.90f, 0.86f },
        .fog_color = { 0.92f, 0.88f, 0.94f }, .fog_density = 0.008f,
        .ink_color = { 0,0,0, 0.0f }, .edge_thresh = { 1, 0.1f, 0.4f, 0.2f },
        .grade = { 1.04f, 0.24f, 1.08f, 0.40f }, .paper_strength = 0.0f, .bloom_threshold = 1.0f,
        .dof = { 11.5f, 3.8f, 9.0f, 5.5f },
        .tick = squishy_tick, .tick_user = &world,
    };
    int r = showcase_run(argc, argv, &cfg, shapes, M_COUNT, objs, n);
    for (int i = 0; i < M_COUNT; ++i) mu_shape_free(&shapes[i]);
    return r;
}
