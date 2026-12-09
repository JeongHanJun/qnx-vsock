#include <stdint.h>
#include <stddef.h>
#include "check.h"
uint16_t crc16(const uint8_t *p, size_t n);
int main(void) { uint16_t c = crc16((const uint8_t *)"123456789", 9); CHECK(c == 0x29B1, "crc16: got 0x%04X, want 0x29B1", c); return 0; }
