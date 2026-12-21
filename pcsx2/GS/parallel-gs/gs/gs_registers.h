/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The GS registers as their bit fields (64-bit fields as in GSRegs.h),
 * each with its union of the fields and the 64 bits (TEX0Reg and the
 * like), its constants (PGS_<REGISTER>_<NAME>) and the few questions
 * asked of it. MSVC C89. */

#ifndef PGS_GS_REGISTERS_H_
#define PGS_GS_REGISTERS_H_

#include <stdint.h>
#include <string.h>
#include <retro_inline.h>
#include "../../GSDepthAddress.h"
#include "pgs_copy.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

#define PGS_REG_U64(name, bits) uint64_t name : bits
#define PGS_REG_PAD64(b) uint64_t : b
#define PGS_REG_U32(name, bits) uint32_t name : bits
#define PGS_REG_PAD32(b) uint32_t : b

typedef struct TEX0Bits
{
	PGS_REG_U64(TBP0, 14);
	PGS_REG_U64(TBW, 6);
	PGS_REG_U64(PSM, 6);
	PGS_REG_U64(TW, 4);
	PGS_REG_U64(TH, 4);
	PGS_REG_U64(TCC, 1);
	PGS_REG_U64(TFX, 2);
	PGS_REG_U64(CBP, 14);
	PGS_REG_U64(CPSM, 4);
	PGS_REG_U64(CSM, 1);
	PGS_REG_U64(CSA, 5);
	PGS_REG_U64(CLD, 3);
} TEX0Bits;
enum
{
	PGS_TEX0_MAX_SIZE_LOG2 = 10,
	PGS_TEX0_MAX_LEVELS = 7,
	PGS_TEX0_CLD_IGNORE = 0,
	PGS_TEX0_CLD_LOAD = 1,
	PGS_TEX0_CLD_LOAD_WRITE_CBP0 = 2,
	PGS_TEX0_CLD_LOAD_WRITE_CBP1 = 3,
	PGS_TEX0_CLD_COMPARE_LOAD_CBP0 = 4,
	PGS_TEX0_CLD_COMPARE_LOAD_CBP1 = 5,
	PGS_TEX0_CSM_LAYOUT_RECT = 0,
	PGS_TEX0_CSM_LAYOUT_LINE = 1,
	PGS_TEX0_COU_SCALE = 16
};

typedef struct TEX1Bits
{
	PGS_REG_U32(LCM, 1);
	PGS_REG_PAD32(1);
	PGS_REG_U32(MXL, 3);
	PGS_REG_U32(MMAG, 1);
	PGS_REG_U32(MMIN, 3);
	PGS_REG_U32(MTBA, 1);
	PGS_REG_PAD32(9);
	PGS_REG_U32(L, 2);
	PGS_REG_PAD32(11);
	PGS_REG_U32(K, 12);
	PGS_REG_PAD32(20);
} TEX1Bits;
enum
{
	PGS_TEX1_NEAREST = 0,
	PGS_TEX1_LINEAR = 1,
	PGS_TEX1_NEAREST_MIPMAP_NEAREST = 2,
	PGS_TEX1_NEAREST_MIPMAP_LINEAR = 3,
	PGS_TEX1_LINEAR_MIPMAP_NEAREST = 4,
	PGS_TEX1_LINEAR_MIPMAP_LINEAR = 5
};

typedef struct MIPTBPBits
{
	PGS_REG_U64(TBP1, 14);
	PGS_REG_U64(TBW1, 6);
	PGS_REG_U64(TBP2, 14);
	PGS_REG_U64(TBW2, 6);
	PGS_REG_U64(TBP3, 14);
	PGS_REG_U64(TBW3, 6);
	PGS_REG_PAD64(4);
} MIPTBPBits;

typedef struct TEXABits
{
	PGS_REG_U32(TA0, 8);
	PGS_REG_PAD32(7);
	PGS_REG_U32(AEM, 1);
	PGS_REG_PAD32(16);
	PGS_REG_U32(TA1, 8);
	PGS_REG_PAD32(24);
} TEXABits;

typedef struct TEXCLUTBits
{
	PGS_REG_U32(CBW, 6);
	PGS_REG_U32(COU, 6);
	PGS_REG_U32(COV, 10);
	PGS_REG_PAD32(10);
	PGS_REG_PAD32(32);
} TEXCLUTBits;

typedef struct FRAMEBits
{
	PGS_REG_U32(FBP, 9);
	PGS_REG_PAD32(7);
	PGS_REG_U32(FBW, 6);
	PGS_REG_PAD32(2);
	PGS_REG_U32(PSM, 6);
	PGS_REG_PAD32(2);
	PGS_REG_U32(FBMSK, 32);
} FRAMEBits;

typedef struct ZBUFBits
{
	PGS_REG_U32(ZBP, 9);
	PGS_REG_PAD32(15);
	PGS_REG_U32(PSM, 4);
	PGS_REG_PAD32(4);
	PGS_REG_U32(ZMSK, 1);
	PGS_REG_PAD32(31);
} ZBUFBits;
/* (the depth formats' top bits, not stored: as pgs_render_pass.h has it) */
#define PGS_ZBUF_PSM_MSB (3u << 4)

/* (pgs_copy.h: the transfer registers, for the C as well) */
typedef struct pgs_bitbltbuf_bits BITBLTBUFBits;
typedef struct pgs_trxdir_bits TRXDIRBits;
typedef struct pgs_trxpos_bits TRXPOSBits;
typedef struct pgs_trxreg_bits TRXREGBits;

typedef struct RGBAQBits
{
	PGS_REG_U32(R, 8);
	PGS_REG_U32(G, 8);
	PGS_REG_U32(B, 8);
	PGS_REG_U32(A, 8);
	float Q;
} RGBAQBits;

typedef struct STBits
{
	float S;
	float T;
} STBits;

typedef struct UVBits
{
	PGS_REG_U32(U, 14);
	PGS_REG_PAD32(2);
	PGS_REG_U32(V, 14);
	PGS_REG_PAD32(2);
	PGS_REG_PAD32(32);
} UVBits;

typedef struct XYZFBits
{
	PGS_REG_U32(X, 16);
	PGS_REG_U32(Y, 16);
	PGS_REG_U32(Z, 24);
	PGS_REG_U32(F, 8);
} XYZFBits;

typedef struct XYZBits
{
	PGS_REG_U32(X, 16);
	PGS_REG_U32(Y, 16);
	PGS_REG_U32(Z, 32);
} XYZBits;

typedef struct FOGBits
{
	PGS_REG_PAD32(32);
	PGS_REG_PAD32(24);
	PGS_REG_U32(FOG, 8);
} FOGBits;

typedef struct PRMODECONTBits
{
	PGS_REG_U32(AC, 1);
	PGS_REG_PAD32(31);
	PGS_REG_PAD32(32);
} PRMODECONTBits;
enum
{
	PGS_PRMODECONT_AC_DEFAULT = 1
};

typedef enum PRIMType
{
	PGS_PRIMTYPE_POINT = 0,
	PGS_PRIMTYPE_LINE_LIST = 1,
	PGS_PRIMTYPE_LINE_STRIP = 2,
	PGS_PRIMTYPE_TRIANGLE_LIST = 3,
	PGS_PRIMTYPE_TRIANGLE_STRIP = 4,
	PGS_PRIMTYPE_TRIANGLE_FAN = 5,
	PGS_PRIMTYPE_SPRITE = 6,
	PGS_PRIMTYPE_INVALID = 7
} PRIMType;

typedef struct PRIMBits
{
	PGS_REG_U32(PRIM, 3);
	PGS_REG_U32(IIP, 1);
	PGS_REG_U32(TME, 1);
	PGS_REG_U32(FGE, 1);
	PGS_REG_U32(ABE, 1);
	PGS_REG_U32(AA1, 1);
	PGS_REG_U32(FST, 1);
	PGS_REG_U32(CTXT, 1);
	PGS_REG_U32(FIX, 1);
	PGS_REG_PAD32(21);
	PGS_REG_PAD32(32);
} PRIMBits;

typedef struct ALPHABits
{
	PGS_REG_U32(A, 2);
	PGS_REG_U32(B, 2);
	PGS_REG_U32(C, 2);
	PGS_REG_U32(D, 2);
	PGS_REG_PAD32(24);
	PGS_REG_U32(FIX, 8);
	PGS_REG_PAD32(24);
} ALPHABits;

typedef struct CLAMPBits
{
	PGS_REG_U64(WMS, 2);
	PGS_REG_U64(WMT, 2);
	PGS_REG_U64(MINU, 10);
	PGS_REG_U64(MAXU, 10);
	PGS_REG_U64(MINV, 10);
	PGS_REG_U64(MAXV, 10);
	PGS_REG_PAD64(20);
} CLAMPBits;
enum
{
	PGS_CLAMP_REPEAT = 0,
	PGS_CLAMP_CLAMP = 1,
	PGS_CLAMP_REGION_CLAMP = 2,
	PGS_CLAMP_REGION_REPEAT = 3
};

typedef struct COLCLAMPBits
{
	PGS_REG_U32(CLAMP, 1);
	PGS_REG_PAD32(31);
	PGS_REG_PAD32(32);
} COLCLAMPBits;

typedef struct DIMXBits
{
	PGS_REG_U32(DM00, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM01, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM02, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM03, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM10, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM11, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM12, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM13, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM20, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM21, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM22, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM23, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM30, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM31, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM32, 3);
	PGS_REG_PAD32(1);
	PGS_REG_U32(DM33, 3);
	PGS_REG_PAD32(1);
} DIMXBits;

typedef struct DTHEBits
{
	PGS_REG_U32(DTHE, 1);
	PGS_REG_PAD32(31);
	PGS_REG_PAD32(32);
} DTHEBits;

typedef struct FBABits
{
	PGS_REG_U32(FBA, 1);
	PGS_REG_PAD32(31);
	PGS_REG_PAD32(32);
} FBABits;

typedef struct FOGCOLBits
{
	PGS_REG_U32(FCR, 8);
	PGS_REG_U32(FCG, 8);
	PGS_REG_U32(FCB, 8);
	PGS_REG_PAD32(8);
	PGS_REG_PAD32(32);
} FOGCOLBits;

typedef struct LABELBits
{
	PGS_REG_U32(ID, 32);
	PGS_REG_U32(IDMSK, 32);
} LABELBits;

typedef struct PABEBits
{
	PGS_REG_U32(PABE, 1);
	PGS_REG_PAD32(31);
	PGS_REG_PAD32(32);
} PABEBits;

typedef struct SCANMSKBits
{
	PGS_REG_U32(MSK, 2);
	PGS_REG_PAD32(30);
	PGS_REG_PAD32(32);
} SCANMSKBits;
enum
{
	PGS_SCANMSK_MSK_NONE = 0,
	PGS_SCANMSK_MSK_SKIP_EVEN = 2,
	PGS_SCANMSK_MSK_SKIP_ODD = 3
};

typedef struct SCISSORBits
{
	PGS_REG_U32(SCAX0, 11);
	PGS_REG_PAD32(5);
	PGS_REG_U32(SCAX1, 11);
	PGS_REG_PAD32(5);
	PGS_REG_U32(SCAY0, 11);
	PGS_REG_PAD32(5);
	PGS_REG_U32(SCAY1, 11);
	PGS_REG_PAD32(5);
} SCISSORBits;

typedef struct TESTBits
{
	PGS_REG_U32(ATE, 1);
	PGS_REG_U32(ATST, 3);
	PGS_REG_U32(AREF, 8);
	PGS_REG_U32(AFAIL, 2);
	PGS_REG_U32(DATE, 1);
	PGS_REG_U32(DATM, 1);
	PGS_REG_U32(ZTE, 1);
	PGS_REG_U32(ZTST, 2);
	PGS_REG_PAD32(13);
	PGS_REG_PAD32(32);
} TESTBits;
enum
{
	PGS_TEST_ZTE_ENABLED = 1,
	PGS_TEST_ZTE_UNDEFINED = 0,
	PGS_TEST_ZTST_NEVER = 0,
	PGS_TEST_ZTST_ALWAYS = 1,
	PGS_TEST_ZTST_GEQUAL = 2,
	PGS_TEST_ZTST_GREATER = 3
};

typedef struct XYOFFSETBits
{
	PGS_REG_U32(OFX, 16);
	PGS_REG_PAD32(16);
	PGS_REG_U32(OFY, 16);
	PGS_REG_PAD32(16);
} XYOFFSETBits;

/* Aliased registers with subset of effective state. */
typedef TEX0Bits TEX2Bits;
typedef LABELBits SIGNALBits;

typedef struct PackedRGBAQBits
{
	PGS_REG_U32(R, 8);
	PGS_REG_PAD32(24);
	PGS_REG_U32(G, 8);
	PGS_REG_PAD32(24);
	PGS_REG_U32(B, 8);
	PGS_REG_PAD32(24);
	PGS_REG_U32(A, 8);
	PGS_REG_PAD32(24);
} PackedRGBAQBits;

typedef struct PackedSTBits
{
	float S;
	float T;
	float Q;
	PGS_REG_PAD32(32);
} PackedSTBits;

typedef struct PackedUVBits
{
	PGS_REG_U32(U, 14);
	PGS_REG_PAD32(18);
	PGS_REG_U32(V, 14);
	PGS_REG_PAD32(18);
	PGS_REG_PAD64(64);
} PackedUVBits;

typedef struct PackedXYZFBits
{
	PGS_REG_U32(X, 16);
	PGS_REG_PAD32(16);
	PGS_REG_U32(Y, 16);
	PGS_REG_PAD32(16);
	PGS_REG_PAD32(4);
	PGS_REG_U32(Z, 24);
	PGS_REG_PAD32(4);
	PGS_REG_PAD32(4);
	PGS_REG_U32(F, 8);
	PGS_REG_PAD32(3);
	PGS_REG_U32(ADC, 1);
	PGS_REG_PAD32(16);
} PackedXYZFBits;

typedef struct PackedXYZBits
{
	PGS_REG_U32(X, 16);
	PGS_REG_PAD32(16);
	PGS_REG_U32(Y, 16);
	PGS_REG_PAD32(16);
	PGS_REG_U32(Z, 32);
	PGS_REG_PAD32(15);
	PGS_REG_U32(ADC, 1);
	PGS_REG_PAD32(16);
} PackedXYZBits;

typedef struct PackedFOGBits
{
	PGS_REG_PAD32(32);
	PGS_REG_PAD32(32);
	PGS_REG_PAD32(32);
	PGS_REG_PAD32(4);
	PGS_REG_U32(F, 8);
	PGS_REG_PAD32(20);
} PackedFOGBits;

typedef struct PackedADBits
{
	uint64_t data;
	PGS_REG_U32(ADDR, 7);
	PGS_REG_PAD32(25);
} PackedADBits;

typedef struct GIFTagBits
{
	PGS_REG_U32(NLOOP, 15);
	PGS_REG_U32(EOP, 1);
	PGS_REG_PAD32(16);
	PGS_REG_PAD32(14);
	PGS_REG_U32(PRE, 1);
	PGS_REG_U32(PRIM, 11);
	PGS_REG_U32(FLG, 2);
	PGS_REG_U32(NREG, 4);
	uint64_t REGS;
} GIFTagBits;
enum
{
	PGS_GIFTAG_PACKED = 0,
	PGS_GIFTAG_REGLIST = 1,
	PGS_GIFTAG_IMAGE = 2,
	PGS_GIFTAG_IMAGE_RESERVED = 3
};

typedef enum GIFAddr
{
	PGS_GIFADDR_PRIM = 0x0,
	PGS_GIFADDR_RGBAQ = 0x1,
	PGS_GIFADDR_ST = 0x02,
	PGS_GIFADDR_UV = 0x03,
	PGS_GIFADDR_XYZF2 = 0x04,
	PGS_GIFADDR_XYZ2 = 0x05,
	PGS_GIFADDR_TEX0_1 = 0x06,
	PGS_GIFADDR_TEX0_2 = 0x07,
	PGS_GIFADDR_CLAMP_1 = 0x08,
	PGS_GIFADDR_CLAMP_2 = 0x09,
	PGS_GIFADDR_FOG = 0xa,
	PGS_GIFADDR_RESERVED = 0xb,
	PGS_GIFADDR_XYZF3 = 0xc,
	PGS_GIFADDR_XYZ3 = 0xd,
	PGS_GIFADDR_A_D = 0xe,
	PGS_GIFADDR_NOP = 0xf
} GIFAddr;

/* For A+D addressing. */
typedef enum RegisterAddr
{
#define DECL_REG(reg, addr) PGS_GSREG_##reg = addr,
#include "gs_register_addr.h"
#undef DECL_REG
	PGS_GSREG_ADDR_MASK = 0x7f /* (A+D's ADDR: 7 bits) */
} RegisterAddr;

typedef struct PMODEBits
{
	PGS_REG_U32(EN1, 1);
	PGS_REG_U32(EN2, 1);
	PGS_REG_U32(CRTMD, 3);
	PGS_REG_U32(MMOD, 1);
	PGS_REG_U32(AMOD, 1);
	PGS_REG_U32(SLBG, 1);
	PGS_REG_U32(ALP, 8);
	PGS_REG_PAD32(16);
	PGS_REG_PAD32(32);
} PMODEBits;
enum
{
	PGS_PMODE_SLBG_ALPHA_BLEND_CIRCUIT2 = 0,
	PGS_PMODE_SLBG_ALPHA_BLEND_BG = 1,
	PGS_PMODE_MMOD_ALPHA_CIRCUIT1 = 0,
	PGS_PMODE_MMOD_ALPHA_ALP = 1
};

typedef struct BGCOLORBits
{
	PGS_REG_U32(R, 8);
	PGS_REG_U32(G, 8);
	PGS_REG_U32(B, 8);
	PGS_REG_PAD32(8);
	PGS_REG_PAD32(32);
} BGCOLORBits;

typedef struct BUSDIRBits
{
	PGS_REG_U32(DIR, 1);
	PGS_REG_PAD32(31);
	PGS_REG_PAD32(32);
} BUSDIRBits;

typedef struct CSRBits
{
	PGS_REG_U32(SIGNAL, 1);
	PGS_REG_U32(FINISH, 1);
	PGS_REG_U32(HSINT, 1);
	PGS_REG_U32(VSINT, 1);
	PGS_REG_U32(EDWINT, 1);
	PGS_REG_PAD32(3);
	PGS_REG_U32(FLUSH, 1);
	PGS_REG_U32(RESET, 1);
	PGS_REG_PAD32(2);
	PGS_REG_U32(NFIELD, 1);
	PGS_REG_U32(FIELD, 1);
	PGS_REG_U32(FIFO, 2);
	PGS_REG_U32(REV, 8);
	PGS_REG_U32(ID, 8);
	PGS_REG_PAD32(32);
} CSRBits;

typedef struct DISPFBBits
{
	PGS_REG_U32(FBP, 9);
	PGS_REG_U32(FBW, 6);
	PGS_REG_U32(PSM, 5);
	PGS_REG_PAD32(12);
	PGS_REG_U32(DBX, 11);
	PGS_REG_U32(DBY, 11);
	PGS_REG_PAD32(10);
} DISPFBBits;

typedef struct DISPLAYBits
{
	PGS_REG_U32(DX, 12);
	PGS_REG_U32(DY, 11);
	PGS_REG_U32(MAGH, 4);
	PGS_REG_U32(MAGV, 2);
	PGS_REG_PAD32(3);
	PGS_REG_U32(DW, 12);
	PGS_REG_U32(DH, 11);
	PGS_REG_PAD32(9);
} DISPLAYBits;

typedef struct EXTBUFBits
{
	PGS_REG_U32(EXBP, 14);
	PGS_REG_U32(EXBW, 6);
	PGS_REG_U32(FBIN, 2);
	PGS_REG_U32(WFFMD, 1);
	PGS_REG_U32(EMODA, 2);
	PGS_REG_U32(EMODC, 2);
	PGS_REG_PAD32(5);
	PGS_REG_U32(WDX, 11);
	PGS_REG_U32(WDY, 11);
	PGS_REG_PAD32(10);
} EXTBUFBits;

typedef struct EXTDATABits
{
	PGS_REG_U32(SX, 12);
	PGS_REG_U32(SY, 11);
	PGS_REG_U32(SMPH, 4);
	PGS_REG_U32(SMPV, 2);
	PGS_REG_PAD32(3);
	PGS_REG_U32(WW, 12);
	PGS_REG_U32(WH, 11);
	PGS_REG_PAD32(9);
} EXTDATABits;

typedef struct EXTWRITEBits
{
	PGS_REG_U32(WRITE, 1);
	PGS_REG_PAD32(31);
	PGS_REG_PAD32(32);
} EXTWRITEBits;

typedef struct IMRBits
{
	PGS_REG_PAD32(8);
	PGS_REG_U32(SIGMSK, 1);
	PGS_REG_U32(FINISHMSK, 1);
	PGS_REG_U32(HSMSK, 1);
	PGS_REG_U32(VSMSK, 1);
	PGS_REG_U32(EDWMSK, 1);
	PGS_REG_PAD32(3);
	PGS_REG_PAD32(16);
	PGS_REG_PAD32(32);
} IMRBits;

typedef struct SIGLBLIDBits
{
	PGS_REG_U32(SIGID, 32);
	PGS_REG_U32(LBLID, 32);
} SIGLBLIDBits;

typedef struct SMODE1Bits
{
	PGS_REG_U32(RC, 3);
	PGS_REG_U32(LC, 7);
	PGS_REG_U32(T1248, 2);
	PGS_REG_U32(SLCK, 1);
	PGS_REG_U32(CMOD, 2);
	PGS_REG_U32(EX, 1);
	PGS_REG_U32(PRST, 1);
	PGS_REG_U32(SINT, 1);
	PGS_REG_U32(XPCK, 1);
	PGS_REG_U32(PCK2, 2);
	PGS_REG_U32(SPML, 4);
	PGS_REG_U32(GCONT, 1);
	PGS_REG_U32(PHS, 1);
	PGS_REG_U32(PVS, 1);
	PGS_REG_U32(PEHS, 1);
	PGS_REG_U32(PEVS, 1);
	PGS_REG_U32(CLKSEL, 2);
	PGS_REG_U32(NVCK, 1);
	PGS_REG_U32(SLCK2, 1);
	PGS_REG_U32(VCKSEL, 2);
	PGS_REG_U32(VHP, 1);
	PGS_REG_PAD32(27);
} SMODE1Bits;
enum
{
	PGS_SMODE1_CMOD_PROGRESSIVE = 0,
	PGS_SMODE1_CMOD_NTSC = 2,
	PGS_SMODE1_CMOD_PAL = 3,
	PGS_SMODE1_LC_ANALOG = 32,
	PGS_SMODE1_LC_HDTV = 22,
	/* VESA-style 640x480 progressive over VGA. Konami Python 1/2 arcade */
	/* titles program it as SetGsCrt(mode 0x1a), which is CMOD 0 with this */
	/* LC; PCSX2 calls the same pair VESA 640x480 @ 59.94. */
	PGS_SMODE1_LC_VGA = 15,
	PGS_SMODE1_LC_UNKNOWN_29 = 29,
	/* no idea ... some weird-ass dump relies on it */
	PGS_SMODE1_CLOCK_DIVIDER_COMPOSITE = 4,
	PGS_SMODE1_CLOCK_DIVIDER_COMPONENT = 2,
	/* Seems to be the case based on progressive scan games. */
	PGS_SMODE1_CLOCK_DIVIDER_HDTV = 1
};

typedef struct SMODE2Bits
{
	PGS_REG_U32(INT, 1);
	PGS_REG_U32(FFMD, 1);
	PGS_REG_U32(DPMS, 2);
	PGS_REG_PAD32(29);
	PGS_REG_PAD32(32);
} SMODE2Bits;

typedef struct SYNCVBits
{
	PGS_REG_U32(VFP, 10);
	PGS_REG_U32(VFPE, 10);
	PGS_REG_U32(VBP, 12);
	PGS_REG_U32(VBPE, 10);
	PGS_REG_U32(VDP, 11);
	PGS_REG_U32(VS, 11);
} SYNCVBits;

typedef struct DummyBits
{
	uint64_t dummy;
} DummyBits;

/* A register and its 64 bits */
#define PGS_REG64(reg) \
	typedef union reg##Reg \
	{ \
		reg##Bits desc; \
		uint64_t bits; \
		uint32_t words[2]; \
	} reg##Reg

PGS_REG64(TEX0);
PGS_REG64(TEX1);
PGS_REG64(MIPTBP);
PGS_REG64(TEXA);
PGS_REG64(TEXCLUT);
PGS_REG64(FRAME);
PGS_REG64(ZBUF);
PGS_REG64(BITBLTBUF);
PGS_REG64(TRXDIR);
PGS_REG64(TRXPOS);
PGS_REG64(TRXREG);
PGS_REG64(RGBAQ);
PGS_REG64(ST);
PGS_REG64(UV);
PGS_REG64(XYZF);
PGS_REG64(XYZ);
PGS_REG64(FOG);
PGS_REG64(PRMODECONT);
PGS_REG64(PRIM);
PGS_REG64(ALPHA);
PGS_REG64(CLAMP);
PGS_REG64(COLCLAMP);
PGS_REG64(DIMX);
PGS_REG64(DTHE);
PGS_REG64(FBA);
PGS_REG64(FOGCOL);
PGS_REG64(LABEL);
PGS_REG64(PABE);
PGS_REG64(SCANMSK);
PGS_REG64(SCISSOR);
PGS_REG64(TEST);
PGS_REG64(XYOFFSET);

/* A+D's 128 bits */
typedef union PackedADReg
{
	PackedADBits desc;
	uint64_t qwords[2];
	uint32_t words[4];
} PackedADReg;

/* (a register 64 bits, a packed one 128: checked once) */
typedef char pgs_reg64_is_64_bits[(sizeof(TEX0Reg) == 8 && sizeof(PRIMReg) == 8 && sizeof(CLAMPReg) == 8 &&
                                   sizeof(RGBAQReg) == 8 && sizeof(XYZFReg) == 8 && sizeof(DIMXReg) == 8) ? 1 : -1];
typedef char pgs_reg128_is_128_bits[sizeof(PackedADReg) == 16 ? 1 : -1];

static INLINE int pgs_tex1_mmin_has_mipmap(const TEX1Bits *t)
{
	return t->MMIN > PGS_TEX1_LINEAR && t->MMIN <= PGS_TEX1_LINEAR_MIPMAP_LINEAR;
}

static INLINE int pgs_tex1_has_mipmap(const TEX1Bits *t)
{
	return pgs_tex1_mmin_has_mipmap(t) && t->MXL != 0;
}

/* FRAME's page in @bytes of VRAM, and whether two FRAMEs address the
 * same memory (GSDepthAddress.h) */
static INLINE uint32_t pgs_frame_bits_page(const FRAMEBits *f, uint32_t bytes)
{
	uint32_t raw;
	memcpy(&raw, f, sizeof(raw));
	return gs_frame_page_decode(raw, bytes);
}

static INLINE int pgs_frame_bits_compatible(const FRAMEBits *a, const FRAMEBits *b, uint32_t bytes)
{
	uint32_t x, y;
	memcpy(&x, a, sizeof(x));
	memcpy(&y, b, sizeof(y));
	return gs_frame_compatible_decode(x, y, bytes) != 0;
}

static INLINE uint32_t pgs_zbuf_bits_page(const ZBUFBits *z, uint32_t bytes)
{
	uint32_t raw;
	memcpy(&raw, z, sizeof(raw));
	return gs_depth_page_decode(raw, bytes);
}

static INLINE int pgs_zbuf_bits_compatible(const ZBUFBits *a, const ZBUFBits *b, uint32_t bytes)
{
	uint32_t x, y;
	memcpy(&x, a, sizeof(x));
	memcpy(&y, b, sizeof(y));
	return gs_depth_compatible_decode(x, y, bytes) != 0;
}

static INLINE uint32_t pgs_dispfb_bits_page(const DISPFBBits *d, uint32_t bytes)
{
	uint32_t raw;
	memcpy(&raw, d, sizeof(raw));
	return gs_display_page_decode(raw, bytes);
}

static INLINE int pgs_prim_type_can_aa1(const PRIMBits *p)
{
	return p->PRIM != PGS_PRIMTYPE_SPRITE && p->PRIM != PGS_PRIMTYPE_POINT;
}

static INLINE int pgs_prim_enables_aa1(const PRIMBits *p)
{
	return p->AA1 && pgs_prim_type_can_aa1(p);
}

static INLINE int pgs_clamp_has_horizontal_region(const CLAMPBits *c)
{
	return c->WMS >= PGS_CLAMP_REGION_CLAMP;
}

static INLINE int pgs_clamp_has_vertical_region(const CLAMPBits *c)
{
	return c->WMT >= PGS_CLAMP_REGION_CLAMP;
}

static INLINE int pgs_clamp_has_horizontal_clamp(const CLAMPBits *c)
{
	return c->WMS == PGS_CLAMP_CLAMP || c->WMS == PGS_CLAMP_REGION_CLAMP;
}

static INLINE int pgs_clamp_has_vertical_clamp(const CLAMPBits *c)
{
	return c->WMT == PGS_CLAMP_CLAMP || c->WMT == PGS_CLAMP_REGION_CLAMP;
}

static INLINE int pgs_scanmsk_has_mask(const SCANMSKBits *s)
{
	return s->MSK >= PGS_SCANMSK_MSK_SKIP_EVEN;
}

static INLINE int pgs_test_has_z_test(const TESTBits *t)
{
	return t->ZTST > PGS_TEST_ZTST_ALWAYS;
}

#ifdef __cplusplus
}
}
#endif

#endif
