# Japan 3.00 Display Enhancements

The SLPS-20015 executable (CRC 06979F19) needs a distinct field-coordinate
port. Stock output is 640 by 224 per field. Progressive output uses the
original scene with corrected projection and converts submitted GS field Y
coordinates by newY = 2 * oldY - 0x8000. VESA is 640 by 480; Cable is
720 by 480. The Cable X converter preserves the original 9/8 scaling.

The guarded UI helper at F7800 handles XYZ and SCISSOR separately; ALPHA
register writes must remain unchanged. The mode flags at FDE88 select Cable
X conversion, MAX depth precision and Japanese field-Y conversion. Full-screen
black/white fade quads use the corrected field bounds. The title menu retains
its original clip constants: their progressive transform already preserves
the partially hidden text and the 16-pixel presentation border. Copying US
title constants would be incorrect for this build.

MAX FX uses 512-square shadows for VESA and 448-square shadows for Cable.
Cable's larger framebuffer leaves less room in the 8 MB GS layout. The UI
resource table and shadow sampler relocate together: the VESA shadow occupies
pages 150 through 213, and Cable pages 180 through 228. The UI resources move
beyond those allocations. No host render pass or texture upload is added.
The original replay guard is retained; the US guard black-screened this build.

Japanese select-body, crowd template/live-owner and movie resume profiles are
handled explicitly. Strict state import validates the mode and immutable code
before repairing supported mutable fields. Old experimental field-helper
states are rejected; there is no production diagnostic bypass.

The generator independently assembles the R5900 UI helper and verifies six
word arrays against 231 original retail guards, including the complete UI
resource-layout table and unchanged title clip instructions. Guest tests
execute field-Y/scissor behavior and ensure unrelated A+D registers are not
changed. Native, sanitizer, MinGW/Wine and ARM64/QEMU checks cover this helper.
Live validation includes cold title/movie/combat paths, School Evening floor,
Cable/VESA shadow layouts, title clipping and strict resume. The separate
JP3 FPS fix retains live floor transforms on interpolated frames instead of
restoring the invalid pre-logic floor snapshot. Full-game coverage and physical
GPU performance are not claimed.
