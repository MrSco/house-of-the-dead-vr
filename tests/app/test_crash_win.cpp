// Windows crash reports (src/platform/windows/crash_win.c) with the two modes' switches as 0.8.3 left them: off in
// either file, nothing is collected or sent; switched on, the crash waiting in crash.txt becomes a report. In a files
// folder with letters outside ASCII; the relay is a closed port on this PC, so nothing leaves it.
//   test_crash_win <a folder to work in>
extern "C" {
#include "core/quest_options.h"
#include "core/release_notice.h"
void crash_win_keep_log(const wchar_t *files);
void crash_win_start(const char *files, const int *opt, const char *platform);
}
#include "platform/platform.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <windows.h>

namespace {
int failures = 0;
void check(bool ok, const char *what) {
    if (!ok) std::printf("FAIL %s\n", what), failures++;
}
std::string dir;
void write(const char *name, const std::string &text) { std::ofstream(dir + "/" + name, std::ios::binary) << text; }
std::string read(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
int reports(std::string *last) {
    int n = 0;
    std::error_code none;
    for (auto &e : std::filesystem::directory_iterator(dir + "/crash-reports", none))
        if (e.path().extension() == ".json") n++, *last = e.path().string();
    return n;
}
} // namespace

int main(int argc, char **argv) {
    dir = std::string(argc > 1 ? argv[1] : ".") + "/crash \xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC";
    plat_rmtree(dir.c_str());
    check(!plat_mkdir(dir.c_str()), "the files folder");
    plat_setenv("QUEST_CRASH_URL", "http://127.0.0.1:9/v1/reports");
    const std::string crash = "crash: access violation (0xC0000005), reading 0x8 at HOTDVR.exe+0x10, thread 7 (the main thread)\r\n"
                              "time 2026-12-24T10:00:00Z\r\nbuild-id 0123ABCD\r\nbacktrace:\r\n  #00 pc HOTDVR.exe+0x10\r\n";
    write("crash.txt", crash);
    write("port.log", "files: " + dir + "\ncrash: written to crash.txt (2026-12-24T10:00:00Z, thread 7)\n");
    wchar_t w[1024];
    MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, w, 1024);
    crash_win_keep_log(w);

    static int opt[QOPT_COUNT];   // (kept: the sending thread reads it)
    qoptions_defaults(opt);
    std::string last;
    // each mode's own file says on (as its switch showed), the other's off
    write("options.cfg", "crash_reports=1\r\n"), write("vr-options.cfg", "crash_reports=0\r\n");
    crash_win_start(dir.c_str(), opt, "windows");
    check(!reports(&last) && read(dir + "/crash.txt") == crash, "off in VR: nothing flat either");
    write("options.cfg", "crash_reports=0\r\n"), write("vr-options.cfg", "crash_reports=1\r\n");
    crash_win_start(dir.c_str(), opt, "pcvr");
    check(!reports(&last) && read(dir + "/crash.txt") == crash, "off flat: nothing in VR either");

    // the player switches it on
    check(qoptions_shared_set(dir.c_str(), QOPT_CRASH_REPORTS, 1) == 1, "switched on");
    crash_win_start(dir.c_str(), opt, "windows");
    check(reports(&last) == 1 && read(dir + "/crash.txt").empty(), "on: the crash is a report now");
    const std::string r = read(last);
    check(r.find("0123ABCD") != std::string::npos && r.find("files: <files>") != std::string::npos, "with its build and its log, the folder's path taken out");
    // it is tried (no answer there), and kept for the next start
    const std::string result = dir + "/crash-reports/last-result.txt";
    for (int i = 0; i < 1200 && !plat_exists(result.c_str()); i++) Sleep(100);
    Sleep(200);
    check(read(result).find(": -1") != std::string::npos && reports(&last) == 1, "tried, and kept");

    // the update check's request (release_win.c): no answer is said, not waited for
    char *body = nullptr, why[100] = "";
    size_t n = 0;
    check(release_os_get("http://127.0.0.1:9/releases?per_page=20", "HouseOfTheDeadVR/test", &body, &n, why, sizeof why) == -1 && !body && why[0], "no answer");
    std::printf("no answer: %s\n", why);

    std::printf("%d failures\n", failures);
    std::fflush(stdout);
    if (!failures) plat_rmtree(dir.c_str());
    ExitProcess(UINT(failures != 0));
}
