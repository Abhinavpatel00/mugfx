#include "mood.h"
#include "../../mu_lib/mu/mu_color.h"
#include "../../mu_lib/mu/mu_math.h"
#include <math.h>

typedef struct KvMoodAuthorKey {
    float tod;
    float sky_zenith[3];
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
} KvMoodAuthorKey;

/* Kilnvale OKLCH-aligned sRGB authoring keys (dawn -> noon -> golden -> dusk -> lantern night).
 * Anti-haze contract enforced across every key:
 *   fog_start_m >= 18 m, fog_density <= 0.004, bloom_threshold >= 1.5, bloom_gain <= 0.10.
 */
static const KvMoodAuthorKey KV_MOOD_KEYS[KV_MOOD_KEY_COUNT] = {
    { /* 0.00: crisp morning mist lift */
        .tod = 0.00f,
        .sky_zenith = { 0.24f, 0.42f, 0.72f }, .sky_mid = { 0.56f, 0.68f, 0.84f },
        .sky_horizon = { 0.96f, 0.80f, 0.68f }, .sun_color = { 1.00f, 0.86f, 0.68f },
        .sun_dir = { -0.78f, 0.34f, 0.52f }, .fog_color = { 0.28f, 0.34f, 0.46f },
        .ambient_sky = { 0.22f, 0.30f, 0.46f }, .ambient_ground = { 0.18f, 0.15f, 0.13f },
        .shadow_tint = { 0.22f, 0.26f, 0.42f },
        .sun_intensity = 2.6f, .fog_start_m = 22.0f, .fog_density = 0.0032f,
        .bloom_threshold = 1.6f, .bloom_gain = 0.08f, .exposure_ev = 0.05f,
        .chroma_scale = 1.15f, .cloud_coverage = 0.42f, .rain_intensity = 0.0f,
        .wetness = 0.25f, .wind_strength = 0.55f, .plant_density = 0.75f
    },
    { /* 0.25: sunlit terracotta noon */
        .tod = 0.25f,
        .sky_zenith = { 0.18f, 0.44f, 0.80f }, .sky_mid = { 0.42f, 0.66f, 0.88f },
        .sky_horizon = { 0.78f, 0.86f, 0.92f }, .sun_color = { 1.00f, 0.95f, 0.86f },
        .sun_dir = { 0.32f, 0.86f, 0.39f }, .fog_color = { 0.24f, 0.34f, 0.48f },
        .ambient_sky = { 0.20f, 0.28f, 0.44f }, .ambient_ground = { 0.26f, 0.20f, 0.14f },
        .shadow_tint = { 0.20f, 0.26f, 0.44f },
        .sun_intensity = 3.2f, .fog_start_m = 26.0f, .fog_density = 0.0024f,
        .bloom_threshold = 1.65f, .bloom_gain = 0.07f, .exposure_ev = 0.00f,
        .chroma_scale = 1.18f, .cloud_coverage = 0.35f, .rain_intensity = 0.0f,
        .wetness = 0.05f, .wind_strength = 0.45f, .plant_density = 1.00f
    },
    { /* 0.52: honey-apricot golden hour */
        .tod = 0.52f,
        .sky_zenith = { 0.22f, 0.30f, 0.58f }, .sky_mid = { 0.62f, 0.46f, 0.52f },
        .sky_horizon = { 0.98f, 0.64f, 0.38f }, .sun_color = { 1.00f, 0.72f, 0.42f },
        .sun_dir = { 0.82f, 0.28f, 0.49f }, .fog_color = { 0.28f, 0.22f, 0.34f },
        .ambient_sky = { 0.18f, 0.20f, 0.36f }, .ambient_ground = { 0.24f, 0.14f, 0.10f },
        .shadow_tint = { 0.26f, 0.18f, 0.38f },
        .sun_intensity = 2.9f, .fog_start_m = 20.0f, .fog_density = 0.0034f,
        .bloom_threshold = 1.55f, .bloom_gain = 0.09f, .exposure_ev = 0.08f,
        .chroma_scale = 1.22f, .cloud_coverage = 0.48f, .rain_intensity = 0.0f,
        .wetness = 0.08f, .wind_strength = 0.70f, .plant_density = 1.00f
    },
    { /* 0.72: tideglass twilight (bridges cleanly into After the Rain) */
        .tod = 0.72f,
        .sky_zenith = { 0.06f, 0.12f, 0.24f }, .sky_mid = { 0.10f, 0.22f, 0.36f },
        .sky_horizon = { 0.18f, 0.34f, 0.46f }, .sun_color = { 0.48f, 0.62f, 0.88f },
        .sun_dir = { 0.46f, 0.40f, -0.79f }, .fog_color = { 0.08f, 0.14f, 0.22f },
        .ambient_sky = { 0.09f, 0.16f, 0.26f }, .ambient_ground = { 0.06f, 0.09f, 0.12f },
        .shadow_tint = { 0.10f, 0.18f, 0.32f },
        .sun_intensity = 1.4f, .fog_start_m = 18.0f, .fog_density = 0.0038f,
        .bloom_threshold = 1.50f, .bloom_gain = 0.10f, .exposure_ev = 0.18f,
        .chroma_scale = 1.20f, .cloud_coverage = 0.68f, .rain_intensity = 0.0f,
        .wetness = 0.45f, .wind_strength = 0.80f, .plant_density = 0.80f
    },
    { /* 0.90: lantern hollow night */
        .tod = 0.90f,
        .sky_zenith = { 0.03f, 0.06f, 0.14f }, .sky_mid = { 0.06f, 0.12f, 0.22f },
        .sky_horizon = { 0.12f, 0.20f, 0.30f }, .sun_color = { 0.44f, 0.56f, 0.82f },
        .sun_dir = { -0.40f, 0.62f, -0.68f }, .fog_color = { 0.05f, 0.09f, 0.16f },
        .ambient_sky = { 0.07f, 0.12f, 0.22f }, .ambient_ground = { 0.04f, 0.06f, 0.09f },
        .shadow_tint = { 0.08f, 0.14f, 0.28f },
        .sun_intensity = 1.1f, .fog_start_m = 18.0f, .fog_density = 0.0038f,
        .bloom_threshold = 1.50f, .bloom_gain = 0.10f, .exposure_ev = 0.24f,
        .chroma_scale = 1.18f, .cloud_coverage = 0.55f, .rain_intensity = 0.0f,
        .wetness = 0.35f, .wind_strength = 0.35f, .plant_density = 0.70f
    }
};

typedef struct KvWeatherDelta {
    float rain;
    float wetness;
    float cloud_add;
    float fog_density_add;
    float fog_start_delta;
    float sun_mul;
    float wind_add;
} KvWeatherDelta;

static const KvWeatherDelta KV_WEATHER_TABLE[KV_WEATHER_COUNT] = {
    { 0.00f, 0.00f,  0.00f, 0.0000f,  0.0f, 1.00f, 0.00f }, /* SUN   */
    { 0.00f, 0.05f,  0.30f, 0.0003f, -1.0f, 0.72f, 0.15f }, /* CLOUD */
    { 0.75f, 0.85f,  0.48f, 0.0008f, -2.0f, 0.52f, 0.45f }, /* RAIN  */
    { 0.10f, 0.40f,  0.35f, 0.0012f, -3.0f, 0.58f, -0.10f }, /* FOG   */
    { 0.00f, 0.00f,  0.12f, 0.0000f,  0.0f, 0.94f, 0.95f }, /* WIND  */
    { 1.00f, 1.00f,  0.65f, 0.0012f, -3.0f, 0.38f, 1.20f }  /* STORM */
};

static const float KV_MAX_FOG_DENSITY     = 0.0040f;
static const float KV_MIN_FOG_START_M     = 16.0f;
static const float KV_MIN_BLOOM_THRESHOLD = 1.50f;
static const float KV_MAX_BLOOM_GAIN      = 0.10f;
static const float KV_WEATHER_LERP_RATE   = 0.35f;

static void srgb_to_oklab_cached(const float srgb[3], float out_lab[3]) {
    float lin[3];
    mu_srgb_to_linear3(srgb, lin);
    mu_lin_to_oklab(lin, out_lab);
}

static void lerp3(const float a[3], const float b[3], float t, float out[3]) {
    out[0] = mu_lerp(a[0], b[0], t);
    out[1] = mu_lerp(a[1], b[1], t);
    out[2] = mu_lerp(a[2], b[2], t);
}

static void lerp_oklab_to_lin(const float a[3], const float b[3], float t, float out_lin[3]) {
    float lab[3];
    lerp3(a, b, t, lab);
    mu_oklab_to_lin(lab[0], lab[1], lab[2], out_lin);
    out_lin[0] = out_lin[0] < 0.0f ? 0.0f : out_lin[0];
    out_lin[1] = out_lin[1] < 0.0f ? 0.0f : out_lin[1];
    out_lin[2] = out_lin[2] < 0.0f ? 0.0f : out_lin[2];
}

static float smoothstep01(float t) {
    float c = mu_clamp(t, 0.0f, 1.0f);
    return c * c * (3.0f - 2.0f * c);
}

void init_mood(KvMoodState *state) {
    MU_ASSERT(state != NULL);
    for (uint32_t i = 0; i < KV_MOOD_KEY_COUNT; ++i) {
        const KvMoodAuthorKey *src = &KV_MOOD_KEYS[i];
        KvMoodKeyLab *dst = &state->keys[i];
        dst->tod = src->tod;
        srgb_to_oklab_cached(src->sky_zenith, dst->sky_zenith);
        srgb_to_oklab_cached(src->sky_mid, dst->sky_mid);
        srgb_to_oklab_cached(src->sky_horizon, dst->sky_horizon);
        srgb_to_oklab_cached(src->sun_color, dst->sun_color);
        dst->sun_dir[0] = src->sun_dir[0];
        dst->sun_dir[1] = src->sun_dir[1];
        dst->sun_dir[2] = src->sun_dir[2];
        mu_vec3_normalize(dst->sun_dir, dst->sun_dir);
        srgb_to_oklab_cached(src->fog_color, dst->fog_color);
        srgb_to_oklab_cached(src->ambient_sky, dst->ambient_sky);
        srgb_to_oklab_cached(src->ambient_ground, dst->ambient_ground);
        srgb_to_oklab_cached(src->shadow_tint, dst->shadow_tint);
        dst->sun_intensity   = src->sun_intensity;
        dst->fog_start_m     = src->fog_start_m;
        dst->fog_density     = src->fog_density;
        dst->bloom_threshold = src->bloom_threshold;
        dst->bloom_gain      = src->bloom_gain;
        dst->exposure_ev     = src->exposure_ev;
        dst->chroma_scale    = src->chroma_scale;
        dst->cloud_coverage  = src->cloud_coverage;
        dst->rain_intensity  = src->rain_intensity;
        dst->wetness         = src->wetness;
        dst->wind_strength   = src->wind_strength;
        dst->plant_density   = src->plant_density;
    }
    state->tod           = 0.25f;
    state->vitality      = 0.50f;
    state->weather       = KV_WEATHER_SUN;
    state->weather_blend = 0.0f;
    eval_mood_sample(state, state->tod, state->weather, state->weather_blend,
                     state->vitality, &state->current);
}

void eval_mood_sample(const KvMoodState *state, float tod,
                      uint8_t weather, float weather_blend, float vitality,
                      KvMoodSample *out) {
    MU_ASSERT(state != NULL && out != NULL);
    float wrapped = tod - floorf(tod);
    uint32_t k0 = KV_MOOD_KEY_COUNT - 1u;
    uint32_t k1 = 0u;
    float span = 0.0f;
    float u = 0.0f;

    for (uint32_t i = 0; i < KV_MOOD_KEY_COUNT; ++i) {
        uint32_t next = (i + 1u) % KV_MOOD_KEY_COUNT;
        float t0 = state->keys[i].tod;
        float t1 = state->keys[next].tod;
        if (next == 0u) {
            if (wrapped >= t0 || wrapped < t1) {
                k0 = i;
                k1 = 0u;
                span = (1.0f - t0) + t1;
                u = (wrapped >= t0) ? (wrapped - t0) : ((1.0f - t0) + wrapped);
                break;
            }
        } else if (wrapped >= t0 && wrapped < t1) {
            k0 = i;
            k1 = next;
            span = t1 - t0;
            u = wrapped - t0;
            break;
        }
    }

    float t = smoothstep01(span > 1e-6f ? (u / span) : 0.0f);
    const KvMoodKeyLab *a = &state->keys[k0];
    const KvMoodKeyLab *b = &state->keys[k1];

    lerp_oklab_to_lin(a->sky_zenith, b->sky_zenith, t, out->sky_zenith);
    lerp_oklab_to_lin(a->sky_mid, b->sky_mid, t, out->sky_mid);
    lerp_oklab_to_lin(a->sky_horizon, b->sky_horizon, t, out->sky_horizon);
    lerp_oklab_to_lin(a->sun_color, b->sun_color, t, out->sun_color);
    lerp_oklab_to_lin(a->fog_color, b->fog_color, t, out->fog_color);
    lerp_oklab_to_lin(a->ambient_sky, b->ambient_sky, t, out->ambient_sky);
    lerp_oklab_to_lin(a->ambient_ground, b->ambient_ground, t, out->ambient_ground);
    lerp_oklab_to_lin(a->shadow_tint, b->shadow_tint, t, out->shadow_tint);

    lerp3(a->sun_dir, b->sun_dir, t, out->sun_dir);
    mu_vec3_normalize(out->sun_dir, out->sun_dir);

    float wb = mu_clamp(weather_blend, 0.0f, 1.0f);
    float vit = mu_clamp(vitality, 0.0f, 1.0f);
    uint32_t wi = (weather < KV_WEATHER_COUNT) ? (uint32_t)weather : 0u;
    const KvWeatherDelta *wd = &KV_WEATHER_TABLE[wi];

    out->sun_intensity   = mu_lerp(a->sun_intensity, b->sun_intensity, t)
                         * mu_lerp(1.0f, wd->sun_mul, wb);
    out->fog_start_m     = mu_lerp(a->fog_start_m, b->fog_start_m, t) + wd->fog_start_delta * wb;
    out->fog_density     = mu_lerp(a->fog_density, b->fog_density, t) + wd->fog_density_add * wb;
    out->bloom_threshold = mu_lerp(a->bloom_threshold, b->bloom_threshold, t);
    out->bloom_gain      = mu_lerp(a->bloom_gain, b->bloom_gain, t);
    out->exposure_ev     = mu_lerp(a->exposure_ev, b->exposure_ev, t);
    out->chroma_scale    = mu_lerp(a->chroma_scale, b->chroma_scale, t) * mu_lerp(0.92f, 1.08f, vit);
    out->cloud_coverage  = mu_clamp(mu_lerp(a->cloud_coverage, b->cloud_coverage, t) + wd->cloud_add * wb, 0.0f, 1.0f);
    out->rain_intensity  = mu_clamp(mu_lerp(a->rain_intensity, b->rain_intensity, t) + wd->rain * wb, 0.0f, 1.0f);
    out->wetness         = mu_clamp(mu_lerp(a->wetness, b->wetness, t) + wd->wetness * wb, 0.0f, 1.0f);
    out->wind_strength   = mu_clamp(mu_lerp(a->wind_strength, b->wind_strength, t) + wd->wind_add * wb, 0.0f, 2.0f);
    out->plant_density   = mu_clamp(mu_lerp(a->plant_density, b->plant_density, t) * mu_lerp(0.45f, 1.15f, vit), 0.0f, 1.0f);

    /* Enforce anti-haze contract (§4.6a) regardless of weather blend. */
    if (out->fog_start_m < KV_MIN_FOG_START_M)         out->fog_start_m = KV_MIN_FOG_START_M;
    if (out->fog_density > KV_MAX_FOG_DENSITY)         out->fog_density = KV_MAX_FOG_DENSITY;
    if (out->bloom_threshold < KV_MIN_BLOOM_THRESHOLD) out->bloom_threshold = KV_MIN_BLOOM_THRESHOLD;
    if (out->bloom_gain > KV_MAX_BLOOM_GAIN)           out->bloom_gain = KV_MAX_BLOOM_GAIN;

    /* Adaptive music stem gains: base always on, family stems wake with vitality. */
    out->music_stems[0] = 1.0f;
    out->music_stems[1] = smoothstep01((vit - 0.10f) * 3.0f);
    out->music_stems[2] = smoothstep01((vit - 0.35f) * 3.0f);
    out->music_stems[3] = smoothstep01((vit - 0.65f) * 3.0f);
    out->music_stems[4] = smoothstep01((vit - 0.85f) * 5.0f);
}

void step_mood(KvMoodState *state, float dt_sec, float tod_speed,
               uint8_t target_weather, float weather_intensity, float vitality) {
    MU_ASSERT(state != NULL);
    state->tod += dt_sec * tod_speed;
    state->tod -= floorf(state->tod);
    state->weather = (target_weather < KV_WEATHER_COUNT) ? target_weather : KV_WEATHER_SUN;
    float alpha = 1.0f - expf(-KV_WEATHER_LERP_RATE * dt_sec);
    state->weather_blend = mu_lerp(state->weather_blend, mu_clamp(weather_intensity, 0.0f, 1.0f), alpha);
    state->vitality = mu_clamp(vitality, 0.0f, 1.0f);
    eval_mood_sample(state, state->tod, state->weather, state->weather_blend,
                     state->vitality, &state->current);
}
