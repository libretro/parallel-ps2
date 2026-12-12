# Authored higher-detail stage materials

Enabled Tekken Graphics Enhancements profiles remap Temple's 48
32x32 railing-ornament strips to the existing 64x64 ornament. TEX0, CLAMP and
the stored normalized UV coordinates move together. No new texture upload,
replacement artwork, guest executable hook, allocation or retained RAM pointer
is needed. The 64x64 variant uses its own authored palette/shading.

The feature is deliberately limited to this verified pair. Texture 87 in the
research contact sheet is a separate 256x256 statue atlas, not a higher-resolution
version of the urn, wall or railing artwork.

## Source evidence

USA v2.00 archive 217, geometry part 4, is 1,201,200 bytes. Its SHA-256 is
`b01732e6ac0ff1cfea7f9fe362b340b4f298cb7e46a9612d34ffd55cfce43e2e`.
The corresponding texture archive is 216. Early Japanese builds use files
214/213 instead. All eight builds' geometry/texture payloads after their
region-dependent first scrambled sector match the USA files exactly; the
background part and relevant texture bank lie entirely beyond that sector.

The low-detail material TEX0 values are `200124269d408120` and
`200124469d408120`, with CLAMP rectangles [0,32..32,64] and [0,64..32,96].
The existing high-detail material is `20012a669d4080c0`, rectangle [0,0..64,64].
All use 128x1024 addressing extents; those extents are not their effective
artwork resolution. UV remapping is S'=2*S and T'=2*(T-old_y/1024).

3569 material records were checked against the loaded background. Their CLAMP
regions match the disc; TEX0 differs only by the common GS relocation. Three
decoded source samples match the runtime RGB pixels exactly. The captured GS
TEX1 values are 0x61/0x1: MXL=0 and K=0, without hardware mipmapping or bias.
Thus this change selects an authored alternative; it does not disable a newly
discovered distance-based background LOD selector.

## Ownership and restoration

Eight CRC-specific, independently extracted three-word mesh getters identify
the current asset pointer. The complete 576-word edit set must be entirely
original or entirely enhanced; mixed/unknown sets decline. GS relocation is
derived separately for each representation and applied modulo the 14-bit
texture/palette fields.

Before a mutation, a normalized FNV-1a word fingerprint covers the whole asset.
The 3569 loader-relocated TEX0 pairs and owned edit words are zeroed for that
fingerprint; all owned values are checked separately. Stock MSCAL 0 words are
expected at their loaded program-0x50 value. The normalized fingerprint is
`e6ed91cad12d9024`. Any other source/layout declines without writes. The next
stage can reuse the same RAM address without inheriting a cached decision.
Already-correct states require no hash scan or writes.

The frontend invokes the remap only while EE/GS work is quiescent, through its
existing guarded patch callback and RAM unprotect/invalidation writer. It also
calls the function with the enhancement disabled, which restores exact original
TEX0/CLAMP/UV words. Existing display-mode savestate compatibility rules remain:
this feature does not permit loading a progressive-owned state with Display OFF.

## Validation scope

USA slot 109 supplies the actual Temple runtime proof on GSdx Vulkan and
paraLLEl-GS. The full loaded asset restores and re-enables byte-for-byte through
the public API. The synthetic C89 unit fixture exercises all eight getter
identities, five GS relocation bases including wraparound, idempotence, every
owned word on enable/restore, whole-asset corruption and bounds rejection.
It contains no retail asset bytes. Native sanitizer, ARM64/QEMU, Windows and
MinGW/Apple build checks cover the host implementation. Regional source identity
is established independently; it is not a claim of eight live Temple captures.

## Independent Graphics Enhancements option

`pcsx2_patch_ttt_graphics` is a dedicated per-game disabled/enabled option,
default disabled, visible for all eight exact texture-detail CRC profiles.
It owns material remaps independently from Display Enhancements and Code
Optimizations, including original interlaced output. Restart content after
changing it. Existing display-mode state compatibility still applies; material
ownership itself supports exact restoration from an enhanced state when the
graphics setting is disabled.
