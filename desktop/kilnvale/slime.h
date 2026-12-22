#ifndef KILNVALE_SLIME_H
#define KILNVALE_SLIME_H

/* Pure C99 SoA creature crowd pool (capacity 256):
 * - 3 distance tiers (near <= 18 m, mid <= 45 m, far > 45 m)
 * - Behavior FSM biased by personality floats (shy, playful, sleepy)
 * - Rule-based Trust state machine (UNKNOWN -> AWARE -> ... -> FAMILY)
 * - 3-channel expression output (color shift, squash tempo, eye/mouth scale)
 * Zero heap allocation, zero Vulkan/GLFW.
 */

#include "body.h"
#include "world.h"
#include "../../mu_lib/mu/mu_macros.h"
#include "../../mu_lib/mu/mu_pcg.h"
#include <stdbool.h>
#include <stdint.h>

MU_BEGIN_EXTERN_C

#define KV_CREATURE_CAP  256u
#define KV_NEAR_LIMIT    24u
#define KV_MID_LIMIT     80u
#define KV_NEAR_DIST_M   18.0f
#define KV_MID_DIST_M    45.0f

typedef enum KvTier {
    KV_TIER_NEAR = 0,
    KV_TIER_MID  = 1,
    KV_TIER_FAR  = 2
} KvTier;

typedef enum KvFsmState {
    KV_FSM_IDLE        = 0,
    KV_FSM_WANDER      = 1,
    KV_FSM_EAT         = 2,
    KV_FSM_FLEE        = 3,
    KV_FSM_APPROACH    = 4,
    KV_FSM_FOLLOW      = 5,
    KV_FSM_SLEEP       = 6,
    KV_FSM_PLAY        = 7,
    KV_FSM_HIDE        = 8,
    KV_FSM_RETURN_HOME = 9
} KvFsmState;

typedef enum KvTrustState {
    KV_TRUST_UNKNOWN  = 0,
    KV_TRUST_AWARE    = 1,
    KV_TRUST_FAMILIAR = 2,
    KV_TRUST_TRUSTING = 3,
    KV_TRUST_FRIEND   = 4,
    KV_TRUST_CLOSE    = 5,
    KV_TRUST_FAMILY   = 6
} KvTrustState;

typedef enum KvFaceExpr {
    KV_FACE_IDLE    = 0,
    KV_FACE_HAPPY   = 1,
    KV_FACE_SCARED  = 2,
    KV_FACE_CURIOUS = 3,
    KV_FACE_SLEEPY  = 4
} KvFaceExpr;

typedef enum KvMemoryBits {
    KV_MEM_SEEN_PLAYER = 1u << 0,
    KV_MEM_WAS_FED     = 1u << 1,
    KV_MEM_WAS_SCARED  = 1u << 2,
    KV_MEM_SHELTERED   = 1u << 3,
    KV_MEM_FED_HAND    = 1u << 4,
    KV_MEM_REUNITED    = 1u << 5
} KvMemoryBits;

typedef struct KvTrustRule {
    uint8_t from_state;
    uint8_t to_state;
    float   threshold;
} KvTrustRule;

typedef struct KvCreaturePool {
    uint32_t count;
    uint8_t  species[KV_CREATURE_CAP];    /* KvFamily */
    uint8_t  tier[KV_CREATURE_CAP];       /* KvTier */
    uint8_t  fsm[KV_CREATURE_CAP];        /* KvFsmState */
    uint8_t  trust_state[KV_CREATURE_CAP];/* KvTrustState */
    uint8_t  face[KV_CREATURE_CAP];       /* KvFaceExpr */
    uint8_t  preferred_food[KV_CREATURE_CAP];
    uint16_t name_id[KV_CREATURE_CAP];    /* 0 = unnamed */
    uint16_t family_id[KV_CREATURE_CAP];
    uint16_t body_id[KV_CREATURE_CAP];

    float    px[KV_CREATURE_CAP], py[KV_CREATURE_CAP], pz[KV_CREATURE_CAP];
    float    vx[KV_CREATURE_CAP], vz[KV_CREATURE_CAP];
    float    home_x[KV_CREATURE_CAP], home_z[KV_CREATURE_CAP];
    float    need_energy[KV_CREATURE_CAP];
    float    need_water[KV_CREATURE_CAP];
    float    need_social[KV_CREATURE_CAP];

    /* Personality biases (4 floats). */
    float    shy[KV_CREATURE_CAP];
    float    playful[KV_CREATURE_CAP];
    float    sleepy[KV_CREATURE_CAP];
    float    curious[KV_CREATURE_CAP];

    /* Evidence counters for data-driven trust rules. */
    float    ev_near_calm_sec[KV_CREATURE_CAP];
    uint8_t  ev_food_drops[KV_CREATURE_CAP];
    uint8_t  ev_preferred_acts[KV_CREATURE_CAP];
    uint8_t  ev_hand_fed[KV_CREATURE_CAP];
    uint8_t  ev_reunion_done[KV_CREATURE_CAP];
    float    ev_follow_sec[KV_CREATURE_CAP];
    float    absence_sec[KV_CREATURE_CAP];

    float    fsm_timer[KV_CREATURE_CAP];
    float    blink_t[KV_CREATURE_CAP];
    float    squash_phase[KV_CREATURE_CAP];
    float    far_squash[KV_CREATURE_CAP];
    uint32_t memory_bits[KV_CREATURE_CAP];

    /* 3-channel expression outputs driven purely by state. */
    float    expr_chroma[KV_CREATURE_CAP];
    float    expr_tempo[KV_CREATURE_CAP];
    float    expr_eye_scale[KV_CREATURE_CAP];
    uint32_t tick_accum;
    uint32_t near_count;
    uint32_t mid_count;
} KvCreaturePool;

typedef struct KvTrustEvent {
    uint16_t creature_id;
    uint8_t  old_state;
    uint8_t  new_state;
} KvTrustEvent;

void     init_creatures(KvCreaturePool *c);
uint16_t add_creature(KvCreaturePool *c, uint8_t species, uint16_t name_id,
                      uint16_t family_id, float x, float z, mu_pcg32 *rng);
uint32_t num_creatures(const KvCreaturePool *c);

/* Trust evidence hooks (called by player actions or quest completion). */
void     creature_notify_food_drop(KvCreaturePool *c, uint16_t id, uint8_t food_species);
void     creature_notify_preferred_action(KvCreaturePool *c, uint16_t id);
void     creature_notify_hand_feed(KvCreaturePool *c, uint16_t id, float player_dist_m);
void     creature_notify_reunion(KvCreaturePool *c, uint16_t family_id);

uint32_t step_creatures(KvCreaturePool *MU_RESTRICT c,
                        const KvWorld *MU_RESTRICT world,
                        const float player_pos[3],
                        bool player_threat,
                        float dt_sec,
                        mu_pcg32 *rng_ai,
                        KvTrustEvent *MU_RESTRICT out_events,
                        uint32_t event_cap);

MU_END_EXTERN_C

#endif
