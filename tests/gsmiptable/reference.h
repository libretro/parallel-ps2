/* GSState's MIPTBP1 load on a TEX0 write (gss_reg_tex0, GS/GSState.c,
 * cut from git before GSMipTable.h), around stand-ins for its context. */
#define GSS_CTX(s, i) (&(s)->ctx[i])
#define GSS_PREV_CTX(s, i) (&(s)->prev[i])
#define GSS_PSM(psm) (&gs_psm[(psm)])
#define GSS_DIRTY_IF(s, i, c, bit) ((void)(c))
struct ref_ctx { GIFRegTEX1 TEX1; GIFRegMIPTBP1 MIPTBP1; };
struct ref_state { struct ref_ctx ctx[2], prev[2]; };

static void ref_reg_tex0(struct ref_state* s, GIFRegTEX0 TEX0, int i)
{
	/* Max allowed MTBA size for 32bit swizzled textures (including 8H 4HL
	 * etc) is 512, 16bit and normal 8/4bit formats can be 1024 */
	const u32 maxTex = (GSS_PSM(TEX0.PSM)->bpp < 32) ? 10 : 9;
	/* MTBA loads are triggered by writes to TEX0 (but not TEX2!). Textures
	 * MUST be a minimum width of 32 pixels. Format must be a color, Z
	 * formats do not trigger MTBA (but are valid for Mipmapping) */
	if (GSS_CTX(s, i)->TEX1.MTBA && TEX0.TW >= 5 && TEX0.TW <= maxTex && (TEX0.PSM & 0x30) != 0x30)
	{
		GIFRegMIPTBP1* mip_tbp1 = &GSS_CTX(s, i)->MIPTBP1;
		/* NOTE 1: TEX1.MXL must not be automatically set to 3 here and it
		 * has no effect on MTBA.
		 * NOTE 2: Mipmap levels are packed with a minimum distance between
		 * them of 1 block, even down at 4bit textures under 16x16.
		 * NOTE 3: Everything is derrived from the width of the texture, TBW
		 * and TH are completely ignored (useful for handling non-rectangular
		 * ones).
		 * NOTE 4: Cartoon Network Racing's menu is VERY sensitive to this
		 * as it uses 4bit sized textures for the sky. */
		u32 bp = TEX0.TBP0;
		u32 bw = pcsx2_max_u(1u, (1u << TEX0.TW) >> 6);

		/* Address is calculated as a 4bit address space, then converted
		 * (/8) to 32bit address space: ((w * w * bpp) / 8) / 64. No the 'w'
		 * is not a typo ;) */
		const u32 bpp = GSS_PSM(TEX0.PSM)->bpp >> 2;
		u32 tex_size = ((1u << TEX0.TW) * (1u << TEX0.TW) * bpp) >> 9;

		bp += tex_size;
		bw = pcsx2_max_u(bw >> 1, 1);
		tex_size = pcsx2_max_u(tex_size >> 2, 1);

		mip_tbp1->TBP1 = bp;
		mip_tbp1->TBW1 = bw;

		bp += tex_size;
		bw = pcsx2_max_u(bw >> 1, 1);
		tex_size = pcsx2_max_u(tex_size >> 2, 1);

		mip_tbp1->TBP2 = bp;
		mip_tbp1->TBW2 = bw;

		bp += tex_size;
		bw = pcsx2_max_u(bw >> 1, 1);

		mip_tbp1->TBP3 = bp;
		mip_tbp1->TBW3 = bw;

		GSS_DIRTY_IF(s, i, GSS_PREV_CTX(s, i)->MIPTBP1.U64 ^ mip_tbp1->U64, GS_DIRTY_REG_MIPTBP1);
	}

}
