/* The cache owns RAM above retail capacity. Validate both SDK startup
 * and the unique GetMemorySize wrapper before changing their arguments. */
static const TttMemoryProfile* s_ttt_cache_heap;
void lrps2_patch_manager_ttt_heap_configure(const char* serial, uint32_t crc, int enabled)
{
 s_ttt_cache_heap = enabled && lrps2_patch_manager_ttt_expansion_supported(serial, crc) ?
  ttt_memory_profile(crc) : NULL;
}
int lrps2_patch_manager_ttt_heap_apply(uint32_t crc, const unsigned char* ram,
 size_t size, void (*write_word)(uint32_t address, uint32_t value))
{
 const TttMemoryProfile* p = s_ttt_cache_heap;
 const ttt_retail_stack_profile* sdk = NULL;
 uint32_t heap_hi, heap_lo, mem_hi, mem_lo, stack_hi, stack_lo, word;
 uint32_t addresses[4], values[4];
 size_t i;
 int original_heap, bounded_heap, original_mem, bounded_mem;
 if (!p || crc != p->crc) return 1;
 if (!ram || !write_word || size != 0x08000000u || p->entry > size - 0x7Cu ||
  p->get_memory > size - 16u) return 0;
 heap_hi = ttt_wide_read(ram, p->entry + 0x68u);
 heap_lo = ttt_wide_read(ram, p->entry + 0x70u);
 mem_hi = ttt_wide_read(ram, p->get_memory);
 mem_lo = ttt_wide_read(ram, p->get_memory + 4u);
 values[0] = 0x3C050000u | (p->heap >> 16);
 values[1] = 0x34A50000u | (p->heap & 0xFFFFu);
 values[2] = 0x3C020200u;
 values[3] = 0;
 bounded_heap = heap_hi == values[0] && heap_lo == values[1];
 bounded_mem = mem_hi == values[2] && mem_lo == values[3];
 if (bounded_heap && bounded_mem) return 1;
 for (i = 0; i < COUNT(ttt_retail_stacks); i++)
  if (ttt_retail_stacks[i].crc == crc) { sdk = &ttt_retail_stacks[i]; break; }
 if (!sdk) return 0;
 original_heap = heap_hi == sdk->words[18] && heap_lo == sdk->words[20];
 original_mem = mem_hi == 0x2403007Fu && mem_lo == 0x0000000Cu;
 if ((!original_heap && !bounded_heap) || (!original_mem && !bounded_mem) ||
  ttt_wide_read(ram, p->get_memory + 8u) != 0x03E00008u ||
  ttt_wide_read(ram, p->get_memory + 12u) != 0) return 0;
 stack_hi = ttt_wide_read(ram, p->entry + 0x30u);
 stack_lo = ttt_wide_read(ram, p->entry + 0x44u);
 if (!((stack_hi == sdk->words[4] && stack_lo == sdk->words[9]) ||
  (stack_hi == 0x3C0501F0u && stack_lo == 0x24A50000u))) return 0;
 for (i = 0; i < 23u; i++)
 {
  if (i == 4u || i == 9u || i == 18u || i == 20u) continue;
  if (ttt_wide_read(ram, p->entry + 0x20u + (uint32_t)i * 4u) != sdk->words[i]) return 0;
 }
 addresses[0] = p->entry + 0x68u;
 addresses[1] = p->entry + 0x70u;
 addresses[2] = p->get_memory;
 addresses[3] = p->get_memory + 4u;
 for (i = 0; i < 4u; i++)
 {
  word = ttt_wide_read(ram, addresses[i]);
  if (word != values[i]) write_word(addresses[i], values[i]);
 }
 return 1;
}
