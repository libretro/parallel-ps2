/* Real memory selection and IOP page table, without BIOS or content. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "pcsx2/Memory.h"
#include "pcsx2/IopMem.h"
#include "pcsx2/USB/usb-host.h"

static void test_log(enum retro_log_level l, const char* f, ...)
{ (void)l; (void)f; }
retro_log_printf_t log_cb = test_log;

int near_room_return(uintptr_t lo, size_t size)
{ (void)lo; (void)size; return 0; }

int main(void)
{
 VirtualMemoryManager map;
 unsigned mode, page;
 assert(ps2_exposed_ram == PS2MEM_MAIN_RAM);
 assert(ps2_exposed_iop_ram == PS2MEM_IOP_RAM);
 assert(sizeof(EEVM_MemoryAllocMess) <= HOSTMEM_IOPMEM_OFFSET);
 assert(sizeof(IopVM_MemoryAllocMess) <= HOSTMEM_VUMEM_OFFSET - HOSTMEM_IOPMEM_OFFSET);
 assert(vmm_init(&map, "systemmemory", HOSTMEM_MAIN_SIZE));
 assert(vmm_map(&map, 0));
 eeMem = (EEVM_MemoryAllocMess*)vmm_alloc(&map, 0, sizeof(*eeMem));
 assert(eeMem);
 iop_memory_assign(&map);
 assert(iopMem);
 for (mode = 0; mode < 3; mode++)
 {
  const int tool = mode == 1;
  memSetExtraMemMode(tool);
  assert(ps2_exposed_ram == (tool ? 128u : 32u) * 1024u * 1024u);
  assert(ps2_exposed_iop_ram == (tool ? 8u : 2u) * 1024u * 1024u);
  assert(USB_IOP_RAM_SIZE == ps2_exposed_iop_ram);
  iop_memory_reset();
  for (page = 0; page < 128; page++)
  {
   const unsigned offset = (page << 16) & (ps2_exposed_iop_ram - 1);
   assert(psxMemRLUT[page] == (uptr)(iopMem->Main + offset));
   *(u32*)psxMemRLUT[page] = page;
   assert(*(u32*)(iopMem->Main + offset) == page);
  }
  /* The last physical page must be independent in TOOL mode. */
  iopMem->Main[0x1ffffc] = 17;
  *(u8*)(psxMemRLUT[0x7f] + 0xfffc) = 29;
  assert(iopMem->Main[0x1ffffc] == (tool ? 17 : 29));
  assert(iopMem->Main[ps2_exposed_iop_ram - 4] == 29);
  eeMem->Main[ps2_exposed_ram - 1] = 47;
  assert(eeMem->Main[ps2_exposed_ram - 1] == 47);
 }
 iop_memory_release(&map);
 vmm_destroy(&map);
 puts("systemmemory: retail 32/2MB, TOOL 128/8MB, retail mirrors restored");
 return 0;
}
