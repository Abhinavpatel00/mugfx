// Exercise capacity/stale-handle checks without allocating hundreds of MiB.
#include "../vk_mobile.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
int main(void) {
    Gpu *g=calloc(1,sizeof *g); assert(g);
    g->buffers[1].buffer=(VkBuffer)(uintptr_t)1; g->buffers[1].generation=1;
    g->buffers[1].size=MAX_UPLOAD_IN_FLIGHT_BYTES+1;
    uint8_t dummy=0; Buffer b={1,1};
    assert(!HANDLE_VALID(upload_buffer_async(g,RANGE_AT(b,0,MAX_UPLOAD_IN_FLIGHT_BYTES+1),&dummy)));
    assert(strstr(gpu_error(g),"byte capacity"));
    g->upload_in_flight_bytes=MAX_UPLOAD_IN_FLIGHT_BYTES-3;
    assert(!HANDLE_VALID(upload_buffer_async(g,RANGE_AT(b,0,4),&dummy)));
    assert(strstr(gpu_error(g),"byte capacity"));
    g->upload_in_flight_bytes=0;
    for (unsigned i=0; i<MAX_UPLOAD_TICKETS; ++i) { g->upload_tickets[i].state=2; g->upload_tickets[i].generation=1; }
    assert(!HANDLE_VALID(upload_buffer_async(g,RANGE_AT(b,0,1),&dummy)));
    assert(strstr(gpu_error(g),"ticket capacity"));
    assert(upload_ticket_poll(g,(UploadTicket){1,2})==UPLOAD_TICKET_ERROR);
    assert(upload_ticket_release(g,(UploadTicket){1,1}));
    assert(upload_ticket_poll(g,(UploadTicket){1,1})==UPLOAD_TICKET_ERROR);
    free(g); puts("async upload capacity and stale-handle unit checks passed"); return 0;
}
