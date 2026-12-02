/*
 * Minimal virtio 1.x PCI transport for QNX 8.0 (split virtqueues only).
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef VIRTIO_H
#define VIRTIO_H

#include <stdint.h>
#include <stddef.h>

/* device status bits */
#define VIRTIO_STATUS_ACK          1
#define VIRTIO_STATUS_DRIVER       2
#define VIRTIO_STATUS_DRIVER_OK    4
#define VIRTIO_STATUS_FEATURES_OK  8
#define VIRTIO_STATUS_FAILED       128

#define VIRTIO_F_VERSION_1         32

/* PCI capability cfg_type values */
#define VIRTIO_PCI_CAP_COMMON_CFG  1
#define VIRTIO_PCI_CAP_NOTIFY_CFG  2
#define VIRTIO_PCI_CAP_ISR_CFG     3
#define VIRTIO_PCI_CAP_DEVICE_CFG  4

/* offsets inside struct virtio_pci_common_cfg */
#define VPC_DFSELECT     0x00
#define VPC_DF           0x04
#define VPC_GFSELECT     0x08
#define VPC_GF           0x0c
#define VPC_MSIX         0x10
#define VPC_NUMQ         0x12
#define VPC_STATUS       0x14
#define VPC_CFGGEN       0x15
#define VPC_Q_SELECT     0x16
#define VPC_Q_SIZE       0x18
#define VPC_Q_MSIX       0x1a
#define VPC_Q_ENABLE     0x1c
#define VPC_Q_NOFF       0x1e
#define VPC_Q_DESCLO     0x20
#define VPC_Q_DESCHI     0x24
#define VPC_Q_AVAILLO    0x28
#define VPC_Q_AVAILHI    0x2c
#define VPC_Q_USEDLO     0x30
#define VPC_Q_USEDHI     0x34

#define VRING_DESC_F_NEXT   1
#define VRING_DESC_F_WRITE  2

struct vring_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct vring_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
};

struct vring_used_elem {
    uint32_t id;
    uint32_t len;
};

struct vring_used {
    uint16_t flags;
    uint16_t idx;
    struct vring_used_elem ring[];
};

/*
 * One split virtqueue. Every descriptor owns one fixed DMA buffer of
 * buf_size bytes (desc i -> buffer i), so a request is always a single
 * descriptor. That keeps the ring logic small and is enough for vsock,
 * where every packet is header + at most 4 KiB of payload.
 */
struct vq {
    uint16_t            index;
    uint16_t            size;
    struct vring_desc  *desc;
    struct vring_avail *avail;
    struct vring_used  *used;
    uint64_t            ring_phys;
    void               *ring_mem;
    size_t              ring_len;

    uint8_t            *bufs;
    uint64_t            bufs_phys;
    size_t              buf_size;

    uint16_t            last_used;
    uint16_t            free_head;
    uint16_t            num_free;
    uint16_t           *next_free;

    volatile uint16_t  *notify;
};

struct virtio_dev {
    unsigned            bdf;          /* pci_bdf_t */
    void               *hdl;          /* pci_devhdl_t */
    volatile uint8_t   *common;
    volatile uint8_t   *isr;
    volatile uint8_t   *devcfg;
    volatile uint8_t   *notify_base;
    uint32_t            notify_mult;
    int                 irq;          /* -1 when not available */
    uint64_t            features;
};

int  virtio_pci_open(struct virtio_dev *d, uint16_t vendor, uint16_t device, unsigned index);
int  virtio_negotiate(struct virtio_dev *d, uint64_t wanted);
int  virtio_vq_setup(struct virtio_dev *d, struct vq *q, uint16_t index,
                     uint16_t max_size, size_t buf_size);
void virtio_driver_ok(struct virtio_dev *d);
void virtio_reset(struct virtio_dev *d);
uint8_t virtio_isr_ack(struct virtio_dev *d);

/* descriptor helpers */
int   vq_get_desc(struct vq *q);                    /* -1 when full */
void  vq_put_desc(struct vq *q, uint16_t id);
void *vq_buf(struct vq *q, uint16_t id);
void  vq_submit(struct vq *q, uint16_t id, uint32_t len, int device_writes);
void  vq_kick(struct vq *q);
int   vq_pop_used(struct vq *q, uint16_t *id, uint32_t *len); /* 1 when one was popped */

#endif
