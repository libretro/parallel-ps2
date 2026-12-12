# Early Japanese Code Optimizations

Supported exact builds: SLPS-20015, Japan 1.20 (40DA9BB8) and 2.00 (844B58EE). The option optimizes the LZSS byte-copy loop only. FPS Unlock, native VU1 and stage batching remain unsupported for these revisions. A separate native VU1 capability whitelist retains the six previously verified revisions.

Eight words per build replace a counter loop with an end-pointer loop. Valid encoded lengths are 1..32 (zero encoding expands to 32); distance is 0..2047. Forward overlapping copies retain the original behavior. The loop costs 5n+5 guest instructions versus 7n+3, equal for one byte and cheaper for longer matches. This is a guest work-count result, not a whole-game performance claim.

The generator checks both full ELF SHA identities and all sixteen original restoration words. Patch Manager restores the original words when disabled and during compatible state import. The exact MIPS delay-slot interpreter checks 262,144 original/optimized cases across both revisions, states, distances and lengths, including canaries and pointer advances.
