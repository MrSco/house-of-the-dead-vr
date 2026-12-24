// "A newer version is out", for the desktop apps (HOTDVR.exe, flat and in a headset; the Mac app): one look at this
// project's GitHub releases a launch, and the SYSTEM tab says so with a button that opens the release's page in the
// browser. A notice only: nothing is downloaded or installed. (The Quest, Steam Frame and Android phones have an
// updater instead, src/quest/java Updater; the App Store apps are updated by TestFlight.) docs/vr.md, "Updates".
//
// The order of versions and the choice of release are UpdateVersion.java's, for official releases alone.
//
// env.txt (tests): HOTD_UPDATE_VERSION=0.8.0 is taken as this app's version; HOTD_UPDATE_URL=... is asked instead of
// GitHub's list of releases.
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- the rules
// Below 0 when version a is older than b, 0 the same, above 0 newer: "v0.8.4", "0.8.4-test.1" (before its release)
int release_compare(const char *a, const char *b);
// The newest official release (no draft, no pre-release) in GitHub's list of releases that is newer than `installed` and
// has a file whose name ends in `suffix` ("-mac.zip"): 1 and its tag; 0 none; -1 when the text is no such list
int release_pick(const char *json, size_t len, const char *installed, const char *suffix, char *tag, size_t tag_size);
// The release's page on GitHub; 0 for a tag that is none of ours (only letters, digits, '.', '-', '_' and '+')
int release_page(const char *tag, char *url, size_t size);

// ---- the app's side (all on the thread that draws the menu; the network and the browser run on threads of their own)
void release_notice_start(int headset);         // at start, env.txt read: the launch's one look, quiet when it fails
// The menu's status line (quest_menu.h, QMenuHost.update), or NULL when this build doesn't know its own version
const char *release_notice_line(void);
void release_notice_cmd(const char *cmd);       // "check" (what fails is said this time), "update": the page, opened

// ---- what each platform gives (platform/windows/release_win.c, platform/apple/release_mac.m). Both may block.
// GET: the HTTP status and the body (malloc'd, a 0 after it), or -1 and a few words on why
int release_os_get(const char *url, const char *agent, char **body, size_t *len, char *why, size_t why_size);
int release_os_open(const char *url);           // the browser; 0 when it could not

#ifdef __cplusplus
}
#endif
