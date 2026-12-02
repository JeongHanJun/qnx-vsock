/* libvsock - small wrappers around the /dev/vsock devctl interface.
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <devctl.h>
#include "vsock.h"

static int fail(int fd, int err)
{
    if (fd >= 0) {
        close(fd);
    }
    errno = err;
    return -1;
}

int vsock_connect(uint32_t cid, uint32_t port)
{
    int fd = open(VSOCK_PATH, O_RDWR);
    if (fd == -1) {
        return -1;
    }
    struct vsock_addr a = { .cid = cid, .port = port };
    int rc = devctl(fd, DCMD_VSOCK_CONNECT, &a, sizeof(a), NULL);
    if (rc != EOK) {
        return fail(fd, rc);
    }
    return fd;
}

int vsock_listen(uint32_t port, int backlog)
{
    int fd = open(VSOCK_PATH, O_RDWR);
    if (fd == -1) {
        return -1;
    }
    struct vsock_listen_req req = { .port = port, .backlog = (uint32_t)backlog };
    int rc = devctl(fd, DCMD_VSOCK_LISTEN, &req, sizeof(req), NULL);
    if (rc != EOK) {
        return fail(fd, rc);
    }
    return fd;
}

int vsock_accept(int listen_fd, struct vsock_addr *peer)
{
    struct vsock_accept_res res;
    int rc = devctl(listen_fd, DCMD_VSOCK_ACCEPT, &res, sizeof(res), NULL);
    if (rc != EOK) {
        errno = rc;
        return -1;
    }
    int fd = open(VSOCK_PATH, O_RDWR);
    if (fd == -1) {
        return -1;
    }
    rc = devctl(fd, DCMD_VSOCK_ADOPT, &res.token, sizeof(res.token), NULL);
    if (rc != EOK) {
        return fail(fd, rc);
    }
    if (peer != NULL) {
        *peer = res.peer;
    }
    return fd;
}

int vsock_local_cid(uint32_t *cid)
{
    int fd = open(VSOCK_PATH, O_RDWR);
    if (fd == -1) {
        return -1;
    }
    struct vsock_info info;
    int rc = devctl(fd, DCMD_VSOCK_INFO, &info, sizeof(info), NULL);
    close(fd);
    if (rc != EOK) {
        errno = rc;
        return -1;
    }
    *cid = info.local_cid;
    return 0;
}
