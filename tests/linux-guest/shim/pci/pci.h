#ifndef SHIM_PCI_H
#define SHIM_PCI_H
#include <stdint.h>
typedef unsigned pci_bdf_t;
typedef void *pci_devhdl_t;
typedef int pci_err_t;
typedef int int_t;
typedef int pci_irq_t;
typedef struct { uint64_t addr, size; int type; int bar_num; } pci_ba_t;
#define PCI_BDF_NONE 0xffffffffu
#define PCI_CCODE_ANY 0xffffffffu
#define PCI_ERR_OK 0
#define pci_attachFlags_EXCLUSIVE_OWNER 0
#define pci_reqType_e_UNSPECIFIED 0
#define pci_asType_e_MEM 1
#define pci_asType_e_IO 2
pci_bdf_t pci_device_find(unsigned idx, uint16_t vid, uint16_t did, unsigned cls);
pci_devhdl_t pci_device_attach(pci_bdf_t bdf, int flags, pci_err_t *err);
pci_err_t pci_device_read_ba(pci_devhdl_t h, int_t *nba, pci_ba_t *ba, int req);
pci_err_t pci_device_read_irq(pci_devhdl_t h, int_t *n, pci_irq_t *irq);
pci_err_t pci_device_cfg_rd8(pci_bdf_t b, unsigned off, uint8_t *v);
pci_err_t pci_device_cfg_rd16(pci_bdf_t b, unsigned off, uint16_t *v);
pci_err_t pci_device_cfg_rd32(pci_bdf_t b, unsigned off, uint32_t *v);
pci_err_t pci_device_cfg_wr16(pci_devhdl_t h, unsigned off, uint16_t v, uint16_t *o);
const char *pci_strerror(pci_err_t e);
#endif
