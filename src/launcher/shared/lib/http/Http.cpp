#include "shared/lib/http/Http.h"

#include <windows.h>
#include <winhttp.h>

#include <vector>

#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::launcher::http {

namespace {
struct Handle {
    HINTERNET h = nullptr;
    ~Handle() {
        if (h) WinHttpCloseHandle(h);
    }
};
}  // namespace

Result Get(const std::string& url, uint64_t from, uint64_t length, const std::function<bool(const char*, size_t)>& sink,
           size_t maxBody, const std::string& headers) {
    Result r;
    std::wstring wurl = Utf8ToWide(url);
    URL_COMPONENTS u{sizeof u};
    wchar_t host[256] = {}, path[2048] = {};
    u.lpszHostName = host, u.dwHostNameLength = 256;
    u.lpszUrlPath = path, u.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &u)) return r;
    std::wstring object = path;
    if (u.lpszExtraInfo && u.dwExtraInfoLength) object.append(u.lpszExtraInfo, u.dwExtraInfoLength);

    std::wstring agent = L"SA-COOP-Launcher/" + Utf8ToWide(COOP_VERSION_STR);
    Handle ses{WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!ses.h)  // Windows before 8.1 has no automatic proxy
        ses.h = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses.h) return r;
    // GitHub takes TLS 1.2 only, which Windows 7 does not offer by default
    DWORD tls = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(ses.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls, sizeof tls);
    WinHttpSetTimeouts(ses.h, 15000, 15000, 30000, 60000);
    Handle con{WinHttpConnect(ses.h, host, u.nPort, 0)};
    if (!con.h) return r;
    Handle req{WinHttpOpenRequest(con.h, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                  u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)};
    if (!req.h) return r;
    std::string head = headers;
    if (length) head += Format("Range: bytes=%llu-%llu\r\n", (unsigned long long)from, (unsigned long long)(from + length - 1));
    std::wstring wh = Utf8ToWide(head);
    if (!WinHttpSendRequest(req.h, wh.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : wh.c_str(), (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr)) {
        LOGW("HTTP %s: no answer (%lu)", url.c_str(), GetLastError());
        return r;
    }
    DWORD status = 0, size = sizeof status;
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
    r.status = (int)status;
    wchar_t lenText[32] = {};
    size = sizeof lenText;
    if (WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, lenText, &size, nullptr)) r.length = _wcstoui64(lenText, nullptr, 10);
    std::vector<char> buf(64 * 1024);
    DWORD n = 0;
    while (WinHttpReadData(req.h, buf.data(), (DWORD)buf.size(), &n) && n > 0) {
        if (sink) {
            if (!sink(buf.data(), n)) break;
        } else {
            r.body.append(buf.data(), n);
            if (r.body.size() > maxBody) break;
        }
    }
    return r;
}

}  // namespace coop::launcher::http
