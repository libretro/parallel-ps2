# Ground resource LOD and Force Texture LOD0

The game selects ground resource levels 1..5 using the average positive
projected W of each ground cell. Stage descriptor offsets 0x30..0x3c hold
thresholds. This is separate from the GS TEX1 mipmap chain.

Force Texture LOD0 retains the original average-depth output and replaces
only the level decision with return 1, the near/highest-detail resources.
It is independent of Display Enhancements, FPS Unlock and Code Optimizations.
Disabling the option restores the exact original pair. Complete routine
fingerprints and exact retail CRCs guard both directions, including savestates.
An unknown or partially modified routine is left unchanged.

Verified selectors: US1/US2, PAL1/PAL2 and Japan3 at 0x340408;
Japan1.20/2.00 at 0x400410; Korea at 0x340518 (different compiler layout).
No guest cave, heap storage, allocation, lock or copied pixel buffer is added.
The existing EE patch writer invalidates translated code for changed words.

PAL2 supplied-state A/B on GSdx Vulkan and paraLLEl-GS: stock selects
levels1/2/3 (10/7/20 cells); forced selects level1 for all37 cells. The
image difference is confined to the ground. Runtime toggles restore the
stock selection and enable the forced selection in both directions.

Background is a separate investigation. In the PAL2 School scene, omitting
0x341f68 removes the buildings and backdrop but retains ground and crowd.
That draw retrieves a fixed mesh from 0x87d4f0 via 0x3681d8; it does not call
the ground selector. No distance-driven alternative mesh selection was found
in this background path. This is not a claim about all individual stage
objects, crowds, or every stage/revision. No background patch is included.
