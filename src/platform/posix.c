// platform.h on POSIX systems (Android; iOS and macOS later): time, thread priority, files. The log is each OS's.
#include "platform.h"
#include <errno.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void plat_log(int level, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    plat_vlog(level, fmt, a);
    va_end(a);
}

uint64_t plat_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void plat_sleep_until_ns(uint64_t t) {
#if defined(__APPLE__)
    // (no clock_nanosleep on Apple: a relative sleep to the same time)
    const uint64_t now = plat_now_ns();
    if (t <= now) return;
    struct timespec ts = { (time_t)((t - now) / 1000000000ull), (long)((t - now) % 1000000000ull) };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
#else
    struct timespec ts = { (time_t)(t / 1000000000ull), (long)(t % 1000000000ull) };
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
#endif
}

// (on Linux and Android this thread only; elsewhere the process, which is why it is only used for helpers)
void plat_thread_background(void) { setpriority(PRIO_PROCESS, 0, 10); }

int plat_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

int plat_file_info(const char *path, uint64_t *size, int64_t *mtime) {
    struct stat st;
    if (stat(path, &st)) return -1;
    if (size) *size = (uint64_t)st.st_size;
    if (mtime) *mtime = (int64_t)st.st_mtime;
    return 0;
}

int plat_mkdir(const char *path) { return mkdir(path, 0775) ? -1 : 0; }

int plat_rmtree(const char *path) {
    DIR *d = opendir(path);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char q[1024];
        snprintf(q, sizeof q, "%s/%s", path, e->d_name);
        struct stat st;
        if (!lstat(q, &st) && S_ISDIR(st.st_mode)) plat_rmtree(q); else unlink(q);
    }
    if (d) closedir(d);
    return rmdir(path) ? -1 : 0;
}
int plat_chdir(const char *path) { return chdir(path) ? -1 : 0; }
int plat_replace(const char *from, const char *to) { return rename(from, to) ? -1 : 0; }
int plat_writable(const char *path) { return access(path, W_OK) == 0; }
int plat_setenv(const char *name, const char *value) { return setenv(name, value, 1) ? -1 : 0; }

// ---- threads and locks (pthreads)
#include <stdlib.h>
struct plat_thread { pthread_t t; int (*fn)(void *); void *data; int ret; };
void plat_thread_ours(void *fn) { (void)fn; }
static void *thread_main(void *p) { plat_thread *t = p; t->ret = t->fn(t->data); return NULL; }
plat_thread *plat_thread_start_stack(int (*fn)(void *), void *data, size_t stack_bytes) {
    plat_thread *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->fn = fn; t->data = data;
    pthread_attr_t at;
    pthread_attr_init(&at);
    if (stack_bytes) pthread_attr_setstacksize(&at, stack_bytes);
    const int bad = pthread_create(&t->t, &at, thread_main, t);
    pthread_attr_destroy(&at);
    if (bad) { free(t); return NULL; }
    return t;
}
plat_thread *plat_thread_start(int (*fn)(void *), void *data) { return plat_thread_start_stack(fn, data, 0); }
int plat_thread_join(plat_thread *t) {
    pthread_join(t->t, NULL);
    const int ret = t->ret;
    free(t);
    return ret;
}

void plat_lock_take(plat_lock *l) { pthread_mutex_lock(l); }
void plat_lock_give(plat_lock *l) { pthread_mutex_unlock(l); }
void plat_cond_wait(plat_cond *c, plat_lock *l) { pthread_cond_wait(c, l); }
void plat_cond_broadcast(plat_cond *c) { pthread_cond_broadcast(c); }
void plat_cond_wait_ms(plat_cond *c, plat_lock *l, int ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_cond_timedwait(c, l, &ts);
}

struct plat_rmutex { pthread_mutex_t m; };
plat_rmutex *plat_rmutex_new(void) {
    plat_rmutex *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&m->m, &a);
    pthread_mutexattr_destroy(&a);
    return m;
}
void plat_rmutex_lock(plat_rmutex *m) { pthread_mutex_lock(&m->m); }
void plat_rmutex_unlock(plat_rmutex *m) { pthread_mutex_unlock(&m->m); }
