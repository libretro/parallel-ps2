#include <stdio.h>
#include <pthread.h>
#include "Profiler.h"
static void* add(void* unused)
{
 unsigned i; (void)unused;
 for (i = 0; i < 10000; i++) pcsx2_profile_pipeline_handover();
 return NULL;
}
int main(void)
{
 pthread_t workers[4]; unsigned i;
 pcsx2_profile_pipeline_handover_reset();
 if (pcsx2_profile_pipeline_handover_count()) return 1;
 for (i = 0; i < 4; i++) if (pthread_create(&workers[i], NULL, add, NULL)) return 2;
 for (i = 0; i < 4; i++) if (pthread_join(workers[i], NULL)) return 3;
 if (pcsx2_profile_pipeline_handover_count() != 40000) return 4;
 pcsx2_profile_pipeline_handover_reset();
 if (pcsx2_profile_pipeline_handover_count()) return 5;
 pcsx2_profile_pipeline_handover();
 if (pcsx2_profile_pipeline_handover_count() != 1) return 6;
 puts("profilepipeline: atomic handover count and reset pass");
 return 0;
}
