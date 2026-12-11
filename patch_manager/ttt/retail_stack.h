/* Verified SDK crt0 stack setup for the eight local retail builds.
 * TOOL memory must not move this retail game's initial stack into the
 * expanded RAM domain. Only the two SetupThread argument instructions
 * change; never move a live stack or rewrite a saved SP. */
typedef struct ttt_retail_stack_profile
{
 uint32_t crc, entry, heap;
 uint32_t words[23];
} ttt_retail_stack_profile;
static const ttt_retail_stack_profile ttt_retail_stacks[] = {
 {0x0DD8941Cu, 0x003572A0u, 0x0002E210u, {
  0x00000000u, 0x1420FFFAu, 0x24420010u, 0x3C040060u, 0x3C050000u, 0x3C060010u,
  0x3C0701FDu, 0x3C080035u, 0x24840FF0u, 0x24A5FFFFu, 0x24C60000u, 0x24E7A2C0u,
  0x25087350u, 0x0080E02Du, 0x2403003Cu, 0x0000000Cu, 0x0040E82Du, 0x3C0401FDu,
  0x3C050000u, 0x24841DF0u, 0x24A5FFFFu, 0x2403003Du, 0x0000000Cu,
 }},
 {0xD07E8F35u, 0x003572A0u, 0x0002E210u, {
  0x00000000u, 0x1420FFFAu, 0x24420010u, 0x3C040060u, 0x3C050000u, 0x3C060010u,
  0x3C0701FDu, 0x3C080035u, 0x24840FF0u, 0x24A5FFFFu, 0x24C60000u, 0x24E7A2C0u,
  0x25087350u, 0x0080E02Du, 0x2403003Cu, 0x0000000Cu, 0x0040E82Du, 0x3C0401FDu,
  0x3C050000u, 0x24841DF0u, 0x24A5FFFFu, 0x2403003Du, 0x0000000Cu,
 }},
 {0x40DA9BB8u, 0x00416F58u, 0x000748D0u, {
  0x00000000u, 0x1420FFFAu, 0x24420010u, 0x3C04006Au, 0x3C050000u, 0x3C060010u,
  0x3C0701F8u, 0x3C080041u, 0x2484EF70u, 0x24A5FFFFu, 0x24C60000u, 0x24E74500u,
  0x25087008u, 0x0080E02Du, 0x2403003Cu, 0x0000000Cu, 0x0040E82Du, 0x3C0401F9u,
  0x3C050000u, 0x2484B730u, 0x24A5FFFFu, 0x2403003Du, 0x0000000Cu,
 }},
 {0x844B58EEu, 0x00416F58u, 0x000743D0u, {
  0x00000000u, 0x1420FFFAu, 0x24420010u, 0x3C04006Au, 0x3C050000u, 0x3C060010u,
  0x3C0701F8u, 0x3C080041u, 0x2484F470u, 0x24A5FFFFu, 0x24C60000u, 0x24E74A00u,
  0x25087008u, 0x0080E02Du, 0x2403003Cu, 0x0000000Cu, 0x0040E82Du, 0x3C0401F9u,
  0x3C050000u, 0x2484BC30u, 0x24A5FFFFu, 0x2403003Du, 0x0000000Cu,
 }},
 {0x06979F19u, 0x00357208u, 0x0010E450u, {
  0x00000000u, 0x1420FFFAu, 0x24420010u, 0x3C04005Fu, 0x3C050000u, 0x3C060010u,
  0x3C0701EFu, 0x3C080035u, 0x2484CFF0u, 0x24A5FFFFu, 0x24C60000u, 0x24E7A080u,
  0x250872B8u, 0x0080E02Du, 0x2403003Cu, 0x0000000Cu, 0x0040E82Du, 0x3C0401EFu,
  0x3C050000u, 0x24841BB0u, 0x24A5FFFFu, 0x2403003Du, 0x0000000Cu,
 }},
 {0xD73A8856u, 0x003578A0u, 0x00035618u, {
  0x00000000u, 0x1420FFFAu, 0x24420010u, 0x3C040060u, 0x3C050000u, 0x3C060010u,
  0x3C0701FCu, 0x3C080035u, 0x248498F0u, 0x24A5FFFFu, 0x24C60000u, 0x24E72B80u,
  0x25087958u, 0x0080E02Du, 0x2403003Cu, 0x0000000Cu, 0x0040E82Du, 0x3C0401FDu,
  0x3C050000u, 0x2484A9E8u, 0x24A5FFFFu, 0x2403003Du, 0x0000000Cu,
 }},
 {0xE84C9242u, 0x00357248u, 0x00032210u, {
  0x00000000u, 0x1420FFFAu, 0x24420010u, 0x3C040060u, 0x3C050000u, 0x3C060010u,
  0x3C0701FCu, 0x3C080035u, 0x2484CFF0u, 0x24A5FFFFu, 0x24C60000u, 0x24E762C0u,
  0x250872F8u, 0x0080E02Du, 0x2403003Cu, 0x0000000Cu, 0x0040E82Du, 0x3C0401FDu,
  0x3C050000u, 0x2484DDF0u, 0x24A5FFFFu, 0x2403003Du, 0x0000000Cu,
 }},
 {0x67454C1Eu, 0x003572A0u, 0x00032110u, {
  0x00000000u, 0x1420FFFAu, 0x24420010u, 0x3C040060u, 0x3C050000u, 0x3C060010u,
  0x3C0701FCu, 0x3C080035u, 0x2484D0F0u, 0x24A5FFFFu, 0x24C60000u, 0x24E763C0u,
  0x25087350u, 0x0080E02Du, 0x2403003Cu, 0x0000000Cu, 0x0040E82Du, 0x3C0401FDu,
  0x3C050000u, 0x2484DEF0u, 0x24A5FFFFu, 0x2403003Du, 0x0000000Cu,
 }},
};
static const ttt_retail_stack_profile* s_ttt_retail_stack;

void lrps2_patch_manager_ttt_retail_stack_configure(const char* serial,
 uint32_t crc, int tool)
{
 size_t i;
 s_ttt_retail_stack = NULL;
 if (!tool || lrps2_patch_manager_ttt_widescreen_find(serial, crc) < 0) return;
 for (i = 0; i < COUNT(ttt_retail_stacks); i++)
  if (ttt_retail_stacks[i].crc == crc) { s_ttt_retail_stack = &ttt_retail_stacks[i]; return; }
}

int lrps2_patch_manager_ttt_retail_stack_apply(uint32_t crc,
 const unsigned char* ram, size_t size,
 void (*write_word)(uint32_t address, uint32_t value))
{
 const ttt_retail_stack_profile* p = s_ttt_retail_stack;
 uint32_t hi, lo, heap_hi, heap_lo, word, address;
 size_t i;
 int original_heap, bounded_heap;
 if (!p || crc != p->crc) return 1;
 if (!ram || !write_word || size != 0x08000000u || p->entry > size - 0x7cu) return 0;
 hi = ttt_wide_read(ram, p->entry + 0x30u);
 lo = ttt_wide_read(ram, p->entry + 0x44u);
 /* No mutation needs no re-authorization, including same-instance states. */
 if (hi == 0x3C0501F0u && lo == 0x24A50000u) return 1;
 if (hi != p->words[4] || lo != p->words[9]) return 0;
 heap_hi = ttt_wide_read(ram, p->entry + 0x68u);
 heap_lo = ttt_wide_read(ram, p->entry + 0x70u);
 original_heap = heap_hi == p->words[18] && heap_lo == p->words[20];
 bounded_heap = heap_hi == (0x3C050000u | (p->heap >> 16)) &&
  heap_lo == (0x34A50000u | (p->heap & 0xFFFFu));
 if (!original_heap && !bounded_heap) return 0;
 /* Validate the complete SDK sequence before either write. The USA EE
  * sector cache already bounds the heap, independently of this stack. */
 for (i = 0; i < 23u; i++)
 {
  if (i == 18u || i == 20u) continue;
  address = p->entry + 0x20u + (uint32_t)i * 4u;
  word = ttt_wide_read(ram, address);
  if (word != p->words[i]) return 0;
 }
 write_word(p->entry + 0x30u, 0x3C0501F0u);
 write_word(p->entry + 0x44u, 0x24A50000u);
 return 1;
}
