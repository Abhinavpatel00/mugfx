# Kilnvale / After the Rain Slang Shaders

> **Status:** Source-only. `slangc` is not on `PATH` in the authoring environment,
> so these files have **not** been compiled to SPIR-V or executed on a GPU yet.

| File | Stage | Notes |
|---|---|---|
| `shared.slang` | ABI | Extends `desktop/shaders/shared.slang` with `SlimeGpu` (64 B), `GpuMaterial` (48 B), `CullItem` (32 B), `GpuLight` (32 B), `DrawIndexedIndirectCmd`. |
| `cull_cluster.slang` | Compute | S1 frustum + reverse-Z Hi-Z cull (`cs_cull`), S2 log-Z `16×9×24` Clustered Forward+ light binning (`cs_cluster_cull`). |
| `scene_jelly.slang` | Gfx | VirtualMaterial Forward+ opaque + wet-ground roughness + hero jelly/glass shader (caustic crescent, crisp wet hotspot, Fresnel, depth-rejected refraction, tight wrap `<= 0.25`, start-distance fog). |
| `sky_clouds_rain.slang` | Gfx | Rayleigh/Mie + OKLab sky, Beer-powder phase helpers, instanced GPU rain streaks. |
| `post_oklab.slang` | Gfx | Optional Roberts hue-shifted outline, YCoCg-variance TAA (tightened on creature IDs), selective bloom, OKLab grading, `mu_tonemap_agx`, IGN dither, sRGB encode. |

Once `slangc` is installed, embed via the repository script:

```sh
python3 scripts/embed_shaders.py --out desktop/kilnvale/build/gen/shaders_kilnvale.h \
  desktop/kilnvale/shaders/cull_cluster.slang \
  desktop/kilnvale/shaders/scene_jelly.slang \
  desktop/kilnvale/shaders/sky_clouds_rain.slang \
  desktop/kilnvale/shaders/post_oklab.slang
```
