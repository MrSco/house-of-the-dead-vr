// platform.h's log for the tests on POSIX systems (each app has its OS's: posix.c leaves it out)
#include "platform/platform.h"
#include <stdio.h>
void plat_vlog(int level, const char *fmt, va_list a) {
    (void)level;
    vfprintf(stdout, fmt, a);
    fputc('\n', stdout);
}
