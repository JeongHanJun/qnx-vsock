/* vsock-agent - lets the host run commands and move files in a QNX guest
 * over vsock, with no network device in the guest.
 *
 * Every connection carries one request. Messages are framed as
 *   [type:1][len:4, little endian][data:len]
 * Requests:  'R' run (data = shell command)
 *            'P' put (data = path), then 'D' chunks, then 'Z'
 *            'G' get (data = path)
 * Replies:   'O' stdout chunk, 'E' stderr chunk, 'X' exit status (int32),
 *            'D' file chunk, 'Z' end of file, '!' error text
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include "vsock.h"

#define DEFAULT_PORT 5000
#define MAX_FRAME    (1u << 20)

static int write_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int read_all(int fd, void *buf, size_t n)
{
    char *p = buf;
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int send_frame(int fd, char type, const void *data, uint32_t len)
{
    /* header and payload in one write, so each frame leaves as full-size packets */
    static unsigned char buf[5 + 65536];
    unsigned char h[5] = { (unsigned char)type, len & 0xff, (len >> 8) & 0xff,
                           (len >> 16) & 0xff, (len >> 24) & 0xff };
    if (len <= 65536) {
        memcpy(buf, h, 5);
        if (len) memcpy(buf + 5, data, len);
        return write_all(fd, buf, 5 + len);
    }
    if (write_all(fd, h, 5) < 0) return -1;
    return write_all(fd, data, len);
}

static int recv_frame(int fd, char *type, char **data, uint32_t *len)
{
    unsigned char h[5];
    if (read_all(fd, h, 5) < 0) return -1;
    *type = (char)h[0];
    *len = (uint32_t)h[1] | ((uint32_t)h[2] << 8) | ((uint32_t)h[3] << 16) | ((uint32_t)h[4] << 24);
    if (*len > MAX_FRAME) return -1;
    *data = malloc(*len + 1);
    if (*data == NULL) return -1;
    if (*len && read_all(fd, *data, *len) < 0) {
        free(*data);
        return -1;
    }
    (*data)[*len] = '\0';
    return 0;
}

static void send_error(int fd, const char *what)
{
    char msg[512];
    snprintf(msg, sizeof(msg), "%s: %s", what, strerror(errno));
    send_frame(fd, '!', msg, (uint32_t)strlen(msg));
}

static void do_run(int fd, const char *cmd)
{
    int out[2], err[2];
    if (pipe(out) < 0 || pipe(err) < 0) {
        send_error(fd, "pipe");
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        send_error(fd, "fork");
        return;
    }
    if (pid == 0) {
        dup2(out[1], 1);
        dup2(err[1], 2);
        close(out[0]); close(out[1]); close(err[0]); close(err[1]);
        close(fd);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, 0);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    close(out[1]);
    close(err[1]);

    struct pollfd p[2] = { { .fd = out[0], .events = POLLIN }, { .fd = err[0], .events = POLLIN } };
    int open_pipes = 2;
    char buf[8192];
    while (open_pipes > 0) {
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; i++) {
            if (p[i].fd >= 0 && (p[i].revents & (POLLIN | POLLHUP | POLLERR))) {
                ssize_t n = read(p[i].fd, buf, sizeof(buf));
                if (n <= 0) {
                    close(p[i].fd);
                    p[i].fd = -1;
                    open_pipes--;
                } else {
                    send_frame(fd, i == 0 ? 'O' : 'E', buf, (uint32_t)n);
                }
            }
        }
    }
    int status = 0;
    waitpid(pid, &status, 0);
    int32_t code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    send_frame(fd, 'X', &code, sizeof(code));
}

static void do_put(int fd, const char *path)
{
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s.part", path);
    int f = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (f < 0) {
        send_error(fd, tmp);
        return;
    }
    for (;;) {
        char type;
        char *data;
        uint32_t len;
        if (recv_frame(fd, &type, &data, &len) < 0) {
            close(f);
            unlink(tmp);
            return;
        }
        if (type == 'D') {
            if (write_all(f, data, len) < 0) {
                send_error(fd, "write");
                free(data);
                close(f);
                unlink(tmp);
                return;
            }
            free(data);
        } else {
            free(data);
            break;
        }
    }
    close(f);
    /* rename so a running binary of the same name is replaced, not rewritten */
    if (rename(tmp, path) < 0) {
        send_error(fd, "rename");
        return;
    }
    int32_t ok = 0;
    send_frame(fd, 'X', &ok, sizeof(ok));
}

static void do_get(int fd, const char *path)
{
    int f = open(path, O_RDONLY);
    if (f < 0) {
        send_error(fd, path);
        return;
    }
    static char buf[65536];
    ssize_t n;
    while ((n = read(f, buf, sizeof(buf))) > 0) {
        if (send_frame(fd, 'D', buf, (uint32_t)n) < 0) break;
    }
    close(f);
    send_frame(fd, 'Z', NULL, 0);
}

static void serve(int fd)
{
    char type;
    char *data;
    uint32_t len;
    if (recv_frame(fd, &type, &data, &len) < 0) {
        return;
    }
    switch (type) {
    case 'R': do_run(fd, data); break;
    case 'P': do_put(fd, data); break;
    case 'G': do_get(fd, data); break;
    default:
        send_frame(fd, '!', "unknown request", 15);
        break;
    }
    free(data);
}

int main(int argc, char **argv)
{
    uint32_t port = DEFAULT_PORT;
    if (argc > 1) {
        port = (uint32_t)strtoul(argv[1], NULL, 0);
    }
    signal(SIGCHLD, SIG_IGN); /* serving children reap themselves */
    signal(SIGPIPE, SIG_IGN);

    int lfd = vsock_listen(port, 128);
    if (lfd < 0) {
        perror("vsock_listen");
        return 1;
    }
    uint32_t cid = 0;
    vsock_local_cid(&cid);
    fprintf(stderr, "vsock-agent: listening on vsock %u:%u\n", cid, port);

    for (;;) {
        struct vsock_addr peer;
        int fd = vsock_accept(lfd, &peer);
        if (fd < 0) {
            if (errno == EINTR) continue;
            perror("vsock_accept");
            sleep(1);
            continue;
        }
        pid_t pid = fork();
        if (pid == 0) {
            close(lfd);
            signal(SIGCHLD, SIG_DFL); /* do_run needs waitpid() */
            serve(fd);
            close(fd);
            _exit(0);
        }
        close(fd);
    }
}
