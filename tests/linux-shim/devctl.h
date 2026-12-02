/* Stand-in for QNX <devctl.h> so the guest tools can be unit-tested on Linux. */
#ifndef SHIM_DEVCTL_H
#define SHIM_DEVCTL_H
#define _DCMD_MISC 0
#define __DIOT(c,n,t)  (n)
#define __DIOF(c,n,t)  (n)
#define __DIOTF(c,n,t) (n)
#define EOK 0
#include <sys/socket.h>
static inline int devctl(int fd, int cmd, void *d, unsigned n, int *info)
{ (void)n; (void)info; if (cmd == 0x5b) { unsigned how = *(unsigned *)d; return shutdown(fd, how == 2 ? SHUT_WR : SHUT_RD) ? -1 : 0; } return -1; }
#endif
