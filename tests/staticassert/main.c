#include "../../common/Pcsx2Defs.h"

PCSX2_STATIC_ASSERT(sizeof(char) == 1, "file scope");
#ifdef FAIL_FILE
PCSX2_STATIC_ASSERT(0, "file scope must fail");
#endif

void static_assert_checks(void)
{
	PCSX2_STATIC_ASSERT(sizeof(char) == 1, "local scope");
	PCSX2_STATIC_ASSERT(sizeof(short) <= sizeof(long), "second local assertion");
#ifdef FAIL_LOCAL
	PCSX2_STATIC_ASSERT(0, "local scope must fail");
#endif
}
