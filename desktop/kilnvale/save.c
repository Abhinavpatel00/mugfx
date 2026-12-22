#define MU_SAVE_IMPLEMENTATION
#include "save.h"
#include "../../mu_lib/mu/mu_save.h"

static const uint16_t KV_META_VERSION = 2u;

/* Day-one migration rung example: v1 META (version, seed) -> v2 META (+ playtime_sec). */
static mu_save_status upgrade_meta_v1_to_v2(mu_save_reader *in, mu_save_writer *out, void *user) {
    (void)user;
    uint64_t seed = mu_save_read_u64(in);
    uint64_t tick = mu_save_read_u64(in);
    if (!mu_save_reader_ok(in)) return mu_save_reader_status(in);
    mu_save_u64(out, seed);
    mu_save_u64(out, tick);
    mu_save_f32(out, (float)tick * KV_FIXED_DT_SEC); /* derived playtime_sec */
    return mu_save_writer_status(out);
}

static const mu_save_upgrade KV_UPGRADES[1] = {
    { KV_CHUNK_META, 1u, upgrade_meta_v1_to_v2 }
};

uint32_t save_app_to_buf(const KvApp *app, uint8_t *buf, uint32_t cap_bytes) {
    MU_ASSERT(app != NULL && buf != NULL);
    mu_save_writer w;
    if (mu_save_writer_begin(&w, buf, cap_bytes, KV_SAVE_FORMAT_ID) != MU_SAVE_OK) return 0u;

    /* META (v2) */
    mu_save_chunk_begin(&w, KV_CHUNK_META, KV_META_VERSION);
    mu_save_u64(&w, app->seed);
    mu_save_u64(&w, app->tick_count);
    mu_save_f32(&w, app->playtime_sec);
    mu_save_chunk_end(&w);

    /* PLAYER */
    mu_save_chunk_begin(&w, KV_CHUNK_PLAYER, 1u);
    uint16_t pid = app->player_id;
    mu_save_f32(&w, app->bodies.px[pid]);
    mu_save_f32(&w, app->bodies.py[pid]);
    mu_save_f32(&w, app->bodies.pz[pid]);
    mu_save_u32(&w, app->bodies.traits[pid]);
    mu_save_u8(&w, app->digest_has_seed);
    mu_save_u8(&w, app->digest_seed_species);
    mu_save_f32(&w, app->digest_timer_sec);
    mu_save_chunk_end(&w);

    /* WORLD */
    mu_save_chunk_begin(&w, KV_CHUNK_WORLD, 1u);
    mu_save_u8(&w, app->world.village_tier);
    for (uint32_t z = 0; z < KV_ZONE_COUNT; ++z) {
        mu_save_f32(&w, app->world.zone_vitality[z]);
    }
    mu_save_u32(&w, app->world.plants.count);
    for (uint32_t i = 0; i < app->world.plants.count; ++i) {
        mu_save_u8(&w, app->world.plants.species[i]);
        mu_save_f32(&w, app->world.plants.px[i]);
        mu_save_f32(&w, app->world.plants.pz[i]);
        mu_save_f32(&w, app->world.plants.growth[i]);
        mu_save_u8(&w, app->world.plants.fruit_count[i]);
        mu_save_u8(&w, app->world.plants.seed_ready[i]);
    }
    mu_save_chunk_end(&w);

    /* NAMED CREATURES ONLY */
    mu_save_chunk_begin(&w, KV_CHUNK_NAMED, 1u);
    uint32_t named_n = 0u;
    for (uint32_t i = 0; i < app->creatures.count; ++i) {
        if (app->creatures.name_id[i] != 0u) named_n++;
    }
    mu_save_u32(&w, named_n);
    for (uint32_t i = 0; i < app->creatures.count; ++i) {
        if (app->creatures.name_id[i] == 0u) continue;
        mu_save_u16(&w, (uint16_t)i);
        mu_save_u16(&w, app->creatures.name_id[i]);
        mu_save_u8(&w, app->creatures.species[i]);
        mu_save_u8(&w, app->creatures.trust_state[i]);
        mu_save_u32(&w, app->creatures.memory_bits[i]);
    }
    mu_save_chunk_end(&w);

    /* QUEST */
    mu_save_chunk_begin(&w, KV_CHUNK_QUEST, 1u);
    mu_save_u8(&w, app->quest.state);
    mu_save_u8(&w, app->quest.fear_learned);
    mu_save_u8(&w, app->quest.gates_solved);
    mu_save_u8(&w, app->quest.travel_arrived);
    mu_save_u8(&w, app->quest.reward_applied);
    mu_save_chunk_end(&w);

    /* PEDIA */
    mu_save_chunk_begin(&w, KV_CHUNK_PEDIA, 1u);
    for (uint32_t s = 0; s < KV_FAMILY_COUNT; ++s) mu_save_u8(&w, app->pedia.species_bits[s]);
    for (uint32_t z = 0; z < KV_ZONE_COUNT; ++z)   mu_save_u8(&w, app->pedia.region_bits[z]);
    for (uint32_t n = 0; n < KV_PEDIA_NAMED_CAP; ++n) {
        mu_save_u8(&w, app->pedia.creature_bits[n]);
        mu_save_u16(&w, app->pedia.creature_memory_n[n]);
    }
    mu_save_u32(&w, app->pedia.total_discoveries);
    mu_save_chunk_end(&w);

    /* WEATHER */
    mu_save_chunk_begin(&w, KV_CHUNK_WEATHER, 1u);
    mu_save_u8(&w, app->world.weather.state);
    mu_save_u8(&w, app->world.weather.storm_armed);
    mu_save_f32(&w, app->world.weather.intensity);
    mu_save_f32(&w, app->world.weather.timer_sec);
    mu_save_f32(&w, app->mood.tod);
    mu_save_chunk_end(&w);

    return mu_save_writer_commit(&w);
}

bool load_app_from_buf(KvApp *app, const uint8_t *buf, uint32_t size_bytes) {
    MU_ASSERT(app != NULL && buf != NULL);
    mu_save_reader r;
    if (mu_save_open(&r, buf, size_bytes, KV_SAVE_FORMAT_ID) != MU_SAVE_OK) return false;

    /* META (with day-one upgrade chain) */
    if (mu_save_find(&r, KV_CHUNK_META) != MU_SAVE_OK) return false;
    uint8_t scratch_a[256], scratch_b[256];
    const uint8_t *meta_ptr = mu_save_chunk_payload(&r);
    uint32_t meta_len = r.chunk_size;
    uint16_t meta_ver = r.chunk_version;
    if (meta_ver < KV_META_VERSION) {
        const uint8_t *upgraded = NULL;
        uint32_t upgraded_len = 0u;
        uint16_t upgraded_ver = 0u;
        if (mu_save_upgrade_chain(KV_UPGRADES, 1u, KV_CHUNK_META, meta_ptr, meta_len,
                                  meta_ver, KV_META_VERSION,
                                  scratch_a, scratch_b, sizeof(scratch_a),
                                  &upgraded, &upgraded_len, &upgraded_ver, NULL) != MU_SAVE_OK) {
            return false;
        }
        mu_save_reader mr;
        if (mu_save_reader_over_payload(&mr, upgraded, upgraded_len) != MU_SAVE_OK) return false;
        app->seed = mu_save_read_u64(&mr);
        app->tick_count = mu_save_read_u64(&mr);
        app->playtime_sec = mu_save_read_f32(&mr);
        mu_save_skip_chunk(&r);
    } else {
        app->seed = mu_save_read_u64(&r);
        app->tick_count = mu_save_read_u64(&r);
        app->playtime_sec = mu_save_read_f32(&r);
    }

    if (mu_save_find(&r, KV_CHUNK_PLAYER) == MU_SAVE_OK) {
        uint16_t pid = app->player_id;
        app->bodies.px[pid] = mu_save_read_f32(&r);
        app->bodies.py[pid] = mu_save_read_f32(&r);
        app->bodies.pz[pid] = mu_save_read_f32(&r);
        app->bodies.traits[pid] = mu_save_read_u32(&r);
        app->digest_has_seed = mu_save_read_u8(&r);
        app->digest_seed_species = mu_save_read_u8(&r);
        app->digest_timer_sec = mu_save_read_f32(&r);
    }

    if (mu_save_find(&r, KV_CHUNK_WORLD) == MU_SAVE_OK) {
        app->world.village_tier = mu_save_read_u8(&r);
        for (uint32_t z = 0; z < KV_ZONE_COUNT; ++z) {
            world_set_zone_vitality(&app->world, (uint8_t)z, mu_save_read_f32(&r));
        }
        uint32_t pc = mu_save_read_u32(&r);
        if (pc > KV_PLANT_CAP) pc = KV_PLANT_CAP;
        app->world.plants.count = pc;
        for (uint32_t i = 0; i < pc; ++i) {
            app->world.plants.species[i]     = mu_save_read_u8(&r);
            app->world.plants.px[i]          = mu_save_read_f32(&r);
            app->world.plants.pz[i]          = mu_save_read_f32(&r);
            app->world.plants.growth[i]      = mu_save_read_f32(&r);
            app->world.plants.fruit_count[i] = mu_save_read_u8(&r);
            app->world.plants.seed_ready[i]  = mu_save_read_u8(&r);
        }
    }

    if (mu_save_find(&r, KV_CHUNK_NAMED) == MU_SAVE_OK) {
        uint32_t named_n = mu_save_read_u32(&r);
        for (uint32_t n = 0; n < named_n; ++n) {
            uint16_t idx = mu_save_read_u16(&r);
            uint16_t name_id = mu_save_read_u16(&r);
            uint8_t sp = mu_save_read_u8(&r);
            uint8_t ts = mu_save_read_u8(&r);
            uint32_t mem = mu_save_read_u32(&r);
            if (idx < app->creatures.count) {
                app->creatures.name_id[idx] = name_id;
                app->creatures.species[idx] = sp;
                app->creatures.trust_state[idx] = ts;
                app->creatures.memory_bits[idx] = mem;
            }
        }
    }

    if (mu_save_find(&r, KV_CHUNK_QUEST) == MU_SAVE_OK) {
        app->quest.state          = mu_save_read_u8(&r);
        app->quest.fear_learned   = mu_save_read_u8(&r);
        app->quest.gates_solved   = mu_save_read_u8(&r);
        app->quest.travel_arrived = mu_save_read_u8(&r);
        app->quest.reward_applied = mu_save_read_u8(&r);
    }

    if (mu_save_find(&r, KV_CHUNK_PEDIA) == MU_SAVE_OK) {
        for (uint32_t s = 0; s < KV_FAMILY_COUNT; ++s) app->pedia.species_bits[s] = mu_save_read_u8(&r);
        for (uint32_t z = 0; z < KV_ZONE_COUNT; ++z)   app->pedia.region_bits[z] = mu_save_read_u8(&r);
        for (uint32_t n = 0; n < KV_PEDIA_NAMED_CAP; ++n) {
            app->pedia.creature_bits[n] = mu_save_read_u8(&r);
            app->pedia.creature_memory_n[n] = mu_save_read_u16(&r);
        }
        app->pedia.total_discoveries = mu_save_read_u32(&r);
    }

    if (mu_save_find(&r, KV_CHUNK_WEATHER) == MU_SAVE_OK) {
        app->world.weather.state       = mu_save_read_u8(&r);
        app->world.weather.storm_armed = mu_save_read_u8(&r);
        app->world.weather.intensity   = mu_save_read_f32(&r);
        app->world.weather.timer_sec   = mu_save_read_f32(&r);
        app->mood.tod                  = mu_save_read_f32(&r);
    }
    return mu_save_reader_ok(&r);
}
