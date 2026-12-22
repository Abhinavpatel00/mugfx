#ifndef KILNVALE_WORLD_H
#define KILNVALE_WORLD_H

/* Pure C99 world grid, heightfield, vitality zones, food/seed ecology, and
 * weather clock (zero Vulkan, zero GLFW, zero heap allocation).
 */

#include "mood.h"
#include "../../mu_lib/mu/mu_macros.h"
#include "../../mu_lib/mu/mu_pcg.h"
#include <stdbool.h>
#include <stdint.h>

MU_BEGIN_EXTERN_C

#define KV_WORLD_SIZE_M    120.0f
#define KV_HEIGHT_RES      128u
#define KV_CELL_SIZE_M     4.0f
#define KV_CELL_GRID       30u
#define KV_CELL_COUNT      (KV_CELL_GRID * KV_CELL_GRID)
#define KV_PLANT_CAP       256u
#define KV_ZONE_COUNT      3u
#define KV_MAX_PLANTS_CELL 3u

typedef enum KvZoneId {
    KV_ZONE_VILLAGE = 0,
    KV_ZONE_GROVE   = 1,
    KV_ZONE_RUIN    = 2
} KvZoneId;

typedef enum KvPlantSpecies {
    KV_PLANT_BERRY     = 0,
    KV_PLANT_DEWFLOWER = 1,
    KV_PLANT_REED      = 2,
    KV_PLANT_SPECIES_COUNT = 3
} KvPlantSpecies;

typedef struct KvPlantPool {
    uint32_t count;
    float    px[KV_PLANT_CAP], pz[KV_PLANT_CAP];
    float    growth[KV_PLANT_CAP];      /* 0..1 */
    uint8_t  species[KV_PLANT_CAP];     /* KvPlantSpecies */
    uint8_t  fruit_count[KV_PLANT_CAP];
    uint8_t  seed_ready[KV_PLANT_CAP];
    uint8_t  pad[KV_PLANT_CAP];
} KvPlantPool;

typedef struct KvWeatherClock {
    uint8_t  state;       /* KvWeather */
    uint8_t  storm_armed; /* storm reserved for scripted story beats only */
    uint8_t  pad[2];
    float    timer_sec;
    float    intensity;
} KvWeatherClock;

typedef struct KvWorld {
    float          height[KV_HEIGHT_RES * KV_HEIGHT_RES];
    float          cell_vitality[KV_CELL_COUNT];
    uint8_t        cell_zone[KV_CELL_COUNT];
    uint8_t        cell_plant_count[KV_CELL_COUNT];
    float          zone_vitality[KV_ZONE_COUNT];
    uint8_t        village_tier; /* 1..3 */
    uint8_t        pad[3];
    KvPlantPool    plants;
    KvWeatherClock weather;
    float          stream_y;
} KvWorld;

void     init_world(KvWorld *w, mu_pcg32 *rng);
float    world_sample_height(const KvWorld *w, float x, float z);
void     world_sample_normal(const KvWorld *w, float x, float z, float out_n[3]);
uint32_t world_cell_index(float x, float z);
uint8_t  world_zone_at(const KvWorld *w, float x, float z);
float    world_mean_vitality(const KvWorld *w);
void     world_set_zone_vitality(KvWorld *w, uint8_t zone, float vitality);
bool     world_plant_seed(KvWorld *w, uint8_t species, float x, float z);
bool     world_harvest_fruit(KvWorld *w, uint16_t plant_id, uint8_t *out_species);
void     world_trigger_storm(KvWorld *w, float duration_sec);
void     step_world(KvWorld *w, mu_pcg32 *rng_weather, float dt_sec);

MU_END_EXTERN_C

#endif
