#include "pedia.h"
#include <string.h>

void init_pedia(KvPedia *p) {
    MU_ASSERT(p != NULL);
    memset(p, 0, sizeof(*p));
}

void pedia_observe_species(KvPedia *p, uint8_t species, uint8_t fact_bit) {
    MU_ASSERT(p != NULL);
    if (species >= KV_FAMILY_COUNT) return;
    if ((p->species_bits[species] & fact_bit) == 0u) {
        p->species_bits[species] |= fact_bit;
        p->total_discoveries++;
    }
}

void pedia_observe_creature(KvPedia *p, uint16_t named_slot, uint8_t fact_bit) {
    MU_ASSERT(p != NULL);
    if (named_slot >= KV_PEDIA_NAMED_CAP) return;
    if ((p->creature_bits[named_slot] & fact_bit) == 0u) {
        p->creature_bits[named_slot] |= fact_bit;
        p->total_discoveries++;
    }
    p->creature_memory_n[named_slot]++;
}

void pedia_observe_region(KvPedia *p, uint8_t zone, uint8_t fact_bit) {
    MU_ASSERT(p != NULL);
    if (zone >= KV_ZONE_COUNT) return;
    if ((p->region_bits[zone] & fact_bit) == 0u) {
        p->region_bits[zone] |= fact_bit;
        p->total_discoveries++;
    }
}

uint32_t num_pedia_discoveries(const KvPedia *p) {
    MU_ASSERT(p != NULL);
    return p->total_discoveries;
}
