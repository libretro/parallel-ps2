// Cut from git (GSRendererPGS Freeze/Defrost before PGSState.c): the
// registers' and GIF paths' part of a state, local memory left out, with
// stand-ins for RegisterState, GIFPath and the interface.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace ref {
typedef uint8_t u8;
typedef uint32_t u32;
struct XYZBits { uint64_t v; };
template <typename T> union Reg64
{
	Reg64() : bits(0) {}
	Reg64(uint64_t b) : bits(b) {}
	uint64_t bits;
	uint32_t words[2];
};
struct ContextState
{
	Reg64<int> tex0, tex1, clamp, xyoffset, miptbl_1_3, miptbl_4_6, scissor, alpha, test, fba, frame, zbuf;
};
struct RegisterState
{
	ContextState ctx[2];
	Reg64<int> prim, rgbaq, st, uv, fog, prmodecont, texclut, texa, fogcol, dimx, dthe, colclamp, pabe, bitbltbuf,
		trxpos, trxreg, trxdir, scanmsk;
	float internal_q;
	uint32_t cached_cbp[2];
};
struct GIFTagBits { uint32_t NLOOP : 15, EOP : 1, pad0 : 16; uint32_t pad1 : 14, PRE : 1, PRIM : 11, FLG : 2, NREG : 4; uint64_t REGS; };
struct GIFPath { GIFTagBits tag; uint32_t reg; uint32_t loop; };
struct Iface
{
	RegisterState *r;
	GIFPath *p;
	RegisterState &get_register_state() { return *r; }
	GIFPath &get_gif_path(int i) { return p[i]; }
};

static void write_data(u8*& dst, const void* src, size_t size)
{
	memcpy(dst, src, size);
	dst += size;
}

template <typename T>
static void write_reg(u8*& data, T t)
{
	write_data(data, &t, sizeof(t));
}

static void read_data(const u8*& src, void* dst, size_t size)
{
	memcpy(dst, src, size);
	src += size;
}

template <typename T>
static void read_reg(const u8*& src, T &t)
{
	read_data(src, &t, sizeof(t));
}


static inline void write(u8 *ptr, Iface &iface)
{
	auto &regs = iface.get_register_state();
	write_reg(ptr, regs.prim);
	write_reg(ptr, regs.prmodecont);
	write_reg(ptr, regs.texclut);
	write_reg(ptr, regs.scanmsk);
	write_reg(ptr, regs.texa);
	write_reg(ptr, regs.fogcol);
	write_reg(ptr, regs.dimx);
	write_reg(ptr, regs.dthe);
	write_reg(ptr, regs.colclamp);
	write_reg(ptr, regs.pabe);
	write_reg(ptr, regs.bitbltbuf);
	write_reg(ptr, regs.trxdir);
	write_reg(ptr, regs.trxpos);
	write_reg(ptr, regs.trxreg);
	write_reg(ptr, regs.trxreg); // Dummy value

	for (const auto &ctx : regs.ctx)
	{
		write_reg(ptr, ctx.xyoffset);
		write_reg(ptr, ctx.tex0);
		write_reg(ptr, ctx.tex1);
		write_reg(ptr, ctx.clamp);
		write_reg(ptr, ctx.miptbl_1_3);
		write_reg(ptr, ctx.miptbl_4_6);
		write_reg(ptr, ctx.scissor);
		write_reg(ptr, ctx.alpha);
		write_reg(ptr, ctx.test);
		write_reg(ptr, ctx.fba);
		write_reg(ptr, ctx.frame);
		write_reg(ptr, ctx.zbuf);
	}

	write_reg(ptr, regs.rgbaq);
	write_reg(ptr, regs.st);
	write_reg(ptr, regs.uv.words[0]);
	write_reg(ptr, regs.fog.words[0]);
	// XYZ register, fill with dummy.
	write_reg(ptr, Reg64<XYZBits>{0});

	write_reg(ptr, UINT32_MAX); // Dummy GIFReg
	write_reg(ptr, UINT32_MAX);

	// Dummy transfer X/Y
	write_reg(ptr, uint32_t(0));
	write_reg(ptr, uint32_t(0));


	// 4 GIF paths
	for (int i = 0; i < 4; i++)
	{
		auto gif_path = iface.get_gif_path(i);
		gif_path.tag.NLOOP -= gif_path.loop;
		write_data(ptr, &gif_path.tag, sizeof(gif_path.tag));
		write_reg(ptr, gif_path.reg);
	}

}

static inline void read(const u8 *ptr, Iface &iface)
{
	auto &regs = iface.get_register_state();
	read_reg(ptr, regs.prim);
	read_reg(ptr, regs.prmodecont);
	read_reg(ptr, regs.texclut);
	read_reg(ptr, regs.scanmsk);
	read_reg(ptr, regs.texa);
	read_reg(ptr, regs.fogcol);
	read_reg(ptr, regs.dimx);
	read_reg(ptr, regs.dthe);
	read_reg(ptr, regs.colclamp);
	read_reg(ptr, regs.pabe);
	read_reg(ptr, regs.bitbltbuf);
	read_reg(ptr, regs.trxdir);
	read_reg(ptr, regs.trxpos);
	read_reg(ptr, regs.trxreg);
	// Dummy value
	ptr += sizeof(uint64_t);

	for (auto &ctx : regs.ctx)
	{
		read_reg(ptr, ctx.xyoffset);
		read_reg(ptr, ctx.tex0);
		read_reg(ptr, ctx.tex1);
		read_reg(ptr, ctx.clamp);
		read_reg(ptr, ctx.miptbl_1_3);
		read_reg(ptr, ctx.miptbl_4_6);
		read_reg(ptr, ctx.scissor);
		read_reg(ptr, ctx.alpha);
		read_reg(ptr, ctx.test);
		read_reg(ptr, ctx.fba);
		read_reg(ptr, ctx.frame);
		read_reg(ptr, ctx.zbuf);
	}

	read_reg(ptr, regs.rgbaq);
	read_reg(ptr, regs.st);
	read_reg(ptr, regs.uv.words[0]);
	read_reg(ptr, regs.fog.words[0]);
	// XYZ register, fill with dummy.
	ptr += sizeof(uint64_t);

	// Dummy GIFReg
	ptr += 2 * sizeof(uint32_t);

	// Dummy transfer X/Y
	ptr += 2 * sizeof(uint32_t);

	// 4 GIF paths: the tag as Freeze wrote it, NLOOP counting what was
	// left of the packet, so the path resumes with none of it done.
	for (int i = 0; i < 4; i++)
	{
		auto &gif_path = iface.get_gif_path(i);
		read_data(ptr, &gif_path.tag, sizeof(gif_path.tag));
		gif_path.loop = 0;
		read_reg(ptr, gif_path.reg);
	}

}
}
