/* desktop/kilnvale/shaders/sky_clouds_rain.slang
 * S3: Rayleigh/Mie + OKLab sky & Beer-powder cumulus clouds.
 * S6: Instanced GPU rain streaks + Beer-Lambert water depth fade/foam.
 * SOURCE ONLY — requires slangc to compile to SPIR-V.
 */
#include "shared.slang"

float cloud_phase(float mu, float g)
{
    float g2 = g * g;
    float hg = (1.0 - g2) / pow(max(1.0 + g2 - 2.0 * g * mu, 1e-3), 1.5);
    return lerp(hg * 0.25, hg, 0.65);
}

float cloud_beer_powder(float tau)
{
    float beer = exp(-tau);
    return beer * lerp(1.0, 1.0 - exp(-tau * 2.0), 0.70);
}

float3 rayleigh_mie_sky(float3 dir, float3 sun_dir, float3 zenith, float3 mid_sky,
                        float3 horizon, float3 sun_color, float cloud_cov)
{
    float3 base = mu_sky_minimal_gradient(dir, sun_dir, zenith, mid_sky, horizon, sun_color);
    float  mu   = dot(dir, sun_dir);
    float  mie  = cloud_phase(mu, 0.72) * 0.08;
    float3 dark_overcast = lerp(base, base * float3(0.42, 0.48, 0.56), cloud_cov * 0.75);
    return dark_overcast + sun_color * mie * (1.0 - cloud_cov * 0.8);
}

struct RainPush
{
    float4x4 view_proj;
    float4   cam_pos_time; /* xyz anchor, w time */
    float4   wind_rain;    /* xz wind, y fall speed, w rain_intensity */
};

[[vk::push_constant]] RainPush pc_rain;

struct RainVsOut
{
    float4 clip : SV_Position;
    float  alpha : TEXCOORD0;
};

[shader("vertex")]
RainVsOut vs_rain_streak(uint vid : SV_VertexID, uint iid : SV_InstanceID)
{
    uint h = iid * 747796405u + 2891336453u;
    float rx = float(h & 0x3FFu) / 1023.0 - 0.5;
    float ry = float((h >> 10) & 0x3FFu) / 1023.0;
    float rz = float((h >> 20) & 0x3FFu) / 1023.0 - 0.5;

    float box_r = 28.0;
    float box_h = 18.0;
    float t = pc_rain.cam_pos_time.w;
    float fall = frac(ry - t * pc_rain.wind_rain.y / box_h);

    float3 p = pc_rain.cam_pos_time.xyz + float3(rx * box_r * 2.0, fall * box_h - 2.0, rz * box_r * 2.0);
    p.xz += pc_rain.wind_rain.xz * (1.0 - fall) * 1.4;

    float corner_y = (vid & 1u) != 0u ? -0.45 : 0.45;
    float corner_x = (vid >= 2u) ? 0.012 : -0.012;
    p += float3(corner_x, corner_y, 0.0);

    RainVsOut o;
    o.clip = mul(pc_rain.view_proj, float4(p, 1.0));
    o.alpha = pc_rain.wind_rain.w * 0.35;
    return o;
}

[shader("fragment")]
float4 fs_rain_streak(RainVsOut i) : SV_Target0
{
    return float4(0.70, 0.82, 0.96, i.alpha);
}
