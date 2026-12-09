#include <stdint.h>
int16_t sat_add16(int16_t a, int16_t b)
{
    int32_t s = (int32_t)a + b;
    return s > INT16_MAX ? INT16_MAX : s < INT16_MIN ? INT16_MIN : (int16_t)s;
}
