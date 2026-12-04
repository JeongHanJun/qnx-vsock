/* Connect from QNX to a listener on the host (CID 2) and send one line. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "vsock.h"

int main(void)
{
    int fd = vsock_connect(VMADDR_CID_HOST, 7000);   /* CID 2 = the host */
    if (fd < 0) {
        perror("vsock_connect");
        return 1;
    }
    const char *msg = "hello from QNX\n";
    write(fd, msg, strlen(msg));
    close(fd);
    return 0;
}
