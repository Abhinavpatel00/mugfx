#ifndef KILNVALE_APP_H
#define KILNVALE_APP_H

/* Pure C99 game root for After the Rain / Kilnvale.
 * Single entry point: step_app(&app, &input, frame_dt_sec).
 * Fixed 60 Hz simulation accumulator with 4-step clamp for deterministic shots.
 */

#include "body.h"
#include "mood.h"
#include "pedia.h"
#include "quest.h"
#include "slime.h"
#include "world.h"
#include "../../mu_lib/mu/mu_pcg.h"
#include <stdint.h>

MU_BEGIN_EXTERN_C

static const float    KV_FIXED_DT_SEC = 1.0f / 60.0f;
static const uint32_t KV_MAX_STEPS    = 4u;

typedef struct KvInputFrame {
    float   move_xz[2];
    uint8_t wants_hop;
    uint8_t player_threat;
    uint8_t override_weather;   /* 0xFF = follow world weather clock */
    uint8_t pad;
    float   weather_intensity;
    float   vitality_override;  /* < 0 = derive from world mean vitality */
} KvInputFrame;

typedef struct KvApp {
    KvWorld          world;
    KvMoodState      mood;
    KvBodyPool       bodies;
    KvWorldColliders colliders;
    KvBodyControl    controls[KV_BODY_CAP];
    KvCreaturePool   creatures;
    KvFamilyQuest    quest;
    KvPedia          pedia;
    mu_pcg32         rng_world;
    mu_pcg32         rng_ai;
    mu_pcg32         rng_weather;
    float            accum_sec;
    float            interp_alpha;
    float            playtime_sec;
    float            digest_timer_sec;
    uint64_t         seed;
    uint64_t         tick_count;
    uint16_t         player_id;
    uint8_t          digest_has_seed;
    uint8_t          digest_seed_species;
} KvApp;

void     init_app(KvApp *app, uint64_t seed);
uint32_t step_app(KvApp *app, const KvInputFrame *input, float frame_dt_sec);
void     app_eat_fruit(KvApp *app, uint8_t species, float drop_delay_sec);
void     app_interp_pos(const KvApp *app, uint16_t body_id, float out_pos[3]);

MU_END_EXTERN_C

#endif
