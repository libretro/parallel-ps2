# Authored higher-resolution stage materials

Tekken Graphics Enhancements is a separate, disabled-by-default option. It
does not require Display Enhancements or Code Optimizations. This table covers
83 material locations across 15 stages, using higher-resolution images already
uploaded by the game. The work audits all 20 normal stages; it does not replace
every texture.
No character remaps are included in this stage patch.

## Additional one-axis and non-square alternatives

The expanded audit accepts authored alternatives that add detail along one
axis, as well as clamped non-square regions. It does not infer a better match
from area or a luminance correlation alone. Nine additional comparisons cover
14 material locations and 516 strips across Law (new), Lei, School (evening
and daytime), Nina (day and night), and Heihachi. Matching source pixels and
shared owning upload sets identify the additional material occurrences.

The N identifiers below belong to the expanded audit, separately from the
earlier numbered 41-comparison review.

| Review | Stage | Material IDs (USA audit) | Effective pixels | Palette |
| --- | --- | --- | --- | --- |
| N1 | Nina day/night | 54 -> 60 | 32x32 -> 128x32 | original CLUT |
| N3 | Lei | 174 -> 173 | 64x32 -> 128x32 | authored CLUT |
| N4 | Lei | 77 -> 71 | 32x32 -> 128x64 | original CLUT |
| N9 | School evening | 54/68 -> 65 | 64x128 -> 64x256 | original CLUT |
| N9 | School daytime | 18/59 -> 57 | 64x128 -> 64x256 | original CLUT |
| N15 | Law new | 77 -> 111 | 256x64 -> 512x64 | authored CLUT |
| N18 | Lei | 132 -> 133 | 64x32 -> 128x32 | original CLUT |
| N19 | Heihachi | 65 -> 81 | 86x240 -> 128x384 | original CLUT |
| N25 | Heihachi | 47 -> 48 | 64x256 -> 128x256 | original CLUT |
| N37 | Lei | 39/80 -> 184 | 64x64 -> 128x64 | original CLUT |

Original CLUTs cannot be substituted blindly: N3 and N15 have different index
semantics, and their original-CLUT previews visibly change the pattern or
shading. These two retain the authored palette. All nine retain source TCC,
TFX, alpha modulation, geometry, and repeat-versus-clamp behavior. No new
texture upload or retained image copy is needed; the draw already borrows
resident game texture storage.

N13 (Lei 145 -> 154) remains a research candidate. Its original CLUT restores
the brown color, but the higher 128-pixel region begins at x=64 and cannot
use a 128-pixel region repeat. A complete address comparison found no exact
aligned rebasing among 16,128 positive-buffer-width register mappings. This
does not rule out a geometry or atlas solution; clamping would change the
existing repeated surface and is not substituted.

## Previous enhanced-state representation

Adding new edits must not make a previously published enhanced background
unknown. Packed bit 60 marks words introduced after `previous_recipe_count`;
the fourth exact representation takes original values at those words and
previous enhanced values elsewhere. Original, current enhanced, and the older
Temple legacy representation remain independently recognized. New recipes
must not overlap a previous recipe's edits. The complete normalized background
fingerprint still authorizes every mutation, and OFF restores original fields.
No additional runtime array, allocation, or decompression copy is introduced.

The independent synthetic migration fixture fails against the old header.
Actual-asset checks compare the complete pre-change enhanced images against
the new runtime for upgrade and OFF restoration, including relocation wrap.

Each remap moves TEX0, CLAMP and normalized UVs together. Wrapping stays
wrapping rather than becoming clamping; non-power-of-two clamped regions are
supported. Pixel coordinates account for both source and destination texture
addressing extents. TCC and the original texture function remain unchanged
except for the explicitly reviewed tint cases below. There are no additional
texture uploads, draw calls, guest executable hooks, allocations, locks,
pipeline creation or retained guest pointers.

## Original-color corrections

- Review #31 uses the original CLUT with the authored higher-resolution image.
- #17 uses an existing resident gray palette. Its source/target are different
  index formats, so blindly copying the old CLUT would not work.
- #3 scales existing vertex RGB, preserving its original modulation and alpha.
- #18/#20/#22 retain the brown/green/orange colors through per-draw RGB tinting.
- #29 uses the resident higher-resolution yellow light rather than the red
  candidate, with a matching tint; this also applies to its night-stage copy.

The tint recipes quantize factors to the GS's 1/128 color units. A decal-to-
modulate change is permitted only for an unlit source with neutral RGB and
unity alpha (all four components 128), checked across every source color
UNPACK. Alpha bytes are preserved. Existing modulated colors are scaled rather
than replaced. Every revised comparison was explicitly reviewed and approved.

## Held candidates

Review #4 (Law's repeated ornamental trim) remains original: its higher image
occupies an atlas region beginning at x=416, which is not aligned for a 64-pixel
region repeat. Clamping it would break the original repeated pattern. It needs
geometry or atlas handling first. Reviews #9/#10 retain their original material
because a satisfactory color/appearance correction has not been verified.

## Source pairs

USA v2.00 geometry archives are 189 + stage*7, part 4; texture archives are
188 + stage*7. Early Japan uses archive numbers three lower. Effective artwork
rectangles below are distinct from the TEX0 TW/TH addressing extents.

| Stage | Original TEX0 | Authored higher TEX0 | Effective pixels | Correction |
| --- | --- | --- | --- | --- |
| Paul | `0x2001702699408260` | `0x200170069d408020` | 64x32 -> 128x64 | authored palette |
| Paul | `0x20016b469d408260` | `0x20016e869d408160` | 32x32 -> 64x64 | authored palette |
| Paul | `0x200168669d408280` | `0x20016e869d408160` | 32x32 -> 64x64 | authored palette |
| Law (new) | `0x2001f2e695408840` | `0x2001eb6699420380` | 32x32 -> 64x64 | authored palette |
| Law (new) | `0x2001eb26a5420400` | `0x2001eb46a5420300` | 64x32 -> 128x64 | authored palette |
| Law (new) | `0x2001f52d99420580` | `0x2001f8cddd308900` | 64x64 -> 128x128 | authored palette |
| Law (new) | `0x2001f286a5420500` | `0x2001ee66a5420500` | 16x32 -> 32x64 | authored palette |
| Law (new) | `0x2001f6e695408820` | `0x2001eb6699420380` | 32x32 -> 64x64 | RGB [189, 97, 80] |
| Law (new) | `0x2001f7069d408860` | `0x2001f146a5420480` | 32x32 -> 64x64 | authored palette |
| Law (new) | `0x2001f70695408860` | `0x2001f146a5420480` | 32x32 -> 64x64 | authored palette |
| Law (new) | `0x2001f4e6a5420500` | `0x2001ef86a5420480` | 64x16 -> 128x32 | authored palette |
| Law (new) | `0x2001ef66a5420380` | `0x2001ed06a5420280` | 64x64 -> 128x128 | authored palette |
| Law (new) | `0x2001ebe699420400` | `0x2001f506a5420200` | 64x64 -> 128x128 | authored palette |
| Yoshimitsu (light snow) | `0x20020d6695408440` | `0x20020d469d408420` | 32x16 -> 128x64 | authored palette |
| Ling | `0x20016dc555408280` | `0x20016a2599408040` | 32x32 -> 64x64 | authored palette |
| Ling | `0x200168069d4081c0` | `0x20016cc69d4081a0` | 16x16 -> 32x32 | authored palette |
| Ling | `0x20016dc55d408280` | `0x20016a2599408040` | 32x32 -> 64x64 | authored palette |
| Hwoarang / Temple | `0x20012aa69d408180` | `0x20012ae69d4080c0` | 16x32 -> 32x64 | authored palette |
| Hwoarang / Temple | `0x20012f26a53208a0` | `0x200124669d4080c0` | 64x64 -> 96x96 | authored palette |
| Hwoarang / Temple | `0x200125469d408180` | `0x200127269d408160` | 32x16 -> 64x32 | authored palette |
| Hwoarang / Temple | `0x200124269d408120` | `0x20012da6994080a0` | 32x32 -> 64x64 | authored palette |
| Hwoarang / Temple | `0x200124469d408120` | `0x20012a66994080c0` | 32x32 -> 64x64 | authored palette |
| Lei | `0x2001e8a69d408500` | `0x2001f7c69d408460` | 32x32 -> 64x64 | authored palette |
| Lei | `0x2001fa26a5420ec0` | `0x2001f5cea1410300` | 32x64 -> 64x128 | authored palette |
| Lei | `0x2001f7269d408440` | `0x2001f526a1410140` | 64x64 -> 128x128 | authored palette |
| Lei | `0x2002068695310880` | `0x2001f026a14100c0` | 32x32 -> 128x128 | resident gray CLUT |
| Lei | `0x20020686a1310880` | `0x2001f026a14100c0` | 32x32 -> 128x128 | resident gray CLUT |
| Lei | `0x2001f1ae9d408540` | `0x20020286a1310b00` | 32x32 -> 128x128 | RGB [94, 69, 47] |
| Lei | `0x2001e8a695408500` | `0x2001f7c69d408460` | 32x32 -> 64x64 | authored palette |
| Lei | `0x2001ef66a5420ec0` | `0x20020286a1310b00` | 32x32 -> 128x128 | RGB [55, 92, 66] |
| Lei | `0x2001ee0ea5420ec0` | `0x2001edcea5420e40` | 32x32 -> 57x57 | authored palette |
| Lei | `0x2001ef46a5420ec0` | `0x20020286a1310b00` | 32x32 -> 128x128 | RGB [185, 109, 44] |
| Lei | `0x2001eb66a5420ec0` | `0x20020286a1310b00` | 32x32 -> 128x128 | authored palette |
| Ogre | `0x2000ef66a54205c0` | `0x2000e846a54205c0` | 16x128 -> 32x256 | authored palette |
| School (evening) | `0x20019686a53205e0` | `0x20019706a5320360` | 32x32 -> 64x64 | authored palette |
| Nina (day) | `0x2001c0a6a5420500` | `0x2001c0c69d4081a0` | 32x128 -> 64x256 | authored palette |
| Nina (day) | `0x2001c686a5420500` | `0x2001c9869d4080a0` | 32x16 -> 64x32 | authored palette |
| Nina (day) | `0x2001c3e6a5420500` | `0x2001c9869d4080a0` | 32x16 -> 64x32 | authored palette |
| Nina (day) | `0x2001c4269d4080c0` | `0x2001c9869d4080a0` | 32x16 -> 64x32 | authored palette |
| Nina (day) | `0x2001c4251d4080c0` | `0x2001c9869d4080a0` | 32x16 -> 64x32 | authored palette |
| Nina (day) | `0x2001c18e9d408040` | `0x2001cc0ea1310240` | 64x64 -> 128x128 | authored palette |
| Nina (day) | `0x2001cc8ea1310340` | `0x2001cc0ea1310240` | 32x32 -> 128x128 | RGB [57, 44, 2] |
| Nina (day) | `0x2001c3269d408060` | `0x2001c5a69d4080a0` | 64x16 -> 128x32 | authored palette |
| Nina (day) | `0x2001c1ce9d4080c0` | `0x2001c2869d408080` | 32x16 -> 128x64 | original CLUT |
| King | `0x200198855d408100` | `0x200198c5994080c0` | 32x32 -> 64x64 | authored palette |
| King | `0x2001a2869d308180` | `0x2001a0069d3081e0` | 32x32 -> 64x64 | authored palette |
| King | `0x20019905994080a0` | `0x20019a65dd408000` | 64x64 -> 128x128 | authored palette |
| Heihachi | `0x200213859d408500` | `0x20020e65dd4084a0` | 16x64 -> 32x128 | authored palette |
| Heihachi | `0x20020ea59d4084c0` | `0x20021046a1410340` | 32x64 -> 64x128 | authored palette |
| Heihachi | `0x2002132699408420` | `0x20020e869d4101c0` | 64x64 -> 128x128 | authored palette |
| Heihachi | `0x200213a561410300` | `0x20021205a1410100` | 128x32 -> 256x64 | authored palette |
| Heihachi | `0x200214ed55308640` | `0x2002156599308600` | 32x32 -> 64x64 | authored palette |
| Law (old) | `0x20016fc69d4081c0` | `0x200169a69d4081e0` | 32x32 -> 64x64 | authored palette |
| Law (old) | `0x20016fc6954081c0` | `0x200169a69d4081e0` | 32x32 -> 64x64 | authored palette |
| Law (old) | `0x20016dc69d408080` | `0x20016b669d4081a0` | 64x16 -> 128x32 | authored palette |
| Law (old) | `0x200167e69d408180` | `0x200170869d3083a0` | 64x64 -> 128x128 | authored palette |
| Nina (night) | `0x2001c0e6a1410200` | `0x2001c766a1410180` | 64x64 -> 128x128 | authored palette |
| Nina (night) | `0x2001c0c6a1410200` | `0x2001c9a6a1410300` | 32x16 -> 64x32 | authored palette |
| Nina (night) | `0x2001c706a1410200` | `0x2001c9a6a1410300` | 32x16 -> 64x32 | authored palette |
| Nina (night) | `0x2001c746a1410200` | `0x2001c9a6a1410300` | 32x16 -> 64x32 | authored palette |
| Nina (night) | `0x2001c74521410200` | `0x2001c9a6a1410300` | 32x16 -> 64x32 | authored palette |
| Nina (night) | `0x2001c02ea14100c0` | `0x2001ccaea13103c0` | 64x64 -> 128x128 | authored palette |
| Nina (night) | `0x2001cd2ea13104c0` | `0x2001ccaea13103c0` | 32x32 -> 128x128 | RGB [57, 44, 2] |
| Nina (night) | `0x2001c606a1410300` | `0x2001c886a1410280` | 64x16 -> 128x32 | authored palette |
| Nina (night) | `0x2001c96ea1410300` | `0x2001c446a1410200` | 32x16 -> 128x64 | original CLUT |
| Nina (night) | `0x2001c3e6a1410180` | `0x2001c406a1410280` | 32x128 -> 64x256 | authored palette |
| Yoshimitsu (heavy snow) | `0x2001c56695408440` | `0x2001c5a69d408420` | 32x16 -> 128x64 | authored palette |

## Ownership and regional evidence

Each supported executable retains its exact three-word background getter
guard. Its independently mapped u16 stage ID selects the descriptor. Before
a mutation, the complete asset must match its normalized 64-bit FNV fingerprint
and a complete original, current or legacy edit representation. All material
TEX0 words remain in the fingerprint, with the common 14-bit GS relocation
removed from TBP and CBP independently. Original edit words are reconstructed
for hashing. Only the known native MSCAL 0/0x50 conversion and RO01/RO02 cache
header tags are normalized. Mixed/unknown images cannot authorize writes.
Already-correct recognized edit sets need no full-image rehash or writes.

The background and each selected material's owning texture upload set were
compared across eight regional sources. All selections match except both
Yoshimitsu sky stages in Japan 1.20/2.00/3.00: those use distinct background
layouts and banks. Two additional exact-fingerprint descriptors now cover those
layouts. All three Japanese releases share each corresponding background and
texture pack byte-for-byte, and their low/high image pixels exactly match the
approved USA artwork. The stage selector tries the alternative descriptor only
after the other exact representation declines; unknown layouts still fail closed. Other regional pack
differences belong to unrelated resources, not the selected owning upload set.
Regional first-sector decryption was independently validated through a unique
pack header, complete bounds and the existing LCG, rather than assuming the
USA initial key applies to another release.

## Compact generated representation

Exact edit records use 64-bit packed entries with a shared dictionary
of original/detailed/legacy words. Each entry contains a 19-bit word
offset, two-bit relocation kind and three 13-bit value indices. All
TEX0/MSCAL offsets are stored as checked 16-bit deltas in four-byte units.
The runtime reconstructs integer words exactly; it does not recalculate UVs
with floating point or allocate a decompression buffer.

At the 14-layout baseline, this reduced the generated header from 2,013,923
to 928,848 bytes, and compiled edits/value/offset arrays from 802,920 to
357,300 bytes, excluding the small descriptors. The two Japanese layouts
use the same compact representation. The generated
header contains remap metadata, not texture pixel images. Complete known
representation checks, hash ownership, restoration and legacy migration remain
unchanged. Dictionary decoding adds a few integer operations and table reads;
this is a storage optimization, not a claim of faster execution.

## Reproducibility

The generated header is included, so building the core needs no disc or Python.
To reproduce it with Python 3.10+ and owned USA v2.00 and Japan v1.20 BIN/ISO images:

```
python3 tools/ttt_texture_detail.py --disc /path/to/usa-v2.bin --japan-disc /path/to/japan-v1.20.bin --check
```

Omit `--check` to regenerate the header. The tool memory-maps the image and
validates the exact executable, source geometry and texture-pack SHA-256 values
before emitting anything. The Japanese source has its own verified executable, 12-byte archive table and
uniquely validated first-sector decryption. Wrong regions/versions are rejected.
The small recipe file specifies the curated material
pairs, rectangles, palettes and integer tint values; the runtime template keeps
the ownership implementation readable. UV/color edits and legacy compatibility
are re-derived from the disc, not copied from the generated word table.

## Validation

- Actual USA v2.00 Practice Mode selection of all 14 affected stages.
- 56 combined-core GSdx Vulkan/paraLLEl-GS ON/OFF runs: each complete loaded
  background matches its generated expected image byte-for-byte, accounting
  only for GS relocation and existing native resource-cache state.
- 268 original/higher texture samples match live VRAM exactly on both backends.
- Three color-sensitive stages: 300-frame controlled playback on each backend,
  then fresh-session restoration of the enhanced savestate with graphics OFF.
  All six playback and six restoration runs preserve the exact expected asset.
- Actual source-asset harness: 384 layout/profile/relocation cases, including
  14-bit wrap, exact enable/restore and legacy/native-cache composition.
- Repository synthetic fixture: 4,608 single-word corruption checks across
  original/current/legacy states; idempotence, whole-image ownership and bounds.
- Native C89 ASan/UBSan, ARM64/QEMU, native Windows/MinGW, Apple/C++98;
  full Make/CMake, common patch suites and MinGW/Apple translation-unit shapes.
- Portable disc-to-header regeneration produces identical numeric data,
  descriptors and runtime code; the complete generated header matches byte-for-byte.

Live renderer captures above are USA v2.00. Regional source equivalence and the
eight guarded profiles are separately checked; this is not a claim that every
regional disc was played through every stage. No installed core is replaced by
the validation tools.

This selects authored higher-resolution alternatives. It is not evidence of
a newly discovered background mip/LOD selector. Force Texture LOD0's existing
ground behavior is independent. Character candidates remain a separate audit.

## Original Temple compatibility

The previously delivered two 32x32 railing variants have a complete legacy
representation. Imported old states migrate to the newly reviewed higher
variant; disabling restores all original fields, including old remap fields.
The old 576-word representation and its original addressing extents are
reconstructed by two legacy recipes. Texture 87 from the old Temple contact
sheet remains a separate 256x256 statue atlas, not an upgrade for unrelated art.

## Japanese snow-stage variants

| Stage | Original TEX0 | Higher TEX0 | Effective pixels |
| --- | --- | --- | --- |
| Light snow | `0x200211c695408460` | `0x200211a69d408420` | 32x16 -> 128x64 |
| Heavy snow | `0x2001ca0695408460` | `0x2001c9e69d408420` | 32x16 -> 128x64 |

These add regional layouts for existing approved pairs, not different artwork
or new texture uploads. The previous USA/common layouts remain in the table
for their original versions and savestates.

Validation of the additional Japanese layouts includes actual Practice Mode
stage selection for both snow stages on all three releases; 24 GSdx Vulkan /
paraLLEl-GS ON/OFF runs with complete background equality; six enhanced-state
imports with Graphics disabled that restore the entire original background;
and 24 live resident RGBA samples matching the decoded source images exactly.
All 30,414 existing common-layout edits still decode to the same words.

## Validation of the additional remaps

- 112 fresh candidate-location checks across all eight owned release profiles:
  exact source backgrounds and owning texture upload sets.
- 28 GSdx Vulkan / paraLLEl-GS ON/OFF runs across all seven affected stages;
  each complete resident background equals its independently generated image.
- 56 complete resident RGBA regions equal the original or selected source,
  including original-CLUT variants, on both renderers.
- 14 enhanced-savestate imports with Graphics OFF restore original backgrounds;
  four 300-frame playback runs retain exact expected geometry/material data.
- 408 actual layout/profile/relocation ASan/UBSan cases and 6,144 synthetic
  single-word faults; previous enhanced, legacy and native-cache composition.
- Full CMake core, 20 relevant patch suites, native Windows and ARM64/QEMU,
  Apple/C++98 material fixtures, and MinGW/Apple main/Patch Manager shapes.
- Exact disc-to-header regeneration and clean mailbox application checks.

Live captures are USA v2.00; regional source equivalence and synthetic profile
coverage are separate evidence. Playback checks validate retained asset data,
not every camera angle, nor performance while other jobs are running.

## Approved Ling roof trim and stair-light caps

Historical review #9 and #10 are approved in their revised forms. They add
two locations in Ling's stage; their review numbers are unrelated to N9.

| Review | Original -> resident source | Effective pixels | Color and texture state |
| --- | --- | --- | --- |
| #9 roof trim | 48 -> 151 | 16x16 -> 64x64 | reviewed resident CLUT and tint; original TFX |
| #10 stair-light caps | 101 -> 49 | 16x16 -> 32x24 sampled | original TEX0, CLUT, TFX and vertex colors |

For #10 the resident source is 32x32. The approved UV rectangle is
[93,3,131,27], clamped to physical [96,0,128,32]; its edge extension and
vertical crop retain the original artwork proportions. The generator permits
a UV rectangle distinct from physical CLAMP only on clamped axes. A changed
repeat period is rejected. Recipes without this property regenerate exactly.

The discarded 64x64 #10 proposal changed DECAL to MODULATE and darkened the
caps in both renderers: source VIF colors did not describe the post-VU colors.
The approved 32x32 revision retains DECAL and the complete original TEX0.
Source pixel comparisons alone cannot validate a texture-function change;
actual in-game lighting and emitted material behavior must also be reviewed.

Both locations match the owning background and upload sets in all eight
supported release profiles. USA v2.00 roof and lamp views were compared on
GSdx Vulkan and paraLLEl-GS. Earlier enhanced states, OFF restoration, full
background validation and corruption rejection continue through the existing
packed representation; no renderer path or runtime template changes are needed.
The draws continue to borrow resident assets, with no new pixel copies,
uploads, allocations or locks. No frame-time claims are made.

Validation of these two additions: 21 patch suites; a synthetic clamped-UV
regression that fails with the previous generator; 408 actual asset/profile/
relocation cases and 6,144 synthetic corruption cases under ASan/UBSan;
exact USA/Japan header regeneration; full CMake core; MinGW/Apple consuming
units and Windows/ARM64-QEMU/Apple/C++98 fixtures. All 39,280 existing edit
records and 34 offset arrays remain exact; 100 records are added.
Sixteen final USA renderer runs cover two camera views on both backends,
ON/OFF, four enhanced-state OFF restores and four 300-frame playback cases.
The final ON images match the approved research build byte-for-byte.
