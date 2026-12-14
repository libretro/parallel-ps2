An enlarged affine screen-copy grid must retain its shared edges. Snapping
each sprite to a native pixel independently changes the texture phase at
the grid boundaries, leaving rectangular bands in motion-blurred scenes.

`build.sh` checks the actual C89 predicate with the 20 by 14, 32 by 16-pixel
copy grid observed in Ridge Racer V's introduction. It covers native and
progressive dimensions, both source offsets, and corruption of every
vertex's position, UV, color, depth, fog and index. Incomplete grids and
single rows are refused. The predicate is read-only and needs no staging
buffer. The renderer retains the original draws and their ordering.

Reproduction: Ridge Racer V (Japan), user state200, compressed-state SHA256
`02cfc8bc145be4a3a8d25df40ec1dee2cd4a25c429de9e81e774b2d20ee0b315`.
GSdx Vulkan, 8x internal resolution, Display Enhancements AUTO (MAX),
Progressive (Cable), Force Texture LOD0 ON, Graphics Enhancements OFF,
Merge Sprite OFF. Capture after loading the state and advancing three
frames. Inspect the rooftop and white building for horizontal and vertical
tile boundaries. Keep the motion-blur pass enabled during comparison.

The saved game state and game files are not included.
