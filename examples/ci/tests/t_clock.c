#include <time.h>
#include "check.h"
/* CLOCK_MONOTONIC on QNX never goes backwards */
int main(void)
{
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < 100000; i++) {
        clock_gettime(CLOCK_MONOTONIC, &b);
        CHECK(b.tv_sec > a.tv_sec || (b.tv_sec == a.tv_sec && b.tv_nsec >= a.tv_nsec), "clock went backwards");
        a = b;
    }
    return 0;
}
