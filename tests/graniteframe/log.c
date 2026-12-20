/* (pgs_log, for the frame's messages: none expected) */
#include <stdarg.h>
#include <stdio.h>
void pgs_log(int level, const char *fmt, ...)
{
	va_list ap;
	(void)level;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}
