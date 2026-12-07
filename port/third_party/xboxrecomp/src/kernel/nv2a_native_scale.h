/* RE-SoT: shared internal pixel scaling; guest coordinates remain unchanged. */
#ifndef RESOT_NATIVE_SCALE_H
#define RESOT_NATIVE_SCALE_H
#include <stdint.h>
static uint32_t resot_internal_extent(uint32_t guest_pixels, uint32_t percent)
{
    /* RE-SoT (Switch): 112 stands for 112.5%, 540p from the 480-line guest
     * (720x540 for 640x480). */
    if (percent == 112u) return (guest_pixels*1125u+500u)/1000u;
    return (guest_pixels*percent+50u)/100u;
}
#endif
