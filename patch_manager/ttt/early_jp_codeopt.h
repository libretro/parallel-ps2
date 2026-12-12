/* Audited early Japanese LZSS copy loops; other paths remain original. */
#ifndef TTT_EARLY_JP_CODEOPT_H
#define TTT_EARLY_JP_CODEOPT_H
#include "../patch_manager.h"
static const lrps2_patch_write_t ttt_jp120_lz_off[]={
 {0x0042314Cu,0x10C00009u},
 {0x00423158u,0x90E30000u},
 {0x0042315Cu,0x25080001u},
 {0x00423160u,0x24E70001u},
 {0x00423164u,0x0106102Au},
 {0x00423168u,0xA0A30000u},
 {0x0042316Cu,0x1440FFFAu},
 {0x00423170u,0x24A50001u},
};
static const lrps2_patch_write_t ttt_jp120_lz_on[]={
 {0x0042314Cu,0x00A63021u},
 {0x00423158u,0x00000000u},
 {0x0042315Cu,0x00000000u},
 {0x00423160u,0x90E30000u},
 {0x00423164u,0x24E70001u},
 {0x00423168u,0x24A50001u},
 {0x0042316Cu,0x14A6FFFCu},
 {0x00423170u,0xA0A3FFFFu},
};
static const lrps2_patch_write_t ttt_jp200_lz_off[]={
 {0x0042317Cu,0x10C00009u},
 {0x00423188u,0x90E30000u},
 {0x0042318Cu,0x25080001u},
 {0x00423190u,0x24E70001u},
 {0x00423194u,0x0106102Au},
 {0x00423198u,0xA0A30000u},
 {0x0042319Cu,0x1440FFFAu},
 {0x004231A0u,0x24A50001u},
};
static const lrps2_patch_write_t ttt_jp200_lz_on[]={
 {0x0042317Cu,0x00A63021u},
 {0x00423188u,0x00000000u},
 {0x0042318Cu,0x00000000u},
 {0x00423190u,0x90E30000u},
 {0x00423194u,0x24E70001u},
 {0x00423198u,0x24A50001u},
 {0x0042319Cu,0x14A6FFFCu},
 {0x004231A0u,0xA0A3FFFFu},
};
#endif
