/* paraLLEl-GS's DXIL bank (gs/shaders/pgs_dxil_bank.c), checked without
 * a GPU or Windows: decoded as the D3D12 renderer decodes it, every
 * module is a signed DXIL container where the table says, its storage
 * buffers are UAVs but for pgs_dxil_read_only.h's, the table is
 * sorted for bsearch on its key, and every pipeline tests/pgs/
 * pgs_dxil_variants lists from today's pgs_prebuild.c tables is in it
 * -- a bank not made again after the renderer's variants change fails
 * here (tests/pgs/dxilbank.sh makes it again).
 *
 *   main < variants.txt          (pgs_dxil_variants' output) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/rzstd.h>
#include "pgs_dxil_bank.h"
#include "pgs_dxil_read_only.h"

static const char *pgs_dxil_test_waves[7] = { "-", "w64", "w32", "f32", "f64", "f8", "f16" };

static int pgs_dxil_test_compare(const void *a, const void *b)
{
	const pgs_dxil_entry *x = (const pgs_dxil_entry *)a, *y = (const pgs_dxil_entry *)b;
	unsigned c;
	if (x->module != y->module)
		return x->module < y->module ? -1 : 1;
	if (x->wave != y->wave)
		return x->wave < y->wave ? -1 : 1;
	if (x->spec_mask != y->spec_mask)
		return x->spec_mask < y->spec_mask ? -1 : 1;
	for (c = 0; c < 8; c++)
		if (x->spec[c] != y->spec[c])
			return x->spec[c] < y->spec[c] ? -1 : 1;
	return 0;
}

static uint32_t pgs_dxil_test_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* The module's storage buffers, from its pipeline state validation part:
 * every one a UAV but the one the renderer binds as an SRV, and that one
 * an SRV. 0 when not so. */
static int pgs_dxil_test_buffers(const uint8_t *m, const char *name)
{
	const uint32_t parts = pgs_dxil_test_u32(m + 28);
	unsigned set = 0, binding = 0, i;
	const int read_only = pgs_dxil_read_only(name, &set, &binding);
	int ok = 0;
	for (i = 0; i < parts; i++)
	{
		const uint8_t *p = m + pgs_dxil_test_u32(m + 32 + 4 * i);
		uint32_t count, stride, k;
		int found = 0;
		if (memcmp(p, "PSV0", 4))
			continue;
		p += 8;
		p += 4 + pgs_dxil_test_u32(p);
		count = pgs_dxil_test_u32(p);
		stride = count ? pgs_dxil_test_u32(p + 4) : 0;
		ok = 1;
		for (k = 0, p += 8; k < count; k++, p += stride)
		{
			/* kind (4: a raw SRV, 7: a raw UAV), space, register */
			const uint32_t kind = pgs_dxil_test_u32(p);
			const int here = read_only && pgs_dxil_test_u32(p + 4) == set && pgs_dxil_test_u32(p + 8) == binding;
			if ((kind == 4 && !here) || (kind == 7 && here))
				ok = 0;
			if (kind == 4 && here)
				found = 1;
		}
		if (read_only && !found)
			ok = 0;
	}
	return ok;
}

int main(void)
{
	const pgs_dxil_entry *table = pgs_dxil_bank_entries();
	size_t frame_size, wrote = 0;
	const uint8_t *frame = pgs_dxil_bank_frame(&frame_size);
	uint8_t *raw = (uint8_t *)malloc(PGS_DXIL_BANK_RAW_SIZE);
	char line[1024];
	unsigned i, k, bad = 0, listed = 0;

	if (!raw || rzstd_decode(raw, PGS_DXIL_BANK_RAW_SIZE, frame, frame_size, &wrote) != RZSTD_PROCESS_END ||
	    wrote != PGS_DXIL_BANK_RAW_SIZE)
	{
		printf("pgsdxilbank: FAIL: the bank does not decode to %lu bytes\n", (unsigned long)PGS_DXIL_BANK_RAW_SIZE);
		return 1;
	}
	for (i = 0; i < PGS_DXIL_BANK_ENTRIES; i++)
	{
		const pgs_dxil_entry *e = &table[i];
		const uint8_t *m = raw + e->offset;
		int digest = 0, bypass = 1;
		if ((unsigned long)e->offset + e->size > PGS_DXIL_BANK_RAW_SIZE || e->size < 32 || memcmp(m, "DXBC", 4) ||
		    pgs_dxil_test_u32(m + 24) != e->size)
		{
			printf("pgsdxilbank: FAIL: %s: not a DXIL container of %u bytes\n", pgs_dxil_bank_module_name(e->module),
			       (unsigned)e->size);
			bad++;
			continue;
		}
		/* the validator's digest: not left empty, and not the bypass that
		 * only newer runtimes take */
		for (k = 4; k < 20; k++)
		{
			digest |= m[k];
			bypass &= m[k] == 1;
		}
		if (!digest || bypass)
		{
			printf("pgsdxilbank: FAIL: %s is not signed\n", pgs_dxil_bank_module_name(e->module));
			bad++;
		}
		if (!pgs_dxil_test_buffers(m, pgs_dxil_bank_module_name(e->module)))
		{
			printf("pgsdxilbank: FAIL: %s: a storage buffer of the wrong kind\n", pgs_dxil_bank_module_name(e->module));
			bad++;
		}
		if (i && pgs_dxil_test_compare(&table[i - 1], e) >= 0)
		{
			printf("pgsdxilbank: FAIL: the table is not sorted at %u\n", i);
			bad++;
		}
	}

	while (fgets(line, sizeof(line), stdin))
	{
		pgs_dxil_entry key;
		char name[64], stage[4], wave[8], sm[8], *p;
		int used;
		memset(&key, 0, sizeof(key));
		if (sscanf(line, "%63s %3s %7s %7s%n", name, stage, wave, sm, &used) != 4)
			continue;
		for (k = 0; k < PGS_DXIL_MODULE_COUNT && strcmp(pgs_dxil_bank_module_name(k), name); k++)
			;
		key.module = (uint8_t)k;
		for (k = 0; k < 7 && strcmp(pgs_dxil_test_waves[k], wave); k++)
			;
		key.wave = (uint8_t)k;
		for (p = line + used;;)
		{
			unsigned id;
			unsigned long value;
			int len;
			if (sscanf(p, " %u=%lu%n", &id, &value, &len) != 2 || id > 7)
				break;
			key.spec_mask |= (uint8_t)(1u << id);
			key.spec[id] = (uint32_t)value;
			p += len;
		}
		listed++;
		if (!bsearch(&key, table, PGS_DXIL_BANK_ENTRIES, sizeof(*table), pgs_dxil_test_compare))
		{
			printf("pgsdxilbank: FAIL: not in the bank: %s", line);
			bad++;
		}
	}
	free(raw);
	if (bad || !listed)
		return 1;
	printf("pgsdxilbank: ok: %u signed modules, every one of the %u pipelines listed\n",
	       (unsigned)PGS_DXIL_BANK_ENTRIES, listed);
	return 0;
}
