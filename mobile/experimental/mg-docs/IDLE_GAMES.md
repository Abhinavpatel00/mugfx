# Beautiful idle games to build with `mg`

## The fit is not a coincidence

Ralph Potter's *Modern Mobile GPU Architecture* slide describing the dominant mobile workload is,
word for word, a profiler trace of an idle game:

> "Layered 2D UI — stacked, often semi-transparent panels, text, and widgets, not complex 3D scenes.
> Geometry processing matters less. Fragment shading and hidden-surface removal matter more — many
> overlapping, blended layers make **overdraw the dominant cost**. Bursty and event-driven — rendering
> fires in response to touch, scroll, and animation, not a continuous simulation loop."

`mg` was designed around that. An idle game is the genre that produces it *without trying*: a dozen
translucent panels, a thousand quads, no geometry worth optimising, frames that only change when the
player touches something. You would have to work to make a game that fits this API worse.

Which means the interesting question is not "does it run" but **"where does the beauty come from when
you have no compute, four textures per material, and a bandwidth bill?"** That is what this document
answers.

---

## Three constraints to design around, honestly

### 1. There is no text rendering yet

An idle game is 40 % numbers. Today you would build a glyph atlas — one texture, one quad per glyph,
thousands of draws — and `mg` handles that fine (**10 000 draws at 60 fps** is the measured figure
this API was built from). But there is a problem before the first line of code:

**`MgTexDesc.mips` must be 1.** There is no mip chain and no generation. A glyph atlas sampled below
1:1 will alias and shimmer as panels scale, and text is the one thing where that is fatal.

So: **build mip-chain support before you build the UI.** That is the single most valuable addition to
`mg` for this genre, ahead of anything clever.

### 2. No compute — and that is correct here

Idle games are CPU simulations that happen to draw. Keep the state in C, in `double`, where a
number can reach 1e40 without anyone caring. Send the GPU **formatted text and small floats**, never a
bignum, never a per-frame particle sim you could have done on the CPU.

This is also what the measurements say to do: CPU culling plus indexed draws beat the fully
GPU-driven path on the same Adreno device (121 FPS / 2.02 W against 84 FPS / 3.84 W, with a thermal
cliff at four minutes for the GPU path). An idle game that runs for thirty minutes on a phone is the
worst possible place to be on the wrong side of that number.

### 3. Thermal and battery are the real budget

Idle games are the thermally hardest genre on the platform: long sessions, screen on, a player who
leaves it running on a desk. Two rules fall out of the research:

- **30 fps is plenty for this genre**, and a frame that did not change does not need a new draw. The
  workload is bursty by nature — lean into it rather than aiming for a solid 60.
- Optimise against a **locked, sustainable clock** and measure for 30 minutes, not 30 seconds. A
  concept that needs constant full-screen overdraw to look alive will not survive the hour.

Which pushes the design toward: **few layers, large, beautiful ones** rather than many small ones.

---

## The beauty kit

Six techniques that make these games look expensive and cost almost nothing. All six work today.

### 1. Half-res offscreen, linearly upsampled — free soft glow

The cheapest "bloom" there is, and it needs no blur: render the glowing layers into a pass at half
resolution, then composite it additively at full size. `MG_LINEAR` magnification does the blur for
free, and the bilinear softening is exactly what light wants.

```c
MgPass glow = mg_pass(d, &(MgPassDesc){
    .name = "glow",
    .color = { { .fmt = MG_RGBA8, .load = MG_CLEAR, .store = MG_STORE } },
    .color_count = 1, .depth = MG_FMT_NONE,
    .width = W / 2, .height = H / 2,        // the pass is smaller than the window
    .subpass_count = 1,
});
MgTex glow_tex = mg_pass_output(d, glow);
```

Then a composite pipe with `MG_BLEND_ADD` samples `glow_tex`. One extra pass, a quarter of the pixels,
and the scene looks lit rather than painted.

*(This path was silently broken until now: the pass images were built at `width/height` but the
viewport and render area were recorded at window size. Fixed in this revision — a half-res pass now
renders into its own extent.)*

### 2. A palette ramp in material slot 1

A 1×64 or 1×256 gradient texture, sampled with `x = t`. It buys you time-of-day, heat, growth stage,
rarity, damage — **all of it with zero shader variants and zero extra pipes**, because the ramp is
just another texture in the four you already have.

```glsl
vec3 ramp(float t) { return texture(u_tex[1], vec2(t, 0.5)).rgb; }
```

This is the single highest beauty-per-byte trick in the document. Idle games are about *change over
long time*; a ramp texture is how you show a hundred hours of change in one lookup.

### 3. Additive for light, and it sorts for free

`MG_BLEND_ADD` is order-independent, so light layers coalesce into one run and need no
`MG_DRAW_ORDERED`. Stack them: caustics, sparks, embers, stars, glow cores. Additive overdraw is the
overdraw a tile-based GPU is least bad at, and it is the most forgiving thing to author — no art
needed, just soft blobs and a ramp.

### 4. Ordered translucent stacks for depth

Everything with alpha that is not light goes `MG_DRAW_ORDERED`, submitted back to front. Panels,
paper, water surfaces, foliage. This is the correctness path and the reason it exists: 16-panel UI
stacks where a state change must not reorder anything.

### 5. Parallax from tilt

Read the accelerometer and offset layer positions by a few pixels each, scaled by depth. Five quads
become a diorama. No geometry, no shading, enormous perceived production value — and it costs four
floats in the frame constants.

### 6. Draw the numbers big

Typography is free beauty. One atlas, `MG_DRAW_ORDERED`, and the restraint to show three numbers
instead of twelve. An idle game's interface is the game; most of them look cheap because they set
thirty numbers in the same size.

---

## Six concepts

Each one is chosen so that its beauty comes from composition, light, and time — not from shader work
you cannot do here.

---

### 1. Tidepool

**Hook:** you are tending a rock pool, and the beauty is light moving through water.

**Why it is beautiful:** caustics. Three or four layers of soft, additive, slowly drifting quads at
half resolution, each a slightly different scale and speed, multiplied against a deep blue ground.
The shimmer reads as water because the layers interfere as they move past each other. Add one darker
`MG_BLEND_MUL` layer for the pool's depth. Nothing in the frame is a lit surface; everything is light
passing through something.

**Why it fits `mg`:** the entire look is 4–6 additive quads at quarter-area — the exact case where the
half-res glow pass (§1) does the work of a shader. The creatures are ordered translucent sprites on
top. Draw count is in the hundreds, not thousands, so there is thermal headroom to leave it running.

**The loop:** tide advances on a real timer → creatures wash in → you place them in niches →
they grow, feed, and produce → deeper tide zones unlock with prettier water. Sessions are minutes,
returns are hours.

**Risk:** the caustic look is easy to get *acceptable* and hard to get *stunning*; it needs hand-tuned
layer speeds and a genuinely good palette ramp. Budget iteration time on that, not on mechanics.

---

### 2. The Loom

**Hook:** the idle mechanic *is* the visual — every generation weaves a row, and the cloth persists.

**Why it is beautiful:** it is a textile. Warp threads fixed, weft rows accumulating, patterns
emerging from the interaction of a hand-authored palette and the player's choice of threads. The
artifact is legible at a glance and unique to the player's history — the cloth is the save file. As
the loom upgrades, the fabric gets wider and the patterns more intricate, so progression is literally
visible in the thing on screen.

**Why it fits `mg`:** this is the concept that uses the API's actual thesis. Thousands of small
ordered quads, all sharing one pipe and one material, coalescing into a handful of binds — the
10 000-draw case the design was built around, with `MG_DRAW_ORDERED` because a weave is a
painter's stack by definition. It also stresses the sort with a *legitimately* ordered workload,
which is the honest test of `mg_coll_key`.

**The loop:** thread → cloth → sell cloth → buy better thread and wider looms → patterned cloth that
is worth more. Prestige: you cut the cloth, keep the pattern knowledge, and start a new bolt.

**Risk:** the visual only works if the weaving is *legible* — the player must be able to see a row
being laid down. That means a slow reveal and a scroll, which is a UI problem, not a rendering one.
Also: this concept is the most text-hungry of the six (thread inventories, pattern names), so it is
the one that needs the mip chain most.

---

### 3. Ink Garden

**Hook:** sumi-e ink blooming in water, and you are the water.

**Why it is beautiful:** negative space and one accent colour. Ink is a soft dark blob that expands,
frays at the edges, and slowly dissolves — done with `MG_BLEND_MUL` layers over paper white, each
layer a scaled, rotated copy of the same soft radial texture, fading at a different rate. A single red
seal in the corner. It is the most beautiful-per-byte concept here and needs *no art pipeline at all* —
every asset is a radial gradient generated in C, like the demo's `make_texture()`.

**Why it fits `mg`:** monochrome means one texture and one material. Multiply blending groups into
order-independent runs, so all the ink sorts and coalesces. Draw count in the low hundreds. This is
the cheapest concept to make *look* finished, which makes it the right first project.

**The loop:** plant a brushstroke → it grows into a plant/creature → it produces ink → ink buys more
strokes, better paper, wider scroll. The garden slowly fills; each prestige is a new scroll.

**Risk:** it lives or dies on easing curves and timing. Beautiful ink is 90 % animation polish. If you
enjoy tuning curves, this is the one.

---

### 4. Astrolabe

**Hook:** a brass instrument you slowly assemble, whose rings actually keep time.

**Why it is beautiful:** precision, and depth from overlap. Concentric rings, each rotating at a
different rate, rendered as ordered translucent bands with a specular-ish bright edge from the ramp
texture. Where rings cross they darken (MUL) or glow (ADD) depending on what they are made of. It
reads as *machined* — the opposite aesthetic to Ink Garden, from the same primitives.

**Why it fits `mg`:** a handful of large translucent quads, all ordered, one pipe, one material, one
ramp. Almost no fill cost because the rings are thin. It is the most thermally polite concept on the
list and would run at 30 fps for hours on nearly nothing.

**The loop:** align bodies → they tick over and produce "years" → years unlock new rings → the
assembled instrument forecasts events you can act on.

**Risk:** it can read as a clock face rather than a game. It needs one strong mechanical metaphor
(an orrery you are *building*, not reading) and restraint with numbers.

---

### 5. Fireflies at Dusk

**Hook:** a dark orchard filling with warm light, on a screen where black costs nothing.

**Why it is beautiful:** the phone's best trick. On OLED, a black frame is *off*, so a scene of many
small warm additive points is simultaneously the most striking and the most battery-friendly thing you
can put on a mobile screen. Fireflies are single quads from a soft-blob atlas, additive, drifting on
cheap noise; trees are dark silhouettes with parallax from tilt (§5). Constellations form when enough
of them gather in a tree.

**Why it fits `mg`:** thousands of additive quads with no state changes, no depth, no blending order —
a single coalesced run. It also lets you demonstrate the thermal argument on the device: the busier it
looks, the *less* the screen draws, because the background is black.

**The loop:** fireflies arrive at dusk → you catch and place them → trees bloom → new groves at
nightfall. Sessions are long and undemanding, which is the genre's natural shape.

**Risk:** fine on OLED, noticeably flatter on LCD. Worth checking `mg_caps()` and, if you care,
offering a "day" palette ramp for LCD devices.

---

### 6. Strata

**Hook:** a cut-away of the ground beneath you, layer by layer, going down.

**Why it is beautiful:** five parallax bands of translucent strata (soil, clay, stone, root, water),
each sliding at a different rate as you scroll down, roots growing downward through them. It is a
cross-section, which is an unusual and instantly readable composition for an idle game — and the
"depth" is trivially cheap because it is fakes all the way down.

**Why it fits `mg`:** ordered translucent bands (one coalesced run per band), additive water glints
from the glow pass, and a strictly bounded draw count that does not grow with progress — the perfect
long-session profile.

**The loop:** roots grow down → reach new strata → extract minerals → grow faster → go deeper. Each
prestige starts a new borehole with the knowledge of what is below.

**Risk:** the theme is quieter than the others; it needs one strong audio direction to feel alive.

---

Two more, in a line each, if none of the above lands: **Paper Theatre** — pop-up silhouette dioramas
with tilt parallax, ordered alpha stacks, gorgeous and cheap. **Sand Mandala** — a mandala drawn over
hours and swept away, where the sweeping *is* the prestige.

---

## If you build one: Ink Garden

It is the one where the beauty is reachable without an artist, a shader, or a content pipeline — every
asset is a radial gradient the CPU generates, and the whole look is multiply-blended soft blobs with
tuned easing. It exercises the half-res glow pass, the ramp texture, ordered stacks, and the draw
coalescing, in about 600 lines.

A weekend scope that is genuinely shippable:

1. `demo/mobile_main.c` as the shell — it already does the Android lifecycle, two passes, and stats.
2. One `MG_RGBA8` radial gradient generated in C, one material, one pipe, `streams = 2`.
3. 200 brushstrokes, each 3–5 layered quads sharing a state, all `MG_DRAW_ORDERED` **or** multiply
   (decide by whether a stroke must occlude another; MUL does not need ordering).
4. One 1×256 ramp texture for the palette; one accent colour.
5. Half-res glow pass composited additively.
6. A `double` in the save file, a `mg_const` slot with its formatted string, and an atlas.

That last item is the one real dependency: **add mip support to `mg_texture()` first.**

---

## What each concept exercises

| Concept | Fill cost | Draw count | Ordered? | Glow pass | Ramp | Text load | Thermal |
|---|---|---|---|---|---|---|---|
| Tidepool | medium (4–6 full-screen additive) | ~200 | sprites only | essential | heavy | low | medium |
| The Loom | low–medium | 2 000–10 000 | nearly all | optional | heavy | **high** | medium |
| Ink Garden | medium (large soft quads) | ~600 | some | nice | light | low | low |
| Astrolabe | **low** | ~100 | all | optional | medium | medium | **lowest** |
| Fireflies | high overdraw, but black | 1 000–4 000 | no | useful | light | low | **lowest on OLED** |
| Strata | medium | ~400 | all | water only | heavy | medium | low |

---

## What to add to `mg` before the second game

In priority order, all genre-driven rather than speculative:

1. **Mip chains on `mg_texture()`** — text without it shimmers. Non-negotiable for any UI-heavy concept.
2. **A text layer on top of the atlas** — measure, wrap, align. Nothing in this genre ships without it.
3. **Readback (`mg_readback`)** — save-file thumbnails and "look at my garden" sharing are cheap
   social features that idle games live on.
4. **`mg_dump()`** — the stats are the only measurement surface today.

Two things you do **not** need, and should not build for this genre: compute dispatch (the simulation
belongs on the CPU) and more than 16 states (a UI has far fewer distinct blend/depth combinations than
it feels like it does).

---

## The honest caveat

None of these has run on a device. The API has, in the sense that it builds and packages correctly,
but I cannot see a frame from here — so treat every aesthetic claim above as a design argument, not an
observation. The ones I am most confident in are the ones that need the least from the hardware:
Fireflies on OLED, Astrolabe's thermal profile, and Ink Garden's beauty-per-byte, because all three
are statements about *composition* rather than about fill rate I have not measured.

If you pick one, I can do the next concrete thing: write the glyph atlas and mip chain into
`mg_texture()`, or build the Ink Garden MVP on top of the demo's shell.
