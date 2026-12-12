/* SCPS-56002 D73A8856: native 640x448 progressive baseline.
 * These words retain full-height world rendering, depth and texture owners.
 * The display scans the existing full-height source; the stock filtered
 * half-height output remains allocated. Movie fields use the existing
 * VBlank counter and weave into the first output with original UV extents.
 * All enabled tiers select this baseline; MAX depth/shadow writes are absent. */
#ifndef LRPS2_TTT_KOREA_DISPLAY_NATIVE448_H
#define LRPS2_TTT_KOREA_DISPLAY_NATIVE448_H
static const lrps2_patch_write_t ttt_korea_display_native448_off[]={
 {0x0039B0E8u,0x24050001u},
 {0x0039B0ECu,0x24060002u},
 {0x0039B28Cu,0x240700E0u},
 {0x0039B2C0u,0x240700E0u},
 {0x0039B2D8u,0x240700E0u},
 {0x0039B9C4u,0x2403008Cu},
 {0x0039F9CCu,0x240700E0u},
 {0x0039FDE8u,0x00023100u},
 {0x0039FE30u,0x00024900u},
 {0x0039FE60u,0x01421021u},
 {0x0039FE64u,0x24030018u},
 {0x0039FFC0u,0x10A00003u},
 {0x003A085Cu,0xDC620000u},
 {0x003A0860u,0x0002137Au},
 {0x003A0A60u,0x1050FFFDu},
 {0x003FA954u,0x14A40029u},
 {0x003FA96Cu,0x260209FFu},
 {0x003FA9D0u,0x26450019u},
 {0x003FA9F8u,0x64E3027Cu},
};
static const lrps2_patch_write_t ttt_korea_display_native448_on[]={
 {0x0039B0E8u,0x0000282Du},
 {0x0039B0ECu,0x2406001Au},
 {0x0039B28Cu,0x240701C0u},
 {0x0039B2C0u,0x240701C0u},
 {0x0039B2D8u,0x240701C0u},
 {0x0039B9C4u,0x0000182Du},
 {0x0039F9CCu,0x240701C0u},
 {0x0039FDE8u,0x00023140u},
 {0x0039FE30u,0x00024940u},
 {0x0039FE60u,0x0140102Du},
 {0x0039FE64u,0x24030008u},
 {0x0039FFC0u,0x10000003u},
 {0x003A085Cu,0x8E020018u},
 {0x003A0860u,0x00000000u},
 {0x003A0A60u,0x00000000u},
 {0x003FA954u,0x00000000u},
 {0x003FA96Cu,0x260204FFu},
 {0x003FA9D0u,0x26450022u},
 {0x003FA9F8u,0x64E30114u},
};
#endif
