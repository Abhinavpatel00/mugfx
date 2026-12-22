#include "app.h"
#include "../../mu_lib/mu/mu_math.h"
#include <math.h>
#include <string.h>

static const float KV_TOD_SPEED_PER_SEC = 1.0f / 360.0f;
static const float KV_PLAYER_HOP        = 6.8f;

void init_app(KvApp *app, uint64_t seed) {
    MU_ASSERT(app != NULL);
    memset(app, 0, sizeof(*app));
    app->seed = seed;
    mu_pcg32_init(&app->rng_world, seed, 1u);
    mu_pcg32_init(&app->rng_ai, seed, 2u);
    mu_pcg32_init(&app->rng_weather, seed, 3u);

    init_world(&app->world, &app->rng_world);
    init_mood(&app->mood);
    init_bodies(&app->bodies);
    init_colliders(&app->colliders);
    init_creatures(&app->creatures);
    init_pedia(&app->pedia);

    float floor_n[3] = { 0.0f, 1.0f, 0.0f };
    add_plane_collider(&app->colliders, floor_n, 0.0f);

    float start[3] = { 60.0f, 0.70f, 60.0f };
    app->player_id = add_body(&app->bodies, KV_FAMILY_DEWBELLE, KV_TRAIT_GLOW, start, 0.55f);

    /* One named starter family (3 members) for the MVP reunion chain. */
    uint16_t fam_ids[3];
    fam_ids[0] = add_creature(&app->creatures, KV_FAMILY_BELLOWKIN, 1u, 1u, 58.0f, 56.0f, &app->rng_ai);
    fam_ids[1] = add_creature(&app->creatures, KV_FAMILY_CLINKER,   2u, 1u, 62.0f, 52.0f, &app->rng_ai);
    fam_ids[2] = add_creature(&app->creatures, KV_FAMILY_SPOOLIT,   3u, 1u, 65.0f, 58.0f, &app->rng_ai);
    init_family_quest(&app->quest, 1u, fam_ids, 3u);
}

void app_eat_fruit(KvApp *app, uint8_t species, float drop_delay_sec) {
    MU_ASSERT(app != NULL);
    if (species >= KV_PLANT_SPECIES_COUNT) return;
    app->digest_has_seed = 1u;
    app->digest_seed_species = species;
    app->digest_timer_sec = mu_clamp(drop_delay_sec, 20.0f, 90.0f);
}

uint32_t step_app(KvApp *app, const KvInputFrame *input, float frame_dt_sec) {
    MU_ASSERT(app != NULL && input != NULL);
    float clamped = frame_dt_sec > 0.0f ? frame_dt_sec : 0.0f;
    app->accum_sec += clamped;

    uint32_t steps = 0u;
    while (app->accum_sec >= KV_FIXED_DT_SEC && steps < KV_MAX_STEPS) {
        KvBodyControl *pc = &app->controls[app->player_id];
        pc->move_dir[0] = input->move_xz[0];
        pc->move_dir[1] = 0.0f;
        pc->move_dir[2] = input->move_xz[1];
        pc->wants_hop   = (steps == 0u) ? input->wants_hop : 0u;
        pc->hop_impulse = KV_PLAYER_HOP;

        step_world(&app->world, &app->rng_weather, KV_FIXED_DT_SEC);

        /* Digest -> seed drop ecology loop (§3.5). */
        if (app->digest_has_seed) {
            app->digest_timer_sec -= KV_FIXED_DT_SEC;
            if (app->digest_timer_sec <= 0.0f) {
                world_plant_seed(&app->world, app->digest_seed_species,
                                 app->bodies.px[app->player_id],
                                 app->bodies.pz[app->player_id]);
                app->digest_has_seed = 0u;
                app->digest_timer_sec = 0.0f;
            }
        }

        uint8_t active_w = (input->override_weather < KV_WEATHER_COUNT)
                         ? input->override_weather : app->world.weather.state;
        float active_wi = (input->override_weather < KV_WEATHER_COUNT)
                        ? input->weather_intensity : app->world.weather.intensity;
        float vit = (input->vitality_override >= 0.0f)
                  ? input->vitality_override : world_mean_vitality(&app->world);

        step_mood(&app->mood, KV_FIXED_DT_SEC, KV_TOD_SPEED_PER_SEC, active_w, active_wi, vit);
        step_bodies(&app->bodies, app->controls, &app->colliders, KV_FIXED_DT_SEC);

        float ppos[3] = {
            app->bodies.px[app->player_id],
            app->bodies.py[app->player_id],
            app->bodies.pz[app->player_id]
        };
        KvTrustEvent events[8];
        uint32_t ne = step_creatures(&app->creatures, &app->world, ppos,
                                     input->player_threat != 0u, KV_FIXED_DT_SEC,
                                     &app->rng_ai, events, 8u);
        for (uint32_t i = 0; i < ne; ++i) {
            uint16_t cid = events[i].creature_id;
            pedia_observe_species(&app->pedia, app->creatures.species[cid], KV_SP_FACT_SEEN);
            if (app->creatures.name_id[cid] != 0u) {
                pedia_observe_creature(&app->pedia, app->creatures.name_id[cid], KV_CR_FACT_MET);
            }
        }

        uint8_t zone = world_zone_at(&app->world, ppos[0], ppos[2]);
        pedia_observe_region(&app->pedia, zone, KV_RG_FACT_ENTERED);
        step_family_quest(&app->quest, &app->creatures, &app->world);

        app->accum_sec -= KV_FIXED_DT_SEC;
        app->playtime_sec += KV_FIXED_DT_SEC;
        app->tick_count++;
        steps++;
    }
    if (steps == KV_MAX_STEPS && app->accum_sec >= KV_FIXED_DT_SEC) {
        app->accum_sec = fmodf(app->accum_sec, KV_FIXED_DT_SEC);
    }
    app->interp_alpha = mu_clamp(app->accum_sec / KV_FIXED_DT_SEC, 0.0f, 1.0f);
    return steps;
}

void app_interp_pos(const KvApp *app, uint16_t body_id, float out_pos[3]) {
    MU_ASSERT(app != NULL && out_pos != NULL && body_id < app->bodies.count);
    float a = app->interp_alpha;
    out_pos[0] = mu_lerp(app->bodies.prev_px[body_id], app->bodies.px[body_id], a);
    out_pos[1] = mu_lerp(app->bodies.prev_py[body_id], app->bodies.py[body_id], a);
    out_pos[2] = mu_lerp(app->bodies.prev_pz[body_id], app->bodies.pz[body_id], a);
}
