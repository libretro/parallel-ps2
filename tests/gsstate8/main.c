/* SPDX-License-Identifier: LGPL-3.0+ */
/* Extended state memory, its page invalidations and rejection before mutation. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "GS/GSStateFile.h"

typedef struct machine
{
	gs_env_regs env;
	gs_drawing_regs ctx[2];
	union gs_vertex vertex;
	gs_transfer transfer;
	GIFPath paths[4];
	float q;
	gs_state_parts parts;
} machine;

static machine source, target;
static machine before_reject;
static u8* before_vm;
static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
	printf("gsstate8: line %d: %s\n", __LINE__, #c); } } while (0)

static void init(machine* m, u8* vm)
{
	memset(m, 0, sizeof(*m));
	m->parts.env = &m->env;
	m->parts.ctx[0] = &m->ctx[0];
	m->parts.ctx[1] = &m->ctx[1];
	m->parts.v = &m->vertex;
	m->parts.tr = &m->transfer;
	m->parts.vm = vm;
	m->parts.path = m->paths;
	m->parts.q = &m->q;
}

static void rejected(const u8* state, size_t size, u32 bytes)
{
	u32 changed[32];
	unsigned i;
	target.env.PRIM.U64 = 0xDEADBEEFu;
	target.parts.vm[0] = 0x31;
	target.parts.vm[GS_STATE_EXTENDED_MEMORY_BYTES - 1] = 0x72;
	for (i = 0; i < 32; i++)
		changed[i] = 0x5A5AA5A5u;
	memcpy(&before_reject, &target, sizeof(target));
	memcpy(before_vm, target.parts.vm, GS_STATE_EXTENDED_MEMORY_BYTES);
	CHECK(!gs_state_read_for_memory(state, size, &target.parts, changed, bytes));
	CHECK(!memcmp(&before_reject, &target, sizeof(target)));
	CHECK(!memcmp(before_vm, target.parts.vm, GS_STATE_EXTENDED_MEMORY_BYTES));
	CHECK(target.env.PRIM.U64 == 0xDEADBEEFu);
	CHECK(target.parts.vm[0] == 0x31);
	CHECK(target.parts.vm[GS_STATE_EXTENDED_MEMORY_BYTES - 1] == 0x72);
	for (i = 0; i < 32; i++)
		CHECK(changed[i] == 0x5A5AA5A5u);
}

int main(void)
{
	const u32 small = GS_STATE_BASE_MEMORY_BYTES;
	const u32 large = GS_STATE_EXTENDED_MEMORY_BYTES;
	const u32 size = gs_state_size_for_memory(large);
	u8 *vm, *dst, *state, *legacy;
	u8 short_header[1];
	u32 changed[32], value, i, offset;
	vm = (u8*)calloc(1, large);
	dst = (u8*)calloc(1, large);
	state = (u8*)malloc((size_t)size + 32);
	legacy = (u8*)malloc(gs_state_size());
	before_vm = (u8*)malloc(large);
	if (!vm || !dst || !state || !legacy || !before_vm)
		return 2;
	init(&source, vm);
	init(&target, dst);
	source.env.PRIM.U64 = 0x114;
	source.ctx[0].ZBUF.U64 = 0x31000200u;
	source.transfer.x = 17;
	source.transfer.y = 19;
	source.q = 1.0f;
	vm[0] = 0x17;
	vm[small - 1] = 0x28;
	vm[small] = 0x39;
	vm[large - 1] = 0x4A;

	CHECK(gs_state_size_for_memory(small) == gs_state_size());
 CHECK(gs_state_wire_version_for_memory(small) == 8);
 CHECK(gs_state_wire_version_for_memory(large) == 9);
 CHECK(gs_state_header_size_for_memory(small) == 4);
 CHECK(gs_state_header_size_for_memory(large) == 8);
 CHECK(!gs_state_wire_version_for_memory(0));
 CHECK(!gs_state_header_size_for_memory(large + 1));
	CHECK(size == gs_state_size() + small + sizeof(u32));
	CHECK(!gs_state_size_for_memory(0));
	CHECK(!gs_state_size_for_memory(small + 1));
	CHECK(!gs_state_size_for_memory(0xFFFFFFFFu));
	memset(state, 0xA5, (size_t)size + 32);
	CHECK(gs_state_write_for_memory(state, size, &source.parts, large));
	CHECK(gs_state_version(state) == GS_STATE_EXTENDED_VERSION);
	memcpy(&value, state + 4, sizeof(value));
	CHECK(value == large);
	for (i = 0; i < 32; i++)
		CHECK(state[size + i] == 0xA5);
	CHECK(gs_state_read_for_memory(state, size, &target.parts, changed, large));
	CHECK(!memcmp(vm, dst, large));
	CHECK(target.env.PRIM.U64 == source.env.PRIM.U64);
	CHECK(target.ctx[0].ZBUF.U64 == source.ctx[0].ZBUF.U64);
	CHECK(target.transfer.x == 17 && target.transfer.y == 19 && target.q == 1.0f);
	for (i = 0; i < 32; i++)
	{
		u32 expected = 0;
		if (i == 0 || i == 16)
			expected |= 1;
		if (i == 15 || i == 31)
			expected |= 0x80000000u;
		CHECK(changed[i] == expected);
	}
	CHECK(gs_state_read_for_memory(state, size, &target.parts, changed, large));
	for (i = 0; i < 32; i++)
		CHECK(changed[i] == 0);

	/* Independent upper-bank pages must never invalidate their low aliases. */
	for (i = 0; i < 512; i += 73)
	{
		u32 j;
		offset = small + i * GS_PAGE_SIZE + 31;
		dst[offset] ^= 0x55;
		CHECK(gs_state_read_for_memory(state, size, &target.parts, changed, large));
		for (j = 0; j < 32; j++)
			CHECK(changed[j] == (j == 16 + i / 32 ? 1u << (i & 31) : 0));
	}
	CHECK(!memcmp(vm, dst, large));

	rejected(state, size - 1, large);
	short_header[0] = GS_STATE_EXTENDED_VERSION;
	rejected(short_header, sizeof(short_header), large);
	rejected(state, size, small);
	rejected(state, 0, large);
	rejected(NULL, size, large);
	rejected(state, size, large + 1);
	value = small;
	memcpy(state + 4, &value, 4);
	rejected(state, size, large);
	value = large;
	memcpy(state + 4, &value, 4);
	value = GS_STATE_EXTENDED_VERSION + 1;
	memcpy(state, &value, 4);
	rejected(state, size, large);

	/* The sized API's base layout must be exactly the existing wire format. */
	gs_state_write(legacy, &source.parts);
	CHECK(gs_state_write_for_memory(state, size, &source.parts, small));
	CHECK(!memcmp(state, legacy, gs_state_size()));
	memset(dst, 0xC3, large);
	for (i = 0; i < 32; i++)
		changed[i] = 0x11223344u;
	CHECK(gs_state_read_for_memory(state, gs_state_size(), &target.parts, changed, small));
	CHECK(!memcmp(vm, dst, small));
	CHECK(dst[small] == 0xC3 && dst[large - 1] == 0xC3);
	for (i = 16; i < 32; i++)
		CHECK(changed[i] == 0x11223344u);
	rejected(state, size, large);
	value = GS_STATE_EXTENDED_VERSION;
	memcpy(state, &value, 4);
	memset(state + 4, 0xFF, 4);
	rejected(state, size, large);
	memset(state, 0xA5, (size_t)size + 32);
	CHECK(!gs_state_write_for_memory(state, size - 1, &source.parts, large));
	CHECK(!gs_state_write_for_memory(state, size, &source.parts, large + 1));
	CHECK(!gs_state_write_for_memory(NULL, size, &source.parts, large));
	for (i = 0; i < size + 32; i++)
		if (state[i] != 0xA5) { CHECK(0); break; }
	printf("gsstate8: %u checks, %u failures\n", checks, failures);
	free(before_vm);
	free(legacy);
	free(state);
	free(dst);
	free(vm);
	return failures ? 1 : 0;
}
