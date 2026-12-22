#ifndef KILNVALE_SHOT_STATS_H
#define KILNVALE_SHOT_STATS_H

/* Offline shot-gate verifier (§4.6a Anti-Haze Contract).
 * Rejects washed-out, foggy, or bloom-blown frames before they ship.
 */

#include <stdint.h>

typedef struct KvShotStats {
    float p5_luma;         /* 5th-percentile linear-ish luma (must be <= 0.12) */
    float p50_luma;        /* median luma */
    float p95_luma;        /* 95th-percentile luma */
    float fog_collapse;    /* fraction within 10% of fog RGB (must be <= 0.15) */
    float mean_local_hp;   /* mean |L - blur3x3(L)| local contrast */
    int   pass_darks;
    int   pass_fog;
    int   pass_contrast;
    int   pass_all;
} KvShotStats;

void compute_shot_stats_rgba8(const uint8_t *rgba, uint32_t w, uint32_t h,
                              const float fog_rgb[3], float min_local_contrast,
                              KvShotStats *out);

#endif
