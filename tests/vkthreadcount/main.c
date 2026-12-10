#include <stdio.h>
#include "../vknegotiate/pipeline_threads.h"
int main(void)
{
	static const char* names[] = {"VK-Warm", "PGS-Compile", "PGS-Compile0", "PGS-Compile1234",
		"PGS-Variant", "PGS-Variant7", "", "GS", "EE", "VU1", "VK-Warmup", "not-VK-Warm", "PGS-Compil", NULL};
	unsigned i, failures = 0;
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (vn_pipeline_compile_thread(names[i]) != (i < 6))
			failures++;
	printf("vkthreadcount: %u names, %u failures\n", i, failures);
	return failures ? 1 : 0;
}
