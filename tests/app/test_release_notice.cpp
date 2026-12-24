// The desktop apps' "a newer version is out" (src/core/release_notice.c): the order of versions and the choice of release
// are the Quest updater's (tools/updater_test has the same cases), GitHub's list is read whatever is in it, and the menu
// is told nothing when the launch's own look fails. The network, the browser and the threads are stand-ins.
#include "core/release_notice.h"
#include "platform/platform.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
int failures = 0, runs = 0;
void check(bool ok, const std::string &what) {
    runs++;
    if (!ok) std::printf("FAIL %s\n", what.c_str()), failures++;
}
int sign(int v) { return v < 0 ? -1 : v > 0; }

struct Rel { const char *tag; bool pre, draft; std::vector<const char *> files; };
std::string list(const std::vector<Rel> &rs) {
    std::string s = "[";
    for (const Rel &r : rs) {
        if (s.size() > 1) s += ",\n ";
        // (as GitHub writes them: a name of its own, an author with fields, and notes that quote anything at all)
        s += "{\"url\":\"https://x/1\",\"id\":12345,\"author\":{\"login\":\"a\",\"tag_name\":\"v99.0.0\",\"site_admin\":false},\"tag_name\":\"";
        s += r.tag;
        s += "\",\"name\":\"House of the Dead \\u2014 VR\",\"draft\":" + std::string(r.draft ? "true" : "false") + ", \"prerelease\" : " + (r.pre ? "true" : "false");
        s += ",\"assets\":[";
        for (size_t i = 0; i < r.files.size(); i++)
            s += std::string(i ? "," : "") + "{\"size\":1.5e+3,\"uploader\":{\"name\":\"evil-mac.zip\"},\"label\":null,\"name\":\"" + r.files[i] + "\",\"digest\":\"sha256:00\"}";
        s += "],\"body\":\"Notes: \\\"tag_name\\\":\\\"v98.0.0\\\", {[ \\\\ \\r\\n\\t \xE2\x9C\x93 \",\"reactions\":{\"+1\":0,\"a\":[1,[2,{}],[]]}}";
    }
    return s + "]";
}
std::string pick(const std::string &json, const char *installed, const char *suffix = "-mac.zip") {
    char tag[64] = "";
    const int r = release_pick(json.data(), json.size(), installed, suffix, tag, sizeof tag);
    return r < 0 ? "bad" : r == 0 ? "none" : tag;
}

// ---- the stand-ins
std::vector<std::pair<int (*)(void *), void *>> waiting;   // threads started, run by run()
int http_code = 200;
std::string http_body, http_why, asked_url, asked_agent, opened;
bool browser_ok = true;
void run() {
    auto now = std::move(waiting);
    waiting.clear();
    for (auto &t : now) t.first(t.second);
}
std::string field(int i) {   // of the menu's line
    const char *l = release_notice_line();
    std::string s = l ? l : "(none)";
    for (; i > 0; i--) { const size_t t = s.find('\t'); s = t == std::string::npos ? "" : s.substr(t + 1); }
    return s.substr(0, s.find('\t'));
}
void version(const char *v) {
#ifdef _WIN32
    _putenv_s("HOTD_UPDATE_VERSION", v);
#else
    setenv("HOTD_UPDATE_VERSION", v, 1);
#endif
}
} // namespace

extern "C" {
void plat_log(int, const char *, ...) {}
void plat_lock_take(plat_lock *) {}
void plat_lock_give(plat_lock *) {}
plat_thread *plat_thread_start(int (*fn)(void *), void *data) {
    static int t;
    waiting.emplace_back(fn, data);
    return reinterpret_cast<plat_thread *>(&t);
}
int release_os_get(const char *url, const char *agent, char **body, size_t *len, char *why, size_t n) {
    asked_url = url, asked_agent = agent;
    std::snprintf(why, n, "%s", http_why.c_str());
    *body = nullptr, *len = 0;
    if (http_code < 0) return -1;
    *body = static_cast<char *>(std::malloc(http_body.size() + 1));
    std::memcpy(*body, http_body.c_str(), http_body.size() + 1);
    *len = http_body.size();
    return http_code;
}
int release_os_open(const char *url) { opened = url; return browser_ok; }
}

int main() {
    // the order (UpdateVersionTest.java's)
    static const char *const lt[][2] = {{"v0.3.0", "v0.4.0"}, {"0.4.9", "0.4.10"}, {"v0.4.0", "0.5"}, {"0.4.1-test.1", "0.4.1"},
        {"0.4.1-test.1", "0.4.1-test.2"}, {"0.4.1-test.2", "0.4.1-test.10"}, {"0.4.1-rc.1", "0.4.1-test.1"}, {"0.4.1-1", "0.4.1-alpha"},
        {"0.4.1-test", "0.4.1-test.1"}, {"0.4.0", "0.4.1-test.1"}, {"0.9", "0.10"}, {"1.0.0", "1.0.1"}, {"v0.8.3", "v0.8.4"}};
    for (auto &p : lt) {
        check(sign(release_compare(p[0], p[1])) == -1, std::string(p[0]) + " < " + p[1]);
        check(sign(release_compare(p[1], p[0])) == 1, std::string(p[1]) + " > " + p[0]);
    }
    static const char *const same[][2] = {{"v0.4.0", "0.4.0"}, {"0.4", "0.4.0"}, {"V1.2.3", "1.2.3+build5"}, {" v0.4.0 ", "0.4.0"}, {"0.4.1-test.1", "0.4.1-test.01"}};
    for (auto &p : same) check(release_compare(p[0], p[1]) == 0, std::string(p[0]) + " == " + p[1]);

    // the choice
    const char *mac = "house-of-the-dead-vr-1-mac.zip", *win = "house-of-the-dead-vr-1-windows-x64.zip", *apk = "house-of-the-dead-vr-1.apk";
    const std::string rs = list({{"v0.4.2-test.1", true, false, {mac, win}}, {"v0.4.3", false, true, {mac, win}}, {"v0.4.1", false, false, {apk, win, mac}},
                                 {"v0.4.0", false, false, {mac, win}}, {"v0.4.4", false, false, {apk}}, {"v0.4.5", false, false, {}}, {"v0.4.6", false, false, {win}}});
    check(pick(rs, "0.4.0") == "v0.4.1", "a release: drafts, pre-releases and those without this download skipped");
    check(pick(rs, "0.4.0", "-windows-x64.zip") == "v0.4.6", "another platform's own newest");
    check(pick(rs, "0.4.1") == "none", "up to date");
    check(pick(rs, "0.4.2-test.1") == "none", "a test build installed: no older release");
    check(pick(list({{"v0.4.2", false, false, {mac}}}), "0.4.2-test.1") == "v0.4.2", "the release of the test build installed");
    check(pick(list({{"v0.4.9", false, false, {"X-MAC.ZIP"}}}), "0.4.0") == "v0.4.9", "a file's name in capitals");
    check(pick(list({{"v0.4.9", false, false, {"x-mac.zip.sha256"}}}), "0.4.0") == "none", "a name that only holds the ending");
    check(pick(list({{"v0.4.10", false, false, {mac}}, {"v0.4.9", false, false, {mac}}}), "0.4.0") == "v0.4.10", "the newest first in the list");
    check(pick(list({{"v0.4.9", false, false, {mac}}, {"v0.4.10", false, false, {mac}}}), "0.4.0") == "v0.4.10", "the newest last in the list");
    check(pick(list({{"v9/../../x", false, false, {mac}}}), "0.4.0") == "none", "a tag that is no tag of ours");
    check(pick("[]", "0.4.0") == "none" && pick(" [ ] ", "0.4.0") == "none", "no releases");
    // answers that are no list: said to be bad, never read past
    for (const char *bad : {"", "{\"message\":\"Not Found\"}", "<html>", "[", "[{", "[{\"tag_name\"", "[{\"tag_name\":\"v9.0.0", "[{\"tag_name\":\"\\u00", "[1]", "[{\"a\":}]"})
        check(pick(bad, "0.4.0") == "bad", std::string("not a list: ") + bad);
    check(pick("[{\"a\":" + std::string(100000, '[') + "]", "0.4.0") == "bad", "nested too deep");
    for (size_t n = 0; n < rs.size(); n++) check(pick(rs.substr(0, n), "0.4.0") == "bad", "cut short");

    char url[256];
    check(release_page("v0.8.3", url, sizeof url) && !std::strcmp(url, "https://github.com/MrSco/house-of-the-dead-vr/releases/tag/v0.8.3"), "a release's page");
    check(!release_page("", url, sizeof url) && !release_page("v1 & calc", url, sizeof url) && !release_page("v1/x", url, sizeof url), "no page for a strange tag");

    // the launch's look, for the menu (this platform's download)
    const std::string news = list({{"v0.9.0", false, false, {mac, win}}});
    check(release_notice_line() == nullptr, "nothing before the start");
    version("0.8.3");
    http_code = -1, http_why = "no internet connection";
    release_notice_start(0);
    check(field(0) == "checking", "checking");
    run();
    check(asked_url == "https://api.github.com/repos/MrSco/house-of-the-dead-vr/releases?per_page=20" && asked_agent == "HouseOfTheDeadVR/0.8.3", "what is asked");
    check(field(0) == "idle" && field(3).empty() && field(4) == "-" && field(5) == "0.8.3", "offline at the start: quiet");
    release_notice_cmd("check");
    run();
    check(field(0) == "error" && field(3) == "Could not check: no internet connection", "offline and asked: said");
    release_notice_start(0);
    release_notice_cmd("check");
    check(waiting.size() == 1, "asked during the launch's look: no second one");
    run();
    check(field(0) == "error", "...and what failed is said");
    http_code = 403;
    release_notice_cmd("check");
    run();
    check(field(3).find("rate limit") != std::string::npos, "GitHub's limit");
    http_code = 200, http_body = "<html>a hotel's sign-in page</html>";
    release_notice_start(0);
    run();
    check(field(0) == "idle", "not GitHub's answer at the start: quiet");
    http_body = list({{"v0.8.3", false, false, {mac, win}}});
    release_notice_cmd("check");
    run();
    check(field(0) == "uptodate" && field(1).empty(), "up to date");
    http_body = news;
    release_notice_cmd("update");
    check(waiting.size() == 1, "nothing to open yet: a check");
    run();
    check(field(0) == "available" && field(1) == "0.9.0" && field(3).empty(), "a newer version");
    release_notice_cmd("check");
    check(waiting.empty(), "found: not asked again");
    release_notice_cmd("update");
    release_notice_cmd("update");
    check(waiting.size() == 1, "one browser at a time");
    run();
    check(opened == "https://github.com/MrSco/house-of-the-dead-vr/releases/tag/v0.9.0", "the page opened");
    check(field(0) == "available" && field(3) == "Its page is open in your browser.", "...and said");
    browser_ok = false;
    release_notice_cmd("update");
    run();
    check(field(3).find("hotdvr.roccojuliano.com") != std::string::npos, "no browser: where to look");
    browser_ok = true;
    release_notice_start(1);
    run();
    release_notice_cmd("update");
    run();
    check(field(3).find("PC's screen") != std::string::npos, "in a headset: where the page is");
    release_notice_start(0);   // (the app quits here with its check still out: nothing waits for it)

    std::printf("%d of %d checks failed\n", failures, runs);
    return failures != 0;
}
