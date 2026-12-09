/* Fixed-size ring buffer for CAN frame ids (the code under test). */
#define RB_CAP 8
struct ringbuf { int buf[RB_CAP]; int head, tail, count; };
void rb_init(struct ringbuf *rb);
int rb_push(struct ringbuf *rb, int v);   /* 0 ok, -1 full */
int rb_pop(struct ringbuf *rb, int *v);   /* 0 ok, -1 empty */
