// release_notice.h: the rules (versions, GitHub's list) and the check's state for the menu
#include "release_notice.h"
#include "platform/platform.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REPO "MrSco/house-of-the-dead-vr"
#define RELEASES_URL "https://api.github.com/repos/" REPO "/releases?per_page=20"
#define PAGE_URL "https://github.com/" REPO "/releases/tag/"
#if defined(_WIN32)
#define DOWNLOAD_SUFFIX "-windows-x64.zip"
#else
#define DOWNLOAD_SUFFIX "-mac.zip"
#endif
#ifndef HOTD_BUILD_VERSION
#define HOTD_BUILD_VERSION ""   // (CMake: scripts/build_info.py gives it)
#endif

// ---------------------------------------------------------------- versions (UpdateVersion.java's compare)
static int digit(char c) { return c >= '0' && c <= '9'; }
static int space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
// "v0.4.1-test.1+abc": the numbers "0.4.1" and the suffix "test.1" (what follows a '+' doesn't count)
typedef struct { const char *p, *end; } Span;
static void split(const char *v, Span *core, Span *suffix) {
    while (space(*v)) v++;
    if (*v == 'v' || *v == 'V') v++;
    const char *end = v + strlen(v);
    while (end > v && space(end[-1])) end--;
    const char *plus = memchr(v, '+', (size_t)(end - v));
    if (plus) end = plus;
    const char *dash = memchr(v, '-', (size_t)(end - v));
    core->p = v;
    core->end = dash ? dash : end;
    suffix->p = dash ? dash + 1 : end;
    while (end > suffix->p && end[-1] == '.') end--;
    suffix->end = end;
}
// the next piece between dots; 0 when there is none left
static int piece(Span *s, Span *out) {
    if (!s->p || s->p > s->end) return 0;
    const char *dot = memchr(s->p, '.', (size_t)(s->end - s->p));
    out->p = s->p;
    out->end = dot ? dot : s->end;
    s->p = dot ? dot + 1 : NULL;
    return 1;
}
static uint64_t leading_number(Span s) {
    uint64_t n = 0;
    for (; s.p < s.end && digit(*s.p); s.p++) {
        if (n > (UINT64_MAX - 9) / 10) return 0;
        n = n * 10 + (uint64_t)(*s.p - '0');
    }
    return n;
}
static int all_digits(Span s) {
    if (s.p == s.end) return 0;
    for (; s.p < s.end; s.p++) if (!digit(*s.p)) return 0;
    return 1;
}
static int compare_text(Span a, Span b) {
    const size_t na = (size_t)(a.end - a.p), nb = (size_t)(b.end - b.p);
    const int c = memcmp(a.p, b.p, na < nb ? na : nb);
    return c ? c : na < nb ? -1 : na > nb;
}
static int compare_digits(Span a, Span b) {   // (of any length)
    while (a.p < a.end && *a.p == '0') a.p++;
    while (b.p < b.end && *b.p == '0') b.p++;
    const size_t na = (size_t)(a.end - a.p), nb = (size_t)(b.end - b.p);
    return na != nb ? (na < nb ? -1 : 1) : compare_text(a, b);
}
int release_compare(const char *a, const char *b) {
    Span ca, cb, sa, sb, x, y;
    split(a, &ca, &sa);
    split(b, &cb, &sb);
    for (;;) {
        const int ha = piece(&ca, &x), hb = piece(&cb, &y);
        if (!ha && !hb) break;
        const uint64_t na = ha ? leading_number(x) : 0, nb = hb ? leading_number(y) : 0;
        if (na != nb) return na < nb ? -1 : 1;
    }
    // the same numbers: a release beats any pre-release of it
    const int pa = sa.p != sa.end, pb = sb.p != sb.end;
    if (!pa || !pb) return pa ? -1 : pb;
    for (;;) {
        const int ha = piece(&sa, &x), hb = piece(&sb, &y);
        if (!ha || !hb) return ha - hb;          // fewer pieces sorts first
        const int da = all_digits(x), db = all_digits(y);
        const int c = da != db ? (da ? -1 : 1)   // numeric pieces sort before words
                      : da ? compare_digits(x, y) : compare_text(x, y);
        if (c) return c < 0 ? -1 : 1;
    }
}

// ---------------------------------------------------------------- GitHub's list (JSON, read once from end to end)
typedef struct { const char *p, *end; int bad; } Json;
static char peek(Json *j) {
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) j->p++;
    return j->p < j->end ? *j->p : 0;
}
static int take(Json *j, char c) {
    if (j->bad || peek(j) != c) return 0;
    j->p++;
    return 1;
}
static void want(Json *j, char c) { if (!take(j, c)) j->bad = 1; }
// A string into out ("" when it doesn't fit: no name or tag of ours). Only ASCII matters here: other characters written
// as \u.... become '?'.
static void string(Json *j, char *out, size_t size) {
    size_t n = 0;
    int fits = 1;
    want(j, '"');
    for (;;) {
        if (j->bad || j->p >= j->end) { j->bad = 1; break; }
        char c = *j->p++;
        if (c == '"') break;
        if (c == '\\') {
            if (j->p >= j->end) { j->bad = 1; break; }
            c = *j->p++;
            if (c == 'u') {
                if (j->end - j->p < 4) { j->bad = 1; break; }
                unsigned u = 0;
                for (int i = 0; i < 4; i++) {
                    const char h = *j->p++;
                    const int d = digit(h) ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
                    if (d < 0) j->bad = 1;
                    u = u * 16 + (unsigned)(d < 0 ? 0 : d);
                }
                c = u >= 0x20 && u < 0x7F ? (char)u : '?';
            } else if (c == 'n' || c == 'r' || c == 't' || c == 'b' || c == 'f') c = ' ';
        }
        if (n + 1 < size) out[n++] = c; else fits = 0;
    }
    if (size) out[fits && !j->bad ? n : 0] = 0;
}
static void skip(Json *j, int depth) {   // any value
    char none[1];
    if (depth > 32) { j->bad = 1; return; }
    const char c = peek(j);
    if (c == '"') string(j, none, sizeof none);
    else if (c == '{' || c == '[') {
        const char close = c == '{' ? '}' : ']';
        j->p++;
        if (take(j, close)) return;
        do {
            if (c == '{') { string(j, none, sizeof none); want(j, ':'); }
            skip(j, depth + 1);
        } while (take(j, ','));
        want(j, close);
    } else {   // a number, true, false, null
        const char *from = j->p;
        while (j->p < j->end && (digit(*j->p) || (*j->p >= 'a' && *j->p <= 'z') || *j->p == '-' || *j->p == '+' || *j->p == '.' || *j->p == 'E')) j->p++;
        if (j->p == from) j->bad = 1;
    }
}
static int is_true(Json *j) {
    const int yes = peek(j) == 't';
    skip(j, 0);
    return yes;
}
static int ends_with(const char *s, const char *end) {   // (whatever the letters' case, as UpdateVersion's)
    const size_t n = strlen(s), m = strlen(end);
    if (n < m) return 0;
    for (size_t i = 0; i < m; i++) {
        char a = s[n - m + i], b = end[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return 0;
    }
    return 1;
}
// a release's files: is one of them the download?
static int assets(Json *j, const char *suffix) {
    int found = 0;
    if (peek(j) != '[') { skip(j, 0); return 0; }
    j->p++;
    if (take(j, ']')) return 0;
    do {
        want(j, '{');
        if (take(j, '}')) continue;
        do {
            char key[32], name[200];
            string(j, key, sizeof key);
            want(j, ':');
            if (!strcmp(key, "name") && peek(j) == '"') { string(j, name, sizeof name); if (ends_with(name, suffix)) found = 1; }
            else skip(j, 0);
        } while (take(j, ','));
        want(j, '}');
    } while (take(j, ','));
    want(j, ']');
    return found;
}
int release_pick(const char *json, size_t len, const char *installed, const char *suffix, char *tag, size_t tag_size) {
    Json j = { json, json + len, 0 };
    char best[64] = "", url[256];
    want(&j, '[');
    if (!j.bad && !take(&j, ']')) {
        do {
            char t[64] = "";
            int draft = 0, pre = 0, has = 0;
            want(&j, '{');
            if (take(&j, '}')) continue;
            do {
                char key[32];
                string(&j, key, sizeof key);
                want(&j, ':');
                if (!strcmp(key, "tag_name") && peek(&j) == '"') string(&j, t, sizeof t);
                else if (!strcmp(key, "draft")) draft = is_true(&j);
                else if (!strcmp(key, "prerelease")) pre = is_true(&j);
                else if (!strcmp(key, "assets")) has = assets(&j, suffix);
                else skip(&j, 0);
            } while (take(&j, ','));
            want(&j, '}');
            if (j.bad || draft || pre || !has || !release_page(t, url, sizeof url)) continue;
            if (!best[0] || release_compare(t, best) > 0) snprintf(best, sizeof best, "%s", t);
        } while (take(&j, ','));
        want(&j, ']');
    }
    if (j.bad) return -1;
    if (!best[0] || release_compare(best, installed) <= 0) return 0;
    snprintf(tag, tag_size, "%s", best);
    return 1;
}
int release_page(const char *tag, char *url, size_t size) {
    if (!tag[0]) return 0;
    for (const char *c = tag; *c; c++)
        if (!digit(*c) && !(*c >= 'a' && *c <= 'z') && !(*c >= 'A' && *c <= 'Z') && !strchr(".-_+", *c)) return 0;
    const int n = snprintf(url, size, PAGE_URL "%s", tag);
    return n > 0 && (size_t)n < size;
}

// ---------------------------------------------------------------- the check, and what the menu shows
static struct {
    plat_lock lock;                  // (the threads' answers, below)
    const char *state;               // "idle", "checking", "uptodate", "available", "error" (quest_menu.c's names)
    char tag[64], message[160];
    int asked;                       // the player pressed CHECK FOR UPDATES: say what went wrong
    int opening;                     // the browser is being asked
    char version[64];                // this app's ("": not known, so nothing is checked or shown)
    int headset;
} N = { PLAT_LOCK_INIT, "idle", "", "", 0, 0, "", 0 };

static void answer(const char *state, const char *tag, const char *message) {
    plat_lock_take(&N.lock);
    N.state = state;
    snprintf(N.tag, sizeof N.tag, "%s", tag);
    snprintf(N.message, sizeof N.message, "%s", message);
    plat_lock_give(&N.lock);
}
static int check_thread(void *arg) {
    (void)arg;
    const char *url = getenv("HOTD_UPDATE_URL");
    char agent[96], why[120] = "", tag[64] = "", message[160];
    char *body = NULL;
    size_t len = 0;
    snprintf(agent, sizeof agent, "HouseOfTheDeadVR/%s", N.version);
    const int code = release_os_get(url && *url ? url : RELEASES_URL, agent, &body, &len, why, sizeof why);
    int newer = -1;
    if (code == 200 && body) {
        newer = release_pick(body, len, N.version, DOWNLOAD_SUFFIX, tag, sizeof tag);
        if (newer < 0) snprintf(why, sizeof why, "GitHub's answer was not understood");
    } else if (code == 403 || code == 429) snprintf(why, sizeof why, "GitHub's rate limit was reached; try again in an hour");
    else if (code >= 0) snprintf(why, sizeof why, "GitHub answered HTTP %d", code);
    free(body);
    if (newer >= 0) {
        plat_log(PLAT_LOG_INFO, "update check: installed %s, newer: %s", N.version, newer ? tag : "none");
        answer(newer ? "available" : "uptodate", tag, "");
        return 0;
    }
    // (the launch's own look says nothing in the menu when it fails, offline say; port.log has it)
    plat_log(PLAT_LOG_INFO, "update check: %s", why);
    plat_lock_take(&N.lock);
    const int say = N.asked;
    plat_lock_give(&N.lock);
    snprintf(message, sizeof message, "Could not check: %s", why);
    answer(say ? "error" : "idle", "", say ? message : "");
    return 0;
}
static void check(int asked) {
    plat_lock_take(&N.lock);
    N.asked = asked;                 // (pressed while the launch's look is still out: that one answers)
    const int busy = !strcmp(N.state, "checking");
    if (!busy) { N.state = "checking"; N.tag[0] = N.message[0] = 0; }
    plat_lock_give(&N.lock);
    if (!busy && !plat_thread_start(check_thread, NULL)) answer(asked ? "error" : "idle", "", asked ? "Could not check." : "");
}
static int open_thread(void *arg) {
    (void)arg;
    char url[256], tag[64];
    plat_lock_take(&N.lock);
    snprintf(tag, sizeof tag, "%s", N.tag);
    plat_lock_give(&N.lock);
    const int ok = release_page(tag, url, sizeof url) && release_os_open(url);
    plat_log(ok ? PLAT_LOG_INFO : PLAT_LOG_ERROR, "update: %s %s", ok ? "opened" : "could not open", url);
    plat_lock_take(&N.lock);
    // (in a headset the browser is on the PC's screen, behind the game: say where to look)
    snprintf(N.message, sizeof N.message, "%s", !ok ? "Could not open the browser. The download is on hotdvr.roccojuliano.com."
             : N.headset ? "Its page is open in the browser on your PC's screen." : "Its page is open in your browser.");
    N.opening = 0;
    plat_lock_give(&N.lock);
    return 0;
}

void release_notice_start(int headset) {
    const char *v = getenv("HOTD_UPDATE_VERSION");
    snprintf(N.version, sizeof N.version, "%s", v && *v ? v : HOTD_BUILD_VERSION);
    N.headset = headset;
    if (N.version[0]) check(0);
}
const char *release_notice_line(void) {
    static char line[400];
    if (!N.version[0]) return NULL;
    plat_lock_take(&N.lock);
    const char *tag = N.tag[0] == 'v' || N.tag[0] == 'V' ? N.tag + 1 : N.tag;
    snprintf(line, sizeof line, "%s\t%s\t-\t%s\t-\t%s", N.state, tag, N.message, N.version);
    plat_lock_give(&N.lock);
    return line;
}
void release_notice_cmd(const char *cmd) {
    if (!N.version[0]) return;
    plat_lock_take(&N.lock);
    const int offered = !strcmp(N.state, "available"), page = !strcmp(cmd, "update") && offered && !N.opening;
    if (page) N.opening = 1;
    plat_lock_give(&N.lock);
    if (!page) { if (!offered) check(1); return; }
    if (!plat_thread_start(open_thread, NULL)) {
        plat_lock_take(&N.lock);
        N.opening = 0;
        plat_lock_give(&N.lock);
    }
}
