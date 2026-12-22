#include "slime.h"
#include "../../mu_lib/mu/mu_math.h"
#include <math.h>
#include <string.h>

static const float KV_TRUST_DECAY_SEC     = 600.0f; /* 10 sim-minutes absent -> -1 step (floor AWARE) */
static const float KV_AWARE_RADIUS_M      = 6.0f;
static const float KV_HAND_FEED_RADIUS_M  = 1.2f;
static const float KV_BASE_WANDER_SPEED   = 1.6f;

/* §3.4 Data-driven trust rules table. */
static const KvTrustRule KV_TRUST_RULES[6] = {
    { KV_TRUST_UNKNOWN,  KV_TRUST_AWARE,    3.0f  }, /* 3 s within 6 m, calm */
    { KV_TRUST_AWARE,    KV_TRUST_FAMILIAR, 2.0f  }, /* 2 preferred food drops */
    { KV_TRUST_FAMILIAR, KV_TRUST_TRUSTING, 3.0f  }, /* 3 preferred actions */
    { KV_TRUST_TRUSTING, KV_TRUST_FRIEND,   1.0f  }, /* hand feed (< 1.2 m) */
    { KV_TRUST_FRIEND,   KV_TRUST_CLOSE,    60.0f }, /* 60 s cumulative follow */
    { KV_TRUST_CLOSE,    KV_TRUST_FAMILY,   1.0f  }  /* reunion quest completed */
};

static float rng_f01(mu_pcg32 *rng) {
    return (float)(mu_pcg32_next_u32(rng) >> 8) * (1.0f / 16777216.0f);
}

void init_creatures(KvCreaturePool *c) {
    MU_ASSERT(c != NULL);
    memset(c, 0, sizeof(*c));
}

uint16_t add_creature(KvCreaturePool *c, uint8_t species, uint16_t name_id,
                      uint16_t family_id, float x, float z, mu_pcg32 *rng) {
    MU_ASSERT(c != NULL && rng != NULL);
    MU_ASSERT(c->count < KV_CREATURE_CAP);
    uint16_t id = (uint16_t)c->count++;
    c->species[id]        = (uint8_t)(species % KV_FAMILY_COUNT);
    c->tier[id]           = KV_TIER_MID;
    c->fsm[id]            = KV_FSM_IDLE;
    c->trust_state[id]    = KV_TRUST_UNKNOWN;
    c->face[id]           = KV_FACE_IDLE;
    c->preferred_food[id] = (uint8_t)(species % KV_PLANT_SPECIES_COUNT);
    c->name_id[id]        = name_id;
    c->family_id[id]      = family_id;
    c->body_id[id]        = 0xFFFFu;
    c->px[id] = x; c->py[id] = 0.0f; c->pz[id] = z;
    c->home_x[id] = x; c->home_z[id] = z;
    c->need_energy[id] = 0.8f;
    c->need_water[id]  = 0.8f;
    c->need_social[id] = 0.5f;
    c->shy[id]     = rng_f01(rng);
    c->playful[id] = rng_f01(rng);
    c->sleepy[id]  = rng_f01(rng);
    c->curious[id] = rng_f01(rng);
    c->fsm_timer[id] = 1.0f + rng_f01(rng) * 3.0f;
    c->blink_t[id]   = 1.0f + rng_f01(rng) * 4.0f;
    c->far_squash[id] = 1.0f;
    c->expr_chroma[id]    = 1.0f;
    c->expr_tempo[id]     = 1.0f;
    c->expr_eye_scale[id] = 1.0f;
    return id;
}

uint32_t num_creatures(const KvCreaturePool *c) {
    MU_ASSERT(c != NULL);
    return c->count;
}

void creature_notify_food_drop(KvCreaturePool *c, uint16_t id, uint8_t food_species) {
    MU_ASSERT(c != NULL && id < c->count);
    if (food_species == c->preferred_food[id]) {
        c->ev_food_drops[id]++;
        c->memory_bits[id] |= KV_MEM_WAS_FED;
        c->need_energy[id] = mu_clamp(c->need_energy[id] + 0.35f, 0.0f, 1.0f);
    }
}

void creature_notify_preferred_action(KvCreaturePool *c, uint16_t id) {
    MU_ASSERT(c != NULL && id < c->count);
    c->ev_preferred_acts[id]++;
    c->memory_bits[id] |= KV_MEM_SHELTERED;
}

void creature_notify_hand_feed(KvCreaturePool *c, uint16_t id, float player_dist_m) {
    MU_ASSERT(c != NULL && id < c->count);
    if (player_dist_m < KV_HAND_FEED_RADIUS_M) {
        c->ev_hand_fed[id] = 1u;
        c->memory_bits[id] |= (KV_MEM_WAS_FED | KV_MEM_FED_HAND);
    }
}

void creature_notify_reunion(KvCreaturePool *c, uint16_t family_id) {
    MU_ASSERT(c != NULL);
    for (uint32_t i = 0; i < c->count; ++i) {
        if (c->family_id[i] == family_id) {
            c->ev_reunion_done[i] = 1u;
            c->memory_bits[i] |= KV_MEM_REUNITED;
        }
    }
}

static uint32_t eval_trust_transition(KvCreaturePool *c, uint32_t i,
                                      KvTrustEvent *out_events, uint32_t ev_count, uint32_t ev_cap) {
    uint8_t st = c->trust_state[i];
    if (st >= KV_TRUST_FAMILY) return ev_count;

    const KvTrustRule *rule = &KV_TRUST_RULES[st];
    float val = 0.0f;
    switch (st) {
        case KV_TRUST_UNKNOWN:  val = c->ev_near_calm_sec[i];         break;
        case KV_TRUST_AWARE:    val = (float)c->ev_food_drops[i];     break;
        case KV_TRUST_FAMILIAR: val = (float)c->ev_preferred_acts[i]; break;
        case KV_TRUST_TRUSTING: val = (float)c->ev_hand_fed[i];       break;
        case KV_TRUST_FRIEND:   val = c->ev_follow_sec[i];            break;
        case KV_TRUST_CLOSE:    val = (float)c->ev_reunion_done[i];   break;
        default: return ev_count;
    }

    if (val >= rule->threshold) {
        c->trust_state[i] = rule->to_state;
        c->absence_sec[i] = 0.0f;
        if (rule->to_state == KV_TRUST_AWARE) c->memory_bits[i] |= KV_MEM_SEEN_PLAYER;
        if (ev_count < ev_cap && out_events != NULL) {
            out_events[ev_count++] = (KvTrustEvent){ (uint16_t)i, st, rule->to_state };
        }
    }
    return ev_count;
}

static void update_expression(KvCreaturePool *c, uint32_t i) {
    /* Exactly 3 channels: chroma shift, squash tempo, eye/mouth scale (§4.3). */
    switch (c->face[i]) {
        case KV_FACE_HAPPY:
            c->expr_chroma[i] = 1.22f; c->expr_tempo[i] = 1.35f; c->expr_eye_scale[i] = 1.18f; break;
        case KV_FACE_SCARED:
            c->expr_chroma[i] = 0.82f; c->expr_tempo[i] = 1.80f; c->expr_eye_scale[i] = 1.30f; break;
        case KV_FACE_CURIOUS:
            c->expr_chroma[i] = 1.10f; c->expr_tempo[i] = 1.10f; c->expr_eye_scale[i] = 1.12f; break;
        case KV_FACE_SLEEPY:
            c->expr_chroma[i] = 0.90f; c->expr_tempo[i] = 0.55f; c->expr_eye_scale[i] = 0.45f; break;
        default:
            c->expr_chroma[i] = 1.00f; c->expr_tempo[i] = 1.00f; c->expr_eye_scale[i] = 1.00f; break;
    }
}

uint32_t step_creatures(KvCreaturePool *MU_RESTRICT c,
                        const KvWorld *MU_RESTRICT world,
                        const float player_pos[3],
                        bool player_threat,
                        float dt_sec,
                        mu_pcg32 *rng_ai,
                        KvTrustEvent *MU_RESTRICT out_events,
                        uint32_t event_cap) {
    MU_ASSERT(c != NULL && world != NULL && player_pos != NULL && rng_ai != NULL);
    c->tick_accum++;
    uint32_t run_mid_fsm = (c->tick_accum % 6u == 0u) ? 1u : 0u; /* 10 Hz at 60 Hz sim */
    uint32_t ev_count = 0u;
    uint32_t near_used = 0u, mid_used = 0u;

    for (uint32_t i = 0; i < c->count; ++i) {
        float dx = player_pos[0] - c->px[i];
        float dz = player_pos[2] - c->pz[i];
        float d2 = dx * dx + dz * dz;
        float dist = sqrtf(d2 + 1e-8f);

        if (dist <= KV_NEAR_DIST_M && near_used < KV_NEAR_LIMIT) {
            c->tier[i] = KV_TIER_NEAR;
            near_used++;
        } else if (dist <= KV_MID_DIST_M && mid_used < KV_MID_LIMIT) {
            c->tier[i] = KV_TIER_MID;
            mid_used++;
        } else {
            c->tier[i] = KV_TIER_FAR;
        }

        /* Needs drift slowly; rest/sleep refills energy. */
        c->need_energy[i] = mu_clamp(c->need_energy[i] - 0.0025f * dt_sec, 0.0f, 1.0f);
        c->need_water[i]  = mu_clamp(c->need_water[i]  - 0.0018f * dt_sec, 0.0f, 1.0f);

        /* Trust evidence & decay (never below AWARE once met). */
        if (dist <= KV_AWARE_RADIUS_M && !player_threat) {
            c->ev_near_calm_sec[i] += dt_sec;
            c->absence_sec[i] = 0.0f;
            if (c->trust_state[i] == KV_TRUST_FRIEND && c->fsm[i] == KV_FSM_FOLLOW) {
                c->ev_follow_sec[i] += dt_sec;
            }
        } else {
            if (player_threat && dist <= KV_AWARE_RADIUS_M) {
                c->ev_near_calm_sec[i] = 0.0f;
                c->memory_bits[i] |= KV_MEM_WAS_SCARED;
            }
            c->absence_sec[i] += dt_sec;
            if (c->absence_sec[i] >= KV_TRUST_DECAY_SEC && c->trust_state[i] > KV_TRUST_AWARE) {
                uint8_t old = c->trust_state[i];
                uint8_t next = (uint8_t)(old - 1u);
                c->trust_state[i] = next;
                c->absence_sec[i] = 0.0f;
                /* Clear evidence for the decayed step so it does not snap back immediately. */
                switch (next) {
                    case KV_TRUST_AWARE:    c->ev_food_drops[i]     = 0u;   break;
                    case KV_TRUST_FAMILIAR: c->ev_preferred_acts[i] = 0u;   break;
                    case KV_TRUST_TRUSTING: c->ev_hand_fed[i]       = 0u;   break;
                    case KV_TRUST_FRIEND:   c->ev_follow_sec[i]     = 0.0f; break;
                    case KV_TRUST_CLOSE:    c->ev_reunion_done[i]   = 0u;   break;
                    default: break;
                }
                if (ev_count < event_cap && out_events != NULL) {
                    out_events[ev_count++] = (KvTrustEvent){ (uint16_t)i, old, next };
                }
            }
        }
        ev_count = eval_trust_transition(c, i, out_events, ev_count, event_cap);

        /* Far tier: cheap routine wobble only. */
        if (c->tier[i] == KV_TIER_FAR) {
            c->squash_phase[i] += dt_sec * 3.0f;
            c->far_squash[i] = 1.0f + 0.04f * sinf(c->squash_phase[i]);
            continue;
        }

        /* Mid tier FSM runs at 10 Hz; near tier runs at 60 Hz. */
        if (c->tier[i] == KV_TIER_NEAR || run_mid_fsm) {
            float fsm_dt = (c->tier[i] == KV_TIER_NEAR) ? dt_sec : (dt_sec * 6.0f);
            c->fsm_timer[i] -= fsm_dt;
            float flee_r = 3.5f + c->shy[i] * 5.0f;
            if (player_threat && dist < flee_r) {
                c->fsm[i] = KV_FSM_FLEE;
                c->face[i] = KV_FACE_SCARED;
            } else if (c->trust_state[i] >= KV_TRUST_FRIEND && dist > 2.2f && dist < 14.0f) {
                c->fsm[i] = KV_FSM_FOLLOW;
                c->face[i] = KV_FACE_HAPPY;
            } else if (c->need_energy[i] < 0.25f + 0.15f * c->sleepy[i]) {
                c->fsm[i] = KV_FSM_SLEEP;
                c->face[i] = KV_FACE_SLEEPY;
            } else if (c->fsm_timer[i] <= 0.0f) {
                float roll = rng_f01(rng_ai);
                if (roll < 0.28f + 0.20f * c->playful[i] && dist < 10.0f) {
                    c->fsm[i] = (c->trust_state[i] >= KV_TRUST_AWARE) ? KV_FSM_APPROACH : KV_FSM_PLAY;
                    c->face[i] = KV_FACE_CURIOUS;
                } else {
                    c->fsm[i] = KV_FSM_WANDER;
                    c->face[i] = KV_FACE_IDLE;
                }
                c->fsm_timer[i] = 1.5f + rng_f01(rng_ai) * 3.5f;
            }
            if (c->fsm[i] == KV_FSM_SLEEP) {
                c->need_energy[i] = mu_clamp(c->need_energy[i] + 0.06f * fsm_dt, 0.0f, 1.0f);
            }
        }

        /* Steering velocity integrated at 60 Hz for both near & mid tiers. */
        float inv_d = 1.0f / dist;
        float speed = KV_BASE_WANDER_SPEED * mu_lerp(0.75f, 1.25f, c->playful[i]);
        switch (c->fsm[i]) {
            case KV_FSM_FLEE:
                c->vx[i] = -dx * inv_d * (speed * 1.45f);
                c->vz[i] = -dz * inv_d * (speed * 1.45f);
                break;
            case KV_FSM_FOLLOW:
            case KV_FSM_APPROACH:
                c->vx[i] = dx * inv_d * (speed * (1.0f - 0.35f * c->shy[i]));
                c->vz[i] = dz * inv_d * (speed * (1.0f - 0.35f * c->shy[i]));
                break;
            case KV_FSM_RETURN_HOME: {
                float hx = c->home_x[i] - c->px[i];
                float hz = c->home_z[i] - c->pz[i];
                float hd = sqrtf(hx * hx + hz * hz + 1e-6f);
                c->vx[i] = (hx / hd) * speed;
                c->vz[i] = (hz / hd) * speed;
                break;
            }
            case KV_FSM_SLEEP:
            case KV_FSM_IDLE:
                c->vx[i] *= 0.85f;
                c->vz[i] *= 0.85f;
                break;
            default: {
                float ang = (float)(i * 37u) + c->squash_phase[i] * 0.25f;
                c->vx[i] = mu_lerp(c->vx[i], cosf(ang) * speed * 0.6f, 0.08f);
                c->vz[i] = mu_lerp(c->vz[i], sinf(ang) * speed * 0.6f, 0.08f);
                break;
            }
        }

        c->px[i] = mu_clamp(c->px[i] + c->vx[i] * dt_sec, 1.0f, KV_WORLD_SIZE_M - 1.0f);
        c->pz[i] = mu_clamp(c->pz[i] + c->vz[i] * dt_sec, 1.0f, KV_WORLD_SIZE_M - 1.0f);
        c->py[i] = world_sample_height(world, c->px[i], c->pz[i]);
        c->squash_phase[i] += dt_sec * 4.5f;
        c->blink_t[i] -= dt_sec;
        if (c->blink_t[i] <= 0.0f) c->blink_t[i] = 2.0f + rng_f01(rng_ai) * 3.5f;
        update_expression(c, i);
    }
    c->near_count = near_used;
    c->mid_count  = mid_used;
    return ev_count;
}
