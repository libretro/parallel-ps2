#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "GS/GSClut.h"
#include "GS/GSOffset.h"
#include "GS/GSWrappedMemory.h"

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
	if (check_addresses())
	{
		fprintf(stderr, "GS address wrapping failed\n");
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
		puts("switch2gs: addresses and CLUT wrapping passed");
	return bad;
}
