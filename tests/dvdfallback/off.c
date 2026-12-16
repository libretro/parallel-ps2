#include "../../libretro/dvd_fallback.h"
int main(void)
{
	return lrps2_dvd_active() || lrps2_dvd_try_load(NULL, NULL, NULL, NULL);
}
