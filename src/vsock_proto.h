/* virtio-vsock wire format (virtio spec 1.2, section 5.10).
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef VSOCK_PROTO_H
#define VSOCK_PROTO_H

#include <stdint.h>

#define VIRTIO_ID_VSOCK_PCI     0x1053   /* 0x1040 + 19 */
#define VIRTIO_VENDOR           0x1af4

#define VSOCK_RXQ   0
#define VSOCK_TXQ   1
#define VSOCK_EVQ   2

#define VIRTIO_VSOCK_TYPE_STREAM 1

enum {
    VIRTIO_VSOCK_OP_INVALID        = 0,
    VIRTIO_VSOCK_OP_REQUEST        = 1,
    VIRTIO_VSOCK_OP_RESPONSE       = 2,
    VIRTIO_VSOCK_OP_RST            = 3,
    VIRTIO_VSOCK_OP_SHUTDOWN       = 4,
    VIRTIO_VSOCK_OP_RW             = 5,
    VIRTIO_VSOCK_OP_CREDIT_UPDATE  = 6,
    VIRTIO_VSOCK_OP_CREDIT_REQUEST = 7,
};

#define VIRTIO_VSOCK_SHUTDOWN_RCV  1   /* sender will not receive any more */
#define VIRTIO_VSOCK_SHUTDOWN_SEND 2   /* sender will not send any more */

#define VIRTIO_VSOCK_EVENT_TRANSPORT_RESET 0

struct vsock_hdr {
    uint64_t src_cid;
    uint64_t dst_cid;
    uint32_t src_port;
    uint32_t dst_port;
    uint32_t len;
    uint16_t type;
    uint16_t op;
    uint32_t flags;
    uint32_t buf_alloc;
    uint32_t fwd_cnt;
} __attribute__((packed));

_Static_assert(sizeof(struct vsock_hdr) == 44, "vsock header must be 44 bytes");

#define VSOCK_MAX_PAYLOAD 4096u
#define VSOCK_PKT_SIZE   (sizeof(struct vsock_hdr) + VSOCK_MAX_PAYLOAD)

#endif
