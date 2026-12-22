# Original Cozy Stylized World & Renderer Design on `mugfx`

> [!IMPORTANT]
> **Inputs & honesty notes before you read**
> - **No local reference path was provided** (`...(Put the local Slime Rancher copy path here)...`). Nothing below inspects, copies, or cites any game binary, asset, shader, or layout. Analysis draws purely from general stylized rendering and color-science principles.
> - **`# Constraints` was cut off** at the end of the prompt. Platform targets (120 FPS desktop, 60 FPS mobile) and MugFX's documented invariants are treated as binding; please reply with any missing constraints.
> - **Tension with your first message (`After the Rain`):** Your earlier plan targets a **dark wet post-storm floor, luminous round slimes, desktop-only Vulkan 1.3, ~10 draw calls, no mobile constraints**. This design prompt targets a **bright cozy world, non-slime creature families, full Clustered Forward+ / GPU-driven / TAA / GI / GTAO / volumetric pipeline, 120 FPS desktop + 60 FPS mobile**. Section 8 shows how to stage one codebase so both do not fight each other.
> - **No runtime claims:** Nothing here has been built or benchmarked. Numbers are **design budgets**, not measurements. `slangc` is not currently on `PATH` in this workspace, and Android hardware is not available here.

---

## 1. Visual Principles Analysis & Original Alternatives

| Domain | Likely Cozy-Stylized Principle | Why It Works Emotionally | Limitation of Naive Approach | Improved Original Alternative |
|---|---|---|---|---|
| **Color palette & harmony** | Analogous warm-midtone terrain + complementary cool shadow bounce + high-chroma focal creatures | Warm/cool complementarity feels inviting; low-chroma ground lets creatures pop instantly (instant readability = zero frustration) | Hardcoded sRGB palettes drift in brightness when hues change; darks turn muddy grey | Author all palettes in **OKLCH**, preconvert on CPU to linear/OKLab (`mu_srgb_to_oklab` once at build/keyframe load; only `mu_oklab_to_linear`, 16 ALU / 0 SFU, runs in shaders) |
| **Saturation strategy** | Desaturated large surfaces (0.12–0.35 C), saturated small pickups/creatures (0.55–0.85 C), reserved neon/gold for rewards | Guides attention silently without UI arrows; creates "candy bowl" delight when discovering rare creatures | High global saturation causes eye fatigue and kills focal hierarchy | Per-class chroma budgets + **OKLab saturation-preserving shoulder** in tone mapping so highlights glow creamy instead of clipping to neon yellow/white |
| **Value hierarchy** | Narrow, bright midtone ground (50–70% L) with crisp dark contact anchors (8–18% L) and luminous accents (80–95% L) | High key reads safe and cheerful; strong value separation preserves readability in motion | Uniform brightness flattens form (the exact washed-out failure in `squishy_creatures.png`) | Lock **3 distinct value bands** per biome + ≥3:1 key:fill ratio at midday (≥4:1 at golden hour), enforced by an offline shot gate |
| **Lighting philosophy** | Directional warm key + broad cool sky hemisphere + subtle rim separating creatures from foliage | Warm sun evokes comfort; cool sky fills feel like open air rather than a cave | Flat 1:1 key/fill turns 3D shapes into stickers | **Key + SH sky/ground bounce + stylized subsurface wrap** (tight wrap `≤0.25` on solids, translucent back-scatter only on leaves/ears/wings/gel) |
| **Indirect lighting / GI** | Smooth lifted shadows tinted toward sky/horizon rather than black | Avoids horror/grimdark mood; keeps exploration cozy even inside groves | Constant ambient ignores bounce color from warm rock or green meadows | **2-tier stylized GI**: baked/updated low-res irradiance SH probe volume (8×4×8 or clipmap) + screen-space height/color ground bounce in OKLab |
| **Shadow softness & AO** | Soft filtered sun shadows + strong grounded contact shadows under feet/props | Soft edges feel painterly and gentle; dark contact anchors stop characters from floating | Wide PCF blurs away grounding; vanilla SSAO darkens flat corners to dirty grey | **Cascaded shadow map (soft Vogel-disk PCF)** + short **screen-space contact shadow ray** + **hue-tinted GTAO** (never neutral black multiply) |
| **Bloom** | Soft wide halo around emissives, sun scatter, and specular glints | Gives magic/wonder to glowing berries, fireflies, and horizon light | Low threshold (1.0, knee 0.5) turns ordinary sunlit terrain milky | **High-threshold selective bloom** (threshold `1.4–1.8`, knee `0.15`, Karis average `mu_karis_weight`, gain `0.06–0.12`) fed only by HDR emissives & specular peaks |
| **Fog & aerial perspective** | Soft distance tint melting distant cliffs into the horizon sky | Adds scale and mystery ("what's over that hill?") | Exponential fog starting at 0 m veils hero subjects at 10–15 m | **Start-distance height fog** (`max(dist - fog_start, 0)`) blended in OKLab toward a slightly darker horizon hue, plus directional sun-scattering lobe |
| **Silhouette & edge language** | Chunky, rounded, asymmetric macro shapes; high ratio of curved-to-flat silhouettes | Round forms signal safety/friendliness; asymmetry signals life and personality | Pure black thick ink reads comic/harsh; zero edge reads blurry on busy grass | **Optional hue-shifted micro-contour** (Roberts depth+normal+ID, tinted 35% darker + cooler than surface) + view-dependent silhouette Fresnel rim |
| **Materials & BRDF** | Mostly high-roughness matte (0.55–0.92) for grass/wood/stone vs glossy/clearcoat accents (0.08–0.28) for creatures, water, dew, ceramic | Clear roughness contrast sells touchability ("clay, wood, dew, jelly") | Everything at uniform gloss 0.3 looks like cheap plastic | **Virtual material table** switching lightweight BRDF profiles: matte clay (`mu_burley_diffuse`), velvety foliage (`mu_sheen_brdf` + backlit `mu_translucency`), glazed ceramic (`mu_clearcoat_brdf`), gel/amber (`SSS + Fresnel + caustic`) |
| **Normal intensity** | Low-frequency gentle macro normals; painted/smoothed micro-detail | Avoids photoreal noise; keeps frames serene and readable at distance | High-frequency normal maps alias/shimmer in TAA and look gritty | **Tri-scale detail**: smooth sculpted vertex normals + soft painterly slope/cavity normals (≤0.35 strength) + specular anti-aliasing (Toksvig/roughness variance) |
| **Terrain & vegetation** | Sculpted sweeping terraces with stepped cliffs; clumped painterly leaf canopies using canopy-projected normals | Invites sightlines and traversal; clump normals make trees read as fluffy clouds of leaves | Noisy heightfields feel chaotic; flat alpha-card planes show harsh cross-seams | **Clumped sphere-normal foliage** + dual-tone sun/shadow canopy gradient + procedural grass blades bent by shared wind field + gentle rock bevels |
| **Sky & clouds** | Stylized clean gradient zenith→horizon with big puffy cumulus silhouettes | Sets emotional clock and frames landmarks | Harsh photo-real haze or noisy cirrus fights silhouette reads | **Analytic/LUT Rayleigh+Mie sky** + low-step raymarched **SDF-lit volumetric cloud layer** with soft silver-lining phase and shadow darkening cast onto terrain |
| **Animation, camera & feel** | Snappy anticipation, squash-and-stretch, overshoot spring settle, responsive camera with gentle lookahead | Makes moving itself joyful ("toyetic" kinesthetics) | Linear easing feels robotic; tight stiff camera hides horizon wonder | **Critically-underdamped spring rigs** on secondary motion + **2–4 frame anticipation/impact poses** + fixed 60 Hz sim with interpolated render + smooth framing camera that pulls back on vistas |
| **VFX philosophy** | Soft rounded particles, lingering sparkles on discoveries, clear color-coded silhouettes | Rewards curiosity with tactile delight without visual clutter | Sharp additive spark spam obscures creatures | **GPU ring-buffer particles** with soft depth-fade, curl-noise drift, OKLab lifetime ramp, and camera-facing squash along velocity |

---

## 2. Original World & Art Direction — **"Kilnvale"**

> A sunlit, wind-swept **terracotta-and-glaze storybook valley** carved by ancient tidal looms — painted like **hand-thrown stoneware, beeswax, woven linen, and blown glass** after the morning mist lifts.

### Visual Identity Pillars
1. **Material contrast triad:** Matte sun-baked terracotta / chalk limestone / woven moss (`roughness 0.72–0.94`) vs. **glazed ceramic ruins & brass wind-chimes** (`clearcoat 0.85, roughness 0.12–0.28`) vs. **living creatures** (felted wool, translucent sea-glass, lacquered chitin, paper-lantern ribs).
2. **Biome color scripts (OKLCH, never ad hoc):**
   - *Meadow Terraces (Day):* sage-ochre turf (`L 0.62, C 0.08`), warm cream limestone (`L 0.78, C 0.04`), cobalt-teal sky shadow (`L 0.34, C 0.09`).
   - *Amber Orchard (Golden Hour):* honey-apricot key, plum-indigo shadow bounce, soft peach-teal fog at >25 m.
   - *Tideglass Hollow (Twilight / Rain):* slate-teal wet stone (`L 0.28, C 0.07` — bridges smoothly into the *After the Rain* mood!), warm lantern brass (`L 0.85, C 0.16`), bioluminescent coral/mint creatures.
3. **Rule of 60-30-10:** 60% calm mid-value terrain/sky, 30% structured silhouettes (terraces, glazed arches, tufted cypresses), 10% vivid moving life, banners, blossoms, and chimes.

### Four Original Creature Families (Not Round Slimes)

| Family | Silhouette & Proportions | Material & Expressive Language | Procedural Personality |
|---|---|---|---|
| **Bellowkin** (Wind-bag moths) | Pear-shaped pleated linen body on two tiny stubby stilts, oversized twin accordion-ear sails (3× head height) | Matte woven cream body + translucent dyed ear membranes (`mu_translucency`); huge blinking button eyes | Shy ones fold sails tight and tiptoe sideways; bold ones puff up like tea kettles and hop into updrafts |
| **Clinkers** (Teacup tortoises) | Low wide scalloped ceramic shell carrying a hollow chime cavity + tiny tapered neck + stubby paddle feet | Glossy cracked-glaze shell (`clearcoat` + iridescent rim) vs. warm matte clay belly; expressive arched brow lids | Curious ones tap their shells to test echoes; sleepy ones tuck legs and roll gently downhill |
| **Spoolits** (Ribbon sprites) | Tall curved spindle torso wrapped in a trailing silk tail ribbon 2.5× body length, zero legs (bouncing spring coil base) | Soft anisotropic satin sheen + luminous thread core; wide tilted crescent eyes that track sounds | Playful ones braid their ribbons around signposts or chase drifting pollen; startled ones snap upright into a corkscrew |
| **Dewbelles** (Lantern beetles) | Three-segment articulated teardrop body, sweeping antler-calyx holding a floating glass nectar bead | Lacquered beetle back + refractive glass bead (`Fresnel + caustic crescent + inner emissive`); tiny expressive antennae | Greedy ones vibrate antennae faster near ripe blooms; trusting ones lower their bead to light dark hollows for you |

**Motion principles (shared procedural rig, no heavy mocap):**
- Every family has a **named squash/stretch tensor** + **2–3 spring chains** (ears/sails, tail ribbon, lantern bead, shell tilt).
- **Anticipation:** Before jumping/dashing/singing, compress 18–25% for 60–90 ms with eyes narrowing and lean-back torque.
- **Follow-through:** Landing triggers a damped second wobble at 0.35× amplitude + dust puff/ripple ring scaled by vertical impulse.
- **Eye rig:** Separate sclera/iris/eyelid geometry or UV-projected SDF eyes (see `toon_pipeline.c` / `nilo_toon.slang`) with saccades, blink timers, and look-at clamping toward player/food/sounds.

---

## 3. Original Gameplay Loop & Psychology

No vacuum cannon, no corrals, no poop-economy currencies. Core verb: **Listen, Resonate, Weave, Restore.**

1. **The Tuning Staff (Tactile Toy):** You carry a wooden-and-brass **wind chime staff** that records **3-note harmonic motifs** from the world (creatures humming, ceramic arches ringing in the wind, tidewater dripping). Playing a motif sends a visible ribbon-wave across the grass.
2. **Emergent Resonance Chemistry (Experimentation & Discovery):**
   - Different creature families react to pitch, tempo, and **simultaneous two-creature duets**: a *Clinker* bass chime + a *Bellowkin* breeze swell lifts a **pollen bridge** across a ravine; a *Dewbelle* bead lit beside a *Spoolit* thread reveals hidden **glaze glyphs** on old walls.
   - Because interactions come from a small rule table `(family_state, motif_feature, weather, terrain_mat) → response`, players discover surprises through curiosity rather than tutorial text.
3. **Symbiotic Trail Weaving (Player Creativity & Spatial Mastery):**
   - Instead of imprisoning creatures in pens, you plant **rest stops** (stepping stones, windbells, dew saucers, lantern perches) that form **living migration routes** across the valley.
   - Creatures voluntarily adopt routes that meet their needs (shelter, draft, echo, snack), visibly changing the ecosystem's bloom density, soundscape stems, and sky clarity (*vitality*!).
4. **The Living Fieldbook (Collection & Wonder):**
   - Discovery happens only by **observing or harmonizing**: sketching a creature's sleeping pose, recording its rain song, or witnessing a duet unlocks an illustrated plate, a musical stem, and a subtle new world clue.
5. **Progression & "One More Minute":**
   - Every 5–10 minutes a shifting weather window (sunbreak, golden breeze, lantern mist) wakes a different creature duet and shifts the terrain's acoustics.
   - Restoring a valley chime tower permanently lifts fog distance, unlocks a new biome harmony, and adds a layer to the adaptive music.

---

## 4. MugFX Full Architecture Overview

### Dual-Backend Reality (Real `mugfx` APIs)

| Layer | Desktop (`desktop/vk.h` + `desktop/fg.h`) | Mobile (`mobile/vk_mobile.h` + `mobile/fg_mobile.h`) |
|---|---|---|
| Vulkan baseline | **Vulkan 1.3** (dynamic rendering, Sync2, timeline semaphores, BDA, optional EDS3) | **Vulkan 1.1** TBDR (render passes + subpasses, static pipelines) |
| Descriptors | **1 bindless set**: `binding 0` 65 536 sampled, `binding 1` 256 samplers, `binding 2` 16 384 storage, `binding 3` whole `ARENA_DEVICE` `ByteAddressBuffer` | **Bindful fixed slots** (no descriptor indexing); bounded texture atlas / material array |
| Geometry | **Pulled geometry** from `g_data` (`binding 3`), per-frame data by BDA from `ARENA_TRANSIENT`, `draw_indirect_count` | Vertex/index buffer bind + `vk_mobile` scratch-buffer indirect expand (or small CPU-culled batches when draw count <250) |
| Frame graph | `fg.h` (`FG_SCHED_OPT` reorder, Sync2 wave barriers, transient heap aliasing, plan cache) | `fg_mobile.h` (`FG_READ_TILE_INPUT`, subpass fusion so G-buffer/lighting/tonemap stay in tile SRAM) |
| Push constants | `<= 256 B` (`PUSH(...)`, 16 B aligned) | `<= 128 B` safe baseline |
| Shaders | Slang -> SPIR-V via `scripts/embed_shaders.py` (`ShaderBlob` + `shader_load_blob()`) | Same Slang leaf math in `mu_lib/mu/shaders/*.slang`, compiled with bindful wrapper entrypoints |

### Frame Graph Order (Desktop 120 FPS Target — 8.33 ms Budget @ 1440p)

```mermaid
flowchart LR
    C1["1. C: Sim Upload & Wind/ToD LUT (0.15ms)"] --> C2["2. C: Frustum + Hi-Z Cull + Indirect Build (0.35ms)"]
    C2 --> G1["3. G: CSM Shadow Cascades (0.70ms)"]
    C2 --> G2["4. G: Depth Prepass + MotionVec + Normals (0.55ms)"]
    G2 --> C3["5. C: Hi-Z Pyramid Build (0.15ms)"]
    G2 --> C4["6. C: Clustered Light Binning 16x9x24 (0.20ms)"]
    G2 --> C5["7. C: Half-Res GTAO + Temporal (0.45ms)"]
    C3 --> C5
    G1 --> C6["8. C: Half-Res Volumetrics / Shafts (0.40ms)"]
    C4 --> G3["9. G: Forward+ Opaque + VirtualMat (2.10ms)"]
    G2 --> G3
    G1 --> G3
    C5 --> G3
    G3 --> G4["10. G: Sky + Volumetric Clouds (0.50ms)"]
    G3 --> G5["11. G: Transparent / Water / Gel / Glass (0.65ms)"]
    C6 --> G5
    G5 --> C7["12. C: GPU Particle Sim + Draw (0.30ms)"]
    G5 --> G6["13. G: Optional Roberts Outline (0.15ms)"]
    G6 --> G7["14. G: TAA Resolve (0.35ms)"]
    G7 --> G8["15. G: Bloom Pre/Down/Up (0.40ms)"]
    G8 --> G9["16. G: OKLab Grade + AgX/ACES + Dither + UI (0.38ms)"]
```
*Total desktop budget ≈ **7.78 ms** (~128 FPS headroom; leaves room for MSAA-off + TAA or 1080p high refresh). Note: `mu_lib` / `desktop/vk.h` supports every stage above via `FG_PASS`, `GPU_COMP`, `gpu_bar_compute_to_indirect`, `fg_history`, and `fg_sub_id`.*

### Mobile Frame Graph Variant (60 FPS Target — 16.6 ms Budget @ 1080p TBDR)
Fuse passes into **3–4 render passes** to keep bandwidth inside tile memory:
1. **Compute:** Frustum-only cull (skip Hi-Z feedback), cluster binning (`8×8×16`), particle step, 1×16 sky LUT update.
2. **Pass 1 (Shadow):** 1 primary cascade (1024²) + baked static far shadow map (updated on large sun-angle delta only).
3. **Pass 2 (Subpass-Fused Main, no MSAA):** Subpass 0 = Forward+ opaque + sky + foliage (half-res AO baked in vertex/ambient + cheap contact term); Subpass 1 = Water/gel/particles + ink edge (if enabled) reading `FG_READ_TILE_INPUT` color/depth; no separate full-res depth prepass unless overdraw >2.5×.
4. **Pass 3 (Post):** 3-mip bloom + optional lightweight TAA/FXAA + OKLab grade + stylized AgX/ACES + UI. *(Skip full GTAO and raymarched volumetric shafts on mobile; replace with baked cavity AO + analytical sun-cone haze.)*

### Memory Layout & Zero-Per-Frame-Alloc Discipline
- **Persistent `ARENA_DEVICE`:** Static pulled vertex/index streams (`32 B` `Vertex`: `float3 p, n; float2 uv`), static prop records, SDF/noise LUTs, baked SH probe volume, particle state ping-pong buffers, indirect draw command pool.
- **Per-frame `ARENA_TRANSIENT` (reset by `frame_begin`):** Dynamic creature/prop transforms (SoA or `64 B` `AnimInstance`), camera/frame UBO (`256 B`–`1 KB`), light array (`32 B` per punctual light), particle spawn commands, UI glyph batch (`text.h`).
- **Cache friendliness:** Align GPU structs to `16 B` (or `64 B` for per-cluster/indirect headers), keep hot CPU sim in SoA (`mu_columnar.h` / flat arrays), zero `malloc`/`free` in frame loops.

---

## 5. Renderer Subsystem Deep Dives (Deliverables 1–10 Each)

### S1. GPU-Driven Culling & Indirect Rendering

1. **Goal:** Render thousands of instanced props, foliage clumps, stones, and articulated creatures in minimal CPU time and ~6–12 indirect draws.
2. **Artistic reasoning:** Lush, handcrafted density (tufts, pebbles, blossoms, floating chimes) sells "living storybook world" without popping empty horizons.
3. **Math:** Frustum test via 6 normalized clip planes on world-space bounding sphere $(c, r)$: $\forall k \in [0,5], \; n_k \cdot c + d_k \ge -r$. Hi-Z occlusion projects the sphere AABB to NDC rect $[u_0,u_1]\times[v_0,v_1]$, picks mip $m = \lceil \log_2(\max(\Delta u \cdot W, \Delta v \cdot H)) \rceil$, and rejects (reverse-Z!) if $z_{\max}^{\text{sphere}} < \min_{4\text{ taps}} \text{HiZ}_m(u,v)$.
4. **Algorithm:** One compute kernel per draw bucket (`opaque_static`, `foliage_alpha`, `transparent`, `shadow_c0..c2`). Passing instances atomically append their instance ID to a visible list and increment `VkDrawIndirectCommand.instanceCount` (or `draw_indirect_count`).
5. **GPU pipeline:** `CS cull` → `gpu_bar_compute_to_indirect` → `draw_indirect_count` (desktop) / `draw_indirect` (fixed bucket count fallback).
6. **Slang pseudocode:**
```slang
struct DrawBucket { uint index_count, instance_count, first_index, vertex_offset, first_instance; };
struct CullItem   { float4 sphere_xyz_r; uint mesh_bucket; uint mat_id; uint flags; uint xform_id; };

[numthreads(64, 1, 1)]
void cs_cull(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= pc.item_count) return;
    CullItem it = g_items.Load<CullItem>(tid.x * sizeof(CullItem));
    if (!in_frustum(it.sphere_xyz_r, g_frame.planes)) return;
    if (pc.use_hiz != 0 && occluded_hiz_revz(it.sphere_xyz_r, g_frame.prev_vp, pc.hiz_tex)) return;
    uint slot;
    InterlockedAdd(g_cmds[it.mesh_bucket].instance_count, 1, slot);
    g_vis[g_bucket_base[it.mesh_bucket] + slot] = tid.x;
}
```
7. **C integration:** Check `gpu_caps(g).draw_indirect_count` at init. Pack `CullItem` (`32 B`, 16 B aligned) once on load; write dynamic xform deltas to `ARENA_TRANSIENT` (`buffer_info().address`). Use `FG_PASS` with explicit `fg_import_buffer(..., FG_RW_STORAGE)` → `FG_READ_INDIRECT`.
8. **Performance analysis:** 8 192 items = 128 workgroups of 64 threads; ~0.10–0.35 ms on desktop GPU, <20 KB of visible index list. Avoids CPU matrix traversal & redundant state binds.
9. **Mobile considerations:** On `vk_mobile.h` (Vulkan 1.1), avoid `draw_indirect_count` expansion overhead for tiny scenes; do frustum cull on CPU using SoA sphere arrays (SIMD-friendly, ~0.05 ms for 2K props) or compute without Hi-Z feedback (which stalls TBDR).
10. **Future improvements:** Meshlet/cluster culling (64-tri clusters) for dense cliff terrain; two-phase occlusion (prev-frame Hi-Z → draw → rebuild Hi-Z → redraw newly visible).

---

### S2. Clustered Forward+ Lighting & Virtual Material System

1. **Goal:** Support 64–256 local lights (lanterns, dew beads, blossoms, chime pulses) + clean transparency + flexible stylized materials with zero G-buffer bloat.
2. **Artistic reasoning:** Cozy worlds come alive at dusk when dozens of tiny warm lantern pools sit against cool teal shadows — and translucent ears/glass/water all need *the exact same* local lighting as opaque terrain.
3. **Math:** Logarithmic depth slicing for froxel slice $k \in [0, N_z - 1]$:
   $$z_k = z_n \cdot (z_f / z_n)^{k / N_z}, \quad k = \left\lfloor N_z \frac{\ln(-z_v / z_n)}{\ln(z_f / z_n)} \right\rfloor$$
   Cluster index `id = tile_x + tile_y * Nx + k * Nx * Ny`. Light AABB/sphere overlap tests against the froxel's view-space frustum bounds.
4. **Algorithm:**
   - Compute pass `cs_cluster_cull` (one group per tile or froxel slice) reads compact `GpuLight` array (`32 B`: `pos_radius`, `color_kind`), writes `(offset, count)` per cluster + packed `uint16_t`/`uint32_t` light index list.
   - **Virtual Material System:** Every surface stores only a `uint16_t mat_id` indexing a flat `GpuMaterial` table (`48 B` in `ARENA_DEVICE`: `albedo_oklch_or_tex`, `normal_rough_tex`, `profile_flags`, `params[4]` for sheen/clearcoat/SSS/emissive). One uber-shader dispatches by **material profile** (not giant texture binds) — keeping bindless/state changes minimal.
5. **GPU pipeline:** `cs_cluster_cull` → Forward+ opaque (`scene_hdr`, `normal_rough`, `motion`, `depth`) → Forward+ transparent (shares the *exact same* cluster buffer!).
6. **Slang pseudocode:**
```slang
struct GpuMaterial {
    uint  albedo_tex, detail_tex, profile, flags;
    float4 p0; /* x rough, y metallic_or_coat, z sss, w emissive */
    float4 base_oklab_alpha; /* precomputed OKLab linear or tint */
    float4 shadow_tint_oklab;
};

float3 eval_clustered_lights(float3 P, float3 N, float3 V, float view_z, uint2 px, GpuMaterial m) {
    uint2  tile  = px >> pc.tile_shift;
    uint   slice = clamp(uint(log(max(-view_z, pc.z_near) / pc.z_near) * pc.z_scale), 0u, pc.z_slices - 1u);
    uint   cid   = tile.x + tile.y * pc.tiles_x + slice * (pc.tiles_x * pc.tiles_y);
    uint2  range = g_cluster_grid[cid]; // offset, count
    float3 sum   = 0.0;
    for (uint i = 0; i < range.y; ++i) {
        GpuLight L = g_lights[g_light_indices[range.x + i]];
        sum += eval_stylized_profile(m, P, N, V, L); // matte / foliage / coat / gel
    }
    return sum;
}
```
7. **C integration:** Upload `GpuMaterial[]` once at init (`ARENA_DEVICE`); keep a hot SoA light pool on CPU (`pos`, `radius`, `color`, `kind`), sort/compact active lights into `ARENA_TRANSIENT` each frame.
8. **Performance analysis:** `16×9×24 = 3 456` clusters at 1440p; culling 128 lights takes ~0.12–0.22 ms. Forward+ avoids G-buffer bandwidth (saves ~6–10 GB/s at 120 FPS vs deferred) and naturally supports clearcoat/sheen/SSS.
9. **Mobile considerations:** Shrink grid to `8×8×16` (1 024 clusters), cap max lights per cluster to 16, skip divergent profile branches by sorting draw buckets by `profile` (matte / foliage / glazed / living), and use fixed-slot material textures packed into a 2D array or atlas (no descriptor indexing in `vk_mobile.h`).
10. **Future improvements:** Light cookies for lantern lattices; 2.5D bitmask depth culling inside froxels to eliminate light leaks behind thin cliffs.

---

### S3. Procedural Sky, Atmospheric Scattering & Volumetric Clouds / Lighting

1. **Goal:** Dynamic, luminous sky dome + billowy storybook cumulus + subtle sun-shaft beams drifting between clouds and arches.
2. **Artistic reasoning:** Sky occupies 25–45% of cozy vista frames and sets the emotional temperature (cool morning wonder → honey sunset nostalgia → safe lantern twilight).
3. **Math:**
   - **Rayleigh + Mie sky:** Single-scattering phase $P_R(\theta) = \frac{3}{16\pi}(1+\cos^2\theta)$, Cornette-Shanks Mie $P_M(\theta,g) = \frac{3(1-g^2)}{8\pi(2+g^2)}\frac{1+\cos^2\theta}{(1+g^2-2g\cos\theta)^{3/2}}$ with artistic ozone/horizon tint ramp blended in OKLab (reuse `mu_sky_minimal_gradient` as stylized fallback/blend).
   - **Volumetric clouds:** 2-layer Worley-Perlin density field (`mu_lib/mu/shaders/proc_clouds.slang` + `proc_voronoi.slang`), Beer-powder lighting $T = e^{-\sigma d}(1 - e^{-2\sigma d})$ so lit cloud tops stay fluffy and bright while bellies shift cool lavender/teal.
   - **Volumetric light shafts:** Half-res depth-aware raymarch (8–12 steps with IGN jitter `mu_dither_ign`) accumulating sun shadow-map visibility × Mie phase.
4. **Algorithm:** Transmittance LUT (`256×64`, rebuilt only when sun/weather changes) + Sky-View LUT (`192×108`, rebuilt when sun moves >0.1°). Volumetric clouds march 16–24 steps at **quarter/half-res** with temporal reprojection (1/16 Bayer pixel update per frame). Shafts march half-res + bilateral depth-upsample into transparent composite.
5. **GPU pipeline:** `CS sky_luts` (amortized) → `G sky` (fullscreen at far depth) → `CS clouds_half` (temporal) → `CS shafts_half` (blue-noise/IGN jitter + bilateral upsample).
6. **Slang pseudocode:**
```slang
float cloud_phase(float mu, float g) {
    float hg = (1.0 - g*g) / pow(max(1.0 + g*g - 2.0*g*mu, 1e-3), 1.5);
    return lerp(hg * 0.25, hg, 0.65); // soft double-lobe silver lining
}
float cloud_beer_powder(float tau) {
    float beer = exp(-tau);
    return beer * lerp(1.0, 1.0 - exp(-tau * 2.0), 0.7);
}
```
7. **C integration:** Store `sky_lut` (`FMT_RGBA16F`, static size `192×108`), `cloud_curr/prev` (`frame_shift = 2`), `shaft_curr` (`frame_shift = 1`). Swap `cloud_curr`/`cloud_prev` handles via `fg_history()`.
8. **Performance analysis:** LUTs ~0.03 ms amortized; quarter-res temporal clouds ~0.25–0.45 ms; half-res shafts ~0.30–0.45 ms.
9. **Mobile considerations:** Replace raymarched clouds with 2-layer parallax dome cards lit by `cloud_beer_powder` approximation using prebaked density atlas; replace shaft raymarch with analytical screen-space sun-flare / god-ray cones on hero arches.
10. **Future improvements:** Cloud shadow map projection onto terrain + dynamic lightning illumination inside storm cells.

---

### S4. Stylized GI Approximation

1. **Goal:** Give shadowed alcoves, tree canopies, and rock faces lively color bounce (warm terracotta under arches, green lift in meadows, cool sky on upward faces) with zero lightmap baking tools.
2. **Artistic reasoning:** Pure black shadows destroy coziness; flat grey ambient kills 3D volume. Hue-shifted indirect bounce makes images feel hand-painted by a lighting artist.
3. **Math:** L1 Spherical Harmonics (4 coefficients RGB = `float4` × 3 channels, or 12 half-floats per probe):
   $$E(\mathbf{n}) = c_0 + c_1 n_x + c_2 n_y + c_3 n_z$$
   Blended trilinearly from an `8×4×8` (or `12×6×12`) probe clipmap around the player, plus an **OKLab chromaticity bias** so deep shadow bounces shift gently toward cool violet/teal while never drifting grey.
4. **Algorithm:** Amortized update: update **1–2 probes per frame** via low-sample hemisphere trace/eval against the terrain heightfield, sky-view LUT, sun visibility, and nearby strong emissives (or update analytically from terrain zone albedo + sun color + canopy occlusion). Fall back smoothly to **hemisphere sky/ground gradient + zone bounce tint** outside clipmap.
5. **GPU pipeline:** `CS gi_probe_update` (1–2 probes/frame, ~0.05 ms) → sampled directly in Forward+ fragment shader (1 trilinear lookup = 8 probes or 1 `Texture3D` hardware trilinear per SH channel = **3 texture fetches**!).
6. **Slang pseudocode:**
```slang
float3 sample_stylized_gi(float3 P, float3 N) {
    float3 uvw = saturate((P - pc.gi_origin) * pc.gi_inv_size);
    float4 r = g_gi_r.SampleLevel(g_lin, uvw, 0);
    float4 g = g_gi_g.SampleLevel(g_lin, uvw, 0);
    float4 b = g_gi_b.SampleLevel(g_lin, uvw, 0);
    float4 sh = float4(1.0, N.x, N.y, N.z);
    float3 irr = max(float3(dot(r, sh), dot(g, sh), dot(b, sh)), 0.0);
    return irr * lerp(pc.shadow_chroma_lift, float3(1.0), saturate(N.y * 0.5 + 0.5));
}
```
7. **C integration:** 3 `Texture3D` `FMT_RGBA16F` images (`12×6×12` = ~60 KB total!). Zero CPU sync stall.
8. **Performance analysis:** ~0.05 ms update + 3 L1-cached 3D tex fetches per pixel (<0.10 ms). Huge visual payoff per byte.
9. **Mobile considerations:** Identical `Texture3D` L1 SH works natively on Vulkan 1.1 with **3 fetches** (or drop to 1 analytical sky/ground + biome-tint formula if ALU-bound).
10. **Future improvements:** Light-propagation between adjacent probes for cavern bounce; baked static visibility term per probe to kill outdoor-to-indoor light leaks.

---

### S5. Shadows, Contact Shadows & Stylized GTAO

1. **Goal:** Crisp-yet-soft sunlight shadows, rock-solid foot/prop grounding, and sculptural crevice darkening without dirty grey corners.
2. **Artistic reasoning:** Creatures bouncing across grass immediately look pasted-on without a dark contact pool directly beneath them and subtle occlusion where stones meet soil.
3. **Math:**
   - **Cascaded Shadow Maps (3 splits, reverse-Z):** Logarithmic/practical split scheme $\lambda = 0.75$ + texel-snapped frustum origin (eliminates shimmer while walking) + 8-tap rotated Vogel-disk PCF.
   - **Contact Shadows:** 4–6 short view-space march steps ($L_{\max} = 0.35\text{ m}$) toward sun against the depth buffer, softened by thickness threshold.
   - **GTAO (Ground-Truth Ambient Occlusion):** Slice-based horizon angle integral across 2 directions × 3 steps per direction at half-res:
     $$A = \frac{1}{\pi} \int_0^\pi \left( \cos n \cdot \sin h + \dots \right) d\phi$$
     **Stylized remap:** $\text{ao}_{\text{col}} = \text{lerp}(\text{zone\_ao\_tint}, 1.0, \text{pow}(A, k))$ (tints dark creases indigo/olive-brown instead of multiplying by black!).
4. **GPU pipeline:** `G shadow_c0..c2` (`D32F 2048²` or atlas) → `CS gtao_half` (IGN jitter) → `CS gtao_temporal_bilateral` → consumed in Forward+ opaque (`contact` computed inline or in `CS gtao_half`).
5. **Slang pseudocode:**
```slang
float contact_shadow(float3 view_pos, float3 L_view, float2 uv) {
    float step_len = 0.06;
    float3 p = view_pos + L_view * (0.02 + step_len * mu_dither_ign(uv * pc.res, pc.frame));
    for (int i = 0; i < 6; ++i) {
        p += L_view * step_len;
        float2 suv = project_view_to_uv(p);
        float  dz  = p.z - linearize_revz(g_depth.SampleLevel(g_pt, suv, 0));
        if (dz > 0.015 && dz < 0.25) return 0.25;
    }
    return 1.0;
}
```
6. **C integration:** One shadow atlas (`IMG_ATTACH | IMG_SAMPLED`), `gtao_curr/prev` (`frame_shift = 1`, `FMT_R8_UNORM` or `FMT_RG16F` with depth key), swap with `fg_history()`.
7. **Performance analysis:** 3 shadow cascades ~0.5–0.7 ms (static far cascade amortized every 2–4 frames when sun barely moves); half-res GTAO+temporal ~0.40–0.50 ms.
8. **Mobile considerations:** 1 primary 1024² cascade + baked static shadow map; skip screen-space GTAO and contact march, substitute **analytical blob shadow discs under creatures** + vertex-color base AO on props/terraces.
9. **Future improvements:** Multi-bounce colored GTAO approximation (Jimenez polynomial) to avoid over-darkening concave grass tufts.

---

### S6. Wind Animation, Stylized Water & GPU Particles

1. **Goal:** Everything sways cohesively in gusts; streams shimmer with depth-tinted clarity and shoreline foam; pollen, chime rings, splashes, and sparkles animate on the GPU.
2. **Artistic reasoning:** Secondary ambient motion makes a still screenshot feel breathable and alive ("Studio Ghibli wind in the grass").
3. **Math:**
   - **Shared wind field:** World-space travelling gust wave $\mathbf{w}(x,z,t) = \mathbf{d} \cdot \left(b + g \cdot \text{fbm}_2(x z \cdot 0.04 - \mathbf{d} t \cdot v)\right)$, weighted by vertex height $h^2$ so roots stay pinned.
   - **Water:** Beer-Lambert depth absorption $\exp(-d \cdot \sigma_{\text{rgb}})$, shore foam `smoothstep(foam_w, 0.0, water_depth)`, refracted background with depth reject, Fresnel sky reflection, caustic Voronoi cells (`mu_coastal_water_shade` extended).
   - **GPU particles:** Flat ring buffer (`16 384` slots, `32 B` `Particle`: `pos_age`, `vel_life`, `color_oklab_size`, `flags`). Curl-noise advection + gravity/buoyancy + velocity-aligned billboard stretch.
4. **GPU pipeline:** `CS particle_step` (updates living slots into compact draw buffer + indirect vertex/instance count) → `G water` (reads copied/history color+depth) → `G particles` (soft depth fade, additive/alpha).
5. **Slang pseudocode:**
```slang
float3 apply_wind(float3 world_p, float h_mask, float phase, float t) {
    float gust = sin(dot(world_p.xz, pc.wind_dir) * 0.32 - t * pc.wind_speed + phase);
    float flutter = sin(t * 4.5 + world_p.x * 2.1 + phase) * 0.25;
    float sway = (0.65 + 0.35 * gust + flutter) * pc.wind_strength * (h_mask * h_mask);
    return world_p + float3(pc.wind_dir.x * sway, -abs(sway) * 0.12, pc.wind_dir.y * sway);
}
```
6. **C integration:** CPU only appends small spawn requests (`ParticleSpawn`, `32 B`) into `ARENA_TRANSIENT` (rain, pollen, footstep dust, chime ripples). Zero CPU per-particle loops.
7. **Performance analysis:** 16 K particles ≈ 0.15–0.30 ms compute + draw; wind costs ~8 ALU in VS.
8. **Mobile considerations:** Cap particles to 2 048–4 096, disable curl noise (use cheap 2-sin turbulence), keep water refraction as simple screen-space offset or pure depth-tinted transparency.
9. **Future improvements:** Interactive grass bend field (`64×64` rolling `RG16F` height/bend texture centered on player) so creatures flatten meadows as they hop through.

---

### S7. Optional Stylized Outlines

1. **Goal:** Crisp, gentle silhouette contour toggled per style/accessibility without harsh black comic ink.
2. **Artistic reasoning:** Helps visually separate small vivid creatures from busy meadow tufts, especially on small screens or in motion.
3. **Math:** Reuse `mu_edge_roberts_depth`, `mu_edge_roberts_normal`, `mu_edge_roberts_id` (`mu_lib/mu/shaders/stylized.slang` + `npr_ink.slang`), combined with distance fade `1 - smoothstep(18, 45, dist)` so distant hills stay airy.
4. **Algorithm:** Fullscreen pass sampling `depth`, `normal_rough`, and `object_id` (only when enabled). Tint outline color by mixing `surface_albedo * 0.38` with cool horizon shadow hue (never pure black).
5. **GPU pipeline:** Optional `G outline` between `particles` and `TAA` (if dead/disabled, `fg.h` automatically culls it!).
6. **Slang pseudocode:**
```slang
float edge = max(mu_edge_roberts_depth(d0,d1,d2,d3, dc, pc.d_thresh),
                 mu_edge_roberts_id(id0,id1,id2,id3, 0.1));
edge *= (1.0 - smoothstep(pc.fade_start, pc.fade_end, lin_d)) * pc.ink_strength;
float3 ink = lerp(col * 0.42, pc.cool_shadow_tint, 0.35);
return lerp(col, ink, saturate(edge));
```
7. **C integration:** One bit in `RenderConfig.flags`; `FG_PASS` skipped completely when off.
8. **Performance analysis:** ~0.12–0.18 ms at 1440p; 0 ms when off.
9. **Mobile considerations:** Off by default on low-tier mobile; on mid/high mobile use inverted-hull outline **only** on player + hero creatures (already implemented in `toon_pipeline.c` / `nilo_toon.slang`) — much cheaper bandwidth than fullscreen Roberts!
10. **Future improvements:** Velocity/importance-modulated ink width so distant clutter drops edges while interacted creatures sharpen subtly.

---

### S8. HDR Post: Temporal AA, Soft Stylized Bloom, OKLab Grading & Stylized ACES/AgX

1. **Goal:** Rock-steady crisp edges on grass/glints, silky creamy highlights, and coherent mood grading across every time of day.
2. **Artistic reasoning:** Traditional ACES desaturates bright oranges/pinks slightly too aggressively for Pixar/Ghibli looks; **AgX-inspired inset + OKLab chroma preservation** keeps sunlit peaches, turquoise pools, and glowing berries luscious.
3. **Math:**
   - **TAA (stylized-safe):** Halton(2,3) 8-phase subpixel jitter. Reproject `prev_uv = uv - velocity`. Clamp history in **YCoCg variance box** ($\mu \pm \gamma\sigma$, $\gamma = 1.25$ on terrain, tightened to $0.75$ when `is_creature` ID bit set so expressive eyes and squash edges **never ghost**!). Blend $\alpha = 0.08$ static, up to $0.35$ on high motion/disocclusion.
   - **Bloom:** 5-mip separable 13-tap down / 9-tap tent up (`mu_bloom_threshold`, `mu_karis_weight`, `mu_bloom_downsample13`, `mu_bloom_upsample9` already in `post.slang`!). Threshold `1.5`, knee `0.15`, gain `0.08`.
   - **OKLab Grading:** Convert linear HDR → OKLab (`mu_linear_to_oklab`), apply shadow/mid/highlight lift-gamma-gain (split-tone warm sun / cool shadow), hue-locked saturation curve, soft gamut compress back via `mu_oklab_to_linear`.
   - **Tone Mapping:** `mu_tonemap_agx` (or stylized ACES inset) with gentle warm shoulder compression + subtle `mu_dither_ign` before 8-bit UNORM sRGB encode.
4. **GPU pipeline:** `G taa_resolve` (reads `hdr_curr`, `fg_history(taa_prev)`, `motion`, `depth`, `id`) → `G bloom_pre/dn×4/up×4` (`frame_shift = 1`) → `G composite` (grade + tonemap + vignette + dither + sRGB encode) → `G ui` (`LOAD_KEEP`).
5. **Slang pseudocode:**
```slang
float3 stylized_grade_and_tonemap(float3 hdr, float2 px, float2 uv) {
    float3 bloom = g_bloom.SampleLevel(g_lin, uv, 0).rgb;
    float3 c = (hdr + bloom * pc.bloom_gain) * exp2(pc.exposure_ev);
    c = mu_tonemap_agx(c); // creamy highlights without neon clip
    float3 lab = mu_linear_to_oklab(max(c, 0.0));
    lab.x = pow(max(lab.x, 0.0), pc.luma_gamma);
    float2 tint = lerp(pc.shadow_ab, pc.highlight_ab, smoothstep(0.15, 0.85, lab.x));
    lab.yz = lab.yz * pc.chroma_scale + tint;
    float3 graded = max(mu_oklab_to_linear(lab), 0.0);
    graded = mu_vignette(graded, uv, 0.78, 0.45);
    return mu_linear_to_srgb(mu_dither_ign(graded, px, 1.0 / 255.0));
}
```
6. **C integration:** Ping-pong `taa_a`/`taa_b` (`FMT_RGBA16F`, `IMG_ATTACH | IMG_SAMPLED`), `motion` (`FMT_RG16F`). Reuse `desktop/shaders/frame.slang` pattern for bloom mip views via `fg_sub_id(FG_SUB_MIP(...))`.
7. **Performance analysis:** TAA ~0.30–0.40 ms, Bloom ~0.35–0.45 ms, Composite ~0.15 ms (total ~0.85–1.0 ms @ 1440p).
8. **Mobile considerations:** Prefer **FXAA/CAS** (`mu_cas_sharpen`) or **half-weight TAA without variance-box 9-tap** if bandwidth-bound; drop bloom to 3 mips starting at quarter-res (`frame_shift = 2`); prebake OKLab grade + tonemap into a single `32³` 3D LUT (`1` fetch in composite — eliminates `cbrt` ALU completely!).
9. **Future improvements:** Separate reactive mask written by particles, water foam, and creature eyes so TAA never blurs fast facial expressions.

---

### S9. Dynamic Time of Day & Weather

1. **Goal:** One smooth table-driven clock transforming the entire valley from crisp dawn → sunny meadow → honey dusk → lantern mist/rain with zero duplicated assets.
2. **Artistic reasoning:** Watching the same grove turn from cool dew to blazing apricot to twinkling indigo gives players effortless wonder and rewards lingering in places they love.
3. **Math:** Piecewise Hermite/cosine interpolation of `MoodKey` structs across `tod ∈ [0, 1)` **in OKLab space** (so dawn-to-noon never passes through muddy green-grey!), blended by `weather_weight`:
   `final_key = lerp_oklab(tod_key, weather_override, weather_intensity)`.
4. **Algorithm:** CPU computes 1 flat `MoodUniform` struct (`~256 B`) every frame driving: sun direction/color, SH sky/ground energy, fog start/density/color, cloud coverage/thickness, wind speed, surface `wetness` (darkens albedo + lowers roughness + puddle mask), bloom gain, exposure EV, and audio stem gains.
5. **GPU pipeline:** Zero extra passes! Read as push/UBO by sky, clouds, Forward+, water, wind, particles, GI, and composite.
6. **Slang pseudocode:**
```slang
float3 apply_wetness(float3 albedo, inout float rough, float wet_mask, float wetness) {
    float w = saturate(wet_mask * wetness);
    albedo = lerp(albedo, albedo * albedo * 1.15, w * 0.55); // darkened internal scatter
    rough  = lerp(rough, 0.08, w);
    return albedo;
}
```
7. **C integration:** Pure C99 module `src/sim/mood.c` (no Vulkan, testable offline!). Precompute `MoodKey` colors to OKLab once at init.
8. **Performance analysis:** <0.01 ms CPU, 0 extra GPU passes.
9. **Mobile considerations:** Identical — wet-ground puddles work cheaply via 1 noise threshold + roughness modulation.
10. **Future improvements:** Per-zone weather microclimates (e.g., misty hollow while ridges stay sunlit) driven by a low-res 2D weather mask texture.

---

## 6. Key Performance Budgets & Hardware Reality

| Target | Desktop (1440p, 120 FPS = 8.33 ms) | Mobile (1080p, 60 FPS = 16.6 ms TBDR) |
|---|---|---|
| CPU sim + cull prep | ≤ 1.5 ms (fixed 60 Hz, interp render) | ≤ 2.5 ms |
| Indirect / Cull + Cluster | ≤ 0.55 ms | ≤ 0.8 ms (no Hi-Z, smaller grid) |
| Shadows | ≤ 0.70 ms (3 cascades, amortized far) | ≤ 1.5 ms (1 cascade + baked static) |
| Depth Pre + GTAO / Shafts | ≤ 1.40 ms | skipped (baked AO + analytical haze) |
| Forward+ Opaque + Transp + Water | ≤ 3.25 ms | ≤ 9.0 ms (subpass-fused in tile SRAM) |
| Sky + Clouds + Particles | ≤ 0.80 ms | ≤ 1.8 ms (dome cards + ≤4K particles) |
| TAA + Bloom + OKLab Grade + UI | ≤ 0.88 ms | ≤ 2.0 ms (32³ LUT + 3-mip bloom) |
| **Total GPU** | **~7.6 ms (margin ~0.7 ms)** | **~15.1 ms (margin ~1.5 ms)** |

*No benchmark has been run yet. Never trust host lavapipe timings as GPU numbers.*

---

## 7. MugFX C Integration & Repo Structure

Keep strict separation between pure-C simulation, desktop backend (`vk.h`/`fg.h`), and future mobile backend (`vk_mobile.h`/`fg_mobile.h`):

```
kilnvale/  (or sibling app repo keeping mugfx as submodule, per AGENTS.md)
  src/
    sim/          # pure C99, zero Vulkan/GLFW — tested under ASan+UBSan
      mood.h/.c     # OKLab ToD + weather keyframe tables (S9)
      world.h/.c    # terraces, heightfield, prop scatter, vitality
      creature.h/.c # SoA pool, 4 families, spring rigs, motif reaction FSM
      player.h/.c   # movement, Tuning Staff 3-note recorder, rest stops
      fieldbook.h/.c# observation-driven discovery bitsets
      save.h/.c     # mu_save chunks + versioning
    gfx/          # backend-agnostic draw list + VirtualMaterial table
      gfx_api.h     # scene packet + RenderConfig (desktop & mobile impls)
      desktop/      # vk.h + fg.h: indirect, Hi-Z, Clustered, TAA, GTAO
      mobile/       # vk_mobile.h + fg_mobile.h: TBDR subpass-fused path
    shaders/      # thin desktop/mobile wrappers over mu_lib/mu/shaders/*.slang
      cull.slang  cluster.slang  sky_luts.slang  clouds.slang
      gtao.slang  shafts.slang   forward_plus.slang  water.slang
      particles.slang  outline.slang  taa.slang  post_oklab.slang
```

**Reusing existing `mu_lib` / `mugfx` assets (verified in tree):**
- Shaders: `mu_srgb_to_oklab` / `mu_linear_to_oklab` / `mu_oklab_to_linear` (`common.slang`), `mu_burley_diffuse` / `mu_clearcoat_brdf` / `mu_sheen_brdf` / `mu_translucency` (`lighting.slang`), `mu_tonemap_agx` / `mu_bloom_threshold` / `mu_karis_weight` / `mu_bloom_downsample13` / `mu_bloom_upsample9` / `mu_dither_ign` / `mu_cas_sharpen` (`post.slang`), `mu_edge_roberts_*` / `mu_sky_minimal_gradient` (`stylized.slang`), `proc_clouds.slang`, `proc_voronoi.slang`.
- C: `mu_pcg.h`, `mu_save.h`, `mu_audio.h` (needs `miniaudio.h` vendored), `mu_shapes.h`, `mu_columnar.h`, `mu_spatial_hash3.h`, `mu_camera.h`, `desktop/text.h`, `desktop/nk_ui.h`.

---

## 8. Reconciling This Plan with *After the Rain* (Decision Gate)

You now have two distinct creative specs in one thread:

| Dimension | Plan A: *After the Rain* (Msg 1) | Plan B: *Kilnvale* (Msg 2) |
|---|---|---|
| Mood & Palette | Dark wet post-storm, luminous slimes | Sunlit ceramic/felt cozy valley (with twilight/rain weather state) |
| Creatures | 3 round deformable slime species | 4 original articulated families (Bellowkin, Clinker, Spoolit, Dewbelle) |
| Renderer Scope | ~10 draw calls, basic shadow/jelly/rain/post | Full Clustered Forward+, GPU-driven, Hi-Z, GTAO, clouds, GI, TAA |
| Platform Target | Desktop only for MVP | 120 FPS desktop + 60 FPS mobile |

**Recommended path (one clean sequence, zero wasted work):**
1. **Do NOT build Clustered Forward+ / Hi-Z / GTAO / TAA before a single hero creature looks and feels magical.**
2. Use the **bright-to-rain mood script** (`mood.c` with OKLab keyframes) so *one* renderer achieves both sunny cozy terraces **and** dark wet post-storm scenes via data, not rewrites.
3. Stage the renderer cleanly:
   - **Stage 1 (Look & Feel Gate):** Static props + 1 hero creature + VirtualMaterial + OKLab grade + AgX + high-threshold bloom + start-distance fog + shadow map + shot-stats regression gate.
   - **Stage 2 (Scale & Motion):** GPU-driven frustum cull + indirect draw + wind + GPU particles + procedural sky LUT + stylized water.
   - **Stage 3 (Lighting Depth):** Clustered Forward+ (`16×9×24`), L1 SH GI clipmap, contact shadows, half-res GTAO, TAA with ID variance clamp.
   - **Stage 4 (Atmosphere & Mobile):** Temporal volumetric clouds/shafts + `vk_mobile` / `fg_mobile` TBDR subpass path + `32³` LUT grade.
