#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "GS/GSClut.h"
#include "GS/GSOffset.h"
#include "GS/GSWrappedMemory.h"
#include "GS/Renderers/SW/GSScanlineEnvironment.h"

void gs_test_scan_load(const GSScanlineGlobalData* global, int addr, u8* out);
void gs_test_scan_store(const GSScanlineGlobalData* global, int addr, unsigned offset, const u8* in, int high);
void gs_test_scan_pixel(const GSScanlineGlobalData* global, int addr, int lane, u32 psm, const u8* in);

static void quiet(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}

retro_log_printf_t log_cb = quiet;

static int check_addresses(void)
{
	const gs_swizzle_info* formats[] = {&gs_swizzle32, &gs_swizzle32Z, &gs_swizzle16,
		&gs_swizzle16S, &gs_swizzle16Z, &gs_swizzle16SZ, &gs_swizzle8, &gs_swizzle4};
	unsigned f, wrapped = 0;
	int x, y;
	for (f = 0; f < sizeof(formats) / sizeof(formats[0]); f++)
	{
		const gs_swizzle_info* s = formats[f];
		const u32 mask = (GS_MAX_PAGES << (s->page_shift_x + s->page_shift_y)) - 1;
		gs_offset off = gs_offset_make(s, GS_MAX_BLOCKS - 1, 16, 0);
		for (y = 0; y < 128; y++)
		{
			gs_pa_helper pa;
			gs_pa_init(&pa, &off, 0, y);
			for (x = 0; x < 128; x++)
			{
				u32 raw = (u32)(pa.base + pa.row[x]) ^ pa.pxor;
				if (raw > mask)
					wrapped++;
				if (gs_pa_value(&pa, x) != (raw & mask))
				{
					fprintf(stderr, "address mismatch: format %u x %d y %d\n", f, x, y);
					return 1;
				}
			}
		}
	}
	return wrapped == 0;
}

static int check_scanlines(void)
{
	GSScanlineGlobalData global;
	u8 in[16], out[16];
	u8* vm;
	u32 size, pos, i;
	int hires, high, lane, psm;
	static const unsigned offsets[] = {0, 4, 16, 20};

	memset(&global, 0, sizeof(global));
	for (i = 0; i < 16; i++) in[i] = (u8)(i + 11);
	for (hires = 0; hires < 2; hires++)
	{
		size = hires ? 4 * VM_SIZE : VM_SIZE;
		vm = (u8*)malloc(size);
		if (!vm) return 1;
		for (i = 0; i < size; i++) vm[i] = (u8)(i ^ (i >> 8));
		global.vm = vm;
		global.sel.hires = hires;
		for (pos = size - 32; pos < size; pos += 2)
		{
			gs_test_scan_load(&global, pos / 2, out);
			for (i = 0; i < 16; i++)
			{
				u32 at = (pos + (i < 8 ? i : i + 8)) & (size - 1);
				if (out[i] != vm[at])
				{
					free(vm);
					return 1;
				}
			}
			for (high = 0; high < 2; high++)
			{
				u32 offset = high ? 16 : 0;
				gs_test_scan_store(&global, pos / 2, offset, in, high);
				for (i = 0; i < 8; i++)
					if (vm[(pos + offset + i) & (size - 1)] != in[i + high * 8])
					{
						free(vm);
						return 1;
					}
			}
			for (psm = 0; psm < 3; psm++)
			{
				/* 32-bit pixel addresses are four-byte aligned. */
				if (psm < 2 && (pos & 3))
					continue;
				for (lane = 0; lane < 4; lane++)
				{
					u32 at = (pos + offsets[lane]) & (size - 1);
					u8 old_alpha = psm == 1 ? vm[at + 3] : 0;
					unsigned bytes = psm == 2 ? 2 : psm == 1 ? 3 : 4;
					gs_test_scan_pixel(&global, pos / 2, lane, psm, in);
					for (i = 0; i < bytes; i++)
						if (vm[at + i] != in[lane * 4 + i])
						{
							free(vm);
							return 1;
						}
					if (psm == 1 && vm[at + 3] != old_alpha)
					{
						free(vm);
						return 1;
					}
				}
			}
		}
		free(vm);
	}
	return 0;
}

int main(void)
{
	static const unsigned cpsms[] = {PSMCT32, PSMCT16, PSMCT16S};
	u8* vm = (u8*)GSAllocateWrappedMemory(VM_SIZE, 4);
	u8* reference = (u8*)calloc(1, VM_SIZE);
	gs_clut actual, expected;
	GIFRegTEX0 tex;
	GIFRegTEXCLUT texclut;
	unsigned i, j;
	int bad = 0;

	if (!vm || !reference)
		return 1;
	gs_tables_init();
	if (check_addresses() || check_scanlines())
	{
		fprintf(stderr, "GS address wrapping or scanline alignment failed\n");
		GSFreeWrappedMemory(vm, VM_SIZE, 4);
		free(reference);
		return 1;
	}
	for (i = 0; i < VM_SIZE; i++)
		vm[i] = (u8)((i * 37u + (i >> 8) * 13u) ^ (i >> 16));
	/* A contiguous reference to the last block and the wrapped bytes. */
	memcpy(reference, vm + VM_SIZE - 256, 256);
	memcpy(reference + 256, vm, 768);
	gs_clut_init(&actual);
	gs_clut_init(&expected);
	memset(&texclut, 0, sizeof(texclut));
	for (i = 0; i < sizeof(cpsms) / sizeof(cpsms[0]); i++)
		for (j = 0; j < 16; j++)
		{
			gs_clut_reset(&actual);
			gs_clut_reset(&expected);
			memset(&tex, 0, sizeof(tex));
			tex.PSM = PSMT8;
			tex.CPSM = cpsms[i];
			tex.CSA = j;
			tex.CBP = GS_MAX_BLOCKS - 1;
			gs_clut_write(&actual, vm, &tex, &texclut);
			tex.CBP = 0;
			gs_clut_write(&expected, reference, &tex, &texclut);
			if (memcmp(actual.clut, expected.clut, 2048) != 0)
			{
				fprintf(stderr, "CLUT wrap mismatch: CPSM %u CSA %u\n", cpsms[i], j);
				bad = 1;
			}
		}
	gs_clut_deinit(&actual);
	gs_clut_deinit(&expected);
	GSFreeWrappedMemory(vm, VM_SIZE, 4);
	free(reference);
	if (!bad)
		puts("switch2gs: addresses, scanlines and CLUT wrapping passed");
	return bad;
}
