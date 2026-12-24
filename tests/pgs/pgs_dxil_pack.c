/* paraLLEl-GS: the DXIL bank's source, from the signed modules.
 *
 * dxilbank.sh converts every line of pgs_dxil_variants' list to DXIL,
 * has Microsoft's validator check and sign each, writes them end to end
 * (blobs.bin) and compresses that to one zstd frame (blobs.bin.zst).
 * This writes pgs_dxil_modules.c and pgs_dxil_bank.h from those: the frame
 * as one array, and a table of every module -- which SPIR-V module and
 * specialization it was built from, how its waves are pinned, and where
 * it lies once the frame is decoded -- sorted for bsearch on its key.
 *
 *   pgs_dxil_pack variants.txt sizes.txt flags.txt hashes.txt blobs.bin.zst raw_size out.c out.h
 *
 * sizes.txt and flags.txt have a line per variant: the signed module's
 * size (0: not in the bank, only its SPIR-V known; the shading variants,
 * which are made from templates), and 1 when it reads the compiler's runtime data (dispatch group
 * counts at cb0 space 31), else 0. hashes.txt has a line per SPIR-V
 * module, its name and the FNV-1a 64-bit hash of its bytes in hex: what
 * a renderer handed the module identifies it by.
 *
 *   cc -O2 -std=c89 -pedantic -Wall pgs_dxil_pack.c -o pgs_dxil_pack */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PGS_DXIL_PACK_MAX_MODULES 64
#define PGS_DXIL_PACK_MAX_LINES 8192

typedef struct pgs_dxil_pack_entry
{
	unsigned module, stage, wave, spec_mask, flags;
	unsigned long spec[8];
	unsigned long offset, size;
} pgs_dxil_pack_entry;

static char pgs_dxil_pack_names[PGS_DXIL_PACK_MAX_MODULES][64];
static unsigned pgs_dxil_pack_num_names;
static pgs_dxil_pack_entry pgs_dxil_pack_entries[PGS_DXIL_PACK_MAX_LINES];

static const char *pgs_dxil_pack_waves[7] = { "-", "w64", "w32", "f32", "f64", "f8", "f16" };

static unsigned pgs_dxil_pack_module(const char *name)
{
	unsigned i;
	for (i = 0; i < pgs_dxil_pack_num_names; i++)
		if (!strcmp(pgs_dxil_pack_names[i], name))
			return i;
	if (pgs_dxil_pack_num_names == PGS_DXIL_PACK_MAX_MODULES || strlen(name) >= 64)
	{
		fprintf(stderr, "too many modules\n");
		exit(1);
	}
	strcpy(pgs_dxil_pack_names[pgs_dxil_pack_num_names], name);
	return pgs_dxil_pack_num_names++;
}

/* The C identifier of a bank module name: ubershader_no16[0][0] is
 * UBERSHADER_NO16_0_0 */
static void pgs_dxil_pack_ident(char *out, const char *name)
{
	for (; *name; name++)
		if (*name == '[')
			*out++ = '_';
		else if (*name != ']')
			*out++ = (char)(*name >= 'a' && *name <= 'z' ? *name - 'a' + 'A' : *name);
	*out = '\0';
}

static int pgs_dxil_pack_compare(const void *a, const void *b)
{
	const pgs_dxil_pack_entry *x = (const pgs_dxil_pack_entry *)a, *y = (const pgs_dxil_pack_entry *)b;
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

int main(int argc, char **argv)
{
	FILE *variants, *sizes, *flags, *hashes, *frame, *c, *h;
	static unsigned long pgs_dxil_pack_hash_hi[PGS_DXIL_PACK_MAX_MODULES], pgs_dxil_pack_hash_lo[PGS_DXIL_PACK_MAX_MODULES];
	char line[1024];
	unsigned long offset = 0, raw, frame_size = 0, i;
	unsigned n = 0, k;
	int byte;
	unsigned long word = 0;

	if (argc != 9)
	{
		fprintf(stderr, "pgs_dxil_pack variants.txt sizes.txt flags.txt hashes.txt blobs.bin.zst raw_size out.c out.h\n");
		return 2;
	}
	variants = fopen(argv[1], "r");
	sizes = fopen(argv[2], "r");
	flags = fopen(argv[3], "r");
	hashes = fopen(argv[4], "r");
	frame = fopen(argv[5], "rb");
	raw = strtoul(argv[6], NULL, 10);
	if (!variants || !sizes || !flags || !hashes || !frame)
		return 1;

	while (fgets(line, sizeof(line), variants) && n < PGS_DXIL_PACK_MAX_LINES)
	{
		pgs_dxil_pack_entry *e = &pgs_dxil_pack_entries[n];
		char name[64], stage[4], wave[8], sm[8], *p;
		int used;
		memset(e, 0, sizeof(*e));
		if (sscanf(line, "%63s %3s %7s %7s%n", name, stage, wave, sm, &used) != 4)
			return 1;
		e->module = pgs_dxil_pack_module(name);
		e->stage = stage[0] == 'v' ? 1u : stage[0] == 'f' ? 2u : 0u;
		for (k = 0; k < 7 && strcmp(pgs_dxil_pack_waves[k], wave); k++)
			;
		if (k == 7)
			return 1;
		e->wave = k;
		for (p = line + used; *p;)
		{
			unsigned id;
			unsigned long value;
			int len;
			if (sscanf(p, " %u=%lu%n", &id, &value, &len) != 2 || id > 7)
				break;
			e->spec_mask |= 1u << id;
			e->spec[id] = value;
			p += len;
		}
		if (fscanf(sizes, "%lu", &e->size) != 1 || fscanf(flags, "%u", &e->flags) != 1)
			return 1;
		e->offset = offset;
		offset += e->size;
		if (e->size)
			n++;
	}
	if (offset != raw)
	{
		fprintf(stderr, "sizes add up to %lu, not %lu\n", offset, raw);
		return 1;
	}
	qsort(pgs_dxil_pack_entries, n, sizeof(pgs_dxil_pack_entries[0]), pgs_dxil_pack_compare);
	for (i = 1; i < n; i++)
		if (!pgs_dxil_pack_compare(&pgs_dxil_pack_entries[i - 1], &pgs_dxil_pack_entries[i]))
		{
			fprintf(stderr, "a variant twice\n");
			return 1;
		}

	/* each module's SPIR-V hash, as two 32-bit halves (C89) */
	while (fgets(line, sizeof(line), hashes))
	{
		char name[64], hex[32];
		if (sscanf(line, "%63s %31s", name, hex) != 2 || strlen(hex) != 16)
			return 1;
		for (k = 0; k < pgs_dxil_pack_num_names && strcmp(pgs_dxil_pack_names[k], name); k++)
			;
		if (k == pgs_dxil_pack_num_names)
			continue;
		pgs_dxil_pack_hash_lo[k] = strtoul(hex + 8, NULL, 16);
		hex[8] = '\0';
		pgs_dxil_pack_hash_hi[k] = strtoul(hex, NULL, 16);
	}
	for (k = 0; k < pgs_dxil_pack_num_names; k++)
		if (!pgs_dxil_pack_hash_hi[k] && !pgs_dxil_pack_hash_lo[k])
		{
			fprintf(stderr, "no hash for %s\n", pgs_dxil_pack_names[k]);
			return 1;
		}
	if (!(h = fopen(argv[8], "w")) || !(c = fopen(argv[7], "w")))
		return 1;
	fprintf(h, "/* Generated by tests/pgs/dxilbank.sh: do not edit. */\n"
	           "/* The DXIL bank: every pipeline the D3D12 renderer builds but the\n"
	           " * shading variants, which are made from pgs_dxil_templates.inc, made\n"
	           " * offline from the SPIR-V bank's modules (no HLSL), checked and signed\n"
	           " * by Microsoft's DXIL validator. MSVC C89. */\n"
	           "#ifndef PGS_DXIL_BANK_H_\n#define PGS_DXIL_BANK_H_\n#include <stdint.h>\n#include <stddef.h>\n\n");
	fprintf(h, "/* The SPIR-V module a DXIL one was made from */\nenum pgs_dxil_module\n{\n");
	for (k = 0; k < pgs_dxil_pack_num_names; k++)
	{
		char ident[80];
		pgs_dxil_pack_ident(ident, pgs_dxil_pack_names[k]);
		fprintf(h, "\tPGS_DXIL_%s = %u,\n", ident, k);
	}
	fprintf(h, "\tPGS_DXIL_MODULE_COUNT = %u\n};\n\n", pgs_dxil_pack_num_names);
	fprintf(h, "/* How a module's waves are pinned: not at all; WaveSize(64) or (32)\n"
	           " * (Shader Model 6.6, for hardware whose waves can be several sizes);\n"
	           " * nothing, for hardware whose waves are always 32, 64, 8 or 16 lanes. */\n"
	           "enum pgs_dxil_wave\n{\n\tPGS_DXIL_WAVE_ANY = 0,\n\tPGS_DXIL_WAVE_SIZE_64 = 1,\n"
	           "\tPGS_DXIL_WAVE_SIZE_32 = 2,\n\tPGS_DXIL_WAVE_FIXED_32 = 3,\n\tPGS_DXIL_WAVE_FIXED_64 = 4,\n"
	           "\tPGS_DXIL_WAVE_FIXED_8 = 5,\n\tPGS_DXIL_WAVE_FIXED_16 = 6\n};\n\n");
	fprintf(h, "/* (the module reads the compiler's runtime data: dispatch group\n"
	           " * counts, cb0 space 31) */\n#define PGS_DXIL_RUNTIME_DATA 0x1u\n\n");
	fprintf(h, "/* One module: its key (module, wave, the specialization constants\n"
	           " * set and their values: those not in spec_mask are 0), stage (0\n"
	           " * compute, 1 vertex, 2 fragment), flags, and where it lies in the\n"
	           " * decoded bank. The table is sorted on the key. */\n"
	           "typedef struct pgs_dxil_entry\n{\n\tuint8_t module;\n\tuint8_t wave;\n\tuint8_t spec_mask;\n"
	           "\tuint8_t stage_flags; /* stage << 4 | flags */\n\tuint32_t spec[8];\n\tuint32_t offset;\n"
	           "\tuint32_t size;\n} pgs_dxil_entry;\n\n");
	fprintf(h, "#define PGS_DXIL_BANK_ENTRIES %u\n#define PGS_DXIL_BANK_RAW_SIZE %luu\n\n", n, raw);
	fprintf(h, "/* The table, and the bank as one zstd frame (*@size bytes) that\n"
	           " * decodes to PGS_DXIL_BANK_RAW_SIZE. */\n"
	           "const pgs_dxil_entry *pgs_dxil_bank_entries(void);\n"
	           "/* The bank's name of a module: ubershader_no16[0][0], binning... */\n"
	           "const char *pgs_dxil_bank_module_name(unsigned module);\n"
	           "/* The module whose SPIR-V hashes to @hash (FNV-1a 64 of its bytes),\n"
	           " * or PGS_DXIL_MODULE_COUNT */\n"
	           "unsigned pgs_dxil_bank_module_by_hash(uint64_t hash);\n"
	           "const uint8_t *pgs_dxil_bank_frame(size_t *size);\n\n#endif\n");
	fclose(h);

	fprintf(c, "/* Generated by tests/pgs/dxilbank.sh: do not edit. MSVC C89. */\n"
	           "#include \"pgs_dxil_bank.h\"\n\nstatic const pgs_dxil_entry pgs_dxil_table[PGS_DXIL_BANK_ENTRIES] =\n{\n");
	for (i = 0; i < n; i++)
	{
		const pgs_dxil_pack_entry *e = &pgs_dxil_pack_entries[i];
		fprintf(c, "\t{ %u, %u, 0x%02x, 0x%02x, { %luu, %luu, %luu, %luu, %luu, %luu, %luu, %luu }, %luu, %luu },\n", e->module,
		        e->wave, e->spec_mask, (e->stage << 4) | e->flags, e->spec[0], e->spec[1], e->spec[2], e->spec[3],
		        e->spec[4], e->spec[5], e->spec[6], e->spec[7], e->offset, e->size);
	}
	fprintf(c, "};\n\nstatic const char *const pgs_dxil_names[PGS_DXIL_MODULE_COUNT] =\n{\n");
	for (k = 0; k < pgs_dxil_pack_num_names; k++)
		fprintf(c, "\t\"%s\",\n", pgs_dxil_pack_names[k]);
	fprintf(c, "};\n\nconst char *pgs_dxil_bank_module_name(unsigned module)\n{\n"
	           "\treturn module < PGS_DXIL_MODULE_COUNT ? pgs_dxil_names[module] : \"\";\n}\n");
	fprintf(c, "\nstatic const uint32_t pgs_dxil_hashes[PGS_DXIL_MODULE_COUNT][2] =\n{\n");
	for (k = 0; k < pgs_dxil_pack_num_names; k++)
		fprintf(c, "\t{ 0x%08lxu, 0x%08lxu },\n", pgs_dxil_pack_hash_hi[k], pgs_dxil_pack_hash_lo[k]);
	fprintf(c, "};\n\nunsigned pgs_dxil_bank_module_by_hash(uint64_t hash)\n{\n\tunsigned k;\n"
	           "\tfor (k = 0; k < PGS_DXIL_MODULE_COUNT; k++)\n"
	           "\t\tif (pgs_dxil_hashes[k][0] == (uint32_t)(hash >> 32) && pgs_dxil_hashes[k][1] == (uint32_t)hash)\n"
	           "\t\t\treturn k;\n\treturn PGS_DXIL_MODULE_COUNT;\n}\n");
	/* (words, the first byte lowest, as every machine it runs on has them:
	 * half the source text of bytes) */
	fprintf(c, "\nstatic const uint32_t pgs_dxil_frame[] =\n{\n");
	k = 0;
	for (;;)
	{
		byte = fgetc(frame);
		if (byte != EOF)
			word |= (unsigned long)byte << (8 * (frame_size++ & 3));
		if (byte == EOF ? (frame_size & 3) != 0 : (frame_size & 3) == 0)
		{
			fprintf(c, "%s0x%lx,", k ? "" : "\t", word);
			word = 0;
			if (++k == 12)
			{
				fputc('\n', c);
				k = 0;
			}
		}
		if (byte == EOF)
			break;
	}
	fprintf(c, "%s};\n\nconst pgs_dxil_entry *pgs_dxil_bank_entries(void)\n{\n\treturn pgs_dxil_table;\n}\n\n"
	           "const uint8_t *pgs_dxil_bank_frame(size_t *size)\n{\n\t*size = %luu;\n"
	           "\treturn (const uint8_t *)pgs_dxil_frame;\n}\n",
	        k ? "\n" : "", frame_size);
	fclose(c);
	fprintf(stderr, "%u modules, %lu bytes, %lu compressed\n", n, raw, frame_size);
	return 0;
}
