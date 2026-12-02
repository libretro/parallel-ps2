/* main.c's names for Granite's thread indices. */
#include "thread_id.h"

void tid_set_count(unsigned count);
void tid_register(unsigned index);
unsigned tid_get(void);
void pgs_log(int level, const char *fmt, ...);

void tid_set_count(unsigned count) { granite_thread_index_count(count); }
void tid_register(unsigned index) { granite_thread_index_register(index); }
unsigned tid_get(void) { return granite_thread_index(); }

/* (Granite's logs go to the core's log, which this test has not) */
void pgs_log(int level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}
