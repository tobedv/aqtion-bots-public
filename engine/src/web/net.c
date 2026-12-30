/*
This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

#include "shared/shared.h"
#include "common/common.h"
#include "common/net/net.h"
#include "system/web.h"

#include <emscripten.h>

// A burst larger than this is dropped, as a socket buffer would.
#define QUEUE_SIZE  256

#ifdef __EMSCRIPTEN_PTHREADS__

// The network worker writes what comes and sends what goes, both straight
// from here. Each counter has one writer.
static web_packet_t in[WEB_PACKETS], out[WEB_PACKETS];

static __attribute__((constructor)) void set_queues(void)
{
    web.in = (int)in;
    web.out = (int)out;
    web.packets = WEB_PACKETS;
    web.stride = sizeof(web_packet_t);
}

void Web_NetReset(void)
{
    atomic_store(&web.packets_read, atomic_load(&web.packets_in));
}

bool Web_PacketWaiting(void)
{
    return atomic_load(&web.packets_in) != web.packets_read;
}

size_t Web_RecvPacket(void *data, size_t size)
{
    const web_packet_t *p = &in[(unsigned)web.packets_read % WEB_PACKETS];
    size_t len;

    if (!Web_PacketWaiting())
        return 0;

    len = min(p->len, size);
    memcpy(data, p->data, len);
    atomic_fetch_add(&web.packets_read, 1);
    return len;
}

void Web_SendPacket(const void *data, size_t len)
{
    unsigned head = web.packets_out;
    web_packet_t *p = &out[head % WEB_PACKETS];

    if (head - (unsigned)atomic_load(&web.packets_sent) >= WEB_PACKETS || len > sizeof(p->data))
        return;

    memcpy(p->data, data, len);
    p->len = len;
    p->time = Web_Now();
    p->input = web_input_taken;
    atomic_store(&web.packets_out, head + 1);
    __builtin_wasm_memory_atomic_notify((int *)&web.packets_out, 1);
}

#else

typedef struct {
    size_t  len;
    byte    data[MAX_PACKETLEN];
} packet_t;

static packet_t queue[QUEUE_SIZE];
static unsigned queue_head, queue_tail;

EM_JS(void, js_send, (const void *data, size_t len), {
    Module.onSend(HEAPU8.slice(data, data + len));
});

// The page asks where to put a packet, writes it there and commits it.
EMSCRIPTEN_KEEPALIVE void *Web_PacketBuffer(void)
{
    if (queue_head - queue_tail >= QUEUE_SIZE)
        return NULL;
    return queue[queue_head % QUEUE_SIZE].data;
}

EMSCRIPTEN_KEEPALIVE void Web_PacketCommit(size_t len)
{
    queue[queue_head % QUEUE_SIZE].len = len;
    queue_head++;
}

void Web_NetReset(void)
{
    queue_tail = queue_head;
}

bool Web_PacketWaiting(void)
{
    return queue_head != queue_tail;
}

size_t Web_RecvPacket(void *data, size_t size)
{
    const packet_t *p;

    if (queue_head == queue_tail)
        return 0;

    p = &queue[queue_tail++ % QUEUE_SIZE];
    memcpy(data, p->data, min(p->len, size));
    return min(p->len, size);
}

void Web_SendPacket(const void *data, size_t len)
{
    js_send(data, len);
}

#endif
