#pragma once
#include <stdint.h>
/* The movement stick and its synthetic direction bits belong to the driver.
   Other gameplay buttons and the aiming stick belong to the gunner. */
#define BEAST_LEFT_BITS (UINT64_C(15) << 16)
#define BEAST_HOST_MENU_BITS (UINT64_C(3) << 10)
typedef struct { uint64_t buttons; int32_t lx, ly, rx, ry; } BeastInput;
static inline BeastInput beast_combine(BeastInput driver, BeastInput gunner) {
    BeastInput result;
    result.buttons = (driver.buttons & (BEAST_LEFT_BITS | BEAST_HOST_MENU_BITS)) |
                     (gunner.buttons & ~BEAST_LEFT_BITS);
    result.lx = driver.lx; result.ly = driver.ly;
    result.rx = gunner.rx; result.ry = gunner.ry;
    return result;
}
