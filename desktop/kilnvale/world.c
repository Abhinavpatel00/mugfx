#include "world.h"
#include "../../mu_lib/mu/mu_math.h"
#include <math.h>
#include <string.h>

static const float   KV_FRUIT_GROW_RATE = 0.045f;
static const uint8_t KV_MAX_FRUIT       = 3u;
static const float   KV_MIN_WEATHER_SEC = 45.0f;
static const float   KV_MAX_WEATHER_SEC = 110.0f;

static float rng_f01(mu_pcg32 *rng) {
    return (float)(mu_pcg32_next_u32(rng) >> 8) * (1.0f / 16777216.0f);
}

static uint8_t pick_natural_weather(mu_pcg32 *rng) {
    /* Weighted table excluding STORM (reserved for scripted story beats). */
    float r = rng_f01(rng);
    if (r < 0.34f) return KV_WEATHER_SUN;
    if (r < 0.56f) return KV_WEATHER_CLOUD;
    if (r < 0.78f) return KV_WEATHER_RAIN;
    if (r < 0.90f) return KV_WEATHER_FOG;
    return KV_WEATHER_WIND;
}

static float authored_height(float x, float z) {
    float cx = x - 60.0f;
    float cz = z - 60.0f;
    float r2 = cx * cx + cz * cz;
    /* Gently terraced valley bowl with a winding shallow stream bed along x ~ 60 + 10*sin(z*0.05). */
    float bowl   = r2 * 0.0014f;
    float terrace = 0.65f * sinf(x * 0.06f) * cosf(z * 0.05f);
    float stream_x = 60.0f + 10.0f * sinf(z * 0.055f);
    float sd = fabsf(x - stream_x);
    float channel = -1.2f * expf(-(sd * sd) / 18.0f);
    float ridge = (z < 24.0f) ? (24.0f - z) * 0.22f : 0.0f;
    return bowl + terrace + channel + ridge;
}

void init_world(KvWorld *w, mu_pcg32 *rng) {
    MU_ASSERT(w != NULL && rng != NULL);
    memset(w, 0, sizeof(*w));
    w->stream_y = -0.35f;
    w->village_tier = 1u;

    for (uint32_t j = 0; j < KV_HEIGHT_RES; ++j) {
        float z = ((float)j / (float)(KV_HEIGHT_RES - 1u)) * KV_WORLD_SIZE_M;
        for (uint32_t i = 0; i < KV_HEIGHT_RES; ++i) {
            float x = ((float)i / (float)(KV_HEIGHT_RES - 1u)) * KV_WORLD_SIZE_M;
            w->height[j * KV_HEIGHT_RES + i] = authored_height(x, z);
        }
    }

    w->zone_vitality[KV_ZONE_VILLAGE] = 0.25f;
    w->zone_vitality[KV_ZONE_GROVE]   = 0.45f;
    w->zone_vitality[KV_ZONE_RUIN]    = 0.15f;

    for (uint32_t cy = 0; cy < KV_CELL_GRID; ++cy) {
        for (uint32_t cx = 0; cx < KV_CELL_GRID; ++cx) {
            uint32_t idx = cy * KV_CELL_GRID + cx;
            uint8_t zone = KV_ZONE_VILLAGE;
            if (cx < 12u) zone = KV_ZONE_GROVE;
            else if (cy < 11u) zone = KV_ZONE_RUIN;
            w->cell_zone[idx] = zone;
            w->cell_vitality[idx] = w->zone_vitality[zone];
        }
    }

    w->weather.state = KV_WEATHER_RAIN;
    w->weather.intensity = 0.65f;
    w->weather.timer_sec = 60.0f;

    /* Initial starter flora scatter (deterministic from rng). */
    for (uint32_t i = 0; i < 18u; ++i) {
        float x = 18.0f + rng_f01(rng) * 84.0f;
        float z = 18.0f + rng_f01(rng) * 84.0f;
        uint8_t sp = (uint8_t)(mu_pcg32_next_u32(rng) % KV_PLANT_SPECIES_COUNT);
        world_plant_seed(w, sp, x, z);
        if (w->plants.count > 0u) {
            uint32_t pid = w->plants.count - 1u;
            w->plants.growth[pid] = 0.6f + rng_f01(rng) * 0.4f;
            w->plants.fruit_count[pid] = (uint8_t)(1u + (mu_pcg32_next_u32(rng) % KV_MAX_FRUIT));
            w->plants.seed_ready[pid] = (w->plants.growth[pid] >= 0.9f) ? 1u : 0u;
        }
    }
}

float world_sample_height(const KvWorld *w, float x, float z) {
    MU_ASSERT(w != NULL);
    float fx = mu_clamp(x / KV_WORLD_SIZE_M, 0.0f, 1.0f) * (float)(KV_HEIGHT_RES - 1u);
    float fz = mu_clamp(z / KV_WORLD_SIZE_M, 0.0f, 1.0f) * (float)(KV_HEIGHT_RES - 1u);
    uint32_t ix = (uint32_t)fx;
    uint32_t iz = (uint32_t)fz;
    if (ix >= KV_HEIGHT_RES - 1u) ix = KV_HEIGHT_RES - 2u;
    if (iz >= KV_HEIGHT_RES - 1u) iz = KV_HEIGHT_RES - 2u;
    float tx = fx - (float)ix;
    float tz = fz - (float)iz;

    float h00 = w->height[iz * KV_HEIGHT_RES + ix];
    float h10 = w->height[iz * KV_HEIGHT_RES + ix + 1u];
    float h01 = w->height[(iz + 1u) * KV_HEIGHT_RES + ix];
    float h11 = w->height[(iz + 1u) * KV_HEIGHT_RES + ix + 1u];
    return mu_lerp(mu_lerp(h00, h10, tx), mu_lerp(h01, h11, tx), tz);
}

void world_sample_normal(const KvWorld *w, float x, float z, float out_n[3]) {
    MU_ASSERT(w != NULL && out_n != NULL);
    float e = 0.5f;
    float hx = world_sample_height(w, x + e, z) - world_sample_height(w, x - e, z);
    float hz = world_sample_height(w, x, z + e) - world_sample_height(w, x, z - e);
    float n[3] = { -hx, 2.0f * e, -hz };
    mu_vec3_normalize(out_n, n);
}

uint32_t world_cell_index(float x, float z) {
    int cx = (int)(x / KV_CELL_SIZE_M);
    int cz = (int)(z / KV_CELL_SIZE_M);
    if (cx < 0) cx = 0;
    if (cz < 0) cz = 0;
    if (cx >= (int)KV_CELL_GRID) cx = (int)KV_CELL_GRID - 1;
    if (cz >= (int)KV_CELL_GRID) cz = (int)KV_CELL_GRID - 1;
    return (uint32_t)cz * KV_CELL_GRID + (uint32_t)cx;
}

uint8_t world_zone_at(const KvWorld *w, float x, float z) {
    MU_ASSERT(w != NULL);
    return w->cell_zone[world_cell_index(x, z)];
}

float world_mean_vitality(const KvWorld *w) {
    MU_ASSERT(w != NULL);
    return (w->zone_vitality[0] + w->zone_vitality[1] + w->zone_vitality[2]) * (1.0f / 3.0f);
}

void world_set_zone_vitality(KvWorld *w, uint8_t zone, float vitality) {
    MU_ASSERT(w != NULL && zone < KV_ZONE_COUNT);
    float v = mu_clamp(vitality, 0.0f, 1.0f);
    w->zone_vitality[zone] = v;
    for (uint32_t i = 0; i < KV_CELL_COUNT; ++i) {
        if (w->cell_zone[i] == zone) w->cell_vitality[i] = v;
    }
}

bool world_plant_seed(KvWorld *w, uint8_t species, float x, float z) {
    MU_ASSERT(w != NULL);
    if (w->plants.count >= KV_PLANT_CAP || species >= KV_PLANT_SPECIES_COUNT) return false;
    uint32_t cell = world_cell_index(x, z);
    if (w->cell_plant_count[cell] >= KV_MAX_PLANTS_CELL) return false;

    uint32_t id = w->plants.count++;
    w->plants.px[id] = mu_clamp(x, 1.0f, KV_WORLD_SIZE_M - 1.0f);
    w->plants.pz[id] = mu_clamp(z, 1.0f, KV_WORLD_SIZE_M - 1.0f);
    w->plants.growth[id] = 0.05f;
    w->plants.species[id] = species;
    w->plants.fruit_count[id] = 0u;
    w->plants.seed_ready[id] = 0u;
    w->cell_plant_count[cell]++;
    return true;
}

bool world_harvest_fruit(KvWorld *w, uint16_t plant_id, uint8_t *out_species) {
    MU_ASSERT(w != NULL && out_species != NULL);
    if (plant_id >= w->plants.count || w->plants.fruit_count[plant_id] == 0u) return false;
    w->plants.fruit_count[plant_id]--;
    *out_species = w->plants.species[plant_id];
    return true;
}

void world_trigger_storm(KvWorld *w, float duration_sec) {
    MU_ASSERT(w != NULL);
    w->weather.state = KV_WEATHER_STORM;
    w->weather.intensity = 1.0f;
    w->weather.timer_sec = duration_sec > 1.0f ? duration_sec : 1.0f;
    w->weather.storm_armed = 1u;
}

void step_world(KvWorld *w, mu_pcg32 *rng_weather, float dt_sec) {
    MU_ASSERT(w != NULL && rng_weather != NULL);

    /* Weather clock transitions (storm never enters random rotation). */
    w->weather.timer_sec -= dt_sec;
    if (w->weather.timer_sec <= 0.0f) {
        w->weather.state = pick_natural_weather(rng_weather);
        w->weather.intensity = 0.45f + rng_f01(rng_weather) * 0.55f;
        w->weather.timer_sec = mu_lerp(KV_MIN_WEATHER_SEC, KV_MAX_WEATHER_SEC, rng_f01(rng_weather));
        w->weather.storm_armed = 0u;
    }

    float rain_boost = (w->weather.state == KV_WEATHER_RAIN || w->weather.state == KV_WEATHER_STORM)
                     ? (1.0f + 0.8f * w->weather.intensity) : 1.0f;

    for (uint32_t i = 0; i < w->plants.count; ++i) {
        uint32_t cell = world_cell_index(w->plants.px[i], w->plants.pz[i]);
        float rate = KV_FRUIT_GROW_RATE * rain_boost * mu_lerp(0.55f, 1.35f, w->cell_vitality[cell]);
        w->plants.growth[i] += rate * dt_sec;
        if (w->plants.growth[i] >= 1.0f) {
            w->plants.growth[i] = 1.0f;
            w->plants.seed_ready[i] = 1u;
            if (w->plants.fruit_count[i] < KV_MAX_FRUIT) {
                w->plants.fruit_count[i]++;
                w->plants.growth[i] = 0.55f;
            }
        }
    }
}
