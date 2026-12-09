# Tekken Tag Tournament: Code Optimizations

The former Renderer Optimizations option is now **Code Optimizations**.
The persisted key `pcsx2_patch_ttt_renderer_optimizations`, enabled/disabled
values, default and rendering work remain compatible. Restart content.
Only SLUS-20001 / executable CRC 67454C1E is supported.

## Boot-image LZSS

The decoder at 0x00364448 consumes LSB-first flag groups terminated by
their highest set bit; a zero flag ends the stream. Back-references are
big-endian 16-bit words: 11-bit distance (zero means 2048) and 5-bit length
(zero means 32). Copies proceed forwards byte by byte, including overlap.
Its verified caller at 0x00366A44 uses executable data at 0x00416E50,
not TEKKEN.BIN. The decoded 6608-byte image has SHA256
`e81f0a8d841f48a52670220ca7ea883bb009bb03211edea71b9036e00c609579`.

Seven in-place instruction edits replace a per-byte index/comparison with
an end pointer and use the branch delay slot for the store. The copy loop
executes five instructions per byte instead of eight. No extra storage,
host interception, allocation, wider memory access or asset cache is added.
Off restores every changed word. Source/destination advancement, writes,
returned length and callee-saved registers are preserved; temporary
caller-clobbered register values may differ. The copy itself remains
necessary to reconstruct the output, particularly self-repeating matches.

The full embedded stream executes 51,556 guest instructions instead of
68,797 (25.06% fewer), with identical output and write-address set.
This is a small boot-only optimization, not a measured match-load or FPS gain.
`tests/tttlz` executes the shipped loop with delay slots against a reference
for all 65,536 legal distance/length pairs and checks metadata and undo.
A real software-renderer controller route through a match also matched
baseline video/audio hashes. The observed route called this decoder once.

## Packed archive contents: separate investigation

The absence of decompression in the outer TEKKEN.BIN loader does not imply
that its leaf assets are uncompressed. Motion_DecodeFrame at 0x00363D00
reconstructs signed 16-bit poses from a combined delta/run-length bitstream.
It was called 4,105 times on the same live route. This is a separate codec,
not two independent archive decompression passes. No animation codec or
geometry quantization patch is included here. A replacement must preserve
exact wrap/sign/bitstream behavior because poses feed joints and collision.

The local executable/disassembly and live traces were primary evidence.
The TekkenTagDecomp project was used to navigate symbols and formats;
no implementation from that project was incorporated into the patch.
