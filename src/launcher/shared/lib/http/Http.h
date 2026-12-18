#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace coop::launcher::http {

struct Result {
    int status = 0;          // 0: no answer
    uint64_t length = 0;     // Content-Length when the server named it
    std::string body;        // without a sink
};

// A GET over WinHTTP (redirects followed: GitHub's assets lie on another host). With length > 0 only the bytes
// [from, from + length) are asked for. A sink takes the body in pieces and stops the transfer by returning false;
// without one the body is kept, up to maxBody bytes. Blocking: call it off the window's thread.
Result Get(const std::string& url, uint64_t from = 0, uint64_t length = 0,
           const std::function<bool(const char*, size_t)>& sink = {}, size_t maxBody = 4 << 20,
           const std::string& headers = "");

}  // namespace coop::launcher::http
