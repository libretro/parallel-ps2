/* paraLLEl-GS: every pipeline the D3D12 renderer can build, for the
 * DXIL bank.
 *
 * D3D12 has no specialization constants: each specialization the
 * renderer builds is a DXIL module of its own, converted offline. This
 * lists them, one per line, in the order the Vulkan renderer enumerates
 * them (pgs_renderer_build.c, with the tables of pgs_prebuild.c), for
 * every device D3D12 may give:
 *
 *   <module> <stage> <wave> <sm> <id>=<value>...
 *
 * <module> names the SPIR-V module as the bank table does (ubershader
 * [0][0], ubershader_no16[0][0], binning...; ubershader_dynamic and
 * ubershader_dynamic_no16 for ubershader_dynamic.inc's); <stage> c, v
 * or f; <sm> the shader model to build for.
 *
 * <wave> is how the module's waves are pinned. Only the ubershader and
 * binning ask Vulkan for a subgroup size, so only they have more than
 * one: w64 and w32 carry WaveSize (Shader Model 6.6), for hardware whose
 * waves can be either size; f8, f16, f32 and f64 carry nothing, for
 * hardware whose waves are always that size (8 is llvmpipe's, so the
 * tests run the bank on it); - for a module that does not care. The
 * constants that follow the wave (binning's workgroup size) are worked
 * out from it as pgs_dispatch_binning_subgroup_config does.
 *
 * The D3D12 renderer has descriptor indexing and no buffer device
 * address, and needs no 8-bit storage builds (the compiler lowers 8-bit
 * access): its modules are the plain ones, or the no16 ones on hardware
 * without native 16-bit operations. Of the ubershader's ~1000 variants
 * per sampling rate, the bank holds those nearly every draw takes (the
 * "small" ones) and the dynamic ubershader at every rate; the rest the
 * renderer makes from the dynamic one's templates (dxilbank.sh
 * --templates) as they are asked for, drawing with the dynamic one until
 * then. Hardware without native 16-bit operations or with waves always of
 * 64 has no templates above the native rate, as it has no dynamic module
 * there.
 *
 *   cc -O2 -std=c89 -pedantic -Wall -I../../pcsx2/GS/parallel-gs/gs \
 *      -I../../libretro/libretro-common/include \
 *      pgs_dxil_variants.c ../../pcsx2/GS/parallel-gs/gs/pgs_prebuild.c \
 *      -o pgs_dxil_variants
 *   ./pgs_dxil_variants > variants.txt
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pgs_prebuild.h"

/* as pgs_renderer.h, pgs_dispatch.h */
#define PGS_DXIL_PAGE_SIZE (8u * 1024u)
#define PGS_DXIL_COPY_SOURCE_DYNAMIC 0xffffffffu
#define PGS_DXIL_PSMCT32 0x00u
#define PGS_DXIL_PSMCT24 0x01u
#define PGS_DXIL_PSMCT16 0x02u
#define PGS_DXIL_PSMCT16S 0x0au

/* The sampling rates pgs_gs.c sets (x, y log2) */
static const unsigned pgs_dxil_rates[8][2] = {
	{ 0, 0 }, { 0, 1 }, { 1, 1 }, { 0, 2 }, { 1, 2 }, { 2, 2 }, { 1, 3 }, { 2, 3 }
};

/* A wave build and the device it is for: the subgroup sizes it may run
 * (log2), and whether one can be asked for. */
typedef struct pgs_dxil_wave
{
	const char *name;
	unsigned min_log2, max_log2, control;
} pgs_dxil_wave;

#define PGS_DXIL_WAVES 6
static const pgs_dxil_wave pgs_dxil_waves[PGS_DXIL_WAVES] = {
	{ "w64", 5, 6, 1 }, /* 32 or 64 lanes (RDNA) */
	{ "w32", 3, 5, 1 }, /* 8 to 32 lanes (Intel) */
	{ "f32", 5, 5, 0 }, /* always 32 (NVIDIA) */
	{ "f64", 6, 6, 0 }, /* always 64 (GCN) */
	{ "f8", 3, 3, 0 },  /* always 8 (llvmpipe: Mesa's software rasterizer, */
	{ "f16", 4, 4, 0 }  /* under vkd3d-proton; 16 its AVX-512 build) */
};

/* As granite_subgroup_size_supported: whether a subgroup size from
 * 2^min to 2^max can be had, all lanes full */
static int pgs_dxil_wave_supports(const pgs_dxil_wave *w, unsigned min_log2, unsigned max_log2)
{
	if (!w->control)
		return w->min_log2 >= min_log2 && w->min_log2 <= max_log2;
	return w->max_log2 >= min_log2 && w->min_log2 <= max_log2;
}

static unsigned pgs_dxil_vram_masks[2] = { 4u * 1024u * 1024u - 1u, 8u * 1024u * 1024u - 1u };

static const char *pgs_dxil_sets[2] = { "", "_no16" };
static const char *pgs_dxil_sm[2] = { "6.2", "6.0" };

static void pgs_dxil_line(const char *module, const char *set, const char *stage, const char *wave, const char *sm,
	const uint32_t *spec, unsigned mask)
{
	unsigned c;
	char name[64];
	const char *bracket = strchr(module, '[');
	if (bracket)
		sprintf(name, "%.*s%s%s", (int)(bracket - module), module, set, bracket);
	else
		sprintf(name, "%s%s", module, set);
	printf("%s %s %s %s", name, stage, wave, sm);
	for (c = 0; c < 8; c++)
		if (mask & (1u << c))
			printf(" %u=%u", c, (unsigned)spec[c]);
	putchar('\n');
}

int main(void)
{
	pgs_ubershader_variant *uber = (pgs_ubershader_variant *)malloc(PGS_UBERSHADER_VARIANTS_MAX * sizeof(*uber));
	pgs_pipeline_variant pv[PGS_UPLOAD_VARIANTS_MAX];
	static const uint32_t psms[4] = { PGS_DXIL_PSMCT32, PGS_DXIL_PSMCT24, PGS_DXIL_PSMCT16, PGS_DXIL_PSMCT16S };
	static const uint32_t super_samples[5] = { 1, 4, 8, 16, 32 };
	static const uint32_t arrays[5][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 1, 0, 1 }, { 1, 1, 1 } };
	unsigned set, vm, w, r, v, n, ss, s, f, a;
	uint32_t spec[8];

	if (!uber)
		return 1;
	for (set = 0; set < 2; set++)
		for (vm = 0; vm < 2; vm++)
		{
			const char *sx = pgs_dxil_sets[set], *sm = pgs_dxil_sm[set];
			const uint32_t mask = pgs_dxil_vram_masks[vm];

			/* the ubershader: at each wave, every rate's plain variants (the
			 * native rate's with super-sampling possible and not, and as a
			 * super-sampled pass drops to it), and the dynamic one at every
			 * rate */
			for (w = 0; w < PGS_DXIL_WAVES; w++)
			{
				const pgs_dxil_wave *wave = &pgs_dxil_waves[w];
				const char *wsm = wave->control ? "6.6" : sm;
				/* the wave-pinned builds are for hardware with native 16-bit
				 * operations */
				if (set && wave->control)
					continue;
				for (ss = 0; ss < 2; ss++)
				{
					n = pgs_ubershader_variants(0, 0, mask, (int)ss, uber);
					for (v = 0; v < n; v++)
						if (uber[v].small)
							pgs_dxil_line("ubershader[0][0]", sx, "c", wave->name, wsm, uber[v].spec, 0xff);
				}
				for (r = 1; r < 8; r++)
				{
					const unsigned x = pgs_dxil_rates[r][0], y = pgs_dxil_rates[r][1];
					/* (not for the oldest: no native 16-bit operations, GCN.
					 * llvmpipe has none either: the tests' are those) */
					if (set != (wave->min_log2 == 3 && !wave->control) ||
						(!wave->control && (wave->min_log2 == 6 || wave->min_log2 == 4)) ||
						(!pgs_dxil_wave_supports(wave, 6, 6) && !pgs_dxil_wave_supports(wave, x + y, 6)))
						continue;
					n = pgs_ubershader_variants(x, y, mask, 1, uber);
					for (v = 0; v < n; v++)
						if (uber[v].small)
							pgs_dxil_line("ubershader[0][0]", sx, "c", wave->name, wsm, uber[v].spec, 0xff);
				}
				for (r = 0; r < 8; r++)
				{
					const unsigned x = pgs_dxil_rates[r][0], y = pgs_dxil_rates[r][1];
					/* as pgs_enumerate_shading: a wave of 64, else one that
					 * holds the rate's samples */
					if (!pgs_dxil_wave_supports(wave, 6, 6) && !pgs_dxil_wave_supports(wave, x + y, 6))
						continue;
					memset(spec, 0, sizeof(spec));
					spec[0] = x;
					spec[1] = y;
					spec[4] = mask;
					pgs_dxil_line("ubershader_dynamic", sx, "c", wave->name, wsm, spec, 0x13);
				}

				/* binning: flat and hierarchical, with the workgroup the
				 * subgroup setup gives it */
				n = pgs_binning_variants(pv);
				for (v = 0; v < n; v++)
				{
					const uint32_t hier = pv[v].program;
					unsigned size_log2 = hier != 1 ? 5 : 6, lanes = 0;
					for (; size_log2 >= 2; size_log2--)
						if (pgs_dxil_wave_supports(wave, size_log2, size_log2))
						{
							lanes = 1u << size_log2;
							break;
						}
					if (!lanes)
						lanes = 1u << wave->min_log2;
					memcpy(spec, pv[v].spec, sizeof(spec));
					spec[0] = lanes * hier * hier;
					pgs_dxil_line("binning", sx, "c", wave->name, wsm, spec, 0x1f);
				}
			}

			/* the VRAM copy (no buffer device address), super-sampling
			 * possible or not */
			for (ss = 0; ss < 2; ss++)
			{
				pgs_pipeline_variant cv[PGS_COPY_VARIANTS_MAX];
				n = pgs_copy_variants(mask, (int)ss, PGS_DXIL_COPY_SOURCE_DYNAMIC, cv);
				for (v = 0; v < n; v++)
					pgs_dxil_line("vram_copy_nobda", sx, "c", "-", sm, cv[v].spec, 0x7f);
			}
			/* uploads, each program's */
			n = pgs_upload_variants(PGS_DXIL_PAGE_SIZE - 1, mask, pv);
			for (v = 0; v < n; v++)
			{
				char module[32];
				sprintf(module, "upload[%u]", (unsigned)pv[v].program);
				pgs_dxil_line(module, sx, "c", "-", sm, pv[v].spec, 0xf);
			}
			/* the scanout: each display format and super-sample count, read
			 * from the buffer or a promoted image */
			for (a = 0; a < 2; a++)
				for (s = 0; s < 5; s++)
					for (f = 0; f < 4; f++)
					{
						char module[32];
						memset(spec, 0, sizeof(spec));
						spec[0] = psms[f];
						spec[1] = mask;
						spec[2] = super_samples[s];
						sprintf(module, "sample_circuit[%u]", a);
						/* only the first has a no16 build: the second's one
						 * build runs everywhere, and reads a promoted image,
						 * so declares only the super-sample count (Granite
						 * passes a module only the constants it declares) */
						if (a)
							pgs_dxil_line(module, "", "f", "-", "6.0", spec, 0x4);
						else
							pgs_dxil_line(module, sx, "f", "-", sm, spec, 0x7);
					}
			/* the small passes: triangle setup at each rate with each texture
			 * array, CLUT writes, EXTWRITE */
			for (r = 0; r < 8; r++)
				for (a = 0; a < 5; a++)
				{
					memset(spec, 0, sizeof(spec));
					spec[0] = pgs_dxil_rates[r][0];
					spec[1] = pgs_dxil_rates[r][1];
					spec[2] = arrays[a][0];
					spec[3] = arrays[a][1];
					spec[4] = arrays[a][2];
					pgs_dxil_line("triangle_setup", sx, "c", "-", sm, spec, 0x1f);
				}
			memset(spec, 0, sizeof(spec));
			spec[0] = mask;
			pgs_dxil_line("clut_write", sx, "c", "-", sm, spec, 0x1);
			for (ss = 0; ss < 2; ss++)
			{
				spec[0] = mask;
				spec[1] = ss;
				pgs_dxil_line("extwrite", "", "c", "-", "6.0", spec, 0x3);
			}
		}

	/* what takes no VRAM size: the single-sample heuristic (a workgroup of
	 * 512: D3D12's limit is 1024), and the scanout's vertex shader, blit
	 * and weave */
	for (set = 0; set < 2; set++)
	{
		memset(spec, 0, sizeof(spec));
		spec[0] = 512;
		pgs_dxil_line("single_sample_heuristic", pgs_dxil_sets[set], "c", "-", pgs_dxil_sm[set], spec, 0x1);
	}
	memset(spec, 0, sizeof(spec));
	pgs_dxil_line("quad", "", "v", "-", "6.0", spec, 0);
	pgs_dxil_line("quad_position", "", "v", "-", "6.0", spec, 0);
	pgs_dxil_line("blit_circuit", "", "f", "-", "6.0", spec, 0);
	pgs_dxil_line("weave", "", "f", "-", "6.0", spec, 0);
	/* Ridge Racer V's mirror (patch_manager), and the D3D12 renderer's
	 * buffer fills and copies */
	pgs_dxil_line("rr5_mirror", "", "c", "-", "6.0", spec, 0);
	pgs_dxil_line("buffer_ops", "", "c", "-", "6.0", spec, 0);
	/* the temporal upscaler's motion pass (pgs_renderer_upscaler.c) */
	pgs_dxil_line("upscaler_motion_vert", "", "v", "-", "6.0", spec, 0);
	pgs_dxil_line("upscaler_depth_frag", "", "f", "-", "6.0", spec, 0);
	pgs_dxil_line("upscaler_motion_frag", "", "f", "-", "6.0", spec, 0);
	free(uber);
	return 0;
}
