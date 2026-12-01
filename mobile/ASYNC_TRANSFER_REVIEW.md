# Evaluation: extending asynchronous upload tickets

Status: **design evaluation only**. No image-upload, GPU-copy or arena-backed
ticket API is implemented here, and no allocation or submission policy changes.
The existing synchronous `Upload` calls and standalone buffer-upload ticket
remain the supported interfaces. Pulse remains bindful.

## Application relevance

The current Pulse Android and desktop preview create a standalone host-coherent
audio buffer and write it through `buffer_info().mapped`. Its scene image is a
render attachment later sampled by the composite pass; it is not populated by
`upload_image`. Both create the Gpu without enabling asynchronous frames. This
source inspection is not a runtime profile: there is currently no measured
Pulse image-upload, GPU-copy or arena-upload bottleneck. In particular, don't
turn on async frames for Pulse merely as part of this work: its single mapped
audio buffer would require independent CPU/GPU lifetime synchronization or
per-frame storage before being overwritten while earlier frames can read it.

## Existing behavior and lifetime constraints

* `upload_buffer_async()` copies the caller's bytes into its own mapped staging
  allocation, flushes noncoherent memory as needed, then submits one copy and
  an individual fence on the existing queue. Up to 16 tickets and 256 MiB of
  unretired **payload** are allowed; the byte cap is not actual allocation size.
  The ticket owns staging, command buffer and fence until completion is observed.
  The source pointer can be reused after return, but mapped source memory must
  already be safe for CPU access. The destination must stay alive. Buffer
  destruction currently waits for device idle; failed waits do not justify freeing
  pending resources. Ticket completion does not imply completion of later uses.
* Async buffer uploads reject every GPU-owned arena backing buffer and the
  internal transfer staging buffer. DEVICE and STAGING arenas are monotonic;
  TRANSIENT ranges belong to one active frame, with separate backing buffers
  per async frame slot. On slot reuse after its fence, the backing buffer's
  generation changes. `arena_alias` allows reuse of storage only when the caller
  has already established that previous use is finished; it does not pin ranges.
* `begin_upload()` waits and retires device work before returning. Its current
  `upload_buffer` writes mapped buffer memory on the CPU, and `copy_buffer`
  invalidates the source as needed then uses CPU `memmove`, including overlapping
  ranges. These are **not** existing asynchronous GPU buffer-copy semantics.
* Image upload, readback, image copy and mip generation use image subresource
  state and synchronous queue waits. Upload/readback use a shared internal
  staging buffer capped by the staging arena capacity. Transfers support a whole
  mip/layer/aspect or whole 3-D mip for selected formats, sample count 1 and
  required usage bits; compressed formats use block dimensions. D24S8 state is
  tracked together per mip/layer and existing aspect upload/copy requires the
  destination already initialized. These restrictions must not silently widen.
* Image state records layout, stages, access and definedness per mip/layer.
  The tracker describes submitted queue work, not a promise that it has already
  finished. `image_destroy`, swapchain release and frame-size changes wait for
  idle through existing paths. Frame-size replacement can retain the public
  image handle/generation while swapping its underlying Vulkan image, so handle
  generation alone does not protect an old pending Vulkan image.

## Decision

**Defer all three extensions** until a concrete application workload and
measurements justify their complexity. Do not interpret rejection as a permanent
architectural rule: standalone image upload is the most plausible first follow-up
if an actual streaming-texture workload needs it. Standalone buffer-to-buffer
copy is separately assessable; image copy and arena support are higher-risk.
Keep the synchronous paths intact and preserve Vulkan 1.1, one queue and the
current bindful application code.

## Minimum contract for a future image-upload ticket

1. Use a dedicated staging allocation per ticket or another bounded allocator
   with explicit fence-based ownership; do **not** reuse the current single
   synchronous staging buffer while it is in flight. Define the ticket/byte
   budget, exact accounting, allocation/flush behavior and exhaustion errors.
2. Start conservatively with one whole supported subresource of a standalone,
   non-imported, single-sample image, exact current size/format/usage and
   depth/stencil constraints. Reject swapchain images, imported hardware buffers,
   frame-sized images, unsupported forms and overlapping active scopes until
   their ownership and state rules are separately designed. No partial-image or
   additional format support is implied. Image destruction must not free an
   in-flight image; a failed wait cannot count as retirement.
3. Record dependencies for prior GPU reads **and** writes before overwriting;
   transition the correct aspect/subresource from the tracked layout. Queue
   submission order by itself is not a substitute for Vulkan memory/layout
   dependencies. On successful submit, commit the pending logical state so a
   later declared same-queue pass can emit a correct dependency without waiting
   on the ticket. Track D24S8 depth/stencil coupling correctly. CPU-visible
   state must not pretend the GPU has already completed.
4. Commit state only at the appropriate successful-submission boundary; on
   known pre-submit or guaranteed-unsubmitted failure, restore/preserve the old
   state and clean up. For device loss or any submission outcome where work may
   be in flight, retain referenced resources until completion or permitted
   lost-device teardown, do not claim a successful ticket, and treat the
   destination contents/layout as uncertain. A design must specify how later
   operations are blocked or recovered; the current upload-lost flag only blocks
   **new async buffer uploads**, not every backend operation.
5. Specify image resize/replacement, destruction, recreation and device-loss
   behavior explicitly before accepting frame-sized/imported images. In
   particular, a public handle with unchanged generation is insufficient to
   prove the underlying `VkImage` is unchanged.
6. Test native and actually forced Vulkan 1.1 with synchronization validation:
   upload then consume without ticket wait, repeat writes and read/write hazards,
   mips/layers/3-D and supported compressed/depth formats, invalid ranges,
   noncoherent flush, source reuse, pending destruction/resize, ticket
   saturation, failures at allocation/record/submit/fence/idle and uncertain
   submission, stale handles, and readback correctness. Synthetic failure and
   coherent-memory simulations are not real device-loss or noncoherent coverage.
   Android imports and real Android drivers require device access.

## Copy and arena-specific requirements

* **Buffer copy:** preserve source and destination lifetimes, range bounds and
  dependencies on prior GPU/host work; record destination writes for later
  passes and define CPU mapping visibility. A GPU copy may not implement the
  current synchronous `memmove` behavior for overlapping memory: reject overlap
  or provide a separately designed safe implementation. Define what a copy
  ticket owns and how its work is bounded even when there is no staging payload.
  Do not silently change `copy_buffer` behavior.
* **Image copy:** independently track source and destination subresources,
  layout/aspect transitions and definedness, including same-image disjoint
  subresources and D24S8 coupling. Recheck format, dimensions, usage and overlap
  restrictions. Failure must not leave partially committed logical state. The
  source and destination must both survive until the command is known retired.
* **Persistent arena ranges:** backing storage is long-lived, but aliasing and
  mapped CPU writes can still race in-flight copies. Decide whether the caller
  explicitly owns all range lifetime/alias synchronization or the backend pins
  ranges and rejects conflicting alias/CPU access; a backing-buffer handle alone
  is not a range-lifetime guarantee. Define invalidation and bounded tracking.
* **Transient arena ranges:** require an active frame, validate the exact current
  slot and generation and forbid stale/out-of-frame use. A successfully submitted
  final frame fence on the same queue can cover earlier submissions, but failure
  before that fence is successfully submitted requires a separate safe
  retirement path. Ticket lifetime must not permit slot reuse to race work,
  including failures, suspend/resize, frame abort and teardown. Do not rely on a
  frame fence that was never successfully queued. Define CPU reuse independently
  of GPU queue ordering.

The existing host tests explicitly check that DEVICE, STAGING, their aliases,
current TRANSIENT ranges and transient aliases are rejected; the Xvfb async-frame
test also checks out-of-frame and stale-after-slot-reuse ranges. These are
regressions for today's restriction, not proof of a future extension's safety.
