#include "vk_mobile.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

int main(int argc, char **argv) {
    assert(argc == 2);
    Gpu *g = gpu_create(&(GpuDesc){.enable_validation = true});
    assert(g);
    Buffer b = buffer_create(g, &(BufferDesc){.size = 64, .host_visible = true,
        .usage = BUF_DEVICE | BUF_INDIRECT | BUF_XFER_SRC | BUF_XFER_DST});
    assert(HANDLE_VALID(b));
    Range all = RANGE_AT(b, 0, 64), args = RANGE_AT(b, 0, 12);
    uint32_t zero[16] = {0};
    Upload *u = upload_begin(g); assert(u); upload_buffer(u, all, (DataSpan){ zero, (uint32_t)(all).size }); upload_end(g, u);
    ShaderId shader = shader_load_path(g, argv[1], STAGE_COMPUTE); assert(shader);
    Pipe pipe = pipe_compute(g, shader); assert(HANDLE_VALID(pipe));
    PassDesc d = {.kind = PASS_COMPUTE, .pipe = pipe, .buffer_count = 2,
        .buffers = {use_storage_buffer(all, ACC_RW, STAGE_COMPUTE), use_indirect_read(args)}};
    Pass *p = begin_pass(g, &d);
    if (!p) { fprintf(stderr, "%s\n", gpu_error(g)); return 1; }
    bind_storage_buffer(p, all);
    uint32_t mode = 2; dispatch(p, BYTE_SPAN(mode), 1, 1, 1);
    mode = 0; dispatch_indirect(p, BYTE_SPAN(mode), args);
    mode = 1; dispatch(p, BYTE_SPAN(mode), 1, 1, 1);
    mode = 0; dispatch_indirect(p, BYTE_SPAN(mode), args);
    end_pass(p);
    // A second pass consumes GPU-produced arguments across submissions, with
    // the overlapping declarations in the opposite order.
    BufferUse tmp = d.buffers[0]; d.buffers[0] = d.buffers[1]; d.buffers[1] = tmp;
    p = begin_pass(g, &d); assert(p); bind_storage_buffer(p, all);
    dispatch_indirect(p, BYTE_SPAN(mode), args); end_pass(p);
    // Undeclared indirect reads retain the existing conservative behavior.
    d.buffers[0] = use_storage_buffer(all, ACC_RW, STAGE_COMPUTE); d.buffer_count = 1;
    p = begin_pass(g, &d); assert(p); bind_storage_buffer(p, all);
    dispatch_indirect(p, BYTE_SPAN(mode), args); end_pass(p);
    Readback *r = readback_buffer_sync(g, all); assert(r);
    const uint32_t *v = readback_data(g, r).data;
    if (v[0] != 1 || v[1] != 1 || v[2] != 1 || v[3] != 5) {
        fprintf(stderr, "bad results: %u %u %u %u\n", v[0], v[1], v[2], v[3]); return 1;
    }
    readback_destroy(g, r);
    // Indirect reads must use the indirect stage and cannot be writable.
    d.buffer_count = 2; d.buffers[1] = use_indirect_read(args);
    d.buffers[1].stages = STAGE_COMPUTE; assert(!begin_pass(g, &d));
    d.buffers[1] = use_indirect_read(args); d.buffers[1].access = ACC_WRITE; assert(!begin_pass(g, &d));
    pipe_destroy(g, pipe); buffer_destroy(g, b); gpu_destroy(g);
    puts("compute indirect declarations and GPU-generated arguments passed");
    return 0;
}
