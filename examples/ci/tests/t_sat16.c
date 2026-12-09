#include <stdint.h>
#include "check.h"
int16_t sat_add16(int16_t a, int16_t b);
int main(void)
{
    CHECK(sat_add16(30000, 10000) == 32767, "sat_add16: no clamp at +32767");
    CHECK(sat_add16(-30000, -10000) == -32768, "sat_add16: no clamp at -32768");
    CHECK(sat_add16(100, -40) == 60, "sat_add16: 100 + -40");
    return 0;
}
