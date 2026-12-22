#ifndef KILNVALE_QUEST_H
#define KILNVALE_QUEST_H

/* Pure C99 family reunion quest state machine & world-gates (§3.7).
 * 6-state machine: FIND -> TRUST -> LEARN_FEAR -> SOLVE -> TRAVEL -> REUNION.
 * Each world-gate requires an actual physical trait action (no dialogue bypass).
 */

#include "body.h"
#include "slime.h"
#include "world.h"
#include "../../mu_lib/mu/mu_macros.h"
#include <stdbool.h>
#include <stdint.h>

MU_BEGIN_EXTERN_C

#define KV_GATE_COUNT      3u
#define KV_MAX_FAM_MEMBERS 4u

typedef enum KvReunionState {
    KV_REUNION_FIND       = 0,
    KV_REUNION_TRUST      = 1,
    KV_REUNION_LEARN_FEAR = 2,
    KV_REUNION_SOLVE      = 3,
    KV_REUNION_TRAVEL     = 4,
    KV_REUNION_COMPLETE   = 5
} KvReunionState;

typedef enum KvWorldGateId {
    KV_GATE_BRIDGE    = 0, /* requires hardened/crystal weight or motif lock */
    KV_GATE_FIRE      = 1, /* requires water trait to extinguish */
    KV_GATE_DARK_CAVE = 2  /* requires glow trait to illuminate */
} KvWorldGateId;

typedef struct KvFamilyQuest {
    uint16_t family_id;
    uint16_t member_ids[KV_MAX_FAM_MEMBERS];
    uint8_t  member_count;
    uint8_t  state;            /* KvReunionState */
    uint8_t  fear_learned;
    uint8_t  gates_solved;     /* bitmask of KvWorldGateId */
    uint8_t  travel_arrived;
    uint8_t  reward_applied;
    uint8_t  pad[2];
    float    gate_pos[KV_GATE_COUNT][3];
    float    home_pos[3];
} KvFamilyQuest;

void init_family_quest(KvFamilyQuest *q, uint16_t family_id,
                       const uint16_t *members, uint8_t member_count);
bool quest_solve_gate(KvFamilyQuest *q, uint8_t gate_id, uint32_t player_traits);
void quest_learn_fear(KvFamilyQuest *q);
void quest_set_travel_arrived(KvFamilyQuest *q, bool arrived);
bool step_family_quest(KvFamilyQuest *q, KvCreaturePool *creatures, KvWorld *world);

MU_END_EXTERN_C

#endif
