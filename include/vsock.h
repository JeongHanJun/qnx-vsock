/*
 * vsock for QNX 8.0 - client API.
 *
 * vsockd exposes the virtio-vsock device as /dev/vsock. Every open() of
 * /dev/vsock is one stream socket. Connected sockets are ordinary file
 * descriptors: read(), write(), poll(), select() and close() work as usual.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef QNX_VSOCK_H
#define QNX_VSOCK_H

#include <stdint.h>
#include <devctl.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VSOCK_PATH          "/dev/vsock"

#ifndef VMADDR_CID_ANY
#define VMADDR_CID_ANY      0xffffffffu
#define VMADDR_CID_HOST     2u
#define VMADDR_PORT_ANY     0xffffffffu
#endif

struct vsock_addr {
    uint32_t cid;
    uint32_t port;
};

struct vsock_listen_req {
    uint32_t port;
    uint32_t backlog;
};

struct vsock_accept_res {
    uint32_t token;        /* hand to DCMD_VSOCK_ADOPT on a fresh fd */
    struct vsock_addr peer;
};

struct vsock_info {
    uint32_t local_cid;
    uint32_t state;        /* VSOCK_ST_* */
    struct vsock_addr local;
    struct vsock_addr peer;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
};

enum {
    VSOCK_ST_FREE = 0,
    VSOCK_ST_CONNECTING,
    VSOCK_ST_CONNECTED,
    VSOCK_ST_LISTEN,
    VSOCK_ST_CLOSED,
};

#define DCMD_VSOCK_CONNECT  __DIOTF(_DCMD_MISC, 0x56, struct vsock_addr)
#define DCMD_VSOCK_LISTEN   __DIOT (_DCMD_MISC, 0x57, struct vsock_listen_req)
#define DCMD_VSOCK_ACCEPT   __DIOF (_DCMD_MISC, 0x58, struct vsock_accept_res)
#define DCMD_VSOCK_ADOPT    __DIOT (_DCMD_MISC, 0x59, uint32_t)
#define DCMD_VSOCK_INFO     __DIOF (_DCMD_MISC, 0x5a, struct vsock_info)
#define DCMD_VSOCK_SHUTDOWN __DIOT (_DCMD_MISC, 0x5b, uint32_t)  /* 1=RD 2=WR */

/* Convenience wrappers (libvsock). They return -1 and set errno on error. */
int vsock_connect(uint32_t cid, uint32_t port);
int vsock_listen(uint32_t port, int backlog);
int vsock_accept(int listen_fd, struct vsock_addr *peer);
int vsock_local_cid(uint32_t *cid);

#ifdef __cplusplus
}
#endif
#endif
