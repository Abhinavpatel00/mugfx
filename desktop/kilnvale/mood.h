#ifndef KILNVALE_MOOD_H
#define KILNVALE_MOOD_H

/* Pure C99 OKLab time-of-day + weather mood table (zero Vulkan, zero heap).
 * Keyframe colors are authored in linear-convertible sRGB and converted once
 * at init_mood() into OKLab so runtime blending never dips through muddy grey.
 */

#include "../../mu_lib/mu/mu_macros.h"
#include <stdint.h>

MU_BEGIN_EXTERN_C

#define KV_MOOD_KEY_COUNT    5u
#define KV_WEATHER_COUNT     6u
#define KV_MUSIC_STEM_COUNT  5u

typedef enum KvWeather {
    KV_WEATHER_SUN   = 0,
    KV_WEATHER_CLOUD = 1,
    KV_WEATHER_RAIN  = 2,
    KV_WEATHER_FOG   = 3,
    KV_WEATHER_WIND  = 4,
    KV_WEATHER_STORM = 5
} KvWeather;

typedef struct KvMoodSample {
    float sky_zenith[3];     /* linear RGB */
    float sky_mid[3];        /* linear RGB */
    float sky_horizon[3];    /* linear RGB */
    float sun_color[3];      /* linear RGB */
    float sun_dir[3];        /* normalized toward sun */
    float fog_color[3];      /* linear RGB, darker than horizon */
    float ambient_sky[3];    /* linear RGB */
    float ambient_ground[3]; /* linear RGB */
    float shadow_tint[3];    /* OKLab-derived cool shadow chroma lift */
    float sun_intensity;
    float fog_start_m;       /* anti-haze: start-distance fog >= 15 m */
    float fog_density;       /* anti-haze: <= 0.005 */
    float bloom_threshold;   /* anti-haze: >= 1.4 */
    float bloom_gain;        /* anti-haze: <= 0.12 */
    float exposure_ev;
    float chroma_scale;      /* OKLab chroma multiplier */
    float cloud_coverage;    /* 0..1 */
    float rain_intensity;    /* 0..1 */
    float wetness;           /* 0..1 ground darkening + roughness drop */
    float wind_strength;     /* 0..2 */
    float plant_density;     /* 0..1 */
    float music_stems[KV_MUSIC_STEM_COUNT];
} KvMoodSample;

typedef struct KvMoodKeyLab {
    float tod;               /* [0, 1) */
    float sky_zenith[3];     /* OKLab */
    float sky_mid[3];
    float sky_horizon[3];
    float sun_color[3];
    float sun_dir[3];
    float fog_color[3];
    float ambient_sky[3];
    float ambient_ground[3];
    float shadow_tint[3];
    float sun_intensity;
    float fog_start_m;
    float fog_density;
    float bloom_threshold;
    float bloom_gain;
    float exposure_ev;
    float chroma_scale;
    float cloud_coverage;
    float rain_intensity;
    float wetness;
    float wind_strength;
    float plant_density;
} KvMoodKeyLab;

typedef struct KvMoodState {
    KvMoodKeyLab keys[KV_MOOD_KEY_COUNT];
    float        tod;              /* [0, 1) */
    float        vitality;         /* [0, 1] biome restoration */
    uint8_t      weather;          /* KvWeather */
    uint8_t      pad[3];
    float        weather_blend;    /* [0, 1] */
    KvMoodSample current;
} KvMoodState;

void init_mood(KvMoodState *state);
void step_mood(KvMoodState *state, float dt_sec, float tod_speed,
               uint8_t target_weather, float weather_intensity, float vitality);
void eval_mood_sample(const KvMoodState *state, float tod,
                      uint8_t weather, float weather_blend, float vitality,
                      KvMoodSample *out);

MU_END_EXTERN_C

#endif
