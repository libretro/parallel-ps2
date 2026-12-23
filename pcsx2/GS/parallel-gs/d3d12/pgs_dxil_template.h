/* paraLLEl-GS on D3D12: shading variants the DXIL bank has not got, made
 * from the dynamic ubershader's templates (gs/shaders/
 * pgs_dxil_templates.inc): the variant words written over the module's
 * constants and the module signed again, as Vulkan's specialisation
 * constants do. MSVC C89. */
#ifndef PGS_DXIL_TEMPLATE_H_
#define PGS_DXIL_TEMPLATE_H_

#include <stddef.h>
#include <stdint.h>

/* The templates, decoded; NULL: they do not decode. free() them. */
uint8_t *pgs_dxil_templates_open(void);

/* The module for one variant: @values are FB_FMT, ZB_FMT, the variant
 * flags, FEEDBACK_PSM and FEEDBACK_CPSM. @no16, @wave (enum pgs_dxil_wave),
 * the sampling rate and the VRAM mask pick the template. A malloc'd module
 * of *@size bytes; NULL: no such template, or no memory. Any thread. */
uint8_t *pgs_dxil_template_build(const uint8_t *templates, unsigned no16, unsigned wave,
	uint32_t x_log2, uint32_t y_log2, uint32_t vram_mask, const uint32_t values[5], size_t *size);

/* A DXIL container's digest (its bytes 4 to 19), computed into @digest:
 * what D3D12 checks a module by. */
void pgs_dxil_digest(const uint8_t *module, size_t size, uint8_t digest[16]);

/* The @index'th template as it is (its words unwritten) and its size; NULL
 * past the last. For the tests. */
const uint8_t *pgs_dxil_template_at(const uint8_t *templates, unsigned index, size_t *size);

#endif
