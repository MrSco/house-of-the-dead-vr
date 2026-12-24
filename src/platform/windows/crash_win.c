// Crash reports on Windows (the SYSTEM tab's Crash reports): as the Quest app's (src/quest/quest_report.c), the same
// JSON to the same relay (tools/vr/crash-relay), so one relay address serves both.
//  - The crash: an unhandled exception's handler appends to crash.txt in the files folder: "crash: " and the
//    exception, the faulting address as module+offset, the thread and whether it is the game's; "time" (UTC);
//    "thread-start" (the module+offset of what the thread runs; for a thread not the game's, where Windows started it:
//    ucrtbase.dll for any made with the C runtime); the build id; "app-build" (version, commit, platform: the next
//    start may be another version's, or flat after VR); the stack as module+offset frames (dbghelp's
//    StackWalk64 on the exception's context; when that gives no more than the crash point, the unwinder's own walk;
//    with under 4 frames, a "stack scan" of return addresses after them); then "module <name> <file version>" for each
//    other module in those lines. Each step that could fault is guarded: the report goes on without it. Nothing is
//    sent from a crashed process.
//  - The next start: with reports on and a relay address, the last crash in crash.txt, the end of the crashed run's
//    port.log (port.prev.log by then: crash_win_keep_log), the build, the settings and the Windows version become
//    crash-reports/<time>.json (crash.txt emptied),
//    and every report not sent yet is POSTed (WinHTTP) on a thread of its own: accepted, <time>.sent.json; refused
//    for good (4xx), <time>.rejected.json; otherwise tried again next time. crash-reports/last-result.txt says how.
// The build id is the PDB's (its GUID and age, as a symbol server names it): build_windows.py keeps HOTDVR.pdb under
// build_windows/symbols/<build id>/. Paths in the files folder are written as <files> (PRIVACY.md says what a report holds).
//
// The same exe runs flat and in a headset (PC VR): the report says which ("platform": windows or pcvr).
//
// env.txt: QUEST_CRASH_URL=https://... (the relay; overrides REPORT_URL), QUEST_CRASH_KEY=... (sent as X-Report-Key),
// FLAT_CRASH_TEST=seconds (crash on purpose that long after the start).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <winhttp.h>
#include <winver.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../platform.h"
#include "quest_options.h"

#define REPORT_URL "https://hotdvr.roccojuliano.com/v1/reports"   // as quest_report.c's: the relay
#define REPORT_LOG_LINES 200
#define REPORT_CRASH_MAX (16 * 1024)
#define REPORT_LOG_MAX (48 * 1024)
#define REPORT_KEEP 10
#define REPORT_SEND_MAX 5
// the version and commit (CMake: scripts/build_info.py gives them)
#ifndef HOTD_BUILD_VERSION
#define HOTD_BUILD_VERSION ""
#endif
#ifndef HOTD_BUILD_COMMIT
#define HOTD_BUILD_COMMIT ""
#endif

static char files_dir[600];
static const char *platform_name = "windows";
static char build_id[64];
static wchar_t crash_path[MAX_PATH];
static const volatile int *settings;   // this mode's, as they are now (the menu changes them)
static int log_kept;   // port.prev.log is the last run's (crash_win_keep_log)

// ---------------------------------------------------------------- the build id: the PDB's GUID and age
const char *crash_win_build_id(void) {
    if (build_id[0]) return build_id;
    snprintf(build_id, sizeof build_id, "none");
    const BYTE *base = (const BYTE *)GetModuleHandleW(NULL);
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    const IMAGE_DEBUG_DIRECTORY *d = (const IMAGE_DEBUG_DIRECTORY *)(base + dd->VirtualAddress);
    for (DWORD i = 0; dd->VirtualAddress && i < dd->Size / sizeof *d; i++) {
        if (d[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW) continue;
        const BYTE *cv = base + d[i].AddressOfRawData;
        if (memcmp(cv, "RSDS", 4)) continue;
        const GUID *g = (const GUID *)(cv + 4);
        const DWORD age = *(const DWORD *)(cv + 20);
        snprintf(build_id, sizeof build_id, "%08lX%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X%lX", g->Data1, g->Data2, g->Data3,
                 g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7], age);
    }
    return build_id;
}

// ---------------------------------------------------------------- the crash
// Everything here runs in the crashed thread, in the unhandled-exception filter: no heap, no locks of our own.
int plat_thread_is_ours(void **fn);   // platform_win.c
static DWORD main_thread;
static HMODULE seen_mods[8];   // the modules the frames are in (besides the exe): their versions follow the frames
static int n_seen_mods;

static void put(HANDLE f, const char *s) { DWORD w; WriteFile(f, s, (DWORD)strlen(s), &w, NULL); }
static HMODULE module_of(DWORD64 pc) {
    HMODULE m = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(uintptr_t)pc, &m))
        return NULL;
    return m;
}
// a module's file name without its folder; 0: gone since (another thread unloaded it)
static int module_name(HMODULE m, char *out, size_t n) {
    char full[MAX_PATH];
    const DWORD len = GetModuleFileNameA(m, full, sizeof full);
    if (!len) return 0;
    full[sizeof full - 1] = 0;
    const char *slash = strrchr(full, '\\');
    snprintf(out, n, "%s", slash ? slash + 1 : full);
    return 1;
}
static void where(HANDLE f, DWORD64 pc) {
    HMODULE m = module_of(pc);
    char line[400], name[MAX_PATH] = "?";
    if (m && !module_name(m, name, sizeof name)) m = NULL;
    if (m) {
        int known = m == GetModuleHandleW(NULL);
        for (int i = 0; i < n_seen_mods && !known; i++) known = seen_mods[i] == m;
        if (!known && n_seen_mods < (int)(sizeof seen_mods / sizeof *seen_mods)) seen_mods[n_seen_mods++] = m;
    }
    snprintf(line, sizeof line, "%s+0x%llx", name, (unsigned long long)(pc - (DWORD64)(uintptr_t)m));
    put(f, line);
}
static void frame(HANDLE f, int i, DWORD64 pc) {
    char line[32];
    snprintf(line, sizeof line, "  #%02d pc ", i);
    put(f, line);
    where(f, pc);
    put(f, "\r\n");
}
static int executable(DWORD64 a) {
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((LPCVOID)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & PAGE_GUARD)) return 0;
    return (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}
// a return address: in a module's code, just after a call (E8 rel32, or FF /2 in any of its forms, 2 to 7 bytes)
static int after_call(DWORD64 a) {
    if (a < 0x10000 || !module_of(a) || !executable(a - 1) || !executable(a - 7)) return 0;
    const BYTE *p = (const BYTE *)(uintptr_t)a;
    if (p[-5] == 0xE8) return 1;
    for (int k = 2; k <= 7; k++) if (p[-k] == 0xFF && ((p[-k + 1] >> 3) & 7) == 2) return 1;
    return 0;
}
// dbghelp's walk. The frames written (all of them, when it faults on a broken stack).
static int walk_dbghelp(HANDLE f, CONTEXT c) {
    volatile int n = 0;
    __try {
        STACKFRAME64 sf;
        memset(&sf, 0, sizeof sf);
        sf.AddrPC.Offset = c.Rip; sf.AddrPC.Mode = AddrModeFlat;
        sf.AddrFrame.Offset = c.Rbp; sf.AddrFrame.Mode = AddrModeFlat;
        sf.AddrStack.Offset = c.Rsp; sf.AddrStack.Mode = AddrModeFlat;
        HANDLE proc = GetCurrentProcess(), thr = GetCurrentThread();
        SymInitialize(proc, NULL, TRUE);
        for (; n < 48; n++) {
            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thr, &sf, &c, NULL, SymFunctionTableAccess64, SymGetModuleBase64, NULL)) break;
            if (!sf.AddrPC.Offset) break;
            frame(f, n, sf.AddrPC.Offset);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}
// The unwinder itself, when StackWalk64 gives no caller: each function's unwind data (a leaf has none: its return
// address is at the stack pointer). From frame i; the number written after it.
static int walk_unwind(HANDLE f, CONTEXT c, int from) {
    volatile int i = from;
    __try {
        for (; i < 48; i++) {
            DWORD64 base = 0;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &base, NULL);
            if (fn) {
                PVOID handler_data;
                DWORD64 establisher;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &handler_data, &establisher, NULL);
            } else {
                c.Rip = *(const DWORD64 *)(uintptr_t)c.Rsp;
                c.Rsp += 8;
            }
            if (!c.Rip || !module_of(c.Rip)) break;
            frame(f, i, c.Rip);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return i;
}
// The last resort: return addresses found on the stack, nearest first. Some are stale (left by calls that have
// returned), so the relay and the digest keep them out of the crash's signature.
static void stack_scan(HANDLE f, DWORD64 rsp, int i) {
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    if (rsp < lo || rsp >= hi) return;
    put(f, "stack scan (return addresses on the stack, nearest first; some may be stale):\r\n");
    const int last = i + 32;
    __try {
        for (const DWORD64 *p = (const DWORD64 *)(uintptr_t)(rsp & ~7ull); (ULONG_PTR)(p + 1) <= hi && p < (const DWORD64 *)(uintptr_t)rsp + 8192 && i < last; p++)
            if (after_call(*p)) frame(f, i++, *p);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// a module's file version, from its version resource as loaded (nothing to allocate, nothing more to link)
static int module_version(HMODULE m, char *out, size_t n) {
    __try {
        HRSRC r = FindResourceW(m, MAKEINTRESOURCEW(VS_VERSION_INFO), MAKEINTRESOURCEW(16));   // (RT_VERSION)
        HGLOBAL g = r ? LoadResource(m, r) : NULL;
        const BYTE *p = g ? (const BYTE *)LockResource(g) : NULL;
        const DWORD sz = r ? SizeofResource(m, r) : 0;
        for (DWORD i = 0; p && i + sizeof(VS_FIXEDFILEINFO) <= sz; i += 4) {
            const VS_FIXEDFILEINFO *v = (const VS_FIXEDFILEINFO *)(p + i);
            if (v->dwSignature != 0xFEEF04BD) continue;
            snprintf(out, n, "%u.%u.%u.%u", HIWORD(v->dwFileVersionMS), LOWORD(v->dwFileVersionMS), HIWORD(v->dwFileVersionLS), LOWORD(v->dwFileVersionLS));
            return 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
}
// where Windows started the crashed thread
static DWORD64 thread_start(void) {
    typedef LONG (NTAPI *PFN_NtQueryInformationThread)(HANDLE, int, PVOID, ULONG, PULONG);
    PFN_NtQueryInformationThread q = (PFN_NtQueryInformationThread)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    PVOID start = NULL;
    if (!q || q(GetCurrentThread(), 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof start, NULL) < 0) return 0;
    return (DWORD64)(uintptr_t)start;
}

static LONG WINAPI on_crash(EXCEPTION_POINTERS *ep) {
    static volatile LONG once;
    if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
    HANDLE f = CreateFileW(crash_path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD *er = ep->ExceptionRecord;
    char line[300];
    const DWORD code = er->ExceptionCode;
    const char *what = code == EXCEPTION_ACCESS_VIOLATION ? "access violation" : code == EXCEPTION_STACK_OVERFLOW ? "stack overflow"
                       : code == EXCEPTION_ILLEGAL_INSTRUCTION ? "illegal instruction" : code == EXCEPTION_INT_DIVIDE_BY_ZERO ? "divide by zero"
                       : code == 0xC0000409 ? "fast fail (stack buffer)" : "exception";
    snprintf(line, sizeof line, "crash: %s (0x%08lX)", what, code);
    put(f, line);
    if (code == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
        snprintf(line, sizeof line, ", %s 0x%llx", er->ExceptionInformation[0] == 1 ? "writing" : er->ExceptionInformation[0] == 8 ? "running" : "reading",
                 (unsigned long long)er->ExceptionInformation[1]);
        put(f, line);
    }
    put(f, " at ");
    where(f, (DWORD64)(uintptr_t)er->ExceptionAddress);
    const DWORD tid = GetCurrentThreadId();
    void *ours_fn = NULL;
    const int ours = plat_thread_is_ours(&ours_fn);
    snprintf(line, sizeof line, ", thread %lu (%s)\r\n", tid, tid == main_thread ? "the main thread" : ours ? "one of the game's threads" : "not one of the game's threads");
    put(f, line);
    SYSTEMTIME st;
    GetSystemTime(&st);
    snprintf(line, sizeof line, "time %04u-%02u-%02uT%02u:%02u:%02uZ\r\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    put(f, line);
    const DWORD64 start = ours_fn ? (DWORD64)(uintptr_t)ours_fn : thread_start();
    if (start) { put(f, "thread-start "); where(f, start); put(f, "\r\n"); }
    snprintf(line, sizeof line, "build-id %s\r\napp-build %s %s %s\r\nbacktrace:\r\n", crash_win_build_id(), *HOTD_BUILD_VERSION ? HOTD_BUILD_VERSION : "?",
             *HOTD_BUILD_COMMIT ? HOTD_BUILD_COMMIT : "?", platform_name);
    put(f, line);
    // the stack, from the exception's context: dbghelp's walker; when it finds no caller (code it cannot unwind, as in
    // another vendor's DLL), the crash point and the unwinder's own walk; with few frames, a stack scan too
    const CONTEXT *ctx = ep->ContextRecord;
    int n = walk_dbghelp(f, *ctx);
    if (n == 0) frame(f, n++, ctx->Rip);
    if (n == 1) n = walk_unwind(f, *ctx, n);
    if (n < 4) stack_scan(f, ctx->Rsp, n);
    // the versions of the other modules in the frames (another vendor's runtime: which build of it)
    for (int i = 0; i < n_seen_mods; i++) {
        char name[MAX_PATH], v[48];
        if (!module_name(seen_mods[i], name, sizeof name)) continue;
        snprintf(line, sizeof line, "module %s %s\r\n", name, module_version(seen_mods[i], v, sizeof v) ? v : "(no version)");
        put(f, line);
    }
    CloseHandle(f);
    // (its time and thread: the report goes with this log only when they are the crash's, log_is_of)
    plat_log(PLAT_LOG_ERROR, "crash: written to crash.txt (%04u-%02u-%02uT%02u:%02u:%02uZ, thread %lu)", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, tid);
    fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;   // (Windows ends the process as it would)
}

// ---------------------------------------------------------------- the report (as quest_report.c's)
typedef struct { char *p; size_t n, cap; } Buf;
static void bput(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) { b->cap = (b->n + n + 1) * 2; b->p = realloc(b->p, b->cap); }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void bputs(Buf *b, const char *s) { bput(b, s, strlen(s)); }
static void jstr(Buf *b, const char *s, size_t n) {
    bputs(b, "\"");
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)s[i];
        char e[8];
        if (c == '"' || c == '\\') { e[0] = '\\'; e[1] = (char)c; bput(b, e, 2); }
        else if (c == '\n') bputs(b, "\\n");
        else if (c == '\r') continue;
        else if (c == '\t') bputs(b, "\\t");
        else if (c < 0x20) { snprintf(e, sizeof e, "\\u%04x", c); bputs(b, e); }
        else bput(b, (const char *)&s[i], 1);
    }
    bputs(b, "\"");
}
static void jkey(Buf *b, const char *k, const char *v) { jstr(b, k, strlen(k)); bputs(b, ":"); jstr(b, v, strlen(v)); }
static char *read_all(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = malloc((size_t)(n > 0 ? n : 0) + 1);
    *len = s ? fread(s, 1, (size_t)(n > 0 ? n : 0), f) : 0;
    if (s) s[*len] = 0;
    fclose(f);
    return s;
}
static char *read_tail(const char *path, int lines, size_t max) {
    size_t n;
    char *s = read_all(path, &n);
    if (!s) return NULL;
    size_t start = n > max ? n - max : 0;
    int seen = 0;
    for (size_t i = n; i > start; i--) if (s[i - 1] == '\n' && ++seen > lines) { start = i; break; }
    memmove(s, s + start, n - start + 1);
    return s;
}
static void scrub(char *s) {   // the files folder's path (either slash) -> <files>
    char a[600], b[600];
    snprintf(a, sizeof a, "%s", files_dir);
    snprintf(b, sizeof b, "%s", files_dir);
    for (char *p = b; *p; p++) if (*p == '\\') *p = '/';
    for (const char *from = a;; from = b) {
        const size_t fl = strlen(from);
        for (char *q = fl ? strstr(s, from) : NULL; q; q = strstr(q, from)) {
            memcpy(q, "<files>", 7);
            memmove(q + 7, q + fl, strlen(q + fl) + 1);
        }
        if (from == b) break;
    }
}
static void report_path(char *out, size_t n, const char *name) { snprintf(out, n, "%s/crash-reports/%s", files_dir, name); }

// is this the log of the run that crashed (c: its part of crash.txt; at: its time)? The handler's last line in it says
// so. Not when that run had no log, or others ran since with reports off. Builds to 0.8.2 wrote the line without a time.
static int log_is_of(const char *log, const char *c, const char *at) {
    char want[120];
    unsigned long tid = 0;
    const char *t = strstr(c, ", thread ");
    if (t) sscanf(t, ", thread %lu", &tid);
    if (at[0]) snprintf(want, sizeof want, "crash: written to crash.txt (%s, thread %lu)", at, tid);
    else snprintf(want, sizeof want, "crash: written to crash.txt");
    const char *l = strstr(log, want);
    return l && (at[0] || l[strlen(want)] != ' ');
}
static void collect(const int *opt) {
    char p[800];
    snprintf(p, sizeof p, "%s/crash.txt", files_dir);
    size_t len = 0;
    char *crash = read_all(p, &len);
    if (!crash || !len) { free(crash); return; }
    char *c = crash, *last = NULL;
    for (char *q = strstr(c, "crash: "); q; q = strstr(q + 1, "crash: ")) if (q == crash || q[-1] == '\n') last = q;
    if (last) c = last;
    if (strlen(c) > REPORT_CRASH_MAX) c[REPORT_CRASH_MAX] = 0;
    char crashed_id[64] = "", crashed_at[32] = "";
    const char *bl = strstr(c, "build-id ");
    if (bl) sscanf(bl + 9, "%63[0-9A-Fa-f]", crashed_id);
    const char *tl = strstr(c, "\ntime ");   // (when it crashed: builds before 0.8.3 wrote none)
    if (tl) sscanf(tl + 6, "%20[0-9T:Z-]", crashed_at);
    if (strlen(crashed_at) != 20) crashed_at[0] = 0;
    snprintf(p, sizeof p, "%s/port.prev.log", files_dir);   // (the crashed run's: crash_win_keep_log)
    char *log = log_kept ? read_tail(p, REPORT_LOG_LINES, REPORT_LOG_MAX) : NULL;
    if (log && !log_is_of(log, c, crashed_at)) { free(log); log = NULL; }   // (another run's: none sent)
    scrub(c);
    if (log) scrub(log);
    // the Windows version (RtlGetVersion: GetVersionEx is shimmed) and the machine
    OSVERSIONINFOW v = { sizeof v };
    typedef LONG (WINAPI *PFN_RtlGetVersion)(OSVERSIONINFOW *);
    PFN_RtlGetVersion rgv = (PFN_RtlGetVersion)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (rgv) rgv(&v);
    char os[64], cpus[16];
    snprintf(os, sizeof os, "%lu.%lu.%lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    snprintf(cpus, sizeof cpus, "%lu", si.dwNumberOfProcessors);
    time_t when = time(NULL);
    struct tm tm;
    gmtime_s(&tm, &when);
    char t[64];
    strftime(t, sizeof t, "%Y-%m-%dT%H:%M:%SZ", &tm);
    Buf b = { 0 };
    bputs(&b, "{\"schema\":1,");
    jkey(&b, "platform", platform_name); bputs(&b, ",");
    jkey(&b, "build_id", crashed_id[0] ? crashed_id : crash_win_build_id()); bputs(&b, ",");
    jkey(&b, "running_build_id", crash_win_build_id()); bputs(&b, ",");
    jkey(&b, "crash_time", crashed_at[0] ? crashed_at : t); bputs(&b, ",\"build_info\":{");
    jkey(&b, "app", "HOTDVR.exe"); bputs(&b, ",");
    jkey(&b, "version", HOTD_BUILD_VERSION); bputs(&b, ",");
    jkey(&b, "commit", HOTD_BUILD_COMMIT); bputs(&b, "},\"device\":{");
    jkey(&b, "os", "windows"); bputs(&b, ",");
    jkey(&b, "windows", os); bputs(&b, ",");
    jkey(&b, "cpus", cpus); bputs(&b, "},\"settings\":{");
    for (int i = 0; i < QOPT_COUNT; i++) {
        char kv[96];
        snprintf(kv, sizeof kv, "%s\"%s\":%d", i ? "," : "", qopt_defs[i].key, opt[i]);
        bputs(&b, kv);
    }
    bputs(&b, "},\"crash\":");
    jstr(&b, c, strlen(c));
    bputs(&b, ",\"log\":");
    jstr(&b, log ? log : "", log ? strlen(log) : 0);
    bputs(&b, "}\n");
    free(crash);
    free(log);
    char dir[700], name[64];
    snprintf(dir, sizeof dir, "%s/crash-reports", files_dir);
    plat_mkdir(dir);
    strftime(name, sizeof name, "%Y%m%d-%H%M%S.json", &tm);
    report_path(p, sizeof p, name);
    FILE *f = fopen(p, "wb");
    const int ok = f && fwrite(b.p, 1, b.n, f) == b.n;
    if (f) fclose(f);
    free(b.p);
    if (!ok) { plat_log(PLAT_LOG_ERROR, "crash report: cannot write %s", p); return; }
    plat_log(PLAT_LOG_INFO, "crash report: %s", name);
    snprintf(p, sizeof p, "%s/crash.txt", files_dir);
    FILE *e = fopen(p, "wb");   // (emptied)
    if (e) fclose(e);
}

// ---------------------------------------------------------------- send (WinHTTP)
static const char *relay_url(void) { const char *u = getenv("QUEST_CRASH_URL"); return u && *u ? u : REPORT_URL; }
// the status (-1: no answer), the body's start in resp
static int http_post(const char *url, const char *key, const char *body, size_t n, char *resp, size_t rn) {
    resp[0] = 0;
    wchar_t wurl[1024], host[256], path[768];
    MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 1024);
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 768;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) return -1;
    int code = -1;
    HINTERNET s = WinHttpOpen(L"hotdvr-crash/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : NULL;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"POST", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
    if (r) {
        WinHttpSetTimeouts(r, 10000, 10000, 15000, 15000);
        wchar_t hdr[400];
        swprintf(hdr, 400, L"Content-Type: application/json\r\n%s%S%s", key && *key ? L"X-Report-Key: " : L"", key && *key ? key : "",
                 key && *key ? L"\r\n" : L"");
        if (WinHttpSendRequest(r, hdr, (DWORD)-1L, (LPVOID)body, (DWORD)n, (DWORD)n, 0) && WinHttpReceiveResponse(r, NULL)) {
            DWORD st = 0, sz = sizeof st;
            if (WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st, &sz, WINHTTP_NO_HEADER_INDEX))
                code = (int)st;
            DWORD got = 0;
            if (WinHttpReadData(r, resp, (DWORD)rn - 1, &got)) resp[got] = 0;
            for (char *q = resp; *q; q++) if (*q == '\r' || *q == '\n') *q = ' ';
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return code;
}
static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int ends_with(const char *s, const char *t) { size_t a = strlen(s), b = strlen(t); return a >= b && !strcmp(s + a - b, t); }
static int send_thread(void *arg) {
    (void)arg;
    char pat[800], p[800], q[800], resp[1024], line[1400];
    snprintf(pat, sizeof pat, "%s/crash-reports/*.json", files_dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    char *names[256];
    int n = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!ends_with(fd.cFileName, ".sent.json") && !ends_with(fd.cFileName, ".rejected.json") && n < 256) names[n++] = _strdup(fd.cFileName);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    qsort(names, (size_t)n, sizeof *names, by_name);
    const char *key = getenv("QUEST_CRASH_KEY");
    Buf result = { 0 };
    const int keep_from = n > REPORT_KEEP ? n - REPORT_KEEP : 0;
    for (int i = 0; i < n; i++) {
        report_path(p, sizeof p, names[i]);
        if (i < keep_from) { remove(p); continue; }
        if (i >= keep_from + REPORT_SEND_MAX) continue;
        size_t len = 0;
        char *body = read_all(p, &len);
        if (!body) continue;
        if (!settings[QOPT_CRASH_REPORTS]) { free(body); break; }   // (switched off since the start: the rest stay here)
        const int code = http_post(relay_url(), key, body, len, resp, sizeof resp);
        free(body);
        const char *to = code >= 200 && code < 300 ? ".sent.json" : code >= 400 && code < 500 && code != 408 && code != 429 ? ".rejected.json" : NULL;
        if (to) {
            snprintf(q, sizeof q, "%s", p);
            q[strlen(q) - 5] = 0;
            strncat(q, to, sizeof q - strlen(q) - 1);
            rename(p, q);
        }
        snprintf(line, sizeof line, "%s: %d %s\n", names[i], code, resp);
        plat_log(PLAT_LOG_INFO, "crash report %s", line);
        bputs(&result, line);
    }
    if (result.p) {
        report_path(p, sizeof p, "last-result.txt");
        FILE *f = fopen(p, "w");
        if (f) { fputs(result.p, f); fclose(f); }
    }
    free(result.p);
    for (int i = 0; i < n; i++) free(names[i]);
    return 0;
}
static int crash_test(void *arg) {
    plat_sleep_until_ns(plat_now_ns() + (uint64_t)(uintptr_t)arg * 1000000000ull);
    plat_log(PLAT_LOG_INFO, "FLAT_CRASH_TEST: crashing on purpose");
    *(volatile int *)(uintptr_t)8 = 1;
    return 0;
}

// Before the front end opens this run's port.log: the last run's becomes port.prev.log (what a crash report sends).
// Copied when it cannot be renamed: the crashed process may still hold it (Windows' error dialog open). When neither
// works, a report goes without a log.
void crash_win_keep_log(const wchar_t *files) {
    wchar_t a[MAX_PATH + 32], b[MAX_PATH + 32];
    swprintf(a, MAX_PATH + 32, L"%s\\port.log", files);
    swprintf(b, MAX_PATH + 32, L"%s\\port.prev.log", files);
    log_kept = MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING) || CopyFileW(a, b, FALSE);
}

// Flat and VR have settings of their own but share crash.txt, port.log and crash-reports/: reports switched off in
// either are off in both, or the other's next start would send what the player said not to.
static int reports_on(const char *files, const int *opt, const char *platform) {
    if (!opt[QOPT_CRASH_REPORTS]) return 0;
    char p[700];
    int other[QOPT_COUNT];
    snprintf(p, sizeof p, "%s/%s", files, strcmp(platform, "pcvr") ? "vr-options.cfg" : "options.cfg");
    qoptions_load(p, other);   // (no such file: the defaults, on)
    return other[QOPT_CRASH_REPORTS] != 0;
}

// At start (platform: "windows" flat, "pcvr" in a headset; the files folder made, env.txt and the settings read, the last run's log kept):
// the handler in place, then a crash of the last run collected and the reports sent (reports on, a relay set).
void crash_win_start(const char *files, const int *opt, const char *platform) {
    snprintf(files_dir, sizeof files_dir, "%s", files);
    platform_name = platform;
    settings = opt;
    char p[700];
    snprintf(p, sizeof p, "%s/crash.txt", files);
    MultiByteToWideChar(CP_UTF8, 0, p, -1, crash_path, MAX_PATH);
    crash_win_build_id();
    main_thread = GetCurrentThreadId();   // (called on the main thread)
    plat_thread_ours(NULL);
    SetUnhandledExceptionFilter(on_crash);
    plat_log(PLAT_LOG_INFO, "build %s, main thread %lu", build_id, main_thread);
    const char *ct = getenv("FLAT_CRASH_TEST");
    if (!ct || !*ct) ct = getenv("QUEST_CRASH_TEST");
    if (ct && atoi(ct) > 0) plat_thread_start(crash_test, (void *)(uintptr_t)atoi(ct));
    if (!reports_on(files, opt, platform) || !*relay_url()) return;   // off, or nowhere to send: crash.txt stays as it is
    collect(opt);
    plat_thread_start(send_thread, NULL);
}
