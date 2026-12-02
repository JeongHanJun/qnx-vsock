/* Linux stand-ins for the few QNX calls virtio_pci.c uses, so the transport can be
 * exercised against QEMU's real vhost-vsock device from a Linux guest (userspace). */
#ifndef SHIM_NEUTRINO_H
#define SHIM_NEUTRINO_H
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>
#include <sys/mman.h>
#define EOK 0
#define NOFD (-1)
#define MAP_PHYS 0
#define PROT_NOCACHE 0
typedef int64_t off64_t_shim;
void *shim_dma(size_t len);
int   shim_phys(void *p, size_t len, off_t *phys);
void *mmap_device_memory(void *a, size_t len, int prot, int flags, uint64_t phys);
#define mmap(a, l, p, f, fd, o) shim_dma(l)
#define mem_offset64(p, fd, l, off, c) shim_phys((void *)(p), (l), (off))
#define off64_t off_t
#endif
