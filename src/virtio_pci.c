/*
 * virtio 1.x PCI transport on top of the QNX 8.0 PCI server (libpci).
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <pci/pci.h>

#include "virtio.h"
#include "log.h"

#define rd8(p, o)      (*(volatile uint8_t  *)((p) + (o)))
#define rd16(p, o)     (*(volatile uint16_t *)((p) + (o)))
#define rd32(p, o)     (*(volatile uint32_t *)((p) + (o)))
#define wr8(p, o, v)   (*(volatile uint8_t  *)((p) + (o)) = (v))
#define wr16(p, o, v)  (*(volatile uint16_t *)((p) + (o)) = (v))
#define wr32(p, o, v)  (*(volatile uint32_t *)((p) + (o)) = (v))

/* Allocate physically contiguous, uncached memory usable for DMA. */
static void *dma_alloc(size_t len, uint64_t *phys)
{
    void *p = mmap(NULL, len, PROT_READ | PROT_WRITE | PROT_NOCACHE,
                   MAP_PHYS | MAP_ANON | MAP_SHARED, NOFD, 0);
    if (p == MAP_FAILED) {
        return NULL;
    }
    off64_t off;
    if (mem_offset64(p, NOFD, len, &off, NULL) == -1) {
        munmap(p, len);
        return NULL;
    }
    memset(p, 0, len);
    *phys = (uint64_t)off;
    return p;
}

int virtio_pci_open(struct virtio_dev *d, uint16_t vendor, uint16_t device, unsigned index)
{
    memset(d, 0, sizeof(*d));
    d->irq = -1;

    pci_bdf_t bdf = pci_device_find(index, vendor, device, PCI_CCODE_ANY);
    if (bdf == PCI_BDF_NONE) {
        LOG_ERR("no PCI device %04x:%04x (index %u)", vendor, device, index);
        return ENODEV;
    }
    d->bdf = bdf;

    pci_err_t err;
    pci_devhdl_t hdl = pci_device_attach(bdf, pci_attachFlags_EXCLUSIVE_OWNER, &err);
    if (hdl == NULL) {
        LOG_ERR("pci_device_attach: %s", pci_strerror(err));
        return EBUSY;
    }
    d->hdl = hdl;

    /* BARs */
    pci_ba_t ba[7];
    int_t nba = 7;
    err = pci_device_read_ba(hdl, &nba, ba, pci_reqType_e_UNSPECIFIED);
    if (err != PCI_ERR_OK) {
        LOG_ERR("pci_device_read_ba: %s", pci_strerror(err));
        return EIO;
    }

    /* enable memory decoding + bus mastering */
    uint16_t cmd = 0;
    pci_device_cfg_rd16(bdf, 0x04, &cmd);
    cmd |= 0x0006;
    cmd &= ~0x0400;  /* make sure INTx is not disabled */
    pci_device_cfg_wr16(hdl, 0x04, cmd, NULL);

    /* walk the capability list and map the regions virtio describes */
    volatile uint8_t *bar_map[7] = { 0 };
    uint8_t cap = 0;
    pci_device_cfg_rd8(bdf, 0x34, &cap);
    while (cap != 0) {
        uint8_t id = 0, next = 0, type = 0, bar = 0;
        uint32_t off = 0, len = 0;
        pci_device_cfg_rd8(bdf, cap + 0, &id);
        pci_device_cfg_rd8(bdf, cap + 1, &next);
        if (id == 0x09) { /* vendor specific = virtio */
            pci_device_cfg_rd8(bdf, cap + 3, &type);
            pci_device_cfg_rd8(bdf, cap + 4, &bar);
            pci_device_cfg_rd32(bdf, cap + 8, &off);
            pci_device_cfg_rd32(bdf, cap + 12, &len);

            int slot = -1;
            for (int i = 0; i < nba; i++) {
                if (ba[i].bar_num == bar) {
                    slot = i;
                    break;
                }
            }
            if (slot >= 0 && ba[slot].type == pci_asType_e_MEM) {
                if (bar_map[bar] == NULL) {
                    void *m = mmap_device_memory(NULL, ba[slot].size,
                                                 PROT_READ | PROT_WRITE | PROT_NOCACHE,
                                                 0, ba[slot].addr);
                    if (m == MAP_FAILED) {
                        LOG_ERR("mmap BAR%u: %s", bar, strerror(errno));
                        return EIO;
                    }
                    bar_map[bar] = m;
                }
                volatile uint8_t *base = bar_map[bar] + off;
                switch (type) {
                case VIRTIO_PCI_CAP_COMMON_CFG: d->common = base; break;
                case VIRTIO_PCI_CAP_ISR_CFG:    d->isr = base; break;
                case VIRTIO_PCI_CAP_DEVICE_CFG: d->devcfg = base; break;
                case VIRTIO_PCI_CAP_NOTIFY_CFG:
                    d->notify_base = base;
                    pci_device_cfg_rd32(bdf, cap + 16, &d->notify_mult);
                    break;
                default: break;
                }
            }
            (void)len;
        }
        cap = next;
    }

    if (!d->common || !d->isr || !d->notify_base) {
        LOG_ERR("device has no modern virtio capabilities");
        return ENOTSUP;
    }

    pci_irq_t irq[1];
    int_t nirq = 1;
    if (pci_device_read_irq(hdl, &nirq, irq) == PCI_ERR_OK && nirq > 0) {
        d->irq = irq[0];
    }

    LOG_INFO("virtio device %04x:%04x at bdf 0x%x, irq %d, notify mult %u",
             vendor, device, (unsigned)bdf, d->irq, d->notify_mult);
    return EOK;
}

void virtio_reset(struct virtio_dev *d)
{
    wr8(d->common, VPC_STATUS, 0);
    while (rd8(d->common, VPC_STATUS) != 0) {
        /* the spec says wait until the device reads back 0 */
    }
}

int virtio_negotiate(struct virtio_dev *d, uint64_t wanted)
{
    virtio_reset(d);
    wr8(d->common, VPC_STATUS, VIRTIO_STATUS_ACK);
    wr8(d->common, VPC_STATUS, VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER);

    wr32(d->common, VPC_DFSELECT, 0);
    uint64_t f = rd32(d->common, VPC_DF);
    wr32(d->common, VPC_DFSELECT, 1);
    f |= (uint64_t)rd32(d->common, VPC_DF) << 32;

    uint64_t use = f & wanted;
    if (!(use & (1ULL << VIRTIO_F_VERSION_1))) {
        LOG_ERR("device does not offer VIRTIO_F_VERSION_1 (features 0x%llx)",
                (unsigned long long)f);
        wr8(d->common, VPC_STATUS, VIRTIO_STATUS_FAILED);
        return ENOTSUP;
    }
    wr32(d->common, VPC_GFSELECT, 0);
    wr32(d->common, VPC_GF, (uint32_t)use);
    wr32(d->common, VPC_GFSELECT, 1);
    wr32(d->common, VPC_GF, (uint32_t)(use >> 32));

    wr8(d->common, VPC_STATUS,
        VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK);
    if (!(rd8(d->common, VPC_STATUS) & VIRTIO_STATUS_FEATURES_OK)) {
        LOG_ERR("device refused features 0x%llx", (unsigned long long)use);
        return ENOTSUP;
    }
    d->features = use;
    return EOK;
}

int virtio_vq_setup(struct virtio_dev *d, struct vq *q, uint16_t index,
                    uint16_t max_size, size_t buf_size)
{
    memset(q, 0, sizeof(*q));
    wr16(d->common, VPC_Q_SELECT, index);
    uint16_t size = rd16(d->common, VPC_Q_SIZE);
    if (size == 0) {
        return ENOENT;
    }
    if (size > max_size) {
        size = max_size;
        wr16(d->common, VPC_Q_SIZE, size);
    }

    size_t desc_len  = 16u * size;
    size_t avail_len = 6u + 2u * size;
    size_t used_off  = (desc_len + avail_len + 3u) & ~3u;
    size_t used_len  = 6u + 8u * size;
    size_t ring_len  = (used_off + used_len + 4095u) & ~4095u;

    uint64_t rphys;
    uint8_t *ring = dma_alloc(ring_len, &rphys);
    if (ring == NULL) {
        return ENOMEM;
    }
    uint64_t bphys;
    size_t bufs_len = (buf_size * size + 4095u) & ~4095u;
    uint8_t *bufs = dma_alloc(bufs_len, &bphys);
    if (bufs == NULL) {
        return ENOMEM;
    }

    q->index     = index;
    q->size      = size;
    q->ring_mem  = ring;
    q->ring_len  = ring_len;
    q->ring_phys = rphys;
    q->desc      = (struct vring_desc *)ring;
    q->avail     = (struct vring_avail *)(ring + desc_len);
    q->used      = (struct vring_used *)(ring + used_off);
    q->bufs      = bufs;
    q->bufs_phys = bphys;
    q->buf_size  = buf_size;
    q->next_free = calloc(size, sizeof(uint16_t));
    if (q->next_free == NULL) {
        return ENOMEM;
    }
    for (uint16_t i = 0; i < size; i++) {
        q->desc[i].addr = bphys + (uint64_t)i * buf_size;
        q->next_free[i] = (uint16_t)(i + 1);
    }
    q->free_head = 0;
    q->num_free  = size;

    uint64_t pd = rphys, pa = rphys + desc_len, pu = rphys + used_off;
    wr32(d->common, VPC_Q_DESCLO, (uint32_t)pd);
    wr32(d->common, VPC_Q_DESCHI, (uint32_t)(pd >> 32));
    wr32(d->common, VPC_Q_AVAILLO, (uint32_t)pa);
    wr32(d->common, VPC_Q_AVAILHI, (uint32_t)(pa >> 32));
    wr32(d->common, VPC_Q_USEDLO, (uint32_t)pu);
    wr32(d->common, VPC_Q_USEDHI, (uint32_t)(pu >> 32));
    wr16(d->common, VPC_Q_MSIX, 0xffff); /* no MSI-X: use INTx */

    uint16_t noff = rd16(d->common, VPC_Q_NOFF);
    q->notify = (volatile uint16_t *)(d->notify_base + (size_t)noff * d->notify_mult);

    wr16(d->common, VPC_Q_ENABLE, 1);
    return EOK;
}

void virtio_driver_ok(struct virtio_dev *d)
{
    wr16(d->common, VPC_MSIX, 0xffff);
    wr8(d->common, VPC_STATUS,
        VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
        VIRTIO_STATUS_FEATURES_OK | VIRTIO_STATUS_DRIVER_OK);
}

uint8_t virtio_isr_ack(struct virtio_dev *d)
{
    return *d->isr; /* reading clears it */
}

int vq_get_desc(struct vq *q)
{
    if (q->num_free == 0) {
        return -1;
    }
    uint16_t id = q->free_head;
    q->free_head = q->next_free[id];
    q->num_free--;
    return id;
}

void vq_put_desc(struct vq *q, uint16_t id)
{
    q->next_free[id] = q->free_head;
    q->free_head = id;
    q->num_free++;
}

void *vq_buf(struct vq *q, uint16_t id)
{
    return q->bufs + (size_t)id * q->buf_size;
}

void vq_submit(struct vq *q, uint16_t id, uint32_t len, int device_writes)
{
    q->desc[id].addr  = q->bufs_phys + (uint64_t)id * q->buf_size;
    q->desc[id].len   = len;
    q->desc[id].flags = device_writes ? VRING_DESC_F_WRITE : 0;
    q->desc[id].next  = 0;

    uint16_t ai = q->avail->idx;
    q->avail->ring[ai % q->size] = id;
    atomic_thread_fence(memory_order_seq_cst);
    q->avail->idx = (uint16_t)(ai + 1);
}

void vq_kick(struct vq *q)
{
    atomic_thread_fence(memory_order_seq_cst);
    *q->notify = q->index;
}

int vq_pop_used(struct vq *q, uint16_t *id, uint32_t *len)
{
    atomic_thread_fence(memory_order_seq_cst);
    if (q->last_used == *(volatile uint16_t *)&q->used->idx) {
        return 0;
    }
    struct vring_used_elem *e = &q->used->ring[q->last_used % q->size];
    *id  = (uint16_t)e->id;
    *len = e->len;
    q->last_used++;
    return 1;
}
