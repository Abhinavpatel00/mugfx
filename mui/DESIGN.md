# mui — a retained-mode UI toolkit for mugfx

**Status:** design + public/internal API + example · **Language:** C17 · **Renderer:**
`vk_mobile` (Vulkan 1.1+, bindful) · **Platform seam:** GLFW (desktop) +
NativeActivity (Android) — no SDL3 · **Target:** Android tablets/phones first,
Windows/Linux second.

---

## 0. Preamble — what this design is welded to

`mui` is not a free-standing fantasy UI library. It ships inside this repository
and every architectural decision below is constrained by three things that
already exist here.

### 0.1 Constraints taken from `mobile/vk_mobile.h`

These are hard facts about the renderer `mui` must call, not preferences:

| # | Fact from `vk_mobile.h` | Consequence for `mui` |
|---|---|---|
| 1 | Exactly two dynamic states: **viewport + scissor**. Blend/depth/cull/topology/write-mask are baked into a static `VkPipeline` selected by an 8-byte `DrawState` key. **`DrawState` has no stencil fields.** | UI clipping = `set_scissor` for rectangles. Rounded/complex clips cannot use stencil (the PSO key cannot express it) → they are done by a **rounded-rect mask in the fragment shader via push constants**. Only two blend variants of the UI pipeline exist: `BLEND_PREMUL` and `BLEND_OPAQUE`. |
| 2 | Push constants ≤ 128 bytes, `draw(p, DataSpan push, …)` | Per-draw push = `{clip rect (16 B), corner radii (16 B), params (16 B)}` = 48 B. Frame-global data (pre-rotation matrix, viewport scale) goes in one uniform range bound per pass, not push. |
| 3 | IDVS: stream 0 = positions, stream 1 = attributes; `bind_vertex_buffers(p, stream0, stream1)` | Vertex = `{pos: f32x2}` / `{uv: f32x2, rgba: u8x4 premul}`. Two ranges, one bind per batch. |
| 4 | `FRAMES_IN_FLIGHT = 3`; "Reusing a frame slot waits for its completion"; `arena_alloc(…, ARENA_TRANSIENT, …)` is valid only in the frame where allocated | `mui` keeps a **3-slot CPU frame ring** (paint lists, event drain) and a **3-slot GPU geometry ring** (vertex/index/uniform). Ring slot reuse is safe because `frame_begin` has already waited for the slot's fence. |
| 5 | Bindful-first: `bind_sampled_image(p, img)` snapshots element 0, **≤ 64 snapshots per set per pass**; non-uniform bindless measured **+48 %…+5270 %** on the Mali-G57 target | Text/images are drawn from **atlas pages**; batching is ordered by atlas page so a frame needs roughly `pages + large_images` image binds. Budget: ≤ 64 per pass, asserted in debug. Large photos are virtualized: only visible ones exist. |
| 6 | `PassDesc` is a value struct built at the call site; `Load/Store` declared per attachment; `attach_clear` / `attach_keep` | The UI pass is `attach_clear(frame_image, …)` every frame by default (tile-GPU friendly). An opt-in damage mode renders into a persistent target with `LOAD`. |
| 7 | `pipe_create(PipeDesc)` compiles for `(state, PassFormat)`; `pipe_warm` pre-compiles variants; `frame_format()` can change across `gpu_resume` | `mui` creates UI pipelines at first render, **detects format change per frame**, and recreates + warms pipelines only then. Never compiles during play otherwise. |
| 8 | `gpu_suspend` / `gpu_resume(surface, w, h)` / `gpu_resize`; pipelines survive resume, swapchain images do not | All `mui` GPU resources (atlases, geometry rings, pipelines, images) are non-swapchain → they **survive backgrounding**. `mui` holds no swapchain-sized resource. |
| 9 | `frame_pre_rotation_matrix` + `handle_surface_pre_rotation` | UI vertices are laid out in unrotated screen space; the pre-rotation matrix rides in the frame uniform. `mui` never rotates on the CPU. |
| 10 | `Gpu` requires external host synchronization; single-queue submissions | Exactly one thread calls into `vk_mobile` (the render thread). Parallel work is confined to layout/shaping/paint-list construction on the CPU side. |
| 11 | `profile_begin/end`, `frame_stats` (draw_calls, pipeline_binds, …) | `mui` wraps its phases in profile scopes (`mui.input`, `mui.layout`, `mui.paint`, `mui.record`) and exposes `mui_stats()` built on `frame_stats`. |
| 12 | `image_from_bytes`, `upload_image` = **whole mip/layer only**; no sub-rect uploads | Atlas pages are updated by re-uploading the **whole page**, once per frame per dirty page. Text pages default to 1024² (1 MB R8) to keep that transfer small. |
| 13 | `image_from_hardware_buffer_fenced` exists | The future video-surface widget is an `AHardwareBuffer` import — no decode path inside `mui`. |

### 0.2 Constraints taken from the repository's house style

`AGENTS.md` (repo) and `desktop/AGENTS.md` + `mu_lib/AGENTS.md` (style contract):

1. **No unnecessary helper functions** — long, straight-line functions; extract
   only for two-or-more call sites, callbacks, or separate transforms.
2. **Few `if` blocks, few null checks** — a failure during setup is fatal where
   it happens; invariants are `MU_ASSERT` in debug, not runtime ladders.
3. **Data layout before algorithms** — SoA, IDs over pointers, existence over
   flags, specialized loops over branchy mega-loops.
4. **IDs/handles instead of long-lived pointers** — `mui`'s `MuiId` is
   `{index, gen}`, deliberately mirroring `Buffer`/`Image`/`Pipe` in `vk_mobile.h`.
5. **Reuse `mu_lib` instead of hand-rolling** — arenas, frame allocator, id
   pool, SPSC queue, easing, hash tables come from `mu/`; `mui` adds only the
   UI-specific primitives.

### 0.3 The platform decision (already made)

**Option B — no SDL3.** A narrow platform seam (`mui_platform.h`) with two
backends:

* `src/platform/mui_glfw.c` — desktop (GLFW already vendored in
  `desktop/external/glfw`), `glfwCreateWindowSurface` produces the
  `VkSurfaceKHR` that `gpu_set_surface` consumes.
* `src/platform/mui_android.c` — NativeActivity, extracted from
  `mobile/visualizer/main.c`'s proven `handle_cmd` / `ALooper_pollOnce` loop.
  `vkCreateAndroidSurfaceKHR` on `gpu_raw_instance()`. Keeps the
  `hasCode=false` aapt2 packaging.

Known, accepted limitations of Option B (from the tradeoff analysis):

* **IME composition is commit-only.** NativeActivity surfaces committed text as
  key events; there is no inline pre-edit and no anchored candidate list. Fine
  for Latin/phonetic input in v1; Devanagari/CJK composition is a documented
  v2 item that requires a Java `InputConnection`.
* **Clipboard needs JNI** — the NDK has no clipboard API. The Android backend
  calls `ClipboardManager` via raw JNI (calling framework classes does not
  require app dex; only *implementing* Java interfaces does).
* File picker / permissions / drag-and-drop arrive later as small JNI helpers
  behind the same seam — they never touch core.

---

## 1. Goals and non-goals

**Goals.** Pure C17, zero C++, Vulkan-first via `vk_mobile`, retained tree,
predictable memory (no GC, no per-frame malloc after warm-up), cache-friendly
data-oriented internals, deterministic frame cost, tablet-first responsive
layouts, composable widgets, explicit ownership, portable desktop later.

**Non-goals (v1).** CSS parsing at runtime, HTML/DOM, accessibility *bridge*
(semantic tree is exported; the TalkBack JNI bridge is roadmap), full SVG 2.0,
GPU-driven rendering, a general render graph, sub-pixel glyph positioning,
iOS/console.

**Design philosophy, concretely.** Every subsystem is a **flat module over flat
arrays**. There is no object model: a "widget" is a slot index + a pointer to a
`static const MuiWidgetClass` table + a few bytes of data. There is no
reflection, no macro DSL, no callback chains (at most one handler per node).
Hidden state is banned: everything that changes between frames is a dirty bit
on a node or a counter in `MuiCtx`.

---

## 2. High-level architecture

```
┌────────────────────────────────────────────────────────────────────────┐
│ app code (gallery.c, the user's app)                                  │
│   mui_button()/mui_slider()…  mui_set_handler()  value pointers       │
└───────────────┬────────────────────────────────────────────────────────┘
                │  public headers: mui.h mui_layout.h mui_style.h
                │  mui_anim.h mui_input.h mui_text.h
┌───────────────▼────────────────────────────────────────────────────────┐
│ mui core (src/)                                                        │
│                                                                        │
│  ┌──────────┐  ┌──────────┐  ┌───────────┐  ┌──────────┐  ┌─────────┐  │
│  │ tree     │→ │ style    │→ │ layout    │→ │ paint    │→ │ render  │  │
│  │ slotmap  │  │ resolve  │  │ measure   │  │ list     │  │ batcher │  │
│  │ dirty    │  │ theme    │  │ arrange   │  │ cull     │  │ clip    │  │
│  └────┬─────┘  └────┬─────┘  └─────┬─────┘  └────┬─────┘  └────┬────┘  │
│       │             │              │             │             │       │
│  ┌────▼─────────────▼──────────────▼─────────────▼─────────────▼────┐  │
│  │ MuiCtx: frame ring, pools, focus, pointer state, stats           │  │
│  └────┬──────────────┬──────────────┬──────────────┬───────────────┘  │
│       │              │              │              │                   │
│  ┌────▼────┐   ┌──────▼─────┐  ┌─────▼─────┐  ┌─────▼──────┐          │
│  │ input   │   │ animation  │  │ text      │  │ image/glyph│          │
│  │ router  │   │ springs    │  │ shaping   │  │ atlases    │          │
│  │ gestures│   │ timelines  │  │ HarfBuzz  │  │            │          │
│  └────┬────┘   └────────────┘  └─────┬─────┘  └─────┬──────┘          │
└───────┼──────────────────────────────┼──────────────┼─────────────────┘
        │ MuiPlatform (function table) │              │ vk_mobile.h
┌───────▼──────────────┐   ┌───────────▼──────────────▼─────────────────┐
│ platform backends    │   │ libvk_mobile.a                             │
│  mui_glfw.c (desktop)│   │  pipelines (static PSO) · arenas · passes │
│  mui_android.c (NatA)│   │  atlases as Image · geometry in TRANSIENT │
└───────┬──────────────┘   └───────────┬────────────────────────────────┘
        │ GLFW / android_native_app_glue           │ Vulkan 1.1
┌───────▼──────────────────────────────────────────▼────────────────────┐
│ X11/Wayland/Win32 · Android Vulkan driver (Mali etc.)                 │
└───────────────────────────────────────────────────────────────────────┘
```

### 2.1 How every subsystem communicates

There are exactly four communication mechanisms; nothing else is allowed:

1. **Dirty bits + counters in `MuiCtx`.** Mutators mark
   `MUI_DIRTY_STYLE / LAYOUT / PAINT / ORDER` on a node and propagate
   `LAYOUT|PAINT` ancestors-up, `ORDER` on topology change. Phase functions
   (`mui_style_resolve`, `mui_layout`, `mui_paint`) run only if their counter
   is nonzero, then zero it. This is the entire "scheduler".
2. **Flat arrays read in phase order.** Layout reads `layout_*` arrays and
   writes `box_*`. Paint reads `box_* + style_*` and writes the paint list.
   No subsystem calls back into another mid-phase.
3. **The event router.** Platform events → hit-test → capture/bubble through
   the class tables → gesture recognizers → optional node handler. Handlers
   mutate nodes (dirty bits) or app state; they never touch layout/render
   internals.
4. **`MuiPlatform` function table** (10 functions, section 18) — the only
   window-system knowledge in the library.

Subsystem data flow per frame, one line each:

```
platform.poll → event ring → router(hits, gestures, focus) → handlers → dirty bits
dirty bits    → style resolve → layout(measure, arrange) → paint(cull, clip, emit)
paint list    → batcher(runs by pipe/state/page) → vk_mobile pass → present
animations    → write style/layout fields directly → dirty bits (same as mutators)
text cache miss → shape job (sync v1) → glyphs rasterized into atlas page (dirty page)
```

---

## 3. Module dependency graph

Arrows mean "may include". The graph is acyclic; `internal` headers never
include public headers except `mui_types.h`.

```
            mui_types.h  (ids, rects, colors, enums — leaf)
                 ▲
   ┌─────────────┼──────────────┬─────────────┬─────────────┐
   │             │              │             │             │
mui_layout.h  mui_style.h   mui_input.h   mui_anim.h   mui_text.h
   ▲             ▲              ▲             ▲             │
   └──────┬──────┴──────┬───────┴──────┬──────┘             │
          │             │              │                    │
       mui.h ───────────┴────── mui_platform.h ◄────────────┘
          ▲                        ▲
          │                        │
   examples/gallery.c        src/platform/*.c
          │                        │
          ▼                        ▼
   src/internal/*.h  ────►  vk_mobile.h, mu/*.h, GLFW/NDK
          │
          ▼
   src/*.c  (core implementation, one .c per internal header)
```

Build artifacts:

```
libmui.a        = core .c + platform backend (.c chosen by TARGET)
app             = libmui.a + libvk_mobile.a + glfw or android glue
                  + freetype/harfbuzz/fribidi (unless MUI_WITH_SHAPING=0)
```

---

## 4. Core data model

### 4.1 The context

`MuiCtx` is one opaque heap block allocated at init and never reallocated. It
owns every pool. Layout of the struct is fixed by this design (internal header
`src/internal/mui_internal.h` has the exact fields):

```
MuiCtx
├── config            copy of MuiConfig (budgets, capacities)
├── gpu, platform     borrowed, never owned (ownership rules §18.6)
├── nodes             slot map + SoA arrays (§4.2)
├── order[]           preorder DFS of the tree, valid when ORDER dirty (§4.3)
├── style_pool[]      deduplicated resolved styles (§7.3)
├── anim[]            active animation records (§11)
├── input             pointer table, focus id, gesture state (§6)
├── text              font registry, shaping cache, glyph pages (§9)
├── images            decoded image cache, icon page (§10.4)
├── frame[3]          CPU frame ring: paint list, event drain, scratch
├── gpu_ring[3]       geometry ring bookkeeping (ranges into TRANSIENT)
├── counters          dirty counters per phase (style/layout/paint/order)
└── stats             MuiStats (frame timings, node count, draw count…)
```

### 4.2 Nodes: slot map + struct-of-arrays

`typedef struct MuiId { uint32_t index, gen; } MuiId;` — index 0 is reserved
(`MUI_ID_NIL`), exactly like `HANDLE_NIL` in `vk_mobile.h`. Freed slots are
recycled with `gen++`; stale ids fail `mui_id_valid()` in debug.

Capacity is fixed at init (`cfg.max_nodes`, default 16384): **no node array
ever reallocates**. Rationale: stable indices (slot map), zero hidden
allocations, predictable RSS, and a tablet UI tree rarely exceeds a few
thousand nodes. Overflow is a debug assert and a logged fatal in release —
it is a bug, not a runtime condition.

The tree edges and per-node data live in parallel arrays, indexed by slot:

```
topology (u32 each)         hot per-frame scalars          warm per-node data
────────────────────        ───────────────────────        ─────────────────────
parent[]                    box_x[], box_y[]               layout params (struct)
first_child[]               box_w[], box_h[]               resolved style index (u16)
next_sibling[]              want_w[], want_h[]             text ref (span + cache id)
prev_sibling[]              flags[] (u32 bitfield)         user data (void*)
depth[] (u16)                                            class ptr (const MuiWidgetClass*)
child_count[] (u16)
```

Why this split: the layout pass loops over `box_*/layout_*` (contiguous floats,
SIMD-able), the paint pass loops over `box_*/style_*/flags`, and topology is
touched only when the tree changes. A monolithic 128-byte node struct would
drag text pointers through the layout loop; the SoA split keeps the hot working
set per phase small. This is the `mu_lib` doctrine applied literally.

Sibling order is the z-order and the focus-traversal order (documented
invariant: **document order = visual order = tab order**, overridable with
`MUI_FOCUS_STOP`/`MUI_FOCUS_BREAK` flags).

### 4.3 The order array

Walking a linked tree every phase is cache-hostile. When `ORDER` is dirty
(topology change, visibility change), `mui` flattens the tree into
`order[]` — a preorder DFS into the frame ring's order buffer — producing a
contiguous visit sequence where children of a node are a contiguous range.
Layout, hit-testing, paint, and focus traversal all iterate `order[]`.
Cost: one pointer-chasing pass over dirty topology only, amortized to zero on
static frames.

### 4.4 Dirty propagation

Mutators are the only writers:

```c
mui_set_layout(ui, id, &params);   // marks id: LAYOUT|PAINT, ancestors: LAYOUT|PAINT
mui_remove(ui, id);                // marks parent subtree: ORDER|LAYOUT|PAINT
mui_style(ui, id, &override);      // marks id: STYLE|PAINT, ancestors: PAINT
```

Phase counters in `Ctx` (`dirty_style`, `dirty_layout`, `dirty_paint`,
`dirty_order`) are incremented by the same calls; a phase runs iff its counter
≠ 0. `PAINT` implies nothing about layout; `LAYOUT` implies `PAINT` (boxes
moved). Ancestor propagation stops at the first node whose size cannot change
(e.g. an absolutely-positioned overlay) — a small optimization guarded by a
flag, not a general constraint solver.

Idle frame cost: `mui_new_frame` sees zero counters → input drain, animation
tick over `anim_count` entries (usually 0), paint list reused verbatim, one
`begin_pass` + replay. No tree walk at all.

---

## 5. Widget system — composition, not inheritance

### 5.1 The class table

A widget behavior is a `static const MuiWidgetClass` — a plain function-pointer
table, the one place callbacks are permitted (AGENTS.md rule allows callbacks
where an API needs them; `PassDesc.record` in the old demos is precedent):

```c
typedef struct MuiWidgetClass {
    const char   *name;          // debug, style selector "button"
    uint16_t      data_size;     // bytes of widget data, arena-aligned
    uint16_t      data_align;
    MuiMeasureFn  measure;       // NULL → default box measure from layout params
    MuiEventFn    on_event;      // NULL → default: bubble to parent
    MuiPaintFn    on_paint;      // NULL → default: paint from resolved style
    uint32_t      default_flags; // FOCUSABLE | HIGHLIGHTABLE | …
} MuiWidgetClass;
```

There is **no base class, no inheritance, no virtual dispatch per instance**:
the table pointer is one load per node per phase; tables are `static const` in
`.rodata` and shared by every instance. A `MuiId` refers to a node; the node's
`class` pointer decides behavior. Composition happens in the *tree*, not in a
type lattice.

### 5.2 What widgets actually are

Widget constructors are thin functions that build subtrees of generic nodes:

| Widget | Composition recipe |
|---|---|
| `label` | node + `text` ref, no children |
| `button` | box (class `button`) + label child; class handles press/ripple state |
| `image` | node + `image` ref (atlas id or direct bind) |
| `slider` | box (class `slider`) + track child + thumb child; owns `float *value` |
| `switch` | slider variant with boolean value, spring thumb animation |
| `checkbox` / `radio` | box + check glyph child; boolean/group value |
| `progress bar` | track + fill child; width animated by anim engine |
| `scroll view` | box (overflow flags) + content child; class owns scroll offset, fling physics, clip rect |
| `list view` | scroll view + **virtualizer**: builds only visible row nodes (recycled from a row pool) |
| `grid view` | scroll view + grid layout mode on content |
| `tree view` | recursive nodes; expansion state in widget data; children materialized on expand |
| `split view` | box (class `split`) + two children + divider child; divider drag writes both flex grows |
| `tabs` | box + tab strip (row of buttons) + page container; index in widget data |
| `popup` / `dialog` | overlay-layer node (root child of `overlay_root`), outside normal flow (absolute + anchor) |
| `menu` | popup + list of menu-item buttons; open/close = subtree add/remove |
| `tooltip` | overlay + timer-triggered label anchored to hover node |
| `canvas` | node with `on_paint` emitting custom draws into the paint list (same batcher) |
| `text field` | box (class `textfield`) + internal text buffer + caret node + selection node; class owns editing state |
| `rich text` | text node with run table (range → style override) |
| `SVG` | phase 2: tessellated path → canvas paint (nanosvg vendored later) |
| `video surface` | image node backed by `image_from_hardware_buffer` (phase 2) |
| `radio group` | parent box with class `radio_group`; children radios share group id via ancestor lookup |

The public API exposes ~20 constructors; everything else (custom widgets) is
user code building the same nodes.

### 5.3 Custom widgets — the recipe

```c
/* 1. state struct (plain data, no vtable of its own) */
typedef struct KnobData { float angle, target; } KnobData;

/* 2. static const class */
static bool knob_event(MuiCtx *ui, MuiId id, const MuiEvent *ev, void *data) {
    KnobData *k = data;
    if (ev->type == MUI_EVENT_DRAG) { k->target += ev->drag.dx * 0.01f;
        mui_invalidate(ui, id, MUI_DIRTY_PAINT); return true; }
    return false;
}
static void knob_paint(MuiCtx *ui, MuiId id, const MuiBox *box,
                       const MuiStyle *st, void *data, MuiPaint *out) {
    KnobData *k = data;
    mui_paint_arc(out, box, 0.5f, 0, k->angle, st->fg, 8.0f * ui->scale);
}
static const MuiWidgetClass knob_class = {
    .name = "knob", .data_size = sizeof(KnobData), .data_align = 4,
    .on_event = knob_event, .on_paint = knob_paint,
    .default_flags = MUI_FOCUSABLE | MUI_DRAGGABLE,
};

/* 3. create anywhere */
MuiId k = mui_node(ui, parent, &knob_class);
```

Rules: data is allocated inline in the node's data arena at creation and freed
with the node; `on_event` gets `data` as its last argument; `on_paint` appends
to the shared paint list (`MuiPaint`) so custom widgets participate in the same
batching, clipping, and damage system as built-ins. No subclassing of built-in
classes is supported or needed — wrap them in a subtree instead.

---

## 6. Input system, event routing, focus

### 6.1 Event model

`MuiEvent` is a flat tagged union (~48 bytes), produced only by the router:

```c
typedef enum MuiEventType {
    MUI_EVENT_POINTER_DOWN, MUI_EVENT_POINTER_UP, MUI_EVENT_POINTER_MOVE,
    MUI_EVENT_POINTER_CANCEL, MUI_EVENT_HOVER_IN, MUI_EVENT_HOVER_OUT,
    MUI_EVENT_KEY_DOWN, MUI_EVENT_KEY_UP, MUI_EVENT_TEXT, MUI_EVENT_TEXT_EDITING,
    MUI_EVENT_WHEEL, MUI_EVENT_PINCH, MUI_EVENT_ROTATE, MUI_EVENT_FLING,
    MUI_EVENT_FOCUS_IN, MUI_EVENT_FOCUS_OUT,
    MUI_EVENT_ACTIVATE,            // enter/space/click on a focused control
    MUI_EVENT_VALUE_CHANGED,       // emitted by value widgets after mutation
    MUI_EVENT_RESIZE, MUI_EVENT_SUSPEND, MUI_EVENT_RESUME, MUI_EVENT_QUIT,
} MuiEventType;
```

Input sources normalized by the platform backends: **touch, stylus, mouse,
keyboard, multitouch pinch/rotate, controller d-pad/keys** (SDL-style
normalization, without SDL). Stylus hover/pressure ride in
`MuiEvent.pointer` (`pressure`, `tilt`, `device`). Accessibility actions
(focus/scroll/activate/scroll-by) enter as synthetic `MuiEvent`s — the router
cannot tell them from hardware, which is the point.

### 6.2 Routing: capture then bubble

```
platform poll ─► event ring (SPSC-style ring, single-threaded here)
      │
      ▼
hit test: reverse preorder over order[] (topmost first),
          clip-constrained, first box-under wins → target
      │
      ▼
CAPTURE:  root → … → target      (each class on_event, until ev->handled)
BUBBLE:   target → … → root      (unless handled during capture)
      │
      ▼
gesture recognizers attached to target & ancestors (§6.3)
      │
      ▼
optional per-node handler (mui_set_handler) — runs last, sees final state
```

`handled` is a bool in the event; a class returns `true` to stop propagation.
Default behavior for `NULL on_event` is "return false" (bubble), so plain
containers are transparent. This is the standard two-phase model — chosen over
direct dispatch because overlays (dialogs/menus) must intercept outside-clicks
during capture, and scroll views must see wheel events during bubble without
owning the target.

Hit-testing walks `order[]` backwards with box tests + clip tests only (no
spatial index in v1). Justification: a 5k-node tablet screen is ~5k branchless
box tests worst case ≈ tens of ns; the common case exits in the first dozen
nodes because topmost nodes are late in preorder. A BVH is a measured future
optimization, not an upfront cost.

### 6.3 Gestures

Recognizers live in a small table (`cfg.max_gestures`, default 256) keyed by
node; each holds per-pointer state. Implementations:

| Gesture | Trigger | Drives |
|---|---|---|
| tap | down→up inside slop (10 dp) & < 300 ms | `MUI_EVENT_ACTIVATE` on buttons etc. |
| long-press | down held 500 ms, no move > slop | context menus |
| drag/pan | move beyond slop, pointer captured | scroll view, split divider, slider |
| fling | pan release with velocity > threshold | decay animation on scroll offset (physics, §11) |
| pinch | two pointers, distance delta | zoomable canvas / list zoom (opt-in per node) |
| rotate | two pointers, angle delta | opt-in per node |
| hover | mouse/stylus proximity | hover style state (desktop) |

Arbitration follows Android's rules: first recognizer to claim the pointer
wins; others get `POINTER_CANCEL`; a claimed pointer is captured to the node
(hit-test bypassed until release) so drags survive leaving the box.

### 6.4 Focus

Single `focus_id` in the context. `MUI_EVENT_KEY_DOWN` (Tab / d-pad / enter)
traverses `order[]` skipping `!FOCUSABLE | !VISIBLE`, honoring
`FOCUS_BREAK` (reset traversal) — focus order is layout order by construction.
Text fields take an editing focus which suppresses navigation keys and routes
them to the editor; the platform seam's `text_input(enable, caret_rect)` shows
the IME anchored to the caret (on Android: `ANativeActivity_showSoftInput`,
commit-only per §0.3).

Pointer-down on a focusable node moves focus before dispatch (standard mobile
behavior: focus follows tap).

---

## 7. Layout engine

### 7.1 Passes

```
PASS 0  style resolve   (only STYLE-dirty nodes; §7.3)
PASS 1  measure         bottom-up, memoized per (node, constraints)   §7.2
PASS 2  arrange         top-down over order[], writes absolute box_*   §7.2
PASS 3  (implicit)      paint reads box_*; no layout work
```

`mui_layout()` runs passes 1–2 iff `dirty_layout ≠ 0`, and is a no-op
otherwise. Both passes iterate `order[]` — measure in reverse (leaves first),
arrange in forward order.

### 7.2 Constraint model

Every measure receives `MuiConstraints { min_w, max_w, min_h, max_h }` in
**dp** (floats). Children are measured with constraints derived from the
parent's algorithm; `max = MUI_INF` along a scroll axis (unbounded content).
The result is the node's *desired* size, clamped by its own min/max. Arrange
assigns final `box_*` in **physical px** (`dp × scale`, rounded once at the
end of arrange — layout math itself is done in dp so results are
resolution-independent and deterministic).

Algorithms (one `switch` on `layout.mode` inside the arrange loop — data, not
subclasses):

| Mode | Semantics |
|---|---|
| `MUI_FLEX` | flexbox subset: main/cross axis, `grow/shrink/basis`, `wrap`, `gap`, `start/center/end/space-between/space-around`, cross-axis stretch. Single-pass free distribution; multi-pass only when wrapping. |
| `MUI_GRID` | explicit/auto/fr tracks (≤ 8 per axis in the struct), gap, span, `start/center/end` per item. Auto tracks measured in a first column/row pass. |
| `MUI_STACK` | children overlaid; per-child alignment; z = sibling order. |
| `MUI_DOCK` | children docked to edges (`left/right/top/bottom/fill`), center last — toolbars/sidebars. |
| `MUI_ABSOLUTE` | `x,y,w,h` relative to parent padding box. |
| `MUI_RELATIVE` | offsets from sibling/parent anchors (`before/after/align` pairs). |
| `MUI_CONSTRAINT` | anchor bitmask (left/right/top/bottom/center×2) + offsets + size — Cassowary-lite: solved analytically for the single-node case, no general solver in v1. |
| `MUI_FLOW` | line-wrapped inline flow for chips/tags (flex-wrap in spirit). |

**Flex is the default** for everything; grid is the default for galleries and
tables. Both operate on `order[]` ranges, not on child pointers.

### 7.3 Responsive, tablets, insets, DPI

* **Size classes, not media queries.** `mui_size_class(ui, id)` returns
  `COMPACT / MEDIUM / EXPANDED` from the node's own box width against theme
  breakpoints (`600 dp / 840 dp` tokens, overridable). Because it reads boxes,
  it is a *container* query — correct for master/detail inside a pane, which
  is exactly what tablets need. Breakpoint changes mark `LAYOUT`.
* **Tablet landscape is a first-class layout:** the example ships the
  canonical two-pane master/detail built from `MUI_DOCK` + `MUI_CONSTRAINT`,
  with the breakpoint flipping detail visibility. No special tablet mode in
  the engine — responsive = different `MuiLayout` structs chosen by size class
  in app code (data, not engine branches).
* **Insets.** The platform backend pushes `MuiInsets {top,right,bottom,left}`
  (display cutout + nav/status bars) every resize/frame event. The root node's
  layout receives them as automatic padding; overlays (popup/tooltip) receive
  them as anchor clamps. Android backend obtains them via JNI `WindowInsets`
  query (framework call, no app dex).
* **DPI.** One `scale` float from the platform (Android density, GLFW
  `window content scale`). All public sizes are dp; `mui` converts to px once.
  Glyphs rasterize at `size_dp × scale` — scale changes mark text dirty
  (re-raster), not layout dirty (dp boxes unchanged).

### 7.4 Measure cache

Each node stores `want_w/want_h` + the constraint tuple it was measured with.
Re-layout with identical constraints (the common case after a sibling changed)
skips the subtree. Invalidation: any `LAYOUT` dirty bit in the subtree clears
the tuple (ancestor propagation already does this). Cache hit rate on static
screens: 100 % (layout doesn't run at all); during a scroll: ~0 % for scrolled
content (positions change, sizes don't — arrange still runs, measure mostly
hits because constraints are unchanged).

---

## 8. Styling system

### 8.1 The style struct — CSS-shaped, C-native

`MuiStyle` is a POD (~96 bytes) with CSS vocabulary and no parser:

```c
typedef struct MuiStyle {
    MuiColor bg, fg, border_color;          // colors (straight sRGB; premul at emit)
    MuiColor shadow_color;
    MuiGradient gradient;                   // NONE | LINEAR (+ stops; radial = phase 2)
    float    border_width, radius[4];
    float    shadow_x, shadow_y, shadow_blur, shadow_spread;
    float    opacity;                       // animatable
    float    padding[4], gap;               // animatable (padding)
    uint16_t font; MuiFontStyle type;       // size/weight/line_height/tracking/align
    uint16_t icon;                          // icon token id
    float    blur;                          // backdrop blur radius (opt-in pass)
    uint16_t transition_mask;               // which animatable fields tween
    uint16_t transition_anim;               // animation preset id (spring/ease)
} MuiStyle;
```

Animatable fields (color, opacity, transform, padding, radius, sizes of
children widths where declared) are tweened by the animation engine writing
into the resolved style → `DIRTY_PAINT` (or `LAYOUT` for geometry fields).

### 8.2 Resolution: match once, not per frame

Styles come from three layers, merged **only when a node or its state changes**
(never in the paint loop):

1. **Theme rules** — a `static const MuiStyleRule[]`: selector = (class name
   string, state mask `HOVER|PRESS|FOCUS|DISABLED|CHECKED|SELECTED`, pseudo
   parent class) → style patch. Specificity = state-mask popcount, then class
   count, then table order. Rules are `.rodata`; zero runtime cost until used.
2. **Class styles** attached per node (`mui_class(ui, id, "card danger")`).
3. **Inline overrides** (`mui_style(ui, id, &s)`) — what widget constructors
   set.

The resolver walks (1)–(3), merges into `style_pool[]`, and stores a `u16`
index on the node. **Deduplication:** identical resolved styles share one slot
(a hash table over the struct bytes) — a screen of 300 labels resolves to ~10
distinct styles, so paint loops read a tiny, hot style pool.

State changes (press, hover, check) re-resolve exactly the affected nodes and
bump `dirty_style` — that is the entire mechanism behind "CSS states".

### 8.3 Themes, dark mode, Material You

A theme is a value struct: color token table (semantic tokens:
`BG, SURFACE, SURFACE_VARIANT, ON_SURFACE, PRIMARY, ON_PRIMARY, ERROR, …`),
spacing scale (4 dp base), radius scale, type scale, durations, easings,
breakpoints. Rules reference **tokens** (`bg = MUI_T_SURFACE`), not raw colors,
so:

* `mui_set_theme(ui, &mui_theme_dark())` re-resolves every node with
  `DIRTY_STYLE|PAINT` — one pass, no re-construction.
* `mui_theme_from_palette(ui, seed_argb)` builds a tonal palette (HSL-based
  tonal ramp approximating Material You) and returns a theme value the app can
  tweak before installing. Dynamic-color updates on Android (wallpaper change)
  arrive through the app → this call.
* Animatable properties keep their transitions across theme swaps (the
  transition mask lives on rules, the values on tokens).

### 8.4 Why not a CSS parser

A runtime CSS parser costs a tokenizer, a cascade, and a stringly-typed
property store — all against "minimal allocations, compile-time friendly,
predictable". Instead: **styles are C struct tables** (the compiler is the
style compiler; hot-reload is a rebuild, which is what the repo already does
for shaders), plus an optional offline build step later that compiles a
CSS-subset text file into the same generated C table if textual stylesheets
are ever wanted. Same data structures either way.

---

## 9. Text engine

### 9.1 Stack

```
UTF-8 in ─► FriBidi (bidi levels, paragraph or span)
        ─► script/itemize runs
        ─► HarfBuzz (shape run → glyph id + advance + offset; ligatures,
              kerning, variable-font axes via hb feature/variation specs)
        ─► line breaking (simplified UAX#14: spaces, ZWSP, CJK, NBSP;
              full UAX#14 tables = phase 2) + alignment + ellipsis
        ─► glyph cache lookup / FreeType raster into atlas page
        ─► paint list glyph runs (quad per glyph, uv from page)
```

Vendored: FreeType, HarfBuzz, FriBidi under `mui/external/` (or shared with
`desktop/external` when added). Build flag `MUI_WITH_SHAPING=0` compiles a
Latin-only path (FreeType metrics + no shaping) for size-constrained builds —
the interfaces (`mui_text.h`) do not change.

### 9.2 Caches (three levels)

| Cache | Key | Invalidated by | Capacity |
|---|---|---|---|
| shaping cache | `(font, size_dp×scale, features, direction, level, script, FNV-1a of span)` | string generation counter (string pool bumps on edit) | LRU, default 4096 runs |
| line-break cache | `(shaped run id, available width, align)` | same + width change | LRU, 1024 |
| glyph raster cache | `(font, glyph_id, size_px, weight)` | font unload, scale change | atlas residency (LRU eviction across pages) |

String ownership rule: `mui_text(ui, id, utf8, len)` **copies** into the
string pool (explicit ownership; no dangling-borrow class of bugs). Editing
(text field) copies into the field's app-owned buffer and bumps the node's
string generation.

### 9.3 Fonts, fallback, emoji

`mui_font_add(ctx, bytes, len)` → `MuiFontId` (registered, owned by ctx until
`mui_font_remove`). A global **fallback chain** is consulted per script run:
missing glyph in run → next font → … → `.notdef` (debug box, logged once).
Android backend seeds the chain from `/system/fonts` (known names:
`NotoSans-Regular`, `NotoSans-Devanagari`, `NotoColorEmoji`, …) read through
`AAssetManager`/plain file IO — no fontconfig.

Emoji: FreeType color-bitmap (CBDT/sbix) glyphs rasterize straight into an
**RGBA atlas page family**; drawn with the same pipeline (vertex color ×
texture). No CBDT support surprises: `mui` logs and falls back to monochrome.

Variable fonts: FreeType variation axes + HarfBuzz variation settings are set
from `MuiFontStyle.weight` (wght axis) — one API, no per-instance font files.

### 9.4 Threading seam

Shaping is the only expensive text work. The seam: a `mu_spsc` job queue +
N workers (`cfg.text_workers`, default 0 = synchronous v1). Workers only read
fonts (HarfBuzz/FreeType faces are per-worker or mutex-guarded — v1 uses
per-worker face duplicates opened lazily) and write into their own scratch,
pushing finished `MuiShapedRun`s; the main thread installs them and marks
paint dirty. Frames render placeholder glyphs for cache misses (like Flutter's
async text) so a cold string never blocks a frame. v1 ships synchronous
shaping with the queue interface in place; flipping the default is a config
change, not a redesign.

---

## 10. Rendering pipeline

### 10.1 Paint list

`mui_paint()` walks `order[]` forward, maintains a clip stack, culls boxes
outside their ancestor clip, and emits into the frame ring's paint list — SoA:

```
verts_pos[]   {f32 x,y}        (px, screen space)
verts_attr[]  {f32 u,v; u8 rgba×4 premul}
indices[]     u16, batch-local (u32 fallback when > 64k verts/batch)
runs[]        {first_idx, count, image(page), clip_rect, radii, blend_variant}
```

Emit primitives (each writes quads into the arrays): solid rect, rounded rect
(SDF in FS), linear gradient rect (vertex colors), border (4 rects or SDF
stroke), shadow (feathered SDF rect — no extra pass), image rect, glyph run
(one quad per glyph from the page), caret, custom (`on_paint` callbacks push
the same primitives). Text is laid out (§9) at paint time from the cached runs.

### 10.2 Clipping — the `vk_mobile`-shaped solution

* **Rectangular clip** → `set_scissor` (free, exact). The clip stack's top
  rect is intersected; a scissor change starts a new batch run.
* **Rounded/complex clip** → push constants carry
  `{clip_rect, radii_tl_tr_br_bl, mode}`; the fragment shader computes a
  rounded-rect SDF and discards outside. This is forced by constraint #1:
  `DrawState` cannot express stencil state, so stencil clipping is simply not
  available. Nesting: scissor holds the conservative rect-ancestor
  intersection (exact for rect clips), push holds the *nearest* rounded clip;
  double-rounded nesting is approximated by the intersection of the two
  rounded SDFs when both fit in the 48-byte push (they do: rect+radii+mode).
  Documented approximation: corner radii of nested clips may render up to the
  intersection — visually identical in practice for card-in-list clipping.

### 10.3 Batching

Batches are **runs of adjacent compatible draws** (not a global sort): painter's
order is preserved for alpha correctness, and merging only happens when
`(pipe, DrawState blend variant, atlas page, clip state)` are equal. Key insight
from `vk_mobile.h`: `draw_sort_key(pipe_id, DrawState)` already encodes
pipe+state; the atlas page rides in the free `depth_u16` field
(`draw_sort_key_depth(pipe, state, page)`), so runs sort naturally if a future
pass wants z-binning — v1 does not sort, it merges.

Typical frame: `1–2 pipelines × ≤4 text pages + ≤2 image pages + a few large
images` → **10–30 draw calls** for a full tablet screen. That is the draw-call
reduction story: atlases do the work; the batcher only exploits adjacency.

Large images (photos, video) bypass the atlas: one `bind_sampled_image` each,
batch-broken. Virtualized lists ensure only visible ones exist, keeping the
≤64 binds/pass budget (asserted).

### 10.4 Atlases

| Atlas | Format | Page | Pack | Upload |
|---|---|---|---|---|
| text glyphs | `FMT_R8_UNORM` | 1024² | shelf | whole-page re-upload, **once per frame per dirty page** (constraint #12) |
| color emoji | `FMT_RGBA8_UNORM` | 1024² | shelf | same |
| icons/images ≤ 256 px | `FMT_RGBA8_UNORM` | 2048² | shelf | same |
| large images | own `Image` | — | — | `image_from_bytes` once |

Eviction: LRU by last-used frame counter per glyph slot; a full page evicts
its coldest glyphs. Warm-up is explicit: `mui_preflight_text(ui, str)` raster
passes a string's glyphs during load screens so first paint doesn't pay. Page
uploads run inside `mui_render` before the UI pass (vk_mobile `Upload`,
batched with any image decode uploads).

### 10.5 Passes and the "render graph"

v1 has a **fixed two-node graph**, expressed as code, not a general RG:

```
[optional] blur pass     (cfg.blur_enabled, only if a visible node has style.blur)
   frame_shift=1 downsampled color ← UI-ish content? No: backdrop is captured
   from the swapchain via a sampled copy — v1 implements dialog scrim as
   translucent solid instead; true backdrop blur = phase 2 (needs the
   persistent target of §10.6 anyway)
▼
UI pass                  attach_clear(frame_image) → all batches → end_pass
▼
frame_end (vk_mobile presents)
```

Justification: UI graphs are static; a general render graph is complexity with
zero payoff here. `PassDesc` is built at the call site anyway (house style).

### 10.6 Partial redraw (opt-in, not default)

Full-clear every frame is the default because (a) `CLEAR` is nearly free on
tile GPUs, (b) swapchain image content after present is undefined — you cannot
`LOAD` it reliably, so cross-frame damage requires a **persistent UI target**
image, and (c) a full-screen composite blit of that target costs the bandwidth
you hoped to save. Mode `MUI_RENDER_DAMAGE` (config): render dirty rects into
a persistent `RGBA8` target with `LOAD`, then one fullscreen triangle
composites it to the swapchain. Worth it only when measured damage < ~40 % and
nothing animates — `mui_stats()` exposes both so the choice is empirical
(vk_mobile's `frame_stats.external_tile_load_bytes` tells the truth on-device).
This is deliberately honest engineering: dirty rects are a feature you can
measure, not a slogan.

### 10.7 Synchronization story

* CPU→GPU geometry: owned **host-visible ring buffer** (3 slots), written via
  `buffer_info().mapped`, bound with `bind_vertex_buffers(RANGE_AT(slot))`.
  Safe because slot reuse coincides with `frame_begin` waiting on that frame's
  fence (constraint #4). No upload pass, no staging round-trip for UI verts.
* Uniforms: `arena_alloc(ARENA_TRANSIENT)` per frame + `bind_uniform_buffer`
  (pre-rotation matrix, scale, time) — recycled by vk_mobile after the slot
  fence.
* Atlas uploads: `begin_upload/end_upload` batched once per frame before the
  pass; vk_mobile orders them against the frame.
* No custom fences, no barriers, no semaphores — every dependency is either
  inside vk_mobile's `PassDesc` declarations (images declared as
  `use_sampled`/`use_storage`) or ordered by frame boundaries. `mui` never
  touches Vulkan synchronization primitives directly.
* Multithreaded recording is **not** in v1 (Gpu requires external sync; one
  recorder). The paint list is the parallelizable artifact — building it on
  workers and replaying single-threaded is a clean phase-2 step because
  batches are already flat data.

### 10.8 Pipelines

Pipes created at first render (or format change):

| Pipe | Shaders | DrawState | Purpose |
|---|---|---|---|
| `ui_main` | `ui.vert` + `ui.frag` (embedded SPIR-V `.inc`, repo pattern) | `BLEND_PREMUL`, `BLEND_OPAQUE` (2 variants warmed via `pipe_warm`) | everything |
| `ui_composite` | fullscreen triangle | `BLEND_OPAQUE` | damage-mode blit (phase 1.5) |

Vertex layout: stream0 `{f32x2 pos}`, stream1 `{f32x2 uv, u8x4 rgba}` —
`VertexLayout` declared in `PipeDesc`. Fragment: sample atlas page (bound
per run), premul output, rounded-clip SDF discard, optional grayscale→alpha.
Pre-rotation matrix applied in VS from the uniform. Spec constants: none in
v1.

Format handling: first `mui_render` reads `frame_format()` → `PassFormat`;
if a later frame sees a different format (resume on some drivers), pipes are
destroyed/recreated/warmed then — checked by comparing one cached `Format`,
no per-frame hashing.

---

## 11. Animation engine

### 11.1 Data

One flat array `anim[]` of `MuiAnim` records (fixed capacity
`cfg.max_animations`, default 4096, free-list recycled, **zero allocation at
runtime**):

```c
typedef struct MuiAnim {
    uint32_t node;            // slot index (gen checked in debug)
    uint16_t prop;            // MuiAnimProp: OPACITY, COLOR_BG, PAD_*, W, H, SCROLL_Y, …
    uint16_t flags;           // ACTIVE | FROM_STYLE | GESTURE_DRIVEN | STAGGER…
    float    from, to, cur, vel;   // scalar or packed color (bits as float)
    float    t, duration;     // time-based easings
    uint16_t preset;          // mu_ease_kind from mu_lib's mu_easing.h, or SPRING
    float    stiffness, damping;   // spring params
    uint16_t timeline, delay;      // grouping for sequences/staggers
} MuiAnim;
```

Writes go through one funnel: `anim_write(ui, a)` stores into the target
(resolved-style field, layout field, or scroll offset) and sets the right dirty
bit — animations are **just mutators with timing**, which is why they compose
perfectly with everything else (no separate "animation scene graph").

### 11.2 Kinds

| Kind | API | Mechanics |
|---|---|---|
| implicit | `mui_style_transition(ui, id, mask, MUI_PRESET_SPRING)` then any `mui_set_*` | setter checks mask → starts/retargets anim instead of instant write |
| explicit | `mui_animate(ui, id, MUI_PROP_OPACITY, 0.0f, &params)` | direct, one-shot |
| spring physics | `params = {MUI_SPRING_CRITICALLY_DAMPED}` or `{stiffness, damping}` | semi-implicit Euler at fixed substep (120 Hz max), velocity carried across retargets |
| easing curves | `mui_ease(MUI_EASE_OUT_CUBIC)` | reuses `mu_easing.h` LUTs — no new easing code in `mui` |
| timeline | `mui_timeline_play(ui, &desc)` | descriptor: array of `{node, prop, delay, duration}`; stagger = delay step; playback states play/pause/seek stored in the timeline table |
| gesture-driven | scroll fling, drag thumb | recognizer seeds `vel`; engine integrates decay (`friction` model) until `|v| < ε` or interrupted |
| state transitions | theme rule with `transition_mask` | state flip (press→release) re-resolves style with transition → tween to new value |

### 11.3 Interruptibility and determinism

Retarget = read `cur` and `vel`, set new `to`, reset `t` — no queuing, no
cancellation bookkeeping (interruptible by construction). Evaluation order is
`anim[]` array order (node insertion), with `dt` from the platform clock,
clamped to `[1/240, 0.1] s` (same clamp as the visualizer loop). Same inputs →
same outputs; springs are deterministic ODE integration at fixed substeps.
Budgets: `max_animations` (excess setter falls back to instant write + debug
log — animations are never a reason to miss a frame).

### 11.4 Animation "graphs" (honest scope)

v1 ships a **state table**, not a graph engine: widget state flags
(`HOVER/PRESS/CHECKED/…`) are the states; theme rules with transitions are the
edges; the resolver is the transition function. That covers buttons, switches,
progress, page transitions (timeline + stagger). A node-graph editor for
arbitrary blend trees is explicitly roadmap — games that need it can drive
`mui_animate` from their own FSM, which is the composable escape hatch.

---

## 12. Frame lifecycle

```
┌──────────────────────────── app main() ────────────────────────────────┐
│                                                                        │
│  platform = mui_platform_glfw(...) / mui_platform_android(...)         │
│  gpu      = gpu_create(&gpu_desc)          // app owns, vk_mobile      │
│  surface  = platform.surface(gpu_raw_instance(gpu))                    │
│  gpu_set_surface(gpu, surface)                                         │
│  ui       = mui_create(gpu, &platform, &cfg)   // mui borrows both     │
│  build_root(ui)  // app constructs the retained tree once              │
│                                                                        │
│  ┌─────────────────────────── per frame ────────────────────────────┐  │
│  │                                                                  │  │
│  │  mui_new_frame(ui, dt)                                           │  │
│  │    1. platform.poll → drain MuiEvent ring                         │  │
│  │       · RESIZE: set root size/insets/scale → dirty LAYOUT         │  │
│  │       · SUSPEND/RESUME: pause anims, drop hover/pointer state     │  │
│  │    2. route input: hit-test → capture/bubble → gestures →        │  │
│  │       handlers (may dirty nodes, mutate app values)               │  │
│  │    3. tick animations → write fields → dirty bits                 │  │
│  │    4. resolve STYLE-dirty nodes (state changes, theme swap)       │  │
│  │                                                                  │  │
│  │  app_update(ui)                    // app mutates retained tree   │  │
│  │                                                                  │  │
│  │  mui_layout(ui)                    // iff dirty: measure+arrange  │  │
│  │  mui_paint(ui)                     // iff dirty: paint list       │  │
│  │                                                                  │  │
│  │  if (frame_begin(gpu)) {            // vk_mobile: acquire + wait  │  │
│  │      mui_render(ui)                                             │  │
│  │        · flush dirty atlas pages (Upload)                        │  │
│  │        · detect PassFormat change → recreate/warm pipes          │  │
│  │        · build PassDesc(name="ui", attach_clear(frame_image))    │  │
│  │        · begin_pass → for each run: set_scissor / bind_pipe /    │  │
│  │          bind_sampled_image(page) / bind_uniform / draw_indexed  │  │
│  │        · end_pass                                                │  │
│  │      app_render(gpu)              // optional custom passes      │  │
│  │      frame_end(gpu)                // present (async-capable)     │  │
│  │  } else { /* no surface: skip render, keep updating */ }          │  │
│  │                                                                  │  │
│  │  mui_end_frame(ui)                 // rotate CPU frame ring,      │  │
│  │                                    // collect stats               │  │
│  └──────────────────────────────────────────────────────────────────┘  │
│                                                                        │
│  mui_destroy(ui);  gpu_destroy(gpu);  platform.shutdown()              │
└────────────────────────────────────────────────────────────────────────┘
```

Android-specific interleaving (from the repo's own `handle_cmd` recipe,
§0.3): `APP_CMD_INIT_WINDOW` → `create_surface + gpu_resume`;
`APP_CMD_TERM_WINDOW` → `gpu_suspend + vkDestroySurfaceKHR`;
`CONFIG_CHANGED / WINDOW_REDRAW_NEEDED` → `gpu_resize`. The `ALooper_pollOnce`
timeout stays `-1` only while `!have_surface`, else `0` — exactly the loop
already proven in `mobile/visualizer/main.c`. When there is no surface,
`frame_begin` is never called: the UI keeps processing input and layout (so
resume is instant) but renders nothing.

---

## 13. Input event flow (end to end)

```
Android: AInputEvent          Desktop: GLFW callback
   │ motion/key/unicode           │ cursor/key/char/wheel
   ▼                              ▼
mui_android.c: normalize     mui_glfw.c: normalize
   │ MuiEvent { POINTER_DOWN, pos in dp, pointer id, pressure, button }   │
   └──────────────► frame-ring event queue ◄─────────────────────────────┘
                          │
                          ▼  (inside mui_new_frame)
              ┌── hit test: reverse order[], clip-aware ──┐
              │  target = topmost visible node under pos  │
              └───────────────┬───────────────────────────┘
                              ▼
        capture pass  root ──────► target   (overlay intercepts outside-click)
        bubble pass   target ────► root     (scroll view sees wheel)
                              │
                              ▼
        gesture table: tap/long-press/drag/fling/pinch arbitration,
        pointer capture on claim (drags survive leaving the box)
                              │
                              ▼
        class on_event → widget state (press ripple, thumb drag,
        textfield editing) → app handler (mui_set_handler)
                              │
                              ▼
        side effects: focus move, IME show/caret anchor via
        platform.text_input(), value pointers written,
        MUI_EVENT_VALUE_CHANGED, dirty bits set
                              │
                              ▼
        next mui_layout / mui_paint observe the mutations
```

Keyboard/desktop parity: the same router receives mouse hover (style states),
wheel (scroll views), Tab/arrow keys (focus), and controller d-pad (focus +
`ACTIVATE`). Stylus = pointer with `device=STYLUS` + pressure → e.g. drawing
canvas nodes read pressure in `on_event`.

---

## 14. Memory model

### 14.1 Pools and arenas (what exists, who resets it)

| Store | Backing | Growth | Reset | Holds |
|---|---|---|---|---|
| node arrays | one `malloc` at init, fixed `max_nodes` | never | slot free-list on node remove | all SoA arrays + widget data slab |
| style pool | fixed array + hash index (4096) | never (fatal on overflow) | never; slots recycled on style change | resolved `MuiStyle` dedup |
| string pool | `mu_vm_arena` pages | chunked | page released when generation flushes (text field edits) | copied UTF-8 spans |
| CPU frame ring ×3 | `mu_frame_arena` (mu_lib) | fixed per-lane bytes (default 512 KB) | `begin_frame` rotates lanes | paint list, order[], event drain, shape scratch |
| anim/gesture/recognizer tables | fixed arrays | never | free-list | §11, §6.3 |
| shaping cache | fixed hash table + LRU (µs: `mu_hash_table` pattern) | fixed | LRU eviction | shaped runs |
| glyph pages | GPU `Image` + CPU page bitmap | fixed page count (default 8 text + 2 emoji + 2 icon) | LRU eviction | rasterized glyphs |
| image cache | hash by content key → `Image` | fixed count (default 256) | LRU + explicit `mui_image_release` | decoded textures |
| GPU geometry ring | `vk_mobile` TRANSIENT arena / owned host-visible VB (3 slots) | per vk_mobile pools | frame rotation | vertices/indices/uniforms |
| GPU persistent | `vk_mobile` DEVICE arena + `image_create` | vk_mobile pools | `gpu_destroy` | atlases, ring VB, pipes |

**Rule: no `malloc` after `mui_create` returns** (except vk_mobile's own pool
growth and `mu_vm_arena` chunk commits, both bounded by config). Debug builds
count every allocator call in `mui_stats().allocs_frame` and assert it is 0 in
steady state. This is what "predictable memory" means operationally: RSS at
startup = init-time formula (documented in README), frame allocations = 0.

### 14.2 Per-frame data flow

```
event queue ──write──► ring lane k        (reset when lane k rotates)
paint build ──write──► ring lane k paintlist
memcpy/emit ─────────► GPU slot k VB/IB   (host-visible mapped, no staging)
page raster ──dirty──► CPU bitmap ─flush─► vk_mobile Upload (before pass)
```

Lane/slot index = `frame_counter % 3` everywhere — one rotation, three
consumers, no cross-talk.

### 14.3 Object lifetimes (explicit ownership table)

| Object | Created by | Destroyed by | Survives suspend? |
|---|---|---|---|
| `Gpu`, window/surface | app | app | surface no, gpu yes |
| `MuiCtx` + all pools | `mui_create` | `mui_destroy` (before `gpu_destroy`) | yes |
| nodes / widget data | `mui_node` / constructors | `mui_remove` / `mui_destroy` | yes |
| `MuiTheme` values | app (`static const` recommended) | app | yes |
| strings passed to `mui_text` | copied into ctx pool | ctx | yes |
| decoded `MuiImage` | `mui_image_from_bytes/ahb` | `mui_image_release` or ctx | yes (device memory) |
| shaped runs / glyphs | caches | LRU / `mui_destroy` | yes |
| geometry | per-frame | frame rotation | n/a |
| pipes | `mui_render` (format change path) | `mui_destroy` / recreate | **yes** (vk_mobile keeps pipelines) |

---

## 15. GPU resource lifetime

```
mui_create
   └─ (nothing GPU yet — lazy)

first mui_render
   ├─ pipe ui_main (premul + opaque warmed) for frame_format()
   ├─ atlas images (image_create: R8/RGBA8, IMG_SAMPLED | IMG_XFER_DST)
   ├─ geometry ring VB (buffer_create: BUF_VERTEX|BUF_INDEX, host_visible)
   └─ uniform range (per-frame ARENA_TRANSIENT, never retained)

steady state
   ├─ glyph page dirty ──► Upload once/frame ──► sampled by runs
   └─ format change after resume ──► pipe_destroy + pipe_create + pipe_warm
                                     (atlases untouched — they are not
                                      swapchain-sized, they survive)

APP_CMD_TERM_WINDOW / backgrounding
   ├─ app: gpu_suspend(gpu)   (vk_mobile destroys swapchain images)
   └─ mui: MUI_EVENT_SUSPEND → pause animations, release pointer state.
      All mui GPU objects are device-lifetime and remain valid.

APP_CMD_INIT_WINDOW / foregrounding
   ├─ app: gpu_resume(gpu, new_surface, w, h)  → new swapchain images
   └─ mui: MUI_EVENT_RESUME → resume anims.
      Next mui_render compares cached PassFormat vs frame_format();
      equal → zero work; different → recreate pipes only.

mui_destroy  (BEFORE gpu_destroy — ownership rule)
   ├─ pipe_destroy × N, image_destroy × N (pages, cache), buffer_destroy (VB)
   ├─ all CPU pools freed
   └─ never calls gpu_destroy / never destroys the surface or window
```

The invariant that makes this simple: **`mui` owns no swapchain-derived
resource**, so the entire suspend/resume dance is vk_mobile's problem plus one
format comparison. Uploads during an active frame are already ordered by
vk_mobile; nothing in this table needs a fence written by `mui`.

---

## 16. Threading model

| Thread | Touches | Sync |
|---|---|---|
| main (render) thread | everything in `MuiCtx`, all `vk_mobile` calls, platform poll | owns the ctx — no locks |
| text workers (optional, default off) | shape job queue (`mu_spsc`), per-worker FreeType/HarfBuzz faces, scratch arenas | SPSC in/out; results installed by main |
| layout workers (phase 2) | measure jobs over independent subtrees of `order[]` | main splits at subtree roots, joins before arrange |
| platform (Android) | `android_native_app_glue` runs callbacks **on the app thread** via `ALooper_pollOnce` — same thread as rendering | none needed (single-threaded by construction) |

Rationale for v1 single-threaded core: the house doctrine in
`mu_lib/AGENTS.md` — single-threaded data-layout efficiency first,
multithreading isolated and deliberate. UI frames are dominated by layout of
one tree and record of one pass; the two real parallel wins (shaping,
subtree measure) sit behind seams that are already designed (§9.4, §7.1).
Nothing in the public API changes when they flip on.

`Gpu` external-synchronization means: **never** call `vk_mobile` from a
worker, ever. The paint list is the handoff artifact if recording is ever
parallelized.

---

## 17. Android integration (Option B, NativeActivity)

### 17.1 Lifecycle — copied from the working recipe

`mui_android.c` is the visualizer's glue, factored: `handle_cmd` maps to
platform events (§12), including `INIT_WINDOW/TERM_WINDOW/CONFIG_CHANGED/
WINDOW_REDRAW_NEEDED/GAINED_FOCUS/LOST_FOCUS`, and the loop keeps the
documented `timeout = -1` iff `!have_surface || !focused`. Surface creation:
`vkCreateAndroidSurfaceKHR(gpu_raw_instance(gpu), …)`.

### 17.2 Feature-by-feature

| Feature | v1 mechanism |
|---|---|
| touch/multitouch/stylus | `AMotionEvent` → normalized `MuiEvent` (pointer ids, pressure via `AMotionEvent_getPressure`) |
| orientation / resize | `APP_CMD_CONFIG_CHANGED` → `gpu_resize` + `MUI_EVENT_RESIZE` with new size/scale; layout reflows (responsive breakpoints do the rest). No fixed orientation in the manifest of UI apps. |
| multi-window / foldables | resize events are the same path — a folded/split window is just a different width; size classes adapt (this is why container queries were chosen over device queries) |
| safe areas / cutouts | JNI `WindowInsets` read on resize → `MuiInsets` pushed with the resize event |
| IME | `ANativeActivity_showSoftInput` on text-field focus; committed text as key events (**commit-only**, §0.3); caret rect from layout anchors the *intended* candidate area for v2 |
| clipboard | raw JNI to `ClipboardManager` (`GetText`/`SetText` via `char*` conversions) — framework call, no app dex |
| drag & drop | Android 13+ `DragEvent` needs Java listeners → roadmap; v1 desktop-only DnD via GLFW |
| file picker | roadmap: JNI `Intent.ACTION_OPEN_DOCUMENT` helper behind the seam |
| permissions | already solved in-repo: `ANativeActivity`'s `AAssetManager`… actually the visualizer's `request_permission()` JNI helper is reused verbatim |
| notifications / camera | out of scope for a UI toolkit; app domain, JNI later |
| packaging | **unchanged**: aapt2 + zip + zipalign + apksigner, `hasCode=false`, `minSdk 30` (vk_mobile needs Vulkan 1.1 symbols) |

### 17.3 Desktop parity

`mui_glfw.c`: window create, `glfwCreateWindowSurface`, callbacks → same
`MuiEvent` normalization (hover exists here), content-scale → `scale`,
`GLFW_KEY_TAB/ENTER/…` → focus/activate, char callback → `MUI_EVENT_TEXT`.
Windows/X11/Wayland come free with GLFW — the "portable later" goal is met by
the seam having exactly one desktop backend.

---

## 18. Public API design

### 18.1 Header organization

```
include/mui/
  mui_types.h     leaf: MuiId, MuiRect, MuiColor, MuiBox, small enums
  mui_layout.h    MuiLayout, modes, constraints, insets, size classes
  mui_style.h     MuiStyle, MuiTheme, tokens, rules, palettes
  mui_input.h     MuiEvent, focus, gesture registration, MuiKey
  mui_anim.h      MuiAnimParams, presets, timelines
  mui_text.h      fonts, MuiFontStyle, text-buffer helper, preflight
  mui_platform.h  MuiPlatform seam + backend constructors + cache/haptic/font helpers
  mui_kit.h       reusable dashboard/UI kit widgets (cards, gauges, charts, icons)
  mui.h           umbrella: MuiCtx, lifecycle, nodes, widgets, stats
```

Apps include `<mui/mui.h>` and get everything (the umbrella includes the rest).
Internal headers live in `src/internal/` and are never installed.

### 18.2 Naming and conventions

* Functions `mui_noun_verb` style: `mui_create`, `mui_frame…` — actually
  `verb_noun` matching the repo (`gpu_create`, `frame_begin`): `mui_create`,
  `mui_remove`, `mui_set_layout`, `mui_new_frame`.
* Types `MuiXxx`, enums `MUI_XXX` with explicit `= 0` first member, bool
  returns for queries that can legitimately fail *at runtime* only.
* Handles: `MuiId {index, gen}`, `MUI_ID_NIL`, `mui_id_valid()` — same shape
  as `Buffer/Image/Pipe` in `vk_mobile.h` (stale-handle detection in debug).
* No macros in the public API except `MUI_ID_NIL`, `MUI_INF`, token
  initializers (`MUI_STYLE(...)` is deliberately *not* provided — plain struct
  literals are the API).
* Structs passed as `const MuiXxx *` for >16 bytes; small values by value.
* `void` return for setters (they cannot fail — capacity is an assert).

### 18.3 Error handling (house style)

Setup failures are **fatal where they happen** (AGENTS.md rule 2): `mui_create`
prints the reason (gpu error string, config violation) and aborts; callers do
not test it. `gpu_resume`-class runtime failures are the app's business (vk_mobile
returns `bool` there). Debug builds assert invariants (`MU_ASSERT`-style
`MUI_ASSERT`) — e.g. stale `MuiId`, exceeding budgets, calling layout mid-pass.
No error codes, no `errno`, no out-parameters for success.

The one runtime query: `mui_stats()` — counts and timings, never errors.

### 18.4 Initialization and the frame loop (realistic example)

```c
#include <mui/mui.h>
#include "vk_mobile.h"
#include <GLFW/glfw3.h>

int main(void) {
    /* --- platform: window + surface (app owns it) --- */
    glfwInit();
    GLFWwindow *win = glfwCreateWindow(1280, 800, "gallery", NULL, NULL);
    MuiPlatform plat = mui_platform_glfw(win);

    /* --- gpu: vk_mobile, app owns it --- */
    Gpu *gpu = gpu_create(&(GpuDesc){
        .name = "gallery", .enable_validation = true, .vsync = true,
        .handle_surface_pre_rotation = true,
    });
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (glfwCreateWindowSurface(gpu_raw_instance(gpu), win, NULL, &surface)
        != VK_SUCCESS) { fprintf(stderr, "surface failed\n"); return 1; }
    if (!gpu_set_surface(gpu, surface)) { fprintf(stderr, "no surface\n"); return 1; }

    /* --- ui: borrows gpu + platform, never owns them --- */
    MuiCtx *ui = mui_create(gpu, &plat, &(MuiConfig){ .max_nodes = 8192 });

    build_gallery(ui);                    /* retained tree, section 18.5 */

    double last = glfwGetTime();
    while (!glfwWindowShouldClose(win)) {
        double now = glfwGetTime();
        float dt = (float)(now - last); last = now;
        if (dt < 1/240.f) dt = 1/240.f; if (dt > 0.1f) dt = 0.1f;

        mui_new_frame(ui, dt);            /* input → gestures → animations */
        app_update(ui);                   /* app mutates the tree          */
        mui_layout(ui);                   /* no-op unless dirty            */
        mui_paint(ui);                    /* no-op unless dirty            */

        if (frame_begin(gpu)) {
            mui_render(ui);               /* one cleared UI pass           */
            frame_end(gpu);
        }
        mui_end_frame(ui);
        glfwPollEvents();
    }

    mui_destroy(ui);                      /* before gpu_destroy            */
    gpu_destroy(gpu);
    glfwDestroyWindow(win);
    glfwTerminate();
}
```

The Android `android_main` is identical from `mui_create` down; only surface
acquisition and the poll loop differ (§12, §17.1).

### 18.5 Building the tree and widgets

```c
static void build_gallery(MuiCtx *ui) {
    MuiId root = mui_root(ui);                    /* implicit root node */

    /* top app bar: dock top */
    MuiId bar = mui_box(ui, root, &(MuiLayout){
        .mode = MUI_DOCK, .dock = MUI_DOCK_TOP, .h = 56.0f });
    mui_label(ui, bar, "mui gallery");
    MuiId dark = mui_switch(ui, bar, &g_dark);    /* value pointer: app-owned */
    mui_set_handler(ui, dark, on_dark_toggled, NULL);

    /* content: two-pane master/detail on wide screens */
    MuiId body = mui_box(ui, root, &(MuiLayout){
        .mode = MUI_DOCK, .dock = MUI_DOCK_FILL, .padding = {16,16,16,16} });

    if (mui_size_class(ui, body) == MUI_SIZE_EXPANDED) {
        MuiId list = mui_list(ui, body, &(MuiLayout){
            .mode = MUI_FLEX, .w = 360, .flex_shrink = 0 });
        mui_list_items(ui, list, g_titles, g_count, on_pick, NULL);
        MuiId detail = mui_box(ui, body, &(MuiLayout){
            .mode = MUI_FLEX, .flex_grow = 1 });
        mui_label(ui, detail, g_title);
    } else {
        MuiId list = mui_list(ui, body, &(MuiLayout){ .mode = MUI_FLEX });
        mui_list_items(ui, list, g_titles, g_count, on_pick, NULL);
    }

    /* control gallery: value widgets bind to app storage */
    MuiId panel = mui_box(ui, body, &(MuiLayout){ .mode = MUI_GRID, .cols = 2 });
    mui_slider(ui, panel, &g_volume, 0.0f, 1.0f);
    mui_progress(ui, panel, &g_progress);
    mui_checkbox(ui, panel, &g_wifi, "Wi-Fi");
    mui_button(ui, panel, "Reset");
}
```

### 18.6 Ownership rules (normative)

1. The **app** owns the window, the `Gpu`, and the surface. `mui_create`
   borrows `Gpu*` and `MuiPlatform*` and must not outlive them.
2. `mui` **owns** every GPU object it creates (pipes, atlas images, geometry
   ring) and destroys them in `mui_destroy`, which the app must call **before**
   `gpu_destroy`.
3. Nodes are owned by the tree; `MuiId`s are values — invalid after remove
   (gen-checked in debug). Widgets never return interior pointers.
4. Strings/images passed in are **copied** (strings) or **copied/uploaded**
   (images) — except `mui_image_from_ahb`, which borrows the AHB until
   `mui_image_release` (documented zero-copy path).
5. Value pointers (`float *`, `bool *`, `MuiTextBuffer *`) are **borrowed**
   for the node's lifetime; the app guarantees the storage outlives the node.
   `mui` writes them (slider drag) and reads them (paint). No hidden copies —
   this is what keeps `mui` out of the app's state-management business.
6. Handlers (`mui_set_handler`) carry `void *user` owned by the app.
7. Themes passed to `mui_set_theme` are **copied** into the ctx (so static
   lifetime is not required).

### 18.7 Custom rendering escape hatch

`mui_paint_canvas(ui, id, callback)` lets a node append raw primitives
(rects, paths as triangle lists, images) during `mui_paint` — same paint list,
same batching/clipping. Games draw their HUD through this and keep full control
without a second renderer.

---

## 19. Folder structure

```
mugfx/
├── desktop/            (existing — toon demo, GLFW, vk.c; untouched)
├── mobile/             (existing — vk_mobile, pass_cache, visualizer; untouched)
└── mui/                ← this library
    ├── DESIGN.md               this document
    ├── README.md               build, budgets, quickstart
    ├── Makefile                libmui.a + examples (desktop / TARGET=android)
    ├── include/mui/
    │   ├── mui.h  mui_types.h  mui_layout.h  mui_style.h
    │   ├── mui_input.h  mui_anim.h  mui_text.h  mui_platform.h
    ├── src/
    │   ├── mui_ctx.c           create/destroy, pools, frame ring, stats
    │   ├── mui_tree.c          slot map, order[], dirty propagation
    │   ├── mui_event.c         hit test, capture/bubble, focus
    │   ├── mui_gesture.c       recognizers, pointer table
    │   ├── mui_layout.c        measure/arrange, all modes
    │   ├── mui_style.c         resolver, theme, palette
    │   ├── mui_anim.c          springs, timelines, tick
    │   ├── mui_text.c          shaping pipeline, caches, fonts
    │   ├── mui_paint.c         paint list emission, cull, clip stack
    │   ├── mui_render.c        atlases, batching, vk_mobile pass, pipes
    │   ├── mui_widgets.c       built-in constructors + class tables
    │   ├── internal/
    │   │   ├── mui_internal.h           ctx, pools, dirty bits
    │   │   ├── mui_layout_internal.h    working sets, constraint helpers
    │   │   ├── mui_render_internal.h    paint list, batches, atlas structs
    │   │   └── mui_text_internal.h      cache structs, run representation
    │   └── platform/
    │       ├── mui_glfw.c               desktop backend
    │       └── mui_android.c            NativeActivity backend (+ JNI helpers)
    ├── shaders/
    │   ├── ui.vert  ui.frag              GLSL source
    │   └── ui_spv.inc                    embedded SPIR-V (repo pattern)
    ├── external/                          freetype, harfbuzz, fribidi (vendored)
    ├── examples/
    │   └── gallery.c                     tablet gallery — the example app
    └── tests/
        ├── layout_test.c                 golden layouts (headless)
        └── event_test.c                  routing/gesture unit tests (headless)
```

Build integration: top-level `make TARGET=mobile` gains a `mui` goal;
`make -C mui` builds `libmui.a` + `gallery` on desktop. Compile flags mirror
`vk_mobile`: `-std=c17 -O2 -Wall -Wextra -Werror`, includes for `vk_mobile.h`,
`mu/`, GLFW, and (shaping on) FreeType/HarfBuzz/FriBidi.

---

## 20. Performance considerations (and how each is earned)

| Strategy | Where it lives | Effect |
|---|---|---|
| arena allocators | `mu_vm_arena` (strings, scratch), `mu_frame_arena` (per-frame lanes) | zero per-frame `malloc`, bump-pointer hot paths |
| frame allocator | 3-lane ring mirroring `FRAMES_IN_FLIGHT` | paint list/order/events never free individually |
| object pools | node slots, anim table, gesture table, style pool | O(1) recycle, no fragmentation, stable addresses |
| SoA layouts | topology / box / layout / style arrays | layout loop touches only floats it needs; SIMD-able (`mu_simd.h` ready) |
| sparse existence | shaping cache table, dirty-node stack (built during dirty walk, not scanned) | work proportional to change, not screen size |
| cache locality | `order[]` preorder flattening; style dedup pool; class tables in `.rodata` | phases are linear scans over contiguous data |
| dirty propagation | 4 counters + per-node bits; ancestor stop at size-stable nodes | idle frames do **zero** tree work |
| SIMD | box intersection (cull), SDF distance, gradient interpolation — arrays not structs | auto-vectorizable loops; measured with `mu_bench` |
| multithreading | shaping SPSC workers (config), subtree measure (phase 2) | only where measured wins; core stays single-threaded |
| batching | adjacency runs over (pipe, blend, page, clip); atlases | 10–30 draws/frame for full screens |
| draw-call reduction | glyph/icon/page atlases, virtualized lists, ≤64 binds/pass budget | bounded binds regardless of content volume |
| lock-free queues | `mu_spsc` for shape jobs and (later) paint shards | no mutexes on the frame path |
| resource lifetime | device-lifetime GPU objects, 3-slot geometry ring, LRU caps everywhere | no destroy/create churn mid-run; no leaks by construction |
| deterministic frame time | budgets: `max_animations`, glyph-raster/frame cap, paint-list cap with documented overflow behavior | worst-case frame cost is config-bounded |

Target envelope (Mali-G57 class, 1080p, full tablet screen): layout+paint
< 1.5 ms CPU, record < 0.5 ms, GPU UI pass < 2 ms, 0 allocations in steady
state. Every claim above is checkable through `mui_stats()` + vk_mobile's
`frame_stats` — the repo's "measure everything" rule applies to `mui` too.

---

## 21. Tradeoffs vs. the competition

| Axis | **mui** | Flutter | Jetpack Compose | Qt Quick | Dear ImGui | React Native |
|---|---|---|---|---|---|---|
| language / runtime | C17, no GC, no VM | Dart VM/AOT | Kotlin + ART runtime | C++/Qt meta-object | C++ (immediate) | JS engine + bridge |
| rendering | `vk_mobile` (static PSO, TBDR-aware) | Skia/Impeller | HWUI/RenderNode | scenegraph → GL/Vulkan | own GL/DX | native views or Fabric |
| UI model | retained tree, explicit dirty | retained, widget rebuild | retained, recomposition | retained scene graph | **immediate** | retained (virtual DOM) |
| per-frame cost | zero when idle; dirty-proportional | rebuild + raster | recomposition | scene sync | full re-walk always | JS reconcile + shadow tree |
| memory | fixed pools, 0 alloc/frame, init-time formula | GC pauses, larger RSS | GC | implicit sharing | grows forever (leak-prone) | GC + bridge copies |
| layout | flex/grid/stack/dock/absolute/constraint, container queries | flex + constraint (RenderBox) | composables + constraint layout | positioners (fewer) | none (manual) | Yoga (flex only) |
| text | FreeType+HarfBuzz+FriBidi, glyph atlases | Skia + HarfBuzz | Android text stack | Qt text + HarfBuzz | stb_truetype (weak) | native text views |
| styling | struct rules + tokens, dark/Material-You themes | widget props + themes | Material themes | QML CSS-like | per-window colors | CSS (real cascade) |
| platform | NativeActivity + GLFW (own seam) | own engine + embedding | Android only | official | embedded anywhere | needs a host app |
| startup / binary | small static lib (~100–300 KB + deps) | large runtime | large runtime | large | small | JS runtime + app shell |
| predictability | deterministic, budgeted, measured | good, GC tail latencies | GC + composition jitter | good | frame cost = content | worst (bridge/JS) |
| **weaknesses (honest)** | no a11y bridge yet, commit-only IME (v1), smaller widget set, no CSS tooling | lock-in, binary size | Android-only, runtime cost | licensing/size, meta-object machinery | not retained, no layout | performance, complexity |

Where `mui` wins: shipping inside an existing C/Vulkan codebase with zero
runtime dependencies, tablet-first layout, mobile-TBDR-aware rendering, and
bounded memory/frames. Where it loses today: ecosystem (widgets, tooling,
a11y bridge, IME composition) — those are roadmap, not architecture.

---

## 22. Roadmap

**v1 (this design):** core tree/SoA, dirty system, flex/grid/stack/dock/
absolute/relative/constraint/flow layout, size classes + insets + DPI, style
resolver + themes + dark mode + palette seeds, springs/easing/timelines/
implicit transitions, full input routing incl. touch gestures + focus, text
with shaping + fallback + emoji, glyph/icon atlases, batched `vk_mobile`
renderer with rounded-clip shader, ~20 widgets incl. virtualized list, scroll
with fling, text field (commit-only IME on Android), both platform backends,
gallery example, headless layout/event tests.

**v1.5:** damage/persistent-target mode (§10.6) with `frame_stats` evidence,
backdrop blur pass, preflight text warm-up API, desktop drag-and-drop,
subtree measure workers, SVG icons (nanosvg → path paint), rich-text runs.

**v2:** Java `InputConnection` helper for real IME composition (opt-in APK
dex), TalkBack bridge over the exported semantic tree, file picker/clipboard
polish via JNI, iOS backend behind the same seam, GPU-driven batching if
measured batch counts demand it.

---

## Appendix A — one-page summary of hard decisions

1. **No SDL3** — seam + GLFW + NativeActivity; commit-only IME accepted for v1.
2. **No stencil clipping** — rounded clips are fragment-shader SDF masks in
   push constants (forced by `DrawState`).
3. **No runtime CSS** — struct rules + token themes; compile-time = the C
   compiler.
4. **No per-frame allocation** — fixed pools + 3-lane frame ring + 3-slot GPU
   ring.
5. **No inheritance** — `static const MuiWidgetClass` tables + tree
   composition; custom widgets are data + up to three functions.
6. **No general render graph / no GPU-driven v1** — two fixed passes, measured
   damage mode as an option.
7. **No multithreaded core in v1** — seams for shaping/subtree layout exist;
   `Gpu` is main-thread-only by vk_mobile contract.
8. **Everything measured** — `mui_stats()` + `frame_stats` + profile scopes
   ship in v1, because unmeasured performance claims violate the repo's rules.

---

## Appendix B — Surviving Android Auto-Rotate & Surface Lifecycle

1. **Manifest**: declare
   `android:configChanges="orientation|screenSize|screenLayout|smallestScreenSize|keyboardHidden|uiMode"`
   and `android:resizeableActivity="true"` on `NativeActivity` so Android does not destroy
   the process/activity on rotation.
2. **Keep `Gpu` + `MuiCtx` alive on `APP_CMD_TERM_WINDOW`**:
   Instead of calling `mui_destroy()` + `gpu_destroy()` when `app->window == NULL`, call
   `mui_notify_suspend(ui)`, `gpu_suspend(gpu)`, and `vkDestroySurfaceKHR(...)`. When the
   new `ANativeWindow` arrives (`APP_CMD_INIT_WINDOW`), recreate the `VkSurfaceKHR`, call
   `gpu_resume(gpu, surface, ww, wh)`, and call `mui_notify_resume(ui)`. Fonts, atlases,
   pipelines, scroll positions, and UI state survive instantaneously.
3. **Sync `gpu_resize` before `mui_new_frame` / `frame_begin`**:
   Poll `ANativeWindow_getWidth`/`Height` each frame; if it differs from `gpu_info(gpu)`,
   call `gpu_resize(gpu, ww, wh)` before `mui_new_frame()` drains `MUI_EVENT_RESIZE` and
   before `frame_begin()` acquires a swapchain image.
4. **Insets convergence**:
   `mui_platform_android`'s `p_poll` automatically detects `ANativeWindow` size changes
   and re-polls `WindowInsets` for 20 frames across transitions so landscape navigation bar
   safe areas stay accurate even when WindowManagerService updates insets asynchronously.

---

## Appendix C — Modular UI Kit (`mui_kit.h`), Semantic Tokens & Platform Helpers

To keep app code free of custom `MuiDraw` math and platform JNI boilerplate, reusable
primitives live directly inside `mui`:

1. **Semantic theme tokens** (`mui_style.h`):
   - `MUI_T_OUTLINE_SUBTLE` — hairline dividers and card borders
   - `MUI_T_SUCCESS` — healthy / nominal status color
   - `MUI_T_WARNING` — amber / caution status color
   - `MUI_T_INFO` — informational highlight / cool accent

2. **Dashboard & UI Kit widgets** (`mui_kit.h`, included via `<mui/mui.h>`):
   All stateful kit widgets live in fixed 96-byte `MUI_DATA_STRIDE` node storage
   with zero per-frame allocation and `*_set()` updaters that dirty paint only on change:
   - Structure & typography: `mui_styled_label()`, `mui_card()`, `mui_card_ex()`,
     `mui_section_header()`, `mui_pill()`
   - Vector indicators: `mui_icon()` / `mui_icon_set()` (`MUI_ICON_*`),
     `mui_pulse_dot()` / `mui_pulse_dot_set()`
   - Data visualizations: `mui_gauge()` / `mui_gauge_set()`,
     `mui_hbar()` / `mui_hbar_set()`, `mui_segmented_bar()` / `mui_segmented_bar_set()`,
     `mui_chart()` / `mui_chart_set()` (auto-scaled multi-series time charts),
     `mui_bar_grid()` / `mui_bar_grid_set()` (e.g. per-core frequency bars)

3. **Portable platform & pipeline helpers** (`mui_platform.h`):
   - Optional `MuiPlatform` callbacks `data_dir`, `haptic`, and `open_settings`
     wrapped safely by `mui_platform_data_dir()`, `mui_platform_haptic()`, and
     `mui_platform_open_settings()` (Android implements vibrator/Settings Intent JNI;
     desktop GLFW provides safe no-op fallbacks).
   - `mui_load_system_fonts(ui, &mono_font)` loads system proportional regular/bold
     and optional monospace fonts on Android and Linux/desktop.
   - `mui_pipeline_cache_load(dir, file, &buf, &sz)` and
     `mui_pipeline_cache_save(dir, file, gpu)` wrap atomic persistence for `vk_mobile`'s
     `initial_pipeline_cache` / `gpu_save_pipeline_cache`.
