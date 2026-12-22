#include "app.h"
#include "pedia.h"
#include "quest.h"
#include "save.h"
#include "slime.h"
#include "tools/shot_stats.h"
#include "world.h"
#include "../../mu_lib/mu/mu_save.h"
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

static void test_world_and_seed_loop(void) {
    KvApp app;
    init_app(&app, 1001u);
    float h0 = world_sample_height(&app.world, 60.0f, 60.0f);
    float n[3];
    world_sample_normal(&app.world, 60.0f, 60.0f, n);
    check_cond(isfinite(h0), "heightfield finite");
    check_cond(fabsf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2] - 1.0f) < 1e-3f, "heightfield normal unit");

    /* Natural weather transitions never enter STORM. */
    mu_pcg32 rng;
    mu_pcg32_init(&rng, 77u, 9u);
    int saw_storm = 0;
    for (int i = 0; i < 400; ++i) {
        step_world(&app.world, &rng, 60.0f);
        if (app.world.weather.state == KV_WEATHER_STORM) saw_storm = 1;
    }
    check_cond(!saw_storm, "natural weather clock excludes scripted STORM");

    /* Digest -> seed drop plants a new plant slot. */
    uint32_t before = app.world.plants.count;
    app_eat_fruit(&app, KV_PLANT_BERRY, 25.0f);
    app.bodies.px[app.player_id] = 50.0f;
    app.bodies.pz[app.player_id] = 50.0f;
    KvInputFrame in;
    memset(&in, 0, sizeof(in));
    in.override_weather = 0xFFu;
    in.vitality_override = -1.0f;
    for (int f = 0; f < 1600; ++f) {
        step_app(&app, &in, KV_FIXED_DT_SEC);
    }
    check_cond(app.world.plants.count == before + 1u || app.world.cell_plant_count[world_cell_index(50.0f, 50.0f)] >= KV_MAX_PLANTS_CELL,
               "seed drop loop plants new flora (respecting cell cap)");
}

static void test_crowd_soak_60_for_10_min(void) {
    KvWorld w;
    mu_pcg32 rng_w, rng_ai;
    mu_pcg32_init(&rng_w, 99u, 1u);
    mu_pcg32_init(&rng_ai, 99u, 2u);
    init_world(&w, &rng_w);

    KvCreaturePool pool;
    init_creatures(&pool);
    for (uint32_t i = 0; i < 60u; ++i) {
        float x = 15.0f + (float)(i % 10u) * 8.0f;
        float z = 15.0f + (float)(i / 10u) * 14.0f;
        add_creature(&pool, (uint8_t)(i % KV_FAMILY_COUNT), 0u, 1u, x, z, &rng_ai);
    }
    check_cond(num_creatures(&pool) == 60u, "60 creatures spawned");

    float player[3] = { 55.0f, 0.0f, 55.0f };
    KvTrustEvent ev[8];
    /* 10 sim-minutes = 600 s = 36,000 ticks at 60 Hz. */
    for (int t = 0; t < 36000; ++t) {
        step_creatures(&pool, &w, player, false, KV_FIXED_DT_SEC, &rng_ai, ev, 8u);
    }
    int all_finite = 1;
    for (uint32_t i = 0; i < pool.count; ++i) {
        if (!isfinite(pool.px[i]) || !isfinite(pool.py[i]) || !isfinite(pool.pz[i])) all_finite = 0;
        if (pool.px[i] < 0.0f || pool.px[i] > KV_WORLD_SIZE_M) all_finite = 0;
    }
    check_cond(all_finite, "60 creatures stable & in-bounds after 10 sim-minutes");
    check_cond(pool.near_count <= KV_NEAR_LIMIT, "near tier capped at 24");
    check_cond(pool.mid_count <= KV_MID_LIMIT, "mid tier capped at 80");
}

static void test_trust_quest_and_pedia(void) {
    KvWorld w;
    mu_pcg32 rw, ra;
    mu_pcg32_init(&rw, 5u, 1u);
    mu_pcg32_init(&ra, 5u, 2u);
    init_world(&w, &rw);

    KvCreaturePool c;
    init_creatures(&c);
    uint16_t fam[2];
    fam[0] = add_creature(&c, KV_FAMILY_BELLOWKIN, 1u, 1u, 60.0f, 60.0f, &ra);
    fam[1] = add_creature(&c, KV_FAMILY_CLINKER,   2u, 1u, 60.5f, 60.0f, &ra);
    KvFamilyQuest q;
    init_family_quest(&q, 1u, fam, 2u);

    float p[3] = { 60.0f, 0.0f, 60.5f };
    KvTrustEvent ev[4];
    /* UNKNOWN -> AWARE (3 s calm near player) */
    for (int t = 0; t < 200; ++t) step_creatures(&c, &w, p, false, KV_FIXED_DT_SEC, &ra, ev, 4u);
    check_cond(c.trust_state[fam[0]] == KV_TRUST_AWARE, "trust UNKNOWN -> AWARE");
    step_family_quest(&q, &c, &w);
    check_cond(q.state == KV_REUNION_TRUST, "quest FIND -> TRUST");

    /* AWARE -> FAMILIAR (2 preferred food drops) -> TRUSTING (3 preferred actions) */
    for (int m = 0; m < 2; ++m) {
        creature_notify_food_drop(&c, fam[m], c.preferred_food[fam[m]]);
        creature_notify_food_drop(&c, fam[m], c.preferred_food[fam[m]]);
        step_creatures(&c, &w, p, false, KV_FIXED_DT_SEC, &ra, ev, 4u);
        creature_notify_preferred_action(&c, fam[m]);
        creature_notify_preferred_action(&c, fam[m]);
        creature_notify_preferred_action(&c, fam[m]);
        step_creatures(&c, &w, p, false, KV_FIXED_DT_SEC, &ra, ev, 4u);
    }
    check_cond(c.trust_state[fam[0]] == KV_TRUST_TRUSTING, "trust FAMILIAR -> TRUSTING");
    step_family_quest(&q, &c, &w);
    check_cond(q.state == KV_REUNION_LEARN_FEAR, "quest TRUST -> LEARN_FEAR");

    /* World gates reject wrong trait, accept matching traits. */
    check_cond(!quest_solve_gate(&q, KV_GATE_FIRE, KV_TRAIT_GLOW), "fire gate rejects GLOW trait");
    check_cond(quest_solve_gate(&q, KV_GATE_BRIDGE, KV_TRAIT_HARDEN), "bridge gate accepts HARDEN");
    check_cond(quest_solve_gate(&q, KV_GATE_FIRE, KV_TRAIT_WATER), "fire gate accepts WATER");
    check_cond(quest_solve_gate(&q, KV_GATE_DARK_CAVE, KV_TRAIT_GLOW), "cave gate accepts GLOW");
    quest_learn_fear(&q);
    step_family_quest(&q, &c, &w);
    step_family_quest(&q, &c, &w);
    check_cond(q.state == KV_REUNION_TRAVEL, "quest SOLVE -> TRAVEL");
    quest_set_travel_arrived(&q, true);
    step_family_quest(&q, &c, &w);
    step_family_quest(&q, &c, &w);
    check_cond(q.state == KV_REUNION_COMPLETE, "quest TRAVEL -> COMPLETE");
    check_cond(w.village_tier == 2u, "reunion upgrades village to tier 2");

    /* Absence decay never drops below AWARE. */
    c.trust_state[fam[0]] = KV_TRUST_FAMILIAR;
    float far_p[3] = { 0.0f, 0.0f, 0.0f };
    for (int i = 0; i < 3; ++i) {
        c.absence_sec[fam[0]] = 601.0f;
        step_creatures(&c, &w, far_p, false, KV_FIXED_DT_SEC, &ra, ev, 4u);
    }
    check_cond(c.trust_state[fam[0]] == KV_TRUST_AWARE, "absence decay floors at AWARE");

    /* Pedia deduplicates observations. */
    KvPedia ped;
    init_pedia(&ped);
    pedia_observe_species(&ped, KV_FAMILY_BELLOWKIN, KV_SP_FACT_SEEN);
    pedia_observe_species(&ped, KV_FAMILY_BELLOWKIN, KV_SP_FACT_SEEN);
    pedia_observe_region(&ped, KV_ZONE_GROVE, KV_RG_FACT_ENTERED);
    check_cond(num_pedia_discoveries(&ped) == 2u, "pedia counts unique discoveries");
}

static void test_save_roundtrip_crc_and_upgrade(void) {
    KvApp src, dst;
    init_app(&src, 7777u);
    init_app(&dst, 1234u);

    src.playtime_sec = 42.5f;
    src.bodies.traits[src.player_id] |= KV_TRAIT_WATER;
    src.creatures.trust_state[0] = KV_TRUST_FRIEND;
    src.creatures.memory_bits[0] = KV_MEM_FED_HAND | KV_MEM_WAS_FED;
    src.quest.state = KV_REUNION_SOLVE;
    src.quest.gates_solved = (1u << KV_GATE_BRIDGE);
    pedia_observe_species(&src.pedia, KV_FAMILY_CLINKER, KV_SP_FACT_ATE);
    world_set_zone_vitality(&src.world, KV_ZONE_GROVE, 0.88f);
    src.world.village_tier = 2u;

    uint8_t buf[KV_SAVE_BUF_CAP];
    uint32_t sz = save_app_to_buf(&src, buf, sizeof(buf));
    check_cond(sz > 0u, "save wrote non-empty buffer");
    check_cond(load_app_from_buf(&dst, buf, sz), "load succeeded on valid buffer");
    check_cond(dst.seed == 7777u, "save restored seed");
    check_cond(dst.creatures.trust_state[0] == KV_TRUST_FRIEND, "save restored named creature trust");
    check_cond(dst.creatures.memory_bits[0] == (KV_MEM_FED_HAND | KV_MEM_WAS_FED), "save restored memory bits");
    check_cond(dst.quest.state == KV_REUNION_SOLVE && dst.quest.gates_solved == 1u, "save restored quest");
    check_cond(dst.pedia.species_bits[KV_FAMILY_CLINKER] == KV_SP_FACT_ATE, "save restored pedia");
    check_cond(dst.world.village_tier == 2u, "save restored village tier");
    check_cond(fabsf(dst.world.zone_vitality[KV_ZONE_GROVE] - 0.88f) < 1e-4f, "save restored zone vitality");

    /* CRC corruption must be rejected. */
    buf[sz / 2u] ^= 0x5Au;
    check_cond(!load_app_from_buf(&dst, buf, sz), "save rejects corrupted CRC byte");

    /* v1 META chunk migration test (no playtime_sec field -> upgraded to v2). */
    mu_save_writer vw;
    check_cond(mu_save_writer_begin(&vw, buf, sizeof(buf), KV_SAVE_FORMAT_ID) == MU_SAVE_OK, "v1 writer begin");
    mu_save_chunk_begin(&vw, KV_CHUNK_META, 1u);
    mu_save_u64(&vw, 5555u);
    mu_save_u64(&vw, 600u);
    mu_save_chunk_end(&vw);
    uint32_t vsz = mu_save_writer_commit(&vw);
    check_cond(load_app_from_buf(&dst, buf, vsz), "v1 -> v2 META upgrade succeeded");
    check_cond(dst.seed == 5555u && fabsf(dst.playtime_sec - 10.0f) < 0.01f, "v1 -> v2 derived playtime_sec=10s");
}

static void test_shot_stats_gate(void) {
    enum { W = 32, H = 32 };
    uint8_t good[W * H * 4];
    uint8_t hazy[W * H * 4];
    float fog[3] = { 0.28f, 0.34f, 0.46f };

    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            uint32_t o = (y * W + x) * 4u;
            /* Good hero shot: dark wet ground + crisp bright slime blob in center. */
            int in_blob = (x >= 10 && x < 22 && y >= 10 && y < 22);
            good[o + 0] = in_blob ? 60u : 18u;
            good[o + 1] = in_blob ? 235u : 22u;
            good[o + 2] = in_blob ? 190u : 28u;
            good[o + 3] = 255u;

            /* Hazy rejected shot: washed-out pastel near fog color. */
            hazy[o + 0] = 74u;
            hazy[o + 1] = 88u;
            hazy[o + 2] = 118u;
            hazy[o + 3] = 255u;
        }
    }

    KvShotStats st_good, st_hazy;
    compute_shot_stats_rgba8(good, W, H, fog, 0.01f, &st_good);
    compute_shot_stats_rgba8(hazy, W, H, fog, 0.01f, &st_hazy);
    check_cond(st_good.pass_all == 1, "shot_stats accepts crisp dark-ground/luminous-slime shot");
    check_cond(st_hazy.pass_all == 0 && !st_hazy.pass_fog && !st_hazy.pass_darks,
               "shot_stats rejects foggy washed-out shot");
}

int main(void) {
    test_world_and_seed_loop();
    test_crowd_soak_60_for_10_min();
    test_trust_quest_and_pedia();
    test_save_roundtrip_crc_and_upgrade();
    test_shot_stats_gate();
    if (failures == 0) {
        printf("PASS: kilnvale sim tests (0 failures)\n");
        return 0;
    }
    fprintf(stderr, "FAIL: %d failure(s)\n", failures);
    return 1;
}
