// release_notice.h on Windows: GitHub's list of releases with WinHTTP, the release's page in the player's browser
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "release_notice.h"

#define ANSWER_MAX (8u << 20)

static void reason(char *why, size_t n) {
    const DWORD e = GetLastError();
    if (e == ERROR_WINHTTP_NAME_NOT_RESOLVED || e == ERROR_WINHTTP_CANNOT_CONNECT) snprintf(why, n, "no internet connection");
    else if (e == ERROR_WINHTTP_TIMEOUT) snprintf(why, n, "the connection timed out");
    else snprintf(why, n, "the connection failed (%lu)", (unsigned long)e);
}
int release_os_get(const char *url, const char *agent, char **body, size_t *len, char *why, size_t why_size) {
    wchar_t wurl[1024], wagent[96], host[256], path[1024], extra[512];
    *body = NULL;
    *len = 0;
    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 1024) || !MultiByteToWideChar(CP_UTF8, 0, agent, -1, wagent, 96)) {
        snprintf(why, why_size, "a bad address");
        return -1;
    }
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 512;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 512;   // ("?per_page=20")
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) { snprintf(why, why_size, "a bad address"); return -1; }
    wcscat_s(path, 1024, extra);
    int code = -1;
    HINTERNET s = WinHttpOpen(wagent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : NULL;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
    int ok = r != NULL;
    if (ok) WinHttpSetTimeouts(r, 10000, 10000, 15000, 20000);
    ok = ok && WinHttpSendRequest(r, L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n", (DWORD)-1L,
                                  WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
         && WinHttpReceiveResponse(r, NULL);
    DWORD st = 0, sz = sizeof st;
    ok = ok && WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st, &sz,
                                   WINHTTP_NO_HEADER_INDEX);
    if (!ok) reason(why, why_size);
    char *b = NULL;
    size_t n = 0, cap = 0;
    while (ok) {
        if (cap - n < 32768) {
            cap = cap ? cap * 2 : 262144;
            char *more = cap <= 2 * (size_t)ANSWER_MAX ? realloc(b, cap) : NULL;
            if (!more) { snprintf(why, why_size, "GitHub's answer is too large"); ok = 0; break; }
            b = more;
        }
        DWORD got = 0;
        if (!WinHttpReadData(r, b + n, (DWORD)(cap - n - 1), &got)) { reason(why, why_size); ok = 0; break; }
        if (!got) break;
        n += got;
    }
    if (ok) { b[n] = 0; *body = b; *len = n; code = (int)st; }
    else free(b);
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return code;
}

// (on a thread of its own: starting a browser can take seconds, and a headset's frames don't wait)
int release_os_open(const char *url) {
    wchar_t w[512], dir[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, w, 512)) return 0;
    const HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);   // (a shell extension may need it)
    SHELLEXECUTEINFOW x;
    memset(&x, 0, sizeof x);
    x.cbSize = sizeof x;
    x.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;   // (this thread ends right after)
    x.lpVerb = L"open";
    x.lpFile = w;
    // (not this process's folder, the files folder: a browser started there would hold it, and the app's folder
    // couldn't be replaced by the new version's while it is open)
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    x.lpDirectory = n && n < MAX_PATH ? dir : NULL;
    x.nShow = SW_SHOWNORMAL;
    const BOOL ok = ShellExecuteExW(&x);
    if (SUCCEEDED(com)) CoUninitialize();
    return ok != 0;
}
