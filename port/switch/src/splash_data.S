/* rePOP for Switch: the boot splash picture (splash_switch.c), zlib-compressed
 * 1280x720 RGB, port/switch/splash.rgb.z. */
    .section .rodata.resot_splash, "a"
    .balign 16
    .global resot_splash_z
resot_splash_z:
    .incbin "splash.rgb.z"
    .global resot_splash_z_end
resot_splash_z_end:
