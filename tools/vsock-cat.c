/* vsock-cat - copy stdin/stdout to a vsock stream (like nc for vsock).
 *
 *   vsock-cat CID PORT      connect (host is CID 2)
 *   vsock-cat -l PORT       listen and serve one connection
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <devctl.h>
#include "vsock.h"

static int write_all(int fd, const char *p, ssize_t n)
{
    while (n > 0) {
        ssize_t w = write(fd, p, (size_t)n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        n -= w;
    }
    return 0;
}

int main(int argc, char **argv)
{
    int fd;
    if (argc == 3 && strcmp(argv[1], "-l") == 0) {
        int lfd = vsock_listen((uint32_t)strtoul(argv[2], NULL, 0), 1);
        if (lfd < 0) {
            perror("vsock_listen");
            return 1;
        }
        struct vsock_addr peer;
        fd = vsock_accept(lfd, &peer);
        if (fd < 0) {
            perror("vsock_accept");
            return 1;
        }
        fprintf(stderr, "connection from %u:%u\n", peer.cid, peer.port);
        close(lfd);
    } else if (argc == 3) {
        fd = vsock_connect((uint32_t)strtoul(argv[1], NULL, 0), (uint32_t)strtoul(argv[2], NULL, 0));
        if (fd < 0) {
            perror("vsock_connect");
            return 1;
        }
    } else {
        fprintf(stderr, "usage: vsock-cat CID PORT | vsock-cat -l PORT\n");
        return 2;
    }

    struct pollfd p[2] = { { .fd = 0, .events = POLLIN }, { .fd = fd, .events = POLLIN } };
    char buf[16384];
    int stdin_open = 1;
    for (;;) {
        p[0].fd = stdin_open ? 0 : -1;
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            return 1;
        }
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n <= 0) {
                break;
            }
            write_all(1, buf, n);
        }
        if (stdin_open && (p[0].revents & (POLLIN | POLLHUP))) {
            ssize_t n = read(0, buf, sizeof(buf));
            if (n <= 0) {
                uint32_t how = 2; /* we are done sending */
                devctl(fd, DCMD_VSOCK_SHUTDOWN, &how, sizeof(how), NULL);
                stdin_open = 0;
            } else if (write_all(fd, buf, n) < 0) {
                perror("write");
                break;
            }
        }
    }
    close(fd);
    return 0;
}
