// platform.h's log on Android: logcat, tag "hotdarcade" (adb logcat -s hotdarcade), and from plat_android_log_open on
// port.log in the files folder too (what a crash report sends: the next start keeps it as port.prev.log).
#include "../platform.h"
#include "android.h"
#include <android/log.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int log_file = -1;

// one line to port.log, in one write (O_APPEND: lines from several threads never interleave)
static void file_line(const char *s, size_t n) {
    if (log_file < 0) return;
    char b[2100];
    if (n > sizeof b - 2) n = sizeof b - 2;
    memcpy(b, s, n);
    if (!n || b[n - 1] != '\n') b[n++] = '\n';
    if (write(log_file, b, n) < 0) {}
}

static void vlog_tag(int prio, const char *tag, const char *fmt, va_list a) {
    char line[2048];
    vsnprintf(line, sizeof line, fmt, a);
    __android_log_write(prio, tag, line);
    if (prio >= ANDROID_LOG_ERROR) {
        char e[2100];
        const int n = snprintf(e, sizeof e, "error: %s", line);
        file_line(e, n < (int)sizeof e ? (size_t)n : sizeof e - 1);
    } else file_line(line, strlen(line));
}
void plat_vlog(int level, const char *fmt, va_list a) {
    vlog_tag(level == PLAT_LOG_ERROR ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, "hotdarcade", fmt, a);
}
void plat_android_log(int prio, const char *tag, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vlog_tag(prio, tag, fmt, a);
    va_end(a);
}

// stdout and stderr (the game's own prints): a pipe read line by line into logcat and port.log
static int pipe_fd[2];
static void *pipe_reader(void *a) {
    (void)a;
    char line[2048];
    FILE *f = fdopen(pipe_fd[0], "r");
    while (f && fgets(line, sizeof line, f)) {
        __android_log_write(ANDROID_LOG_INFO, "hotd", line);
        file_line(line, strlen(line));
    }
    return NULL;
}

void plat_android_log_open(const char *files) {
    char a[700], b[700];
    snprintf(a, sizeof a, "%s/port.log", files);
    snprintf(b, sizeof b, "%s/port.prev.log", files);
    if (log_file < 0) {
        rename(a, b);   // (the last run's, for a crash report of it: quest_report.c)
        log_file = open(a, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0660);
    }
    if (!pipe_fd[1]) {
        setvbuf(stdout, NULL, _IOLBF, 0);
        setvbuf(stderr, NULL, _IONBF, 0);
        if (pipe(pipe_fd)) { pipe_fd[1] = 0; return; }
        dup2(pipe_fd[1], 1);
        dup2(pipe_fd[1], 2);
        pthread_t t;
        pthread_create(&t, NULL, pipe_reader, NULL);
        pthread_detach(t);
    }
}
