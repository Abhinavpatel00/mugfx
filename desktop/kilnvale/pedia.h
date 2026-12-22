#ifndef KILNVALE_PEDIA_H
#define KILNVALE_PEDIA_H

/* Pure C99 observation-granted knowledge bitsets (Slimepedia / Fieldbook, §3.8).
 * Facts are granted only by observing world events, never by menu clicks.
 */

#include "body.h"
#include "world.h"
#include "../../mu_lib/mu/mu_macros.h"
#include <stdint.h>

MU_BEGIN_EXTERN_C

#define KV_PEDIA_NAMED_CAP 32u

typedef enum KvSpeciesFactBits {
    KV_SP_FACT_SEEN    = 1u << 0,
    KV_SP_FACT_ATE     = 1u << 1,
    KV_SP_FACT_HABITAT = 1u << 2,
    KV_SP_FACT_WEATHER = 1u << 3,
    KV_SP_FACT_FEAR    = 1u << 4,
    KV_SP_FACT_FAMILY  = 1u << 5
} KvSpeciesFactBits;

typedef enum KvCreatureFactBits {
    KV_CR_FACT_MET     = 1u << 0,
    KV_CR_FACT_FED     = 1u << 1,
    KV_CR_FACT_FEAR    = 1u << 2
} KvCreatureFactBits;

typedef enum KvRegionFactBits {
    KV_RG_FACT_ENTERED  = 1u << 0,
    KV_RG_FACT_RESTORED = 1u << 1
} KvRegionFactBits;

typedef struct KvPedia {
    uint8_t  species_bits[KV_FAMILY_COUNT];
    uint8_t  region_bits[KV_ZONE_COUNT];
    uint8_t  creature_bits[KV_PEDIA_NAMED_CAP];
    uint16_t creature_memory_n[KV_PEDIA_NAMED_CAP];
    uint32_t total_discoveries;
} KvPedia;

void     init_pedia(KvPedia *p);
void     pedia_observe_species(KvPedia *p, uint8_t species, uint8_t fact_bit);
void     pedia_observe_creature(KvPedia *p, uint16_t named_slot, uint8_t fact_bit);
void     pedia_observe_region(KvPedia *p, uint8_t zone, uint8_t fact_bit);
uint32_t num_pedia_discoveries(const KvPedia *p);

MU_END_EXTERN_C

#endif
