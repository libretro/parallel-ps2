/* GSDevice::BlendFactor and BlendOp, HWBlendFlags and gs_hw_blend_map;
 * GSDevice.c holds them, tests linking without it include this. */

#include "common/Pcsx2Defs.h"
#include "GSDeviceBase.h"

enum
{
	SRC_COLOR, INV_SRC_COLOR, DST_COLOR, INV_DST_COLOR,
	SRC1_COLOR, INV_SRC1_COLOR, SRC_ALPHA, INV_SRC_ALPHA,
	DST_ALPHA, INV_DST_ALPHA, SRC1_ALPHA, INV_SRC1_ALPHA,
	CONST_COLOR, INV_CONST_COLOR, CONST_ONE, CONST_ZERO
};
enum
{
	OP_ADD, OP_SUBTRACT, OP_REV_SUBTRACT
};
PCSX2_STATIC_ASSERT(SRC1_ALPHA == GS_HW_BLEND_SRC1_ALPHA && INV_SRC1_ALPHA == GS_HW_BLEND_INV_SRC1_ALPHA
	&& CONST_ONE == GS_HW_BLEND_CONST_ONE && CONST_ZERO == GS_HW_BLEND_CONST_ZERO, "GSDeviceBase.h's names");
#define BLEND_CD 0x1
#define BLEND_HW1 0x2
#define BLEND_HW2 0x4
#define BLEND_HW3 0x8
#define BLEND_HW4 0x10
#define BLEND_HW5 0x20
#define BLEND_HW6 0x40
#define BLEND_HW7 0x80
#define BLEND_HW8 0x100
#define BLEND_HW9 0x200
#define BLEND_MIX1 0x400
#define BLEND_MIX2 0x800
#define BLEND_MIX3 0x1000
#define BLEND_ACCU 0x2000
#define BLEND_NO_REC 0x4000
#define BLEND_A_MAX 0x8000

const gs_hw_blend gs_hw_blend_map[81] = {
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 0000: (Cs - Cs)*As + Cs ==> Cs */
	{ BLEND_CD                 , OP_ADD          , CONST_ZERO      , CONST_ONE}       , /* 0001: (Cs - Cs)*As + Cd ==> Cd */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ZERO      , CONST_ZERO}      , /* 0002: (Cs - Cs)*As +  0 ==> 0 */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 0010: (Cs - Cs)*Ad + Cs ==> Cs */
	{ BLEND_CD                 , OP_ADD          , CONST_ZERO      , CONST_ONE}       , /* 0011: (Cs - Cs)*Ad + Cd ==> Cd */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ZERO      , CONST_ZERO}      , /* 0012: (Cs - Cs)*Ad +  0 ==> 0 */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 0020: (Cs - Cs)*F  + Cs ==> Cs */
	{ BLEND_CD                 , OP_ADD          , CONST_ZERO      , CONST_ONE}       , /* 0021: (Cs - Cs)*F  + Cd ==> Cd */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ZERO      , CONST_ZERO}      , /* 0022: (Cs - Cs)*F  +  0 ==> 0 */
	{ BLEND_A_MAX | BLEND_MIX2 , OP_SUBTRACT     , CONST_ONE       , SRC1_COLOR}      , /* 0100: (Cs - Cd)*As + Cs ==> Cs*(As + 1) - Cd*As */
	{ BLEND_MIX1               , OP_ADD          , SRC1_COLOR      , INV_SRC1_COLOR}  , /* 0101: (Cs - Cd)*As + Cd ==> Cs*As + Cd*(1 - As) */
	{ BLEND_MIX1               , OP_SUBTRACT     , SRC1_COLOR      , SRC1_COLOR}      , /* 0102: (Cs - Cd)*As +  0 ==> Cs*As - Cd*As */
	{ BLEND_A_MAX              , OP_SUBTRACT     , CONST_ONE       , DST_ALPHA}       , /* 0110: (Cs - Cd)*Ad + Cs ==> Cs*(Ad + 1) - Cd*Ad */
	{ 0                        , OP_ADD          , DST_ALPHA       , INV_DST_ALPHA}   , /* 0111: (Cs - Cd)*Ad + Cd ==> Cs*Ad + Cd*(1 - Ad) */
	{ BLEND_HW5                , OP_SUBTRACT     , DST_ALPHA       , DST_ALPHA}       , /* 0112: (Cs - Cd)*Ad +  0 ==> Cs*Ad - Cd*Ad */
	{ BLEND_A_MAX | BLEND_MIX2 , OP_SUBTRACT     , CONST_ONE       , CONST_COLOR}     , /* 0120: (Cs - Cd)*F  + Cs ==> Cs*(F + 1) - Cd*F */
	{ BLEND_MIX1               , OP_ADD          , CONST_COLOR     , INV_CONST_COLOR} , /* 0121: (Cs - Cd)*F  + Cd ==> Cs*F + Cd*(1 - F) */
	{ BLEND_MIX1               , OP_SUBTRACT     , CONST_COLOR     , CONST_COLOR}     , /* 0122: (Cs - Cd)*F  +  0 ==> Cs*F - Cd*F */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 0200: (Cs -  0)*As + Cs ==> Cs*(As + 1) */
	{ BLEND_ACCU               , OP_ADD          , SRC1_COLOR      , CONST_ONE}       , /* 0201: (Cs -  0)*As + Cd ==> Cs*As + Cd */
	{ BLEND_NO_REC             , OP_ADD          , SRC1_COLOR      , CONST_ZERO}      , /* 0202: (Cs -  0)*As +  0 ==> Cs*As */
	{ BLEND_A_MAX | BLEND_HW8  , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 0210: (Cs -  0)*Ad + Cs ==> Cs*(Ad + 1) */
	{ BLEND_HW3                , OP_ADD          , DST_ALPHA       , CONST_ONE}       , /* 0211: (Cs -  0)*Ad + Cd ==> Cs*Ad + Cd */
	{ BLEND_HW3                , OP_ADD          , DST_ALPHA       , CONST_ZERO}      , /* 0212: (Cs -  0)*Ad +  0 ==> Cs*Ad */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 0220: (Cs -  0)*F  + Cs ==> Cs*(F + 1) */
	{ BLEND_ACCU               , OP_ADD          , CONST_COLOR     , CONST_ONE}       , /* 0221: (Cs -  0)*F  + Cd ==> Cs*F + Cd */
	{ BLEND_NO_REC             , OP_ADD          , CONST_COLOR     , CONST_ZERO}      , /* 0222: (Cs -  0)*F  +  0 ==> Cs*F */
	{ BLEND_MIX3               , OP_ADD          , INV_SRC1_COLOR  , SRC1_COLOR}      , /* 1000: (Cd - Cs)*As + Cs ==> Cd*As + Cs*(1 - As) */
	{ BLEND_A_MAX | BLEND_MIX1 , OP_REV_SUBTRACT , SRC1_COLOR      , CONST_ONE}       , /* 1001: (Cd - Cs)*As + Cd ==> Cd*(As + 1) - Cs*As */
	{ BLEND_MIX1               , OP_REV_SUBTRACT , SRC1_COLOR      , SRC1_COLOR}      , /* 1002: (Cd - Cs)*As +  0 ==> Cd*As - Cs*As */
	{ 0                        , OP_ADD          , INV_DST_ALPHA   , DST_ALPHA}       , /* 1010: (Cd - Cs)*Ad + Cs ==> Cd*Ad + Cs*(1 - Ad) */
	{ BLEND_A_MAX              , OP_REV_SUBTRACT , DST_ALPHA       , CONST_ONE}       , /* 1011: (Cd - Cs)*Ad + Cd ==> Cd*(Ad + 1) - Cs*Ad */
	{ BLEND_HW5                , OP_REV_SUBTRACT , DST_ALPHA       , DST_ALPHA}       , /* 1012: (Cd - Cs)*Ad +  0 ==> Cd*Ad - Cs*Ad */
	{ BLEND_MIX3               , OP_ADD          , INV_CONST_COLOR , CONST_COLOR}     , /* 1020: (Cd - Cs)*F  + Cs ==> Cd*F + Cs*(1 - F) */
	{ BLEND_A_MAX | BLEND_MIX1 , OP_REV_SUBTRACT , CONST_COLOR     , CONST_ONE}       , /* 1021: (Cd - Cs)*F  + Cd ==> Cd*(F + 1) - Cs*F */
	{ BLEND_MIX1               , OP_REV_SUBTRACT , CONST_COLOR     , CONST_COLOR}     , /* 1022: (Cd - Cs)*F  +  0 ==> Cd*F - Cs*F */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 1100: (Cd - Cd)*As + Cs ==> Cs */
	{ BLEND_CD                 , OP_ADD          , CONST_ZERO      , CONST_ONE}       , /* 1101: (Cd - Cd)*As + Cd ==> Cd */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ZERO      , CONST_ZERO}      , /* 1102: (Cd - Cd)*As +  0 ==> 0 */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 1110: (Cd - Cd)*Ad + Cs ==> Cs */
	{ BLEND_CD                 , OP_ADD          , CONST_ZERO      , CONST_ONE}       , /* 1111: (Cd - Cd)*Ad + Cd ==> Cd */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ZERO      , CONST_ZERO}      , /* 1112: (Cd - Cd)*Ad +  0 ==> 0 */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 1120: (Cd - Cd)*F  + Cs ==> Cs */
	{ BLEND_CD                 , OP_ADD          , CONST_ZERO      , CONST_ONE}       , /* 1121: (Cd - Cd)*F  + Cd ==> Cd */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ZERO      , CONST_ZERO}      , /* 1122: (Cd - Cd)*F  +  0 ==> 0 */
	{ BLEND_HW4                , OP_ADD          , CONST_ONE       , SRC1_COLOR}      , /* 1200: (Cd -  0)*As + Cs ==> Cs + Cd*As */
	{ BLEND_HW1                , OP_ADD          , DST_COLOR       , SRC1_COLOR}      , /* 1201: (Cd -  0)*As + Cd ==> Cd*(1 + As) */
	{ BLEND_HW2                , OP_ADD          , DST_COLOR       , SRC1_COLOR}      , /* 1202: (Cd -  0)*As +  0 ==> Cd*As */
	{ BLEND_HW6                , OP_ADD          , CONST_ONE       , DST_ALPHA}       , /* 1210: (Cd -  0)*Ad + Cs ==> Cs + Cd*Ad */
	{ BLEND_HW1                , OP_ADD          , DST_COLOR       , DST_ALPHA}       , /* 1211: (Cd -  0)*Ad + Cd ==> Cd*(1 + Ad) */
	{ BLEND_HW5                , OP_ADD          , CONST_ZERO      , DST_ALPHA}       , /* 1212: (Cd -  0)*Ad +  0 ==> Cd*Ad */
	{ BLEND_HW4                , OP_ADD          , CONST_ONE       , CONST_COLOR}     , /* 1220: (Cd -  0)*F  + Cs ==> Cs + Cd*F */
	{ BLEND_HW1                , OP_ADD          , DST_COLOR       , CONST_COLOR}     , /* 1221: (Cd -  0)*F  + Cd ==> Cd*(1 + F) */
	{ BLEND_HW2                , OP_ADD          , DST_COLOR       , CONST_COLOR}     , /* 1222: (Cd -  0)*F  +  0 ==> Cd*F */
	{ BLEND_NO_REC             , OP_ADD          , INV_SRC1_COLOR  , CONST_ZERO}      , /* 2000: (0  - Cs)*As + Cs ==> Cs*(1 - As) */
	{ BLEND_ACCU               , OP_REV_SUBTRACT , SRC1_COLOR      , CONST_ONE}       , /* 2001: (0  - Cs)*As + Cd ==> Cd - Cs*As */
	{ BLEND_NO_REC             , OP_REV_SUBTRACT , SRC1_COLOR      , CONST_ZERO}      , /* 2002: (0  - Cs)*As +  0 ==> 0 - Cs*As */
	{ BLEND_HW9                , OP_ADD          , INV_DST_ALPHA   , CONST_ZERO}      , /* 2010: (0  - Cs)*Ad + Cs ==> Cs*(1 - Ad) */
	{ BLEND_HW3                , OP_REV_SUBTRACT , DST_ALPHA       , CONST_ONE}       , /* 2011: (0  - Cs)*Ad + Cd ==> Cd - Cs*Ad */
	{ 0                        , OP_REV_SUBTRACT , DST_ALPHA       , CONST_ZERO}      , /* 2012: (0  - Cs)*Ad +  0 ==> 0 - Cs*Ad */
	{ BLEND_NO_REC             , OP_ADD          , INV_CONST_COLOR , CONST_ZERO}      , /* 2020: (0  - Cs)*F  + Cs ==> Cs*(1 - F) */
	{ BLEND_ACCU               , OP_REV_SUBTRACT , CONST_COLOR     , CONST_ONE}       , /* 2021: (0  - Cs)*F  + Cd ==> Cd - Cs*F */
	{ BLEND_NO_REC             , OP_REV_SUBTRACT , CONST_COLOR     , CONST_ZERO}      , /* 2022: (0  - Cs)*F  +  0 ==> 0 - Cs*F */
	{ BLEND_HW4                , OP_SUBTRACT     , CONST_ONE       , SRC1_COLOR}      , /* 2100: (0  - Cd)*As + Cs ==> Cs - Cd*As */
	{ 0                        , OP_ADD          , CONST_ZERO      , INV_SRC1_COLOR}  , /* 2101: (0  - Cd)*As + Cd ==> Cd*(1 - As) */
	{ 0                        , OP_SUBTRACT     , CONST_ZERO      , SRC1_COLOR}      , /* 2102: (0  - Cd)*As +  0 ==> 0 - Cd*As */
	{ BLEND_HW6                , OP_SUBTRACT     , CONST_ONE       , DST_ALPHA}       , /* 2110: (0  - Cd)*Ad + Cs ==> Cs - Cd*Ad */
	{ BLEND_HW7                , OP_ADD          , CONST_ZERO      , INV_DST_ALPHA}   , /* 2111: (0  - Cd)*Ad + Cd ==> Cd*(1 - Ad) */
	{ 0                        , OP_SUBTRACT     , CONST_ZERO      , DST_ALPHA}       , /* 2112: (0  - Cd)*Ad +  0 ==> 0 - Cd*Ad */
	{ BLEND_HW4                , OP_SUBTRACT     , CONST_ONE       , CONST_COLOR}     , /* 2120: (0  - Cd)*F  + Cs ==> Cs - Cd*F */
	{ 0                        , OP_ADD          , CONST_ZERO      , INV_CONST_COLOR} , /* 2121: (0  - Cd)*F  + Cd ==> Cd*(1 - F) */
	{ 0                        , OP_SUBTRACT     , CONST_ZERO      , CONST_COLOR}     , /* 2122: (0  - Cd)*F  +  0 ==> 0 - Cd*F */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 2200: (0  -  0)*As + Cs ==> Cs */
	{ BLEND_CD                 , OP_ADD          , CONST_ZERO      , CONST_ONE}       , /* 2201: (0  -  0)*As + Cd ==> Cd */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ZERO      , CONST_ZERO}      , /* 2202: (0  -  0)*As +  0 ==> 0 */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 2210: (0  -  0)*Ad + Cs ==> Cs */
	{ BLEND_CD                 , OP_ADD          , CONST_ZERO      , CONST_ONE}       , /* 2211: (0  -  0)*Ad + Cd ==> Cd */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ZERO      , CONST_ZERO}      , /* 2212: (0  -  0)*Ad +  0 ==> 0 */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ONE       , CONST_ZERO}      , /* 2220: (0  -  0)*F  + Cs ==> Cs */
	{ BLEND_CD                 , OP_ADD          , CONST_ZERO      , CONST_ONE}       , /* 2221: (0  -  0)*F  + Cd ==> Cd */
	{ BLEND_NO_REC             , OP_ADD          , CONST_ZERO      , CONST_ZERO}      , /* 2222: (0  -  0)*F  +  0 ==> 0 */
};
