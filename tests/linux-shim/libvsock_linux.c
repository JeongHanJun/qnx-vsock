/* Linux AF_VSOCK implementation of the vsock.h API, for testing the guest tools
 * against the host tool without a QNX VM (uses vsock loopback, CID 1). */
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <linux/vm_sockets.h>
#include "vsock.h"
int vsock_connect(uint32_t cid, uint32_t port) {
  int fd = socket(AF_VSOCK, SOCK_STREAM, 0); if (fd < 0) return -1;
  struct sockaddr_vm a; memset(&a,0,sizeof a); a.svm_family=AF_VSOCK; a.svm_cid=cid; a.svm_port=port;
  if (connect(fd,(void*)&a,sizeof a)) { close(fd); return -1; } return fd; }
int vsock_listen(uint32_t port, int backlog) {
  int fd = socket(AF_VSOCK, SOCK_STREAM, 0); if (fd < 0) return -1;
  struct sockaddr_vm a; memset(&a,0,sizeof a); a.svm_family=AF_VSOCK; a.svm_cid=VMADDR_CID_ANY; a.svm_port=port;
  if (bind(fd,(void*)&a,sizeof a) || listen(fd,backlog)) { close(fd); return -1; } return fd; }
int vsock_accept(int lfd, struct vsock_addr *peer) {
  struct sockaddr_vm a; socklen_t l = sizeof a; int fd = accept(lfd,(void*)&a,&l);
  if (fd >= 0 && peer) { peer->cid=a.svm_cid; peer->port=a.svm_port; } return fd; }
int vsock_local_cid(uint32_t *cid) { *cid = 1; return 0; }
