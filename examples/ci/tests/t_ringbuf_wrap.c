#include "check.h"
#include "ringbuf.h"
/* 100 frames through an 8-slot buffer, 5 at a time: the indexes wrap many times. */
int main(void)
{
    struct ringbuf rb; int v, next = 0; rb_init(&rb);
    for (int i = 0; i < 100; i++) {
        CHECK(rb_push(&rb, i) == 0, "push %d failed", i);
        if (rb.count == 5) while (rb_pop(&rb, &v) == 0) { CHECK(v == next, "ringbuf wrap: frame %d came out as %d", next, v); next++; }
    }
    return 0;
}
