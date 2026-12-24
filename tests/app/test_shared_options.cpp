// HOTDVR.exe's settings files (src/core/quest_options.c), in a folder whose name has accented, Greek and Japanese
// letters: Crash reports is one switch in options.cfg (the screen) and vr-options.cfg (a headset), off when either
// file has it off, and every other line stays each file's own. On Windows this program has HOTDVR.exe's manifest, and
// the folder is checked through Windows' wide calls: the C and C++ file functions take its UTF-8 paths.
//   test_shared_options <a folder to work in>
extern "C" {
#include "core/quest_options.h"
}
#include "platform/platform.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
int failures = 0;
void check(bool ok, const char *what) {
    if (!ok) std::printf("FAIL %s\n", what), failures++;
}
// "Spiele José Ωμέγα 日本語"
const char *const kName = "Spiele Jos\xC3\xA9 \xCE\xA9\xCE\xBC\xCE\xAD\xCE\xB3\xCE\xB1 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E";
std::string dir, flat, vr;

bool there(const std::string &path) {   // by the system's own names
#ifdef _WIN32
    wchar_t w[1024];
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, w, 1024) && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
#else
    return plat_exists(path.c_str()) != 0;
#endif
}
void write(const std::string &path, const char *text) {
    std::remove(path.c_str());
    if (!text) return;
    FILE *f = std::fopen(path.c_str(), "w");
    check(f != nullptr, "a settings file made");
    if (f) std::fputs(text, f), std::fclose(f);
}
std::string read(const std::string &path) {
    std::ifstream f(path);
    return {std::istreambuf_iterator<char>(f), {}};
}
bool on() { return qoptions_shared_on(dir.c_str(), QOPT_CRASH_REPORTS) != 0; }
int set(int v) { return qoptions_shared_set(dir.c_str(), QOPT_CRASH_REPORTS, v); }
} // namespace

int main(int argc, char **argv) {
    const std::string root = argc > 1 ? argv[1] : ".";
    dir = root + "/" + kName;
    plat_rmtree(dir.c_str());
    check(!plat_mkdir(dir.c_str()) && there(dir), "the folder");
    flat = dir + "/options.cfg", vr = dir + "/vr-options.cfg";

    // ---- the C and C++ file functions in it
#ifdef _WIN32
    check(GetACP() == CP_UTF8, "HOTDVR.exe's manifest: UTF-8 char strings");
#endif
    const std::string a = dir + "/\xE9\x8A\x83.bin", b = dir + "/\xC3\xBC.bin";
    {
        std::ofstream f(a, std::ios::binary);   // (the scores: tools/common/nvram.h)
        f << "gun";
    }
    check(there(a) && read(a) == "gun", "std::ofstream and std::ifstream");
    check(std::filesystem::exists(a) && std::filesystem::file_size(a) == 3, "std::filesystem");
    check(!std::rename(a.c_str(), b.c_str()) && !there(a) && there(b), "rename");
    check(!std::remove(b.c_str()) && !there(b), "remove");

    // ---- the settings are kept
    int v[QOPT_COUNT], w[QOPT_COUNT];
    qoptions_defaults(v);
    v[QOPT_VOLUME] = 35;
    v[QOPT_WORLD] = 120;
    check(qoptions_save(flat.c_str(), v) && there(flat) && !there(flat + ".tmp"), "saved");
    v[QOPT_VOLUME] = 40;
    check(qoptions_save(flat.c_str(), v) != 0, "saved over the old ones");
    qoptions_load(flat.c_str(), w);
    check(w[QOPT_VOLUME] == 40 && w[QOPT_WORLD] == 120, "and read back");

    // ---- one switch: off in either file is off
    static const struct { const char *flat, *vr; bool on; const char *what; } start[] = {
        {nullptr, nullptr, true, "a new player: on"},
        {"crash_reports=1\n", nullptr, true, "never in VR: on"},
        {"crash_reports=0\n", nullptr, false, "off flat, never in VR: off"},
        {nullptr, "crash_reports=0\n", false, "off in VR, never flat: off"},
        {"crash_reports=1\n", "crash_reports=1\n", true, "on in both: on"},
        {"crash_reports=0\n", "crash_reports=1\n", false, "0.8.3's two switches disagree: off"},
        {"crash_reports=1\n", "crash_reports=0\n", false, "...the other way round: off"},
        {"crash_reports=0\n", "crash_reports=0\n", false, "off in both: off"},
        {"game_volume=50\n", "gun_pitch=3\n", true, "files that don't have it: on"},
        {"crash_reports=1\ncrash_reports=0\n", nullptr, false, "twice in a file: the last counts"},
    };
    for (auto &s : start) {
        write(flat, s.flat), write(vr, s.vr);
        check(on() == s.on, s.what);
        // whatever they were, the switch then turns it really on, and really off
        check(set(1) == 1 && on(), "switched on: on in both");
        check(set(0) == 0 && !on(), "switched off");
        write(flat, nullptr);
        check(!on(), "...in the VR file too");
        write(flat, s.flat), write(vr, s.vr);
        set(0);
        write(vr, nullptr);
        check(!on(), "...and in the flat one");
    }

    // ---- the other lines stay (a later version's too), and what a file doesn't have isn't added
    const std::string longer(400, 'x');
    write(flat, ("# mine\ncabinet_crosshair=1\ncrash_reports=0\nlater_crash_reports=0\nnew_setting=7\nlong=" + longer + "\ngame_volume=20").c_str());
    write(vr, nullptr);
    check(set(1) == 1, "on again");
    check(read(flat) == "# mine\ncabinet_crosshair=1\nlater_crash_reports=0\nnew_setting=7\nlong=" + longer + "\ngame_volume=20\ncrash_reports=1\n", "every other line kept");
    check(!there(vr), "no VR file made when there is nothing to say in it");
    write(flat, "crash_reports=1");   // (no line end)
    check(set(0) == 0 && read(flat) == "crash_reports=0\n" && read(vr) == "crash_reports=0\n", "one line each");
    qoptions_load(vr.c_str(), w);
    qoptions_defaults(v);
    v[QOPT_CRASH_REPORTS] = 0;
    bool rest = true;
    for (int i = 0; i < QOPT_COUNT; i++) rest = rest && v[i] == w[i];
    check(rest, "the other mode's settings: still the defaults");

    // ---- a file that can't be read or written: never on by mistake
    write(flat, "crash_reports=1\n"), write(vr, nullptr);
    plat_mkdir(vr.c_str());                // (a folder in its place: there, but no file to open)
    check(!on(), "a file there that can't be read: off");
    check(set(1) == 0, "switched on, but one file couldn't take it: still off");
    plat_rmtree(vr.c_str());

    check(!plat_rmtree(dir.c_str()) && !there(dir), "the folder gone");
    std::printf("%d failures\n", failures);
    return failures != 0;
}
