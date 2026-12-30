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

//
// web.h -- the page carries the packets of one connection; there are no
// sockets and no addresses in the browser
//

#include "system/web.h"

// address the engine connected to, for show: the page knows the real peer
static netadr_t web_peer;

static const char *os_error_string(int err)
{
    return strerror(err);
}

static int os_udp_recv(qsocket_t sock, void *data,
                       size_t len, netadr_t *from)
{
    int ret = Web_RecvPacket(data, len);

    *from = web_peer;
    return ret ? ret : NET_AGAIN;
}

static int os_udp_send(qsocket_t sock, const void *data,
                       size_t len, const netadr_t *to)
{
    web_peer = *to;
    Web_SendPacket(data, len);
    return len;
}

static int os_unsupported(void)
{
    net_error = ENOTSUP;
    return NET_ERROR;
}

#define os_recv(sock, data, len, flags)     os_unsupported()
#define os_send(sock, data, len, flags)     os_unsupported()
#define os_listen(sock, backlog)            os_unsupported()
#define os_connect(sock, to)                os_unsupported()
#define os_getsockopt(sock, level, name, val)   os_unsupported()
#define os_make_nonblock(sock, val)         NET_OK
#define os_setsockopt(sock, level, name, val)   NET_OK
#define os_bind(sock, addr, addrlen)        NET_OK
#define os_connect_hack(e)                  NET_OK
#define os_net_init()                       (void)0
#define os_net_shutdown()                   (void)0

static neterr_t os_accept(qsocket_t sock, qsocket_t *newsock, netadr_t *from)
{
    *newsock = -1;
    return os_unsupported();
}

static neterr_t os_getsockname(qsocket_t sock, netadr_t *name)
{
    memset(name, 0, sizeof(*name));
    name->type = NA_IP;
    return NET_OK;
}

static qsocket_t os_socket(int domain, int type, int protocol)
{
    if (domain != AF_INET || type != SOCK_DGRAM) {
        net_error = ENOTSUP;
        return -1;
    }

    Web_NetReset();
    return 0;
}

static void os_closesocket(qsocket_t sock)
{
}

// never waits, unless the engine has a thread of its own
static int os_poll(struct pollfd *fds, int nfds, int timeout)
{
    int count = 0;

#ifdef __EMSCRIPTEN_PTHREADS__
    if (timeout && !Web_PacketWaiting())
        Web_Sleep(Q_clip(timeout, 1, 100) * 1000);
#endif

    for (int i = 0; i < nfds; i++) {
        fds[i].revents = 0;
        if (fds[i].fd != -1 && fds[i].events & POLLIN && Web_PacketWaiting()) {
            fds[i].revents = POLLIN;
            count++;
        }
    }

    return count;
}
