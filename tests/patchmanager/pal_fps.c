/* Execute the emitted scheduler, including branch delay slots. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"

#define RAM_BYTES 0x02000000u
#define BASE 0x000fe000u
#define STATE 0x000fe578u
#define GP 0x00342c70u
#define STOP 0x00001234u
static unsigned char *ram;
static uint64_t reg[32];
static unsigned blanks;
static int failed;
#define CHECK(x) do { if (!(x)) { printf("PAL scheduler: line %u\n", (unsigned)__LINE__); failed++; } } while (0)
static uint32_t read32(uint32_t a)
{
	uint32_t v;
	if (a > RAM_BYTES - 4) { failed++; return 0; }
	memcpy(&v, ram + a, 4);
	return v;
}
static void write32(uint32_t a, uint32_t v)
{
	if (a > RAM_BYTES - 4) { failed++; return; }
	memcpy(ram + a, &v, 4);
}
static uint64_t sign32(uint32_t v)
{
	return (uint64_t)(int64_t)(int32_t)v;
}
static int call_scheduler(void)
{
	uint32_t pc = BASE, delayed = 0, target = 0;
	unsigned steps;
	reg[31] = STOP;
	for (steps = 0; steps < 1000 && pc != STOP; steps++)
	{
		const uint32_t w = read32(pc);
		const unsigned op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31;
		const unsigned rd = (w >> 11) & 31;
		const int32_t imm = (int16_t)(w & 65535);
		const uint32_t address = (uint32_t)reg[rs] + (uint32_t)imm;
		uint32_t next = delayed ? target : pc + 4;
		delayed = 0;
		switch (op)
		{
			case 0:
				if ((w & 63) == 8) { delayed = 1; target = (uint32_t)reg[rs]; }
				else if ((w & 63) == 37) reg[rd] = reg[rs] | reg[rt];
				else { CHECK(w == 0); }
				break;
			case 3:
				CHECK(((w & 0x03ffffffu) << 2) == 0x002c5460u);
				blanks++;
				reg[31] = pc + 8;
				delayed = 1; target = pc + 8; /* SDK wait stub */
				break;
			case 4: case 5:
				if ((reg[rs] == reg[rt]) == (op == 4))
				{
					delayed = 1;
					target = pc + 4 + (uint32_t)(imm * 4);
				}
				break;
			case 9: reg[rt] = sign32(address); break;
			case 10: reg[rt] = (int32_t)reg[rs] < imm; break;
			case 13: reg[rt] = reg[rs] | (w & 65535); break;
			case 15: reg[rt] = sign32(w << 16); break;
			case 35: reg[rt] = sign32(read32(address)); break;
			case 43: write32(address, (uint32_t)reg[rt]); break;
			case 55: reg[rt] = read32(address) | ((uint64_t)read32(address + 4) << 32); break;
			case 63:
				write32(address, (uint32_t)reg[rt]);
				write32(address + 4, (uint32_t)(reg[rt] >> 32));
				break;
			default: CHECK(0); return 0;
		}
		reg[0] = 0;
		pc = next;
	}
	CHECK(pc == STOP && reg[29] == RAM_BYTES - 16);
	return pc == STOP;
}

int check_pal_fps(void)
{
	const lrps2_patch_write_t *writes;
	size_t count, i;
	unsigned mode, tick, whole, begin, start_blanks;
	const int index = lrps2_patch_manager_find("SCES-50000", 0x5bbc2f40u);
	CHECK(index >= 0 && lrps2_patch_manager_native_fps(index) == 50);
	ram = (unsigned char *)calloc(1, RAM_BYTES);
	CHECK(ram != NULL);
	if (!ram) return failed;
	writes = lrps2_patch_manager_fps_unlock(index, 60, &count);
	CHECK(writes != NULL && count > 0);
	if (!writes) { free(ram); return failed; }
	for (i = 0; i < count; i++)
		write32(writes[i].address, writes[i].value);
	for (mode = 0; mode < 5; mode++)
	{
		memset(ram + STATE, 0, 0x60);
		memset(reg, 0, sizeof(reg));
		reg[28] = GP; reg[29] = RAM_BYTES - 16;
		write32(STATE + 4, 1);
		write32(0x0033d604u, mode == 1 ? 0x20004 : mode == 4 ? 5 : 0x20001);
		write32(0x01dc8940u, mode == 2 ? 0 : 1);
		write32(0x01dc8950u, mode == 3 ? 1 : 0);
		write32(0x0033d5e0u, 1000);
		whole = begin = 0; start_blanks = blanks;
		for (tick = 0; tick < 300; tick++)
		{
			if (!call_scheduler()) break;
			whole += read32(STATE + 4);
			begin += read32(STATE + 8);
			write32(0x0033d5e0u, read32(0x0033d5e0u) + 1);
			CHECK(read32(STATE) < 60);
			CHECK(read32(STATE + 4) <= 1 && read32(STATE + 8) <= 1);
			CHECK(read32(0x0033d568u) == (mode < 2 ? 0x3c888889u : 0x3ca3d70au));
			CHECK(read32(0x0033d8e8u) == read32(STATE + 4));
		}
		CHECK(whole == (mode < 2 ? 250u : 300u));
		CHECK(begin == (mode < 2 ? 250u : 300u));
		CHECK(blanks - start_blanks == (mode < 2 ? 300u : 360u));
		CHECK(read32(0x0033d5e0u) == (mode < 2 ? 1250u : 1300u));
	}
	free(ram);
	return failed;
}
