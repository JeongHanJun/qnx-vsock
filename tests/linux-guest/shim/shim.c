#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include "pci/pci.h"
#include <stdint.h>
#include <sys/types.h>

static char g_dev[256];          /* /sys/bus/pci/devices/XXXX */
static uint8_t *g_pool; static size_t g_used;

void *shim_dma(size_t len) {
  if (!g_pool) {
    g_pool = mmap(NULL, 2u << 20, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB|MAP_LOCKED|MAP_POPULATE, -1, 0);
    if (g_pool == MAP_FAILED) { perror("hugepage"); exit(1); }
  }
  len = (len + 4095) & ~4095ul;
  if (g_used + len > (2u << 20)) return MAP_FAILED;
  void *p = g_pool + g_used; g_used += len; return p;
}
int shim_phys(void *p, size_t len, off_t *phys) {
  (void)len; int fd = open("/proc/self/pagemap", O_RDONLY); uint64_t e;
  uintptr_t v = (uintptr_t)p; pread(fd, &e, 8, (off_t)(v / 4096) * 8); close(fd);
  if (!(e >> 63)) return -1;
  *phys = (off_t)((e & ((1ull << 55) - 1)) * 4096 + (v % 4096)); return 0;
}
static int rd(const char *name, char *buf, size_t n) {
  char p[512]; snprintf(p, sizeof p, "%s/%s", g_dev, name); int fd = open(p, O_RDONLY);
  if (fd < 0) return -1; ssize_t r = read(fd, buf, n - 1); close(fd); buf[r > 0 ? r : 0] = 0; return 0; }
pci_bdf_t pci_device_find(unsigned idx, uint16_t vid, uint16_t did, unsigned cls) {
  (void)cls; DIR *d = opendir("/sys/bus/pci/devices"); struct dirent *e; unsigned n = 0;
  while ((e = readdir(d))) { if (e->d_name[0] == '.') continue;
    snprintf(g_dev, sizeof g_dev, "/sys/bus/pci/devices/%s", e->d_name); char b[32];
    rd("vendor", b, sizeof b); unsigned v = strtoul(b, 0, 16); rd("device", b, sizeof b); unsigned dv = strtoul(b, 0, 16);
    if (v == vid && dv == did && n++ == idx) { closedir(d); return 1; } }
  closedir(d); return PCI_BDF_NONE; }
pci_devhdl_t pci_device_attach(pci_bdf_t b, int f, pci_err_t *err) { (void)b; (void)f; *err = 0; return (void *)1; }
pci_err_t pci_device_read_ba(pci_devhdl_t h, int_t *nba, pci_ba_t *ba, int req) {
  (void)h; (void)req; char p[512]; snprintf(p, sizeof p, "%s/resource", g_dev); FILE *f = fopen(p, "r");
  unsigned long long s, e, fl; int i = 0, n = 0;
  while (fscanf(f, "%llx %llx %llx", &s, &e, &fl) == 3 && i < 6) {
    if (s && n < *nba) { ba[n].addr = s; ba[n].size = e - s + 1; ba[n].type = (fl & 0x200) ? 1 : 2; ba[n].bar_num = i; n++; } i++; }
  fclose(f); *nba = n; return 0; }
pci_err_t pci_device_read_irq(pci_devhdl_t h, int_t *n, pci_irq_t *irq) { (void)h; (void)irq; *n = 0; return 1; }
static pci_err_t cfg(unsigned off, void *v, size_t n, int w) {
  char p[512]; snprintf(p, sizeof p, "%s/config", g_dev); int fd = open(p, w ? O_RDWR : O_RDONLY);
  ssize_t r = w ? pwrite(fd, v, n, off) : pread(fd, v, n, off); close(fd); return r == (ssize_t)n ? 0 : 1; }
pci_err_t pci_device_cfg_rd8(pci_bdf_t b, unsigned o, uint8_t *v) { (void)b; return cfg(o, v, 1, 0); }
pci_err_t pci_device_cfg_rd16(pci_bdf_t b, unsigned o, uint16_t *v) { (void)b; return cfg(o, v, 2, 0); }
pci_err_t pci_device_cfg_rd32(pci_bdf_t b, unsigned o, uint32_t *v) { (void)b; return cfg(o, v, 4, 0); }
pci_err_t pci_device_cfg_wr16(pci_devhdl_t h, unsigned o, uint16_t v, uint16_t *x) { (void)h; (void)x; return cfg(o, &v, 2, 1); }
const char *pci_strerror(pci_err_t e) { return e ? "error" : "ok"; }
void *mmap_device_memory(void *a, size_t len, int prot, int flags, uint64_t phys) {
  (void)a; (void)prot; (void)flags; char p[512]; FILE *f; snprintf(p, sizeof p, "%s/resource", g_dev); f = fopen(p, "r");
  unsigned long long s, e, fl; int i = 0;
  while (fscanf(f, "%llx %llx %llx", &s, &e, &fl) == 3) { if (s && phys >= s && phys <= e) break; i++; }
  fclose(f); snprintf(p, sizeof p, "%s/resource%d", g_dev, i); int fd = open(p, O_RDWR | O_SYNC);
  if (fd < 0) { perror(p); return MAP_FAILED; }
  void *m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)(phys - s)); close(fd); return m; }
