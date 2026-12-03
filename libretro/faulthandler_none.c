/* faulthandler.h where the host delivers no fault signals (Switch 2),
 * in place of libretro-common's faulthandler.c. Nothing there is made to
 * fault on purpose: fastmem is off (no memshm area) and the EE recompiler
 * checks every block's source rather than protecting its pages, so a
 * handler is installed in name only and a fault is a crash. C89. */

#include <faulthandler.h>

bool retro_faulthandler_install(retro_fault_handler_t handler)
{
	(void)handler;
	return true;
}

void retro_faulthandler_remove(retro_fault_handler_t handler)
{
	(void)handler;
}

bool retro_faulthandler_register_thread(void)
{
	return true;
}

void retro_faulthandler_unregister_thread(void) { }
