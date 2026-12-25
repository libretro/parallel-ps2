/* paraLLEl-GS on D3D12's variant templates (d3d12/pgs_dxil_template.h):
 * the templates are made from the dynamic ubershader in the tree; the
 * digest computed for a module is the one Microsoft's validator signed
 * each bank module and template with; a variant built from a template
 * differs from it in its five constants and its digest alone; and every
 * template reads the state vectors and the texture infos as raw buffer
 * SRVs (pgs_dxil_read_only.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/rzstd.h>

#include "pgs_dxil_template.h"
#include "shaders/pgs_dxil_bank.h"
#include "shaders/pgs_dxil_read_only.h"
#include "shaders/ubershader_dynamic.inc"
#include "shaders/pgs_dxil_templates.inc"

static int failures;

static void expect(int held, const char *what)
{
	if (!held)
	{
		printf("  FAIL: %s\n", what);
		failures++;
	}
}

/* FNV-1a 64 of the module's bytes, as dxilbank.sh has it, against the two
 * halves noted */
static int made_from(const uint32_t *words, size_t count, uint32_t high, uint32_t low)
{
	uint32_t h = 0xcbf29ce4u, l = 0x84222325u;
	size_t i;
	unsigned b;
	for (i = 0; i < count; i++)
		for (b = 0; b < 32; b += 8)
		{
			/* times 2^40 + 0x1b3, in two halves */
			uint32_t carry, lo16, hi16;
			l ^= (words[i] >> b) & 0xffu;
			lo16 = (l & 0xffffu) * 0x1b3u;
			hi16 = (l >> 16) * 0x1b3u + (lo16 >> 16);
			carry = hi16 >> 16;
			h = h * 0x1b3u + carry + (l << 8);
			l = (hi16 << 16) | (lo16 & 0xffffu);
		}
	return h == high && l == low;
}

static uint32_t word_at(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* The bindings of set 0 a module has of @kind, of the 32 first (pipeline
 * state validation's kinds: 1 a constant buffer, 4 a raw SRV) */
static uint32_t bindings_of(const uint8_t *m, uint32_t kind)
{
	uint32_t found = 0, i, k;
	for (i = 0; i < word_at(m + 28); i++)
	{
		const uint8_t *p = m + word_at(m + 32 + 4 * i);
		uint32_t count, stride;
		if (memcmp(p, "PSV0", 4))
			continue;
		p += 8;
		p += 4 + word_at(p);
		count = word_at(p);
		stride = count ? word_at(p + 4) : 0;
		for (k = 0, p += 8; k < count; k++, p += stride)
			if (word_at(p) == kind && !word_at(p + 4) && word_at(p + 8) < 32)
				found |= 1u << word_at(p + 8);
	}
	return found;
}

int main(void)
{
	static const uint32_t values[2][5] = { { 1, 0x31, 3, 0x24, 0 }, { 0x1a, 0xffffffffu, 0x7f, 0x2c, 2 } };
	uint8_t *templates = pgs_dxil_templates_open();
	uint8_t *bank = (uint8_t *)malloc(PGS_DXIL_BANK_RAW_SIZE);
	const pgs_dxil_entry *entries = pgs_dxil_bank_entries();
	const uint8_t *frame, *module;
	size_t frame_size, wrote = 0, size;
	uint8_t digest[16];
	unsigned i, k, differ = 0, constants = 0;

	(void)pgs_dxil_read_only;
	expect(made_from(pgs_ubershader_dynamic_no8, sizeof(pgs_ubershader_dynamic_no8) / 4,
		PGS_DXIL_TEMPLATE_SOURCE_0_HIGH, PGS_DXIL_TEMPLATE_SOURCE_0_LOW),
		"the templates are of ubershader_dynamic.inc (run dxilbank.sh --templates)");
	expect(made_from(pgs_ubershader_dynamic_no16, sizeof(pgs_ubershader_dynamic_no16) / 4,
		PGS_DXIL_TEMPLATE_SOURCE_1_HIGH, PGS_DXIL_TEMPLATE_SOURCE_1_LOW),
		"the no16 templates are of ubershader_dynamic.inc (run dxilbank.sh --templates)");
	frame = pgs_dxil_bank_frame(&frame_size);
	if (!templates || !bank ||
		rzstd_decode(bank, PGS_DXIL_BANK_RAW_SIZE, frame, frame_size, &wrote) != RZSTD_PROCESS_END)
	{
		printf("  FAIL: the bank or the templates do not decode\n");
		return 1;
	}
	for (i = 0; i < PGS_DXIL_BANK_ENTRIES; i++)
	{
		pgs_dxil_digest(bank + entries[i].offset, entries[i].size, digest);
		differ += memcmp(digest, bank + entries[i].offset + 4, 16) != 0;
	}
	expect(!differ, "every bank module's digest");
	differ = 0;
	for (i = 0; (module = pgs_dxil_template_at(templates, i, &size)) != NULL; i++)
	{
		const uint32_t *t = pgs_dxil_template_table[i];
		pgs_dxil_digest(module, size, digest);
		differ += memcmp(digest, module + 4, 16) != 0;
		constants += bindings_of(module, 4) != PGS_DXIL_CONSTANT_SRVS ||
		             (bindings_of(module, 1) & PGS_DXIL_CONSTANT_SRVS);
		for (k = 0; k < 2; k++)
		{
			size_t built_size = 0, at, changed = 0;
			uint8_t *built = pgs_dxil_template_build(templates, t[0], t[1], t[2], t[3], t[4], values[k], &built_size);
			unsigned w;
			if (!built || built_size != size)
			{
				differ++;
				free(built);
				continue;
			}
			for (at = 0; at < size; at++)
			{
				int inside = at >= 4 && at < 20;
				for (w = 0; w < 5; w++)
					inside |= at >= t[7 + w] / 8 && at <= (t[7 + w] + 39) / 8;
				changed += !inside && built[at] != module[at];
			}
			/* each constant, read back from its five chunks */
			for (w = 0; w < 5; w++)
			{
				uint32_t low = 0, high = 0, v;
				unsigned c, bit;
				for (c = 0; c < 5; c++)
				{
					uint32_t chunk = 0;
					for (bit = 0; bit < 7; bit++)
					{
						const uint32_t from = t[7 + w] + 8 * c + bit;
						chunk |= (uint32_t)((built[from >> 3] >> (from & 7)) & 1u) << bit;
					}
					if (c < 4)
						low |= chunk << (7 * c);
					else
					{
						low |= chunk << 28;
						high = chunk >> 4;
					}
				}
				v = (low >> 1) | (high << 31);
				if (low & 1u)
					v = 0u - v;
				changed += v != values[k][w];
			}
			differ += changed != 0;
			free(built);
		}
	}
	expect(i == PGS_DXIL_TEMPLATES && !differ, "every template, and the variants built from it");
	expect(!constants, "the state vectors and the texture infos are SRVs in every template");
	free(bank);
	free(templates);
	if (failures)
		return 1;
	printf("pgsdxiltemplate: ok\n");
	return 0;
}
