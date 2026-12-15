/* Optional secondary pause-menu shim for the exact shipped FPS image. */
#include <stdint.h>
#include "profile.h"
#define U32(a) (*(uint32_t *)(uintptr_t)(a))
#define U16(a) (*(uint16_t *)(uintptr_t)(a))
#define SECONDARY_HISTORY U32(0xe5864u)
#define SECONDARY_LAST_ACTIVE U32(0xe5860u)

static void copy_words(uint32_t dst, uint32_t src, unsigned words)
{
 unsigned i;
 for(i=0;i<words;i++)U32(dst+i*4u)=U32(src+i*4u);
}
#include "menu_shim.h"

/* old_hud is linked to the separately verified address in each image. */
extern unsigned old_hud(unsigned apply);
unsigned secondary_menu_shim(unsigned apply) __attribute__((section(".text.entry")));
unsigned secondary_menu_shim(unsigned apply)
{
 unsigned result=old_hud(apply);
 if(apply && result)early_secondary_menu();
 return result;
}
