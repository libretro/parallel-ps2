/* SCPS-56002 D73A8856: audited forward-overlap LZSS copy loop only.
 * Whole VU1 batches use the existing independent microcode guards.
 * The Korean stage batching and display-strip code retain original paths. */
#ifndef LRPS2_TTT_KOREA_CODE_OPTIMIZATIONS_H
#define LRPS2_TTT_KOREA_CODE_OPTIMIZATIONS_H
static const lrps2_patch_write_t ttt_korea_gfx_off[]={
 {0x00364CFCu,0x10C00009u},{0x00364D10u,0x25290001u},
 {0x00364D14u,0x0126102Au},{0x00364D18u,0xA0A30000u},
 {0x00364D1Cu,0x1440FFFAu},{0x00364D20u,0x24A50001u}
};
static const lrps2_patch_write_t ttt_korea_gfx[]={
 {0x00364CFCu,0x00A63021u},{0x00364D10u,0x24A50001u},
 {0x00364D14u,0x14A6FFFCu},{0x00364D18u,0xA0A3FFFFu},
 {0x00364D1Cu,0x00000000u},{0x00364D20u,0x00000000u}
};
#endif
