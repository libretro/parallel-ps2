#define TTT_VU1_TEST
#include "../../patch_manager/ttt/native_vu1.c"
#include <assert.h>
#include <stdio.h>
#include "cases.h"
int main(void)
{
#ifdef TTT_VU1_NATIVE
	test_ground640();
	puts("tttground640: packets, delayed vertices, cycles, FP state and guarded fallback passed");
#endif
	return 0;
}
