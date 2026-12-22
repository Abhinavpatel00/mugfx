#include "shot_stats.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static float luma_from_u8(uint8_t r, uint8_t g, uint8_t b) {
    float rf = (float)r * (1.0f / 255.0f);
    float gf = (float)g * (1.0f / 255.0f);
    float bf = (float)b * (1.0f / 255.0f);
    return 0.2126f * rf + 0.7152f * gf + 0.0722f * bf;
}

void compute_shot_stats_rgba8(const uint8_t *rgba, uint32_t w, uint32_t h,
                              const float fog_rgb[3], float min_local_contrast,
                              KvShotStats *out) {
    uint32_t hist[256] = { 0 };
    uint32_t total = w * h;
    uint32_t fog_hits = 0u;
    float fr = fog_rgb ? fog_rgb[0] : 0.28f;
    float fg = fog_rgb ? fog_rgb[1] : 0.34f;
    float fb = fog_rgb ? fog_rgb[2] : 0.46f;

    for (uint32_t i = 0; i < total; ++i) {
        const uint8_t *px = &rgba[i * 4u];
        float l = luma_from_u8(px[0], px[1], px[2]);
        int bin = (int)(l * 255.0f + 0.5f);
        if (bin < 0) bin = 0;
        if (bin > 255) bin = 255;
        hist[bin]++;

        float dr = fabsf((float)px[0] * (1.0f / 255.0f) - fr);
        float dg = fabsf((float)px[1] * (1.0f / 255.0f) - fg);
        float db = fabsf((float)px[2] * (1.0f / 255.0f) - fb);
        if (dr <= 0.10f && dg <= 0.10f && db <= 0.10f) fog_hits++;
    }

    uint32_t c5 = total / 20u, c50 = total / 2u, c95 = (total * 19u) / 20u;
    uint32_t acc = 0u;
    out->p5_luma = 0.0f; out->p50_luma = 0.0f; out->p95_luma = 1.0f;
    int got5 = 0, got50 = 0, got95 = 0;
    for (uint32_t b = 0; b < 256u; ++b) {
        acc += hist[b];
        float v = (float)b / 255.0f;
        if (!got5 && acc >= c5)   { out->p5_luma = v; got5 = 1; }
        if (!got50 && acc >= c50) { out->p50_luma = v; got50 = 1; }
        if (!got95 && acc >= c95) { out->p95_luma = v; got95 = 1; }
    }

    /* Mean 3x3 high-pass energy |L - blur3x3(L)| over interior pixels. */
    double hp_sum = 0.0;
    uint32_t hp_n = 0u;
    if (w >= 3u && h >= 3u) {
        for (uint32_t y = 1u; y + 1u < h; ++y) {
            for (uint32_t x = 1u; x + 1u < w; ++x) {
                float blur = 0.0f;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const uint8_t *q = &rgba[((y + (uint32_t)dy) * w + (x + (uint32_t)dx)) * 4u];
                        blur += luma_from_u8(q[0], q[1], q[2]);
                    }
                }
                blur *= (1.0f / 9.0f);
                const uint8_t *cp = &rgba[(y * w + x) * 4u];
                hp_sum += (double)fabsf(luma_from_u8(cp[0], cp[1], cp[2]) - blur);
                hp_n++;
            }
        }
    }

    out->fog_collapse = total > 0u ? (float)fog_hits / (float)total : 0.0f;
    out->mean_local_hp = hp_n > 0u ? (float)(hp_sum / (double)hp_n) : 0.0f;
    out->pass_darks    = (out->p5_luma <= 0.12f);
    out->pass_fog      = (out->fog_collapse <= 0.15f);
    out->pass_contrast = (out->mean_local_hp >= min_local_contrast);
    out->pass_all      = (out->pass_darks && out->pass_fog && out->pass_contrast);
}

#ifdef KV_SHOT_STATS_MAIN
#define STB_IMAGE_IMPLEMENTATION
#include "../../../desktop/external/stb_image.h"

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <image.png> [fog_r fog_g fog_b] [min_hp]\n", argv[0]);
        return 2;
    }
    float fog[3] = { 0.28f, 0.34f, 0.46f };
    float min_hp = 0.015f;
    if (argc >= 5) {
        fog[0] = (float)atof(argv[2]);
        fog[1] = (float)atof(argv[3]);
        fog[2] = (float)atof(argv[4]);
    }
    if (argc >= 6) min_hp = (float)atof(argv[5]);

    int w = 0, h = 0, comp = 0;
    unsigned char *img = stbi_load(argv[1], &w, &h, &comp, 4);
    if (!img) {
        fprintf(stderr, "ERROR: cannot load %s\n", argv[1]);
        return 2;
    }
    KvShotStats st;
    compute_shot_stats_rgba8(img, (uint32_t)w, (uint32_t)h, fog, min_hp, &st);
    stbi_image_free(img);

    printf("shot: %s (%dx%d)\n", argv[1], w, h);
    printf("  luma p5=%.3f p50=%.3f p95=%.3f  [%s]\n",
           st.p5_luma, st.p50_luma, st.p95_luma, st.pass_darks ? "PASS" : "FAIL");
    printf("  fog_collapse=%.3f (<=0.150)  [%s]\n",
           st.fog_collapse, st.pass_fog ? "PASS" : "FAIL");
    printf("  local_contrast=%.4f (>=%.4f) [%s]\n",
           st.mean_local_hp, min_hp, st.pass_contrast ? "PASS" : "FAIL");
    return st.pass_all ? 0 : 1;
}
#endif
