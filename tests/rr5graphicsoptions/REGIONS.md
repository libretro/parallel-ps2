Force Texture LOD0 alone selects the existing four-times car-detail range
in every registered RR5 version. Graphics Enhancements is independent.
The display-list-space safety fallback remains native detail. This is a
range extension, not an unconditional highest-detail model at every distance.

The PAL car-only payload retains native disappearance distance and does
not port the Japan/US course-distance wrapper. Its selector is the same
native implementation, with the original seven five-float rows byte-equal
across the three ELF files. The new hook replaces the verified NOP in the
native table-selection path. The guarded selector's regional memory inputs:

| Version | Native selector hook | Native table | GP | Packet globals | Display record |
| --- | --- | --- | --- | --- | --- |
| Japan | 2271d4 | 2f4060 | 338f70 | 333640/333644 | 345900 |
| US | 22718c | 2f5460 | 33a670 | 334dd0/334dd4 | 347080 |
| PAL | 2271cc | 2f7470 | 342c70 | 33d5d0/33d5d4 | 34f880 |

PAL's native stores at 21e6c8/21e6cc and argument setup at 2207b4
independently bind the packet globals to gp-56a0/gp-569c. The display
record is also the existing verified PAL Display Enhancements record.
The C test executes the actual installed selector words against these
regional addresses for both fields, including either side of the 180000
free-space boundary and the equality case. All eight option combinations
are checked separately in all three regions.

Original executable SHA256:

- Japan: `4532fb27202f6259c37d1e0d9f9d02f59f9479da29f0ac7d95e04bf5b5d759fa`
- US: `fb5b4d3f6d74384cee9da4c8b954b40a0205da0a9ae7db9e68d670156f5e706f`
- PAL: `d0891738a1bd7626acdad190a8d2f79d2ea6b21a85d66220718b4eb83c449c54`
