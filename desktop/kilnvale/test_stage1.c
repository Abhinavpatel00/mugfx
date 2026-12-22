#include "app.h"
#include "body.h"
#include "mood.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int failures = 0;

static void check_cond(int ok, const char *label) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", label);
        failures++;
    }
}

static void test_mood_and_antihaze(void) {
    KvMoodState ms;
    init_mood(&ms);
    for (int i = 0; i < 40; ++i) {
        float tod = (float)i / 40.0f;
        for (uint8_t w = 0; w < KV_WEATHER_COUNT; ++w) {
            KvMoodSample s;
            eval_mood_sample(&ms, tod, w, 1.0f, 0.7f, &s);
            check_cond(s.fog_start_m >= 16.0f, "mood fog_start >= 16 m");
            check_cond(s.fog_density <= 0.00401f, "mood fog_density <= 0.004");
            check_cond(s.bloom_threshold >= 1.50f, "mood bloom_threshold >= 1.5");
            check_cond(s.bloom_gain <= 0.1001f, "mood bloom_gain <= 0.10");
            check_cond(isfinite(s.sun_intensity) && s.sun_intensity > 0.0f, "mood sun_intensity valid");
        }
    }
    KvMoodSample sun, storm;
    eval_mood_sample(&ms, 0.25f, KV_WEATHER_SUN, 0.0f, 0.5f, &sun);
    eval_mood_sample(&ms, 0.25f, KV_WEATHER_STORM, 1.0f, 0.5f, &storm);
    check_cond(storm.rain_intensity > sun.rain_intensity + 0.8f, "storm raises rain intensity");
    check_cond(storm.wetness > sun.wetness + 0.8f, "storm raises wetness");
}

static void test_volume_and_recovery(void) {
    KvBodyPool pool;
    KvWorldColliders col;
    init_bodies(&pool);
    init_colliders(&col);
    float up[3] = { 0.0f, 1.0f, 0.0f };
    add_plane_collider(&col, up, 0.0f);

    float pos[3] = { 0.0f, 2.5f, 0.0f };
    uint16_t id = add_body(&pool, KV_FAMILY_BELLOWKIN, KV_TRAIT_NONE, pos, 0.55f);
    KvBodyControl ctrl;
    memset(&ctrl, 0, sizeof(ctrl));

    float max_det_err = 0.0f;
    for (int t = 0; t < 1000; ++t) {
        ctrl.wants_hop = (t % 120 == 40) ? 1u : 0u;
        ctrl.hop_impulse = 6.5f;
        ctrl.move_dir[0] = sinf((float)t * 0.07f);
        ctrl.move_dir[2] = cosf((float)t * 0.05f);
        step_bodies(&pool, &ctrl, &col, KV_FIXED_DT_SEC);
        float err = fabsf(body_det_d(&pool, id) - 1.0f);
        if (err > max_det_err) max_det_err = err;
    }
    check_cond(max_det_err < 0.03f, "det(D) stays within +-3% over 1000 ticks");

    /* 30% vertical squash recovery with non-growing energy. */
    float rest_pos[3] = { 0.0f, 5.0f, 0.0f };
    uint16_t id2 = add_body(&pool, KV_FAMILY_CLINKER, KV_TRAIT_NONE, rest_pos, 0.65f);
    pool.d_yy[id2] = 0.70f;
    float s = 1.0f / sqrtf(0.70f);
    pool.d_xx[id2] = s;
    pool.d_zz[id2] = s;
    float e0 = body_strain_energy(&pool, id2);
    float e_max = e0;
    for (int t = 0; t < 180; ++t) {
        step_bodies(&pool, NULL, &col, KV_FIXED_DT_SEC);
        float e = body_strain_energy(&pool, id2);
        if (e > e_max) e_max = e;
    }
    float e_end = body_strain_energy(&pool, id2);
    check_cond(e_max <= e0 * 1.05f, "squash energy does not grow");
    check_cond(e_end < e0 * 0.05f, "body recovers close to rest from 30% squash");
}

static void test_slope_roll_ceiling_and_gap(void) {
    /* 25-degree slope slides and rolls. */
    KvBodyPool pool;
    KvWorldColliders col;
    init_bodies(&pool);
    init_colliders(&col);
    float rad = 25.0f * (3.14159265f / 180.0f);
    float slope_n[3] = { sinf(rad), cosf(rad), 0.0f };
    add_plane_collider(&col, slope_n, 0.0f);
    float p0[3] = { 0.0f, 1.0f, 0.0f };
    uint16_t id = add_body(&pool, KV_FAMILY_CLINKER, KV_TRAIT_NONE, p0, 0.60f);
    for (int t = 0; t < 120; ++t) {
        step_bodies(&pool, NULL, &col, KV_FIXED_DT_SEC);
    }
    check_cond(pool.px[id] > 0.5f, "25 deg slope produces downhill slide");
    check_cond(fabsf(pool.wz[id]) > 0.2f, "25 deg slope produces rolling spin");

    /* Ceiling adhesion holds vs non-adhesive falls. */
    init_bodies(&pool);
    init_colliders(&col);
    float ceil_n[3] = { 0.0f, -1.0f, 0.0f };
    add_plane_collider(&col, ceil_n, -3.0f);
    float cp[3] = { 0.0f, 2.5f, 0.0f };
    uint16_t sticky = add_body(&pool, KV_FAMILY_DEWBELLE, KV_TRAIT_ADHESION, cp, 0.52f);
    uint16_t normal = add_body(&pool, KV_FAMILY_DEWBELLE, KV_TRAIT_NONE, cp, 0.52f);
    for (int t = 0; t < 90; ++t) {
        step_bodies(&pool, NULL, &col, KV_FIXED_DT_SEC);
    }
    check_cond(pool.py[sticky] > 2.2f, "adhesive body holds on ceiling");
    check_cond(pool.py[normal] < 0.0f, "non-adhesive body falls from ceiling");

    /* Squeeze gap compresses within max_strain, ejects if too narrow. */
    init_bodies(&pool);
    init_colliders(&col);
    float up[3] = { 0.0f, 1.0f, 0.0f };
    add_plane_collider(&col, up, 0.0f);
    KvGap fit_gap = { { 0.0f, 0.5f, 0.0f }, 1.0f, 1.5f, 0.75f };
    add_gap_collider(&col, &fit_gap);
    float gp[3] = { 0.0f, 0.5f, 0.0f };
    uint16_t sq = add_body(&pool, KV_FAMILY_BELLOWKIN, KV_TRAIT_NONE, gp, 0.55f);
    step_bodies(&pool, NULL, &col, KV_FIXED_DT_SEC);
    check_cond(pool.d_xx[sq] < 0.85f && fabsf(body_det_d(&pool, sq) - 1.0f) < 0.03f,
               "gap squeeze compresses X while conserving volume");

    init_colliders(&col);
    add_plane_collider(&col, up, 0.0f);
    KvGap tiny_gap = { { 0.0f, 0.5f, 0.0f }, 1.0f, 1.5f, 0.20f };
    add_gap_collider(&col, &tiny_gap);
    pool.pz[sq] = 0.2f;
    step_bodies(&pool, NULL, &col, KV_FIXED_DT_SEC);
    check_cond(fabsf(pool.pz[sq]) > 1.0f, "too-narrow gap ejects body");
}

static void test_accumulator_and_replay(void) {
    KvApp a, b;
    init_app(&a, 4242u);
    init_app(&b, 4242u);

    KvInputFrame in;
    memset(&in, 0, sizeof(in));
    in.move_xz[0] = 0.8f;
    in.move_xz[1] = -0.3f;
    in.override_weather = KV_WEATHER_RAIN;
    in.weather_intensity = 0.6f;
    in.vitality_override = 0.75f;

    uint32_t clamped = step_app(&a, &in, 0.5f);
    check_cond(clamped == KV_MAX_STEPS, "accumulator clamps large dt to 4 steps");
    check_cond(a.interp_alpha >= 0.0f && a.interp_alpha <= 1.0f, "interp alpha bounded");

    step_app(&b, &in, 0.5f);
    for (int f = 0; f < 120; ++f) {
        in.wants_hop = (f % 35 == 0) ? 1u : 0u;
        step_app(&a, &in, 0.017f);
        step_app(&b, &in, 0.017f);
    }
    check_cond(memcmp(&a, &b, sizeof(a)) == 0, "seeded replay is byte-identical");
}

int main(void) {
    test_mood_and_antihaze();
    test_volume_and_recovery();
    test_slope_roll_ceiling_and_gap();
    test_accumulator_and_replay();
    if (failures == 0) {
        printf("PASS: kilnvale stage1 tests (0 failures)\n");
        return 0;
    }
    fprintf(stderr, "FAIL: %d failure(s)\n", failures);
    return 1;
}
