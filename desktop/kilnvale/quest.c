#include "quest.h"
#include <string.h>

static const uint32_t KV_GATE_REQUIRED_TRAIT[KV_GATE_COUNT] = {
    KV_TRAIT_HARDEN, /* BRIDGE    */
    KV_TRAIT_WATER,  /* FIRE      */
    KV_TRAIT_GLOW    /* DARK_CAVE */
};

static const uint8_t KV_ALL_GATES_MASK = (uint8_t)((1u << KV_GATE_COUNT) - 1u);

void init_family_quest(KvFamilyQuest *q, uint16_t family_id,
                       const uint16_t *members, uint8_t member_count) {
    MU_ASSERT(q != NULL);
    memset(q, 0, sizeof(*q));
    q->family_id = family_id;
    q->member_count = member_count <= KV_MAX_FAM_MEMBERS ? member_count : KV_MAX_FAM_MEMBERS;
    for (uint8_t i = 0; i < q->member_count; ++i) {
        q->member_ids[i] = members[i];
    }
    q->state = KV_REUNION_FIND;
    q->gate_pos[KV_GATE_BRIDGE][0]    = 48.0f; q->gate_pos[KV_GATE_BRIDGE][2]    = 58.0f;
    q->gate_pos[KV_GATE_FIRE][0]      = 64.0f; q->gate_pos[KV_GATE_FIRE][2]      = 38.0f;
    q->gate_pos[KV_GATE_DARK_CAVE][0] = 74.0f; q->gate_pos[KV_GATE_DARK_CAVE][2] = 24.0f;
    q->home_pos[0] = 60.0f; q->home_pos[2] = 60.0f;
}

bool quest_solve_gate(KvFamilyQuest *q, uint8_t gate_id, uint32_t player_traits) {
    MU_ASSERT(q != NULL);
    if (gate_id >= KV_GATE_COUNT) return false;
    if ((player_traits & KV_GATE_REQUIRED_TRAIT[gate_id]) == 0u) return false;
    q->gates_solved |= (uint8_t)(1u << gate_id);
    return true;
}

void quest_learn_fear(KvFamilyQuest *q) {
    MU_ASSERT(q != NULL);
    q->fear_learned = 1u;
}

void quest_set_travel_arrived(KvFamilyQuest *q, bool arrived) {
    MU_ASSERT(q != NULL);
    q->travel_arrived = arrived ? 1u : 0u;
}

bool step_family_quest(KvFamilyQuest *q, KvCreaturePool *creatures, KvWorld *world) {
    MU_ASSERT(q != NULL && creatures != NULL && world != NULL);
    uint8_t old_state = q->state;

    switch (q->state) {
        case KV_REUNION_FIND: {
            for (uint8_t i = 0; i < q->member_count; ++i) {
                uint16_t id = q->member_ids[i];
                if (id < creatures->count && creatures->trust_state[id] >= KV_TRUST_AWARE) {
                    q->state = KV_REUNION_TRUST;
                    break;
                }
            }
            break;
        }
        case KV_REUNION_TRUST: {
            uint8_t ready = 0u;
            for (uint8_t i = 0; i < q->member_count; ++i) {
                uint16_t id = q->member_ids[i];
                if (id < creatures->count && creatures->trust_state[id] >= KV_TRUST_TRUSTING) ready++;
            }
            if (q->member_count > 0u && ready == q->member_count) {
                q->state = KV_REUNION_LEARN_FEAR;
            }
            break;
        }
        case KV_REUNION_LEARN_FEAR:
            if (q->fear_learned) q->state = KV_REUNION_SOLVE;
            break;
        case KV_REUNION_SOLVE:
            if ((q->gates_solved & KV_ALL_GATES_MASK) == KV_ALL_GATES_MASK) {
                q->state = KV_REUNION_TRAVEL;
            }
            break;
        case KV_REUNION_TRAVEL:
            if (q->travel_arrived) {
                q->state = KV_REUNION_COMPLETE;
            }
            break;
        case KV_REUNION_COMPLETE:
            if (!q->reward_applied) {
                q->reward_applied = 1u;
                creature_notify_reunion(creatures, q->family_id);
                if (world->village_tier < 2u) world->village_tier = 2u;
                world_set_zone_vitality(world, KV_ZONE_VILLAGE, 0.85f);
                world_set_zone_vitality(world, KV_ZONE_GROVE, 0.90f);
                world_set_zone_vitality(world, KV_ZONE_RUIN, 0.80f);
            }
            break;
        default:
            break;
    }
    return q->state != old_state;
}
