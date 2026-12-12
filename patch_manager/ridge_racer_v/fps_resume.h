/* SPDX-License-Identifier: GPL-3.0+ */
/* Countdown draw is separate from the simulation tick. Its native sound
 * latch advances once per number, so repeated pictures do not repeat sound.
 * Upgrade imported enhanced states while the EE is parked, before any old
 * branch can be compiled. Unknown cave contents are never overwritten. */
int lrps2_patch_manager_rr5_fps_resume(uint32_t crc, unsigned fps,
 const unsigned char* ram, size_t size,
 void (*write_word)(uint32_t, uint32_t))
{
 static const uint32_t words[8] = {
  0x3c010010u, 0x8c23e57cu, 0u, 0u,
  0u, 0u, 0x03e00008u, 0u
 };
 uint32_t jump, current;
 unsigned i;
 if (crc == 0x4f9c7fcfu && (fps == 90 || fps == 120)) jump=0x08085a42u;
 else if (crc == 0x06ad9ca0u && (fps == 90 || fps == 120)) jump=0x08085a40u;
 else if (crc == 0x5bbc2f40u && fps == 60) jump=0x08085a50u;
 else return 1;
 if (!ram || !write_word || size < 0xfe40cu) return 0;
 /* A stock state has no installed scheduler yet. The normal boot list
  * will install the current code; there is no old compiled gate to upgrade. */
 memcpy(&current,ram+0xfe3ecu,4);
 if (!current) return 1;
 for (i=0;i<8;i++)
 {
  memcpy(&current,ram+0xfe3ecu+4u*i,4);
  if (i==2) { if (current!=0 && current!=0x10600003u) return 0; }
  else if (current!=(i==4 ? jump : words[i])) return 0;
 }
 memcpy(&current,ram+0xfe3f4u,4);
 if (current) write_word(0xfe3f4u,0);
 return 1;
}
