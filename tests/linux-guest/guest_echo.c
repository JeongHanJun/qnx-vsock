/* Transport + wire-format check: drives QEMU's vhost-vsock-pci from a Linux guest
 * through the same virtio_pci.c that vsockd uses, and echoes every stream back.
 * The host side (check.py) connects with plain AF_VSOCK and compares the bytes. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include "virtio.h"
#include "vsock_proto.h"
int g_verbose = 1;
static struct virtio_dev d; static struct vq rx, tx, ev; static uint64_t cid;
static uint8_t pend[8u << 20]; static size_t plen, poff; static uint32_t sent_fwd; static struct vsock_hdr last;
static uint32_t fwd[65536], peer_alloc[65536], peer_fwd[65536], txcnt[65536];

static void send(const struct vsock_hdr *in, uint16_t op, const void *data, uint32_t len) {
  int id; while ((id = vq_get_desc(&tx)) < 0) { uint16_t u; uint32_t l; while (vq_pop_used(&tx, &u, &l)) vq_put_desc(&tx, u); }
  uint8_t *b = vq_buf(&tx, (uint16_t)id); struct vsock_hdr h; memset(&h, 0, sizeof h);
  h.src_cid = cid; h.dst_cid = in->src_cid; h.src_port = in->dst_port; h.dst_port = in->src_port;
  h.type = 1; h.op = op; h.len = len; h.buf_alloc = 256 * 1024; h.fwd_cnt = fwd[in->src_port & 0xffff];
  memcpy(b, &h, sizeof h); if (len) memcpy(b + sizeof h, data, len);
  vq_submit(&tx, (uint16_t)id, sizeof h + len, 0); vq_kick(&tx);
}
int main(void) {
  if (virtio_pci_open(&d, VIRTIO_VENDOR, VIRTIO_ID_VSOCK_PCI, 0)) return 1;
  if (virtio_negotiate(&d, 1ULL << 32)) return 1;
  if (virtio_vq_setup(&d, &rx, 0, 64, VSOCK_PKT_SIZE) || virtio_vq_setup(&d, &tx, 1, 64, VSOCK_PKT_SIZE) || virtio_vq_setup(&d, &ev, 2, 4, 8)) { puts("vq setup failed"); return 1; }
  virtio_driver_ok(&d);
  cid = *(volatile uint32_t *)d.devcfg;
  for (int i = 0; i < rx.size; i++) vq_submit(&rx, (uint16_t)vq_get_desc(&rx), VSOCK_PKT_SIZE, 1);
  vq_kick(&rx);
  for (int i = 0; i < ev.size; i++) vq_submit(&ev, (uint16_t)vq_get_desc(&ev), 8, 1);
  vq_kick(&ev);
  printf("GUEST READY cid=%llu\n", (unsigned long long)cid); fflush(stdout);
  unsigned long long pkts = 0, bytes = 0;
  for (;;) {
    uint16_t id; uint32_t len; int any = 0;
    while (vq_pop_used(&rx, &id, &len)) {
      any = 1; struct vsock_hdr h; uint8_t *b = vq_buf(&rx, id); memcpy(&h, b, sizeof h); pkts++;
      unsigned p = h.src_port & 0xffff; peer_alloc[p] = h.buf_alloc; peer_fwd[p] = h.fwd_cnt;
      switch (h.op) {
      case VIRTIO_VSOCK_OP_REQUEST: fwd[p] = 0; txcnt[p] = 0; plen = poff = 0; sent_fwd = 0; send(&h, VIRTIO_VSOCK_OP_RESPONSE, NULL, 0); printf("REQUEST from %llu:%u -> RESPONSE\n", (unsigned long long)h.src_cid, h.src_port); break;
      case VIRTIO_VSOCK_OP_RW:
        /* keep the bytes; they go back out as soon as the host gives credit */
        if (plen + h.len <= sizeof(pend)) { memcpy(pend + plen, b + sizeof h, h.len); plen += h.len; }
        fwd[p] += h.len; bytes += h.len; last = h;
        if (fwd[p] - sent_fwd >= 65536) { send(&h, VIRTIO_VSOCK_OP_CREDIT_UPDATE, NULL, 0); sent_fwd = fwd[p]; }
        break;
      case VIRTIO_VSOCK_OP_CREDIT_REQUEST: send(&h, VIRTIO_VSOCK_OP_CREDIT_UPDATE, NULL, 0); break;
      case VIRTIO_VSOCK_OP_SHUTDOWN: send(&h, VIRTIO_VSOCK_OP_RST, NULL, 0); printf("SHUTDOWN -> RST, echoed %llu bytes in %llu packets so far\n", bytes, pkts); fflush(stdout); break;
      default: break;
      }
      vq_submit(&rx, id, VSOCK_PKT_SIZE, 1);
    }
    if (any) vq_kick(&rx);
    while (poff < plen) {
      unsigned p = last.src_port & 0xffff;
      uint32_t credit = peer_alloc[p] - (txcnt[p] - peer_fwd[p]);
      if (credit == 0 || (int32_t)credit < 0) break;
      uint32_t n = plen - poff; if (n > 4096) n = 4096; if (n > credit) n = credit;
      send(&last, VIRTIO_VSOCK_OP_RW, pend + poff, n); poff += n; txcnt[p] += n;
    }
    if (poff == plen) poff = plen = 0;
    { uint16_t u; uint32_t l; while (vq_pop_used(&tx, &u, &l)) vq_put_desc(&tx, u); }
  }
}
