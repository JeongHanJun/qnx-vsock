#include "check.h"
#include "ringbuf.h"
int main(void)
{
    struct ringbuf rb; int v; rb_init(&rb);
    for (int i = 1; i <= 3; i++) CHECK(rb_push(&rb, i) == 0, "push %d failed", i);
    for (int i = 1; i <= 3; i++) { CHECK(rb_pop(&rb, &v) == 0 && v == i, "pop: got %d, want %d", v, i); }
    CHECK(rb_pop(&rb, &v) == -1, "pop on empty buffer did not fail");
    return 0;
}
