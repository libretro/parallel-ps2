# Streaming archive LZSS copy

Code Optimizations is independent of the display and texture options and
disabled by default. It changes seven words in the streaming archive
decoder, retaining byte-wise forward copies for overlapping matches.
The loop costs 5n+2 guest instructions instead of 7n for a match of n
bytes: equal for one byte and cheaper for longer matches. No host decoder,
pixel copy, retained guest pointer, allocation or new storage is added.

The 31-word surrounding instruction group is checked before any write.
Only a complete original or optimized representation permits enabling or
restoration. An imported state stopped in the decoder, including its
interrupt return PC, defers conversion until execution leaves the routine.
Changed words use the existing EE writer and invalidate translated code.

| Build | CRC | Guard address | Source executable SHA-256 |
| --- | --- | --- | --- |
| SLPS-20001 | 4F9C7FCF | 00221FD4 | 4532fb27202f6259c37d1e0d9f9d02f59f9479da29f0ac7d95e04bf5b5d759fa |
| SLUS-20002 | 06AD9CA0 | 00221F8C | fb5b4d3f6d74384cee9da4c8b954b40a0205da0a9ae7db9e68d670156f5e706f |
| SCES-50000 | 5BBC2F40 | 00221FCC | d0891738a1bd7626acdad190a8d2f79d2ea6b21a85d66220718b4eb83c449c54 |

All three source executables independently match the guarded instructions,
including their distinct reset-call targets. The called decoder accepts
partial input and resumes from its own globals; those boundaries and the
other decoding routines are unchanged.

`tests/rr5lz` executes the actual original and optimized MIPS words with
branch delay slots in 11,799 cases. It covers overlapping and disjoint
distances, lengths 1..512 and 32768, memory canaries, pointer advancement,
instruction counts, all three regional guards, exact restoration, corrupt
and mixed instruction groups, and suspended decoder deferral.

The Japanese supplied course-preview state was replayed through course
loading to the race for 1,800 frames on paraLLEl-GS. The reference and
integrated option produced a byte-identical captured final image. This
is a reproduction check, not a measured whole-game speed claim or a
claim of live regional coverage beyond Japan.
