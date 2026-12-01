#include "buffer_tracker.h"
#include <stdlib.h>
#include <string.h>

// Track exact prior writer and all outstanding read stages per interval. Cache
// only exact stage/access visibility pairs: OR-ing pairs can invent visibility
// combinations that were never synchronized.
enum { VISIBILITY_SLOTS = 8 };
typedef struct Visibility { VkPipelineStageFlags2 stages; VkAccessFlags2 access; } Visibility;
typedef struct Segment {
    VkDeviceSize lo, hi;
    BarrierPrior prior;
    Visibility visible[VISIBILITY_SLOTS];
    unsigned visible_count;
} Segment;
typedef struct BufferEntry {
    VkBuffer buffer;
    VkDeviceSize size;
    Segment *segments;
    size_t count;
} BufferEntry;
struct BufferTracker { BufferEntry *entries; size_t count; };

BufferTracker *buffer_tracker_create(void) { return calloc(1, sizeof(BufferTracker)); }
void buffer_tracker_destroy(BufferTracker *t) {
    if (!t) return;
    for (size_t i = 0; i < t->count; ++i) free(t->entries[i].segments);
    free(t->entries);
    free(t);
}
static BufferEntry *find(BufferTracker *t, VkBuffer b) {
    if (!t) return NULL;
    for (size_t i = 0; i < t->count; ++i) if (t->entries[i].buffer == b) return &t->entries[i];
    return NULL;
}
bool buffer_tracker_register(BufferTracker *t, VkBuffer b, VkDeviceSize size) {
    if (!t || b == VK_NULL_HANDLE || !size || find(t, b)) return false;
    if (t->count == SIZE_MAX / sizeof(*t->entries)) return false;
    Segment *seg = calloc(1, sizeof(*seg));
    if (!seg) return false;
    seg->hi = size;
    BufferEntry *entries = realloc(t->entries, (t->count + 1) * sizeof(*entries));
    if (!entries) { free(seg); return false; }
    t->entries = entries;
    t->entries[t->count++] = (BufferEntry){ .buffer = b, .size = size, .segments = seg, .count = 1 };
    return true;
}
bool buffer_tracker_forget(BufferTracker *t, VkBuffer b) {
    BufferEntry *e = find(t, b);
    if (!e) return false;
    size_t n = (size_t)(e - t->entries);
    free(e->segments);
    memmove(t->entries + n, t->entries + n + 1, (t->count - n - 1) * sizeof(*e));
    --t->count;
    return true;
}
static bool already_visible(const Segment *s, BarrierScope scope) {
    for (unsigned i = 0; i < s->visible_count; ++i) {
        if ((s->visible[i].stages & scope.stages) == scope.stages &&
            (s->visible[i].access & scope.read_access) == scope.read_access) return true;
    }
    return false;
}
static void remember_visibility(Segment *s, BarrierScope scope) {
    if (s->visible_count < VISIBILITY_SLOTS)
        s->visible[s->visible_count++] = (Visibility){scope.stages, scope.read_access};
}

bool buffer_tracker_use(BufferTracker *t, VkCommandBuffer cb,
                        PFN_vkCmdPipelineBarrier2 cmd, VkBuffer buffer,
                        VkDeviceSize offset, VkDeviceSize size, BarrierScope next) {
    BufferEntry *e = find(t, buffer);
    if (!e || !cmd || cb == VK_NULL_HANDLE || !next.stages ||
        !(next.read_access | next.write_access) || offset >= e->size || !size) return false;
    if (size == VK_WHOLE_SIZE) size = e->size - offset;
    if (size > e->size - offset) return false;
    const VkDeviceSize end = offset + size;
    // Each interval can split at most twice; build a new copy transactionally.
    if (e->count > (SIZE_MAX - 2) / 3 || e->count * 3 + 2 > SIZE_MAX / sizeof(Segment)) return false;
    size_t capacity = e->count * 3 + 2;
    Segment *updated = malloc(capacity * sizeof(*updated));
    VkBufferMemoryBarrier2 *barriers = malloc(capacity * sizeof(*barriers));
    if (!updated || !barriers) { free(updated); free(barriers); return false; }
    size_t count = 0;
    uint32_t nbarriers = 0;
    bool ok = true;
    for (size_t i = 0; i < e->count; ++i) {
        Segment s = e->segments[i];
        if (s.hi <= offset || s.lo >= end) { updated[count++] = s; continue; }
        if (s.lo < offset) { Segment left = s; left.hi = offset; updated[count++] = left; s.lo = offset; }
        Segment right = s;
        const bool has_right = s.hi > end;
        if (has_right) { right.lo = end; s.hi = end; }
        BarrierPrior prior = s.prior;
        const bool read_only = !next.write_access;
        if (read_only && already_visible(&s, next)) {
            prior.write_stages = 0;
            prior.write_access = 0;
        }
        VkBufferMemoryBarrier2 b;
        BarrierResult result = buffer_barrier(buffer, s.lo, s.hi - s.lo, prior, next, &b);
        if (result == BARRIER_INVALID || (result == BARRIER_NEEDED && nbarriers == UINT32_MAX)) {
            ok = false; break;
        }
        if (result == BARRIER_NEEDED) barriers[nbarriers++] = b;
        if (next.write_access) {
            s.prior = (BarrierPrior){ .read_stages = next.read_access ? next.stages : 0,
                                      .write_stages = next.stages,
                                      .write_access = next.write_access };
            s.visible_count = 0;
        } else {
            s.prior.read_stages |= next.stages;
            if (result == BARRIER_NEEDED && s.prior.write_access) remember_visibility(&s, next);
        }
        updated[count++] = s;
        if (has_right) updated[count++] = right;
    }
    if (ok) ok = emit_barriers(cmd, cb, barriers, nbarriers, NULL, 0);
    if (ok) { free(e->segments); e->segments = updated; e->count = count; }
    else free(updated);
    free(barriers);
    return ok;
}
