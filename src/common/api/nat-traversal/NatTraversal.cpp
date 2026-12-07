#include "common/api/nat-traversal/NatTraversal.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <poll.h>
#include <curl/curl.h>
#include <chrono>
#endif

#include <cstdlib>
#include <cctype>

#include <algorithm>
#include <cstring>
#include <random>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::nat {

#ifdef _WIN32
using NatSocket = SOCKET;
using SocketLength = int;
constexpr NatSocket kInvalidSocket = INVALID_SOCKET;
#else
using NatSocket = int;
using SocketLength = socklen_t;
constexpr NatSocket kInvalidSocket = -1;
#endif

static void CloseSocket(NatSocket socket) {
    if (socket == kInvalidSocket) return;
#ifdef _WIN32
    closesocket(socket);
#else
    close(socket);
#endif
}

// ============================================================================ helpers
std::string IpToString(uint32_t ipNet) {
    const uint8_t* b = (const uint8_t*)&ipNet;
    return Format("%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

std::string Endpoint::ToString() const { return IpToString(ip) + ":" + std::to_string(port); }
std::string Endpoint::ForLog() const { return IpForLog(ip) + ":" + std::to_string(port); }

bool Endpoint::Parse(const std::string& s, Endpoint& out) {
    size_t colon = s.rfind(':');
    if (colon == std::string::npos) return false;
    in_addr a{};
    if (inet_pton(AF_INET, s.substr(0, colon).c_str(), &a) != 1) return false;
    int port = atoi(s.c_str() + colon + 1);
    if (port <= 0 || port > 65535) return false;
    out.ip = a.s_addr;
    out.port = (uint16_t)port;
    return true;
}

static void EnsureWinsock() {
#ifdef _WIN32
    static const bool done = [] {
        WSADATA wsa{};
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    (void)done;
#endif
}

uint32_t LocalIp() {
    EnsureWinsock();
    NatSocket s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kInvalidSocket) return 0;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &to.sin_addr);
    uint32_t ip = 0;
    // connect() on UDP sends nothing, it only selects the outgoing interface
    if (connect(s, (sockaddr*)&to, sizeof(to)) == 0) {
        sockaddr_in me{};
        SocketLength len = sizeof(me);
        if (getsockname(s, (sockaddr*)&me, &len) == 0) ip = me.sin_addr.s_addr;
    }
    CloseSocket(s);
    return ip;
}

bool IsPrivateIp(uint32_t ipNet) {
    uint32_t ip = ntohl(ipNet);
    return (ip >> 24) == 10 || (ip >> 20) == (172 << 4 | 1) || (ip >> 16) == (192 << 8 | 168) ||
           (ip >> 22) == ((100 << 2) | 1) /* 100.64/10 */ || (ip >> 24) == 127 || ip == 0;
}

bool IsPublicIp(uint32_t ipNet) {
    uint32_t ip = ntohl(ipNet);
    return !IsPrivateIp(ipNet) && (ip >> 16) != (169 << 8 | 254) && (ip >> 28) < 14;  // link-local, 224/4 and up
}

std::string IpForLog(uint32_t ipNet) {
    const uint8_t* b = (const uint8_t*)&ipNet;
    return IsPublicIp(ipNet) ? Format("%u.%u.x.x", b[0], b[1]) : IpToString(ipNet);
}

std::string IpForLog(const std::string& ip) {
    in_addr a{};
    return inet_pton(AF_INET, ip.c_str(), &a) == 1 ? IpForLog(a.s_addr) : ip;
}

static std::string Lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// Extracts the text of the first <tag>...</tag> after `from`.
static std::string XmlTag(const std::string& xml, const std::string& tag, size_t from = 0, size_t* endPos = nullptr) {
    std::string open = "<" + tag + ">", close = "</" + tag + ">";
    // tags may carry namespace prefixes, so search case-insensitively for the local name
    std::string lx = Lower(xml), lo = Lower(open), lc = Lower(close);
    size_t a = lx.find(lo, from);
    if (a == std::string::npos) {
        // try any prefix: ":tag>"
        size_t p = lx.find(":" + Lower(tag) + ">", from);
        if (p == std::string::npos) return "";
        a = lx.rfind('<', p);
        if (a == std::string::npos) return "";  // a router's broken answer: substr threw and ended the server
        lo = lx.substr(a, p + tag.size() + 2 - a);
        lc = "</" + lo.substr(1);
    }
    size_t b = lx.find(lc, a + lo.size());
    if (b == std::string::npos) return "";
    if (endPos) *endPos = b + lc.size();
    return Trim(xml.substr(a + lo.size(), b - a - lo.size()));
}

// ============================================================================ minimal HTTP over TCP (for the router)
struct Url {
    std::string host, path = "/";
    uint16_t port = 80;
};

static bool ParseUrl(const std::string& url, Url& u) {
    std::string s = url;
    size_t p = s.find("://");
    if (p != std::string::npos) s = s.substr(p + 3);
    size_t slash = s.find('/');
    std::string hostport = slash == std::string::npos ? s : s.substr(0, slash);
    u.path = slash == std::string::npos ? "/" : s.substr(slash);
    size_t colon = hostport.find(':');
    u.host = colon == std::string::npos ? hostport : hostport.substr(0, colon);
    u.port = colon == std::string::npos ? 80 : (uint16_t)atoi(hostport.c_str() + colon + 1);
    return !u.host.empty();
}

#ifdef _WIN32
static std::string RawHttp(const Url& u, const std::string& request, int timeoutMs) {
    EnsureWinsock();
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(u.host.c_str(), std::to_string(u.port).c_str(), &hints, &res) != 0 || !res) return "";
    NatSocket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    DWORD to = (DWORD)timeoutMs;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&to, sizeof(to));
    std::string out;
    if (connect(s, res->ai_addr, (int)res->ai_addrlen) == 0) {
        send(s, request.data(), (int)request.size(), 0);
        char buf[4096];
        int n;
        while ((n = recv(s, buf, sizeof(buf), 0)) > 0) {
            out.append(buf, n);
            if (out.size() > 512 * 1024) break;
        }
    }
    CloseSocket(s);
    freeaddrinfo(res);
    return out;
}

static std::string HttpBody(const std::string& resp, int* status = nullptr) {
    if (status) *status = resp.size() > 12 ? atoi(resp.c_str() + 9) : 0;
    size_t p = resp.find("\r\n\r\n");
    if (p == std::string::npos) return "";
    std::string headers = Lower(resp.substr(0, p));
    std::string body = resp.substr(p + 4);
    if (headers.find("transfer-encoding: chunked") != std::string::npos) {
        std::string out;
        size_t i = 0;
        while (i < body.size()) {
            size_t e = body.find("\r\n", i);
            if (e == std::string::npos) break;
            size_t len = strtoul(body.substr(i, e - i).c_str(), nullptr, 16);
            if (len == 0 || len > body.size() - (e + 2)) break;  // a length past the end wrapped i in 32 bits
            out += body.substr(e + 2, len);
            i = e + 2 + len + 2;
        }
        return out;
    }
    return body;
}

#endif

// ============================================================================ UPnP IGD
static std::vector<std::string> SsdpDiscover(int timeoutMs) {
    EnsureWinsock();
    std::vector<std::string> locations;
    NatSocket s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kInvalidSocket) return locations;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = LocalIp();  // send from the interface that has the default route
    bind(s, (sockaddr*)&local, sizeof(local));
    int ttl = 2;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (const char*)&ttl, sizeof(ttl));
    sockaddr_in mc{};
    mc.sin_family = AF_INET;
    mc.sin_port = htons(1900);
    inet_pton(AF_INET, "239.255.255.250", &mc.sin_addr);
    const char* targets[] = {"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                             "urn:schemas-upnp-org:service:WANIPConnection:1",
                             "urn:schemas-upnp-org:service:WANPPPConnection:1",
                             "urn:schemas-upnp-org:device:InternetGatewayDevice:2"};
    for (const char* st : targets) {
        std::string msg = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nST: ") + st +
                          "\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\n\r\n";
        sendto(s, msg.data(), (int)msg.size(), 0, (sockaddr*)&mc, sizeof(mc));
    }
    uint64_t end = NowMs() + (uint64_t)timeoutMs;
    char buf[2048];
    while (NowMs() < end) {
#ifdef _WIN32
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(s, &fds);
        timeval tv{0, 100 * 1000};
        if (select(0, &fds, nullptr, nullptr, &tv) <= 0) continue;
#else
        pollfd fd{s, POLLIN, 0};
        if (poll(&fd, 1, 100) <= 0 || !(fd.revents & POLLIN))
            continue;
#endif
        int n = recv(s, buf, sizeof(buf) - 1, 0);
        if (n <= 0) continue;
        buf[n] = 0;
        std::string resp(buf), low = Lower(resp);
        size_t p = low.find("\r\nlocation:");
        if (p == std::string::npos) continue;
        size_t e = resp.find("\r\n", p + 2);
        std::string loc = Trim(resp.substr(p + 11, e - p - 11));
        if (std::find(locations.begin(), locations.end(), loc) == locations.end()) locations.push_back(loc);
    }
    CloseSocket(s);
    return locations;
}

#ifndef _WIN32
static HttpResponse CurlRequest(
    const std::string& method,
    const std::string& url,
    const std::string& body,
    const std::string& headers,
    int timeoutMs,
    bool direct,
    size_t bodyLimit
);
#endif

static std::string Soap(const UpnpResult& r, const std::string& action, const std::string& args, int* status) {
    Url u;
    ParseUrl(r.controlUrl, u);
    std::string body = "<?xml version=\"1.0\"?>\r\n"
                       "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                       "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
                       "<u:" + action + " xmlns:u=\"" + r.serviceType + "\">" + args + "</u:" + action +
                       "></s:Body></s:Envelope>\r\n";
#ifdef _WIN32
    std::string req = "POST " + u.path + " HTTP/1.1\r\nHost: " + u.host + ":" + std::to_string(u.port) +
                      "\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + r.serviceType + "#" + action +
                      "\"\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    return HttpBody(RawHttp(u, req, 4000), status);
#else
    auto response = CurlRequest(
        "POST", r.controlUrl, body,
        "Content-Type: text/xml; charset=utf-8\r\nSOAPAction: \"" +
            r.serviceType + "#" + action + "\"\r\n",
        4000, true, 512 * 1024
    );

    if (status) *status = response.status;
    return response.body;
#endif
}

UpnpResult UpnpMapPort(uint16_t port, const std::string& description) {
    UpnpResult r;
    uint32_t local = LocalIp();
    if (!local) {
        r.error = "нет сетевого подключения";
        return r;
    }
    auto locations = SsdpDiscover(2500);
    if (locations.empty()) {
        r.error = "роутер с UPnP не найден (UPnP выключен в настройках роутера?)";
        return r;
    }
    for (auto& loc : locations) {
        Url u;
        if (!ParseUrl(loc, u)) continue;
#ifdef _WIN32
        std::string req = "GET " + u.path + " HTTP/1.1\r\nHost: " + u.host + ":" + std::to_string(u.port) +
                          "\r\nConnection: close\r\n\r\n";
        std::string xml = HttpBody(RawHttp(u, req, 3000));
#else
        auto response = CurlRequest(
            "GET", loc, "", "", 3000, true, 512 * 1024
        );
        if (response.status != 200) continue;
        std::string xml = std::move(response.body);
#endif
        if (xml.empty()) continue;
        std::string base = XmlTag(xml, "URLBase");
        if (base.empty()) base = "http://" + u.host + ":" + std::to_string(u.port);
        while (!base.empty() && base.back() == '/') base.pop_back();
        // find WANIPConnection / WANPPPConnection service blocks
        size_t pos = 0;
        while (true) {
            size_t end = 0;
            std::string svc = XmlTag(xml, "service", pos, &end);
            if (svc.empty()) break;
            pos = end;
            std::string type = XmlTag(svc, "serviceType");
            if (type.find("WANIPConnection") == std::string::npos && type.find("WANPPPConnection") == std::string::npos)
                continue;
            std::string ctl = XmlTag(svc, "controlURL");
            if (ctl.empty()) continue;
            r.serviceType = type;
            r.controlUrl = ctl.rfind("http", 0) == 0 ? ctl : base + (ctl[0] == '/' ? "" : "/") + ctl;
            int st = 0;
            std::string ipResp = Soap(r, "GetExternalIPAddress", "", &st);
            r.externalIp = XmlTag(ipResp, "NewExternalIPAddress");
            std::string localStr = IpToString(local);
            // a finite lease first: a crashed server must not leave the port open for good
            for (int lease : {3600, 0}) {
                std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) +
                                   "</NewExternalPort><NewProtocol>UDP</NewProtocol><NewInternalPort>" +
                                   std::to_string(port) + "</NewInternalPort><NewInternalClient>" + localStr +
                                   "</NewInternalClient><NewEnabled>1</NewEnabled><NewPortMappingDescription>" +
                                   description + "</NewPortMappingDescription><NewLeaseDuration>" +
                                   std::to_string(lease) + "</NewLeaseDuration>";
                Soap(r, "AddPortMapping", args, &st);
                if (st == 200) {
                    r.ok = true;
                    r.leaseSeconds = lease;
                    LOGI("UPnP: UDP %u -> %s:%u на роутере (%s), внешний IP %s", port, localStr.c_str(), port,
                         type.c_str(), IpForLog(r.externalIp).c_str());
                    return r;
                }
            }
            r.error = Format("роутер отказал в пробросе порта (код %d)", st);
        }
    }
    if (r.error.empty()) r.error = "роутер не поддерживает WANIPConnection";
    return r;
}

void UpnpUnmapPort(const UpnpResult& r, uint16_t port) {
    if (!r.ok) return;
    int st = 0;
    Soap(r, "DeletePortMapping",
         "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) +
             "</NewExternalPort><NewProtocol>UDP</NewProtocol>",
         &st);
}

// ============================================================================ STUN
const std::vector<std::string>& StunServers() {
    static const std::vector<std::string> servers = {
        "stun.l.google.com:19302", "stun1.l.google.com:19302", "stun.cloudflare.com:3478",
        "stun.sipnet.ru:3478",     "stun.voip.blackberry.com:3478"};
    return servers;
}

void BuildStunRequest(uint8_t out[20], uint8_t txid[12]) {
    static thread_local std::mt19937 rng{
        std::random_device{}()
    };
    out[0] = 0x00;
    out[1] = 0x01;  // Binding Request
    out[2] = 0x00;
    out[3] = 0x00;  // length
    out[4] = 0x21;
    out[5] = 0x12;
    out[6] = 0xA4;
    out[7] = 0x42;  // magic cookie
    for (int i = 0; i < 12; ++i) txid[i] = (uint8_t)rng();
    memcpy(out + 8, txid, 12);
}

bool IsStunPacket(const uint8_t* d, size_t len) {
    return len >= 20 && (d[0] & 0xC0) == 0 && d[4] == 0x21 && d[5] == 0x12 && d[6] == 0xA4 && d[7] == 0x42;
}

bool ParseStunResponse(const uint8_t* d, size_t len, const uint8_t txid[12], Endpoint& mapped) {
    if (!IsStunPacket(d, len) || d[0] != 0x01 || d[1] != 0x01) return false;
    if (txid && memcmp(d + 8, txid, 12) != 0) return false;
    size_t msgLen = (size_t)(d[2] << 8 | d[3]);
    size_t end = std::min(len, 20 + msgLen);
    size_t p = 20;
    bool got = false;
    while (p + 4 <= end) {
        uint16_t type = (uint16_t)(d[p] << 8 | d[p + 1]);
        uint16_t alen = (uint16_t)(d[p + 2] << 8 | d[p + 3]);
        const uint8_t* v = d + p + 4;
        if (p + 4 + alen > end) break;
        if ((type == 0x0020 || type == 0x8020) && alen >= 8 && v[1] == 0x01) {  // XOR-MAPPED-ADDRESS, IPv4
            uint16_t port = (uint16_t)((v[2] << 8 | v[3]) ^ 0x2112);
            uint8_t ip[4] = {(uint8_t)(v[4] ^ 0x21), (uint8_t)(v[5] ^ 0x12), (uint8_t)(v[6] ^ 0xA4), (uint8_t)(v[7] ^ 0x42)};
            memcpy(&mapped.ip, ip, 4);
            mapped.port = port;
            return true;
        }
        if (type == 0x0001 && alen >= 8 && v[1] == 0x01 && !got) {  // MAPPED-ADDRESS
            mapped.port = (uint16_t)(v[2] << 8 | v[3]);
            memcpy(&mapped.ip, v + 4, 4);
            got = true;
        }
        p += 4 + ((alen + 3) & ~3u);
    }
    return got;
}

// ============================================================================ invite code
static const char kAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

static int DecodeChar(char c) {
    c = (char)toupper((unsigned char)c);
    if (c == 'O') c = '0';
    if (c == 'I' || c == 'L') c = '1';
    const char* p = strchr(kAlphabet, c);
    return p && c ? (int)(p - kAlphabet) : -1;
}

constexpr int kCodeDigits = 20, kOldCodeDigits = 12;

// the code's base32 digits: no "SA-" in front, no dashes and spaces, O read as 0, I and L as 1
static bool CodeDigits(const std::string& code, std::vector<uint8_t>& digits) {
    std::string c = code;
    if (c.size() > 3 && (c.rfind("SA-", 0) == 0 || c.rfind("sa-", 0) == 0)) c = c.substr(3);
    for (char ch : c) {
        if (ch == '-' || ch == ' ') continue;
        int d = DecodeChar(ch);
        if (d < 0 || digits.size() >= 64) return false;
        digits.push_back((uint8_t)d);
    }
    return true;
}

std::string MakeInviteCode(const Endpoint& ep, uint64_t secret) {
    // 100 bits, the first one first: [version:4][ip:32][port:16][secret:48]
    const uint8_t* b = (const uint8_t*)&ep.ip;
    uint64_t head = 2;  // version 2
    for (int i = 0; i < 4; ++i) head = (head << 8) | b[i];
    head = (head << 16) | ep.port;
    uint8_t digits[kCodeDigits] = {};
    auto put = [&](uint64_t v, int bits, int at) {
        for (int i = 0; i < bits; ++i)
            if ((v >> (bits - 1 - i)) & 1) digits[(at + i) / 5] |= (uint8_t)(0x10 >> ((at + i) % 5));
    };
    put(head, 52, 0);
    put(secret, 48, 52);
    std::string out;
    for (int i = 0; i < kCodeDigits; ++i) {
        if (i && i % 5 == 0) out += '-';
        out += kAlphabet[digits[i]];
    }
    return out;
}

bool ParseInviteCode(const std::string& code, Endpoint& ep, uint64_t& secret) {
    std::vector<uint8_t> digits;
    if (!CodeDigits(code, digits) || digits.size() != kCodeDigits) return false;
    auto get = [&](int at, int bits) {
        uint64_t v = 0;
        for (int i = 0; i < bits; ++i) v = (v << 1) | ((digits[(at + i) / 5] >> (4 - (at + i) % 5)) & 1u);
        return v;
    };
    if (get(0, 4) != 2) return false;  // version
    uint32_t ipHost = (uint32_t)get(4, 32);
    uint8_t b[4] = {(uint8_t)(ipHost >> 24), (uint8_t)(ipHost >> 16), (uint8_t)(ipHost >> 8), (uint8_t)ipHost};
    memcpy(&ep.ip, b, 4);
    ep.port = (uint16_t)get(36, 16);
    secret = get(52, 48);
    return ep.Valid();
}

bool IsOldInviteCode(const std::string& code) {
    std::vector<uint8_t> digits;
    return CodeDigits(code, digits) && digits.size() == kOldCodeDigits && (digits[0] >> 1) == 1;  // its version: 1
}

// From the secret alone, so the same channel however the code was typed (up to 0.3.4 it was a hash of the typed text:
// an O for a 0 or "SA-" in front led to another channel, and the host never heard the joiner)
std::string SignalTopic(uint64_t secret) { return Format("sacoop2-%012llx", (unsigned long long)secret); }

// ============================================================================ WinHTTP
#ifdef _WIN32
struct CrackedUrl {
    std::wstring host, path;
    INTERNET_PORT port = 0;
    bool https = false;
};

static bool Crack(const std::string& url, CrackedUrl& out) {
    std::wstring w = Utf8ToWide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256], path[2048];
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &uc)) return false;
    out.host.assign(host, uc.dwHostNameLength);
    out.path.assign(path, uc.dwUrlPathLength);
    if (out.path.empty()) out.path = L"/";
    out.port = uc.nPort;
    out.https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    return true;
}

HttpResponse HttpRequest(const std::string& method, const std::string& url, const std::string& body,
                         const std::string& headers, int timeoutMs) {
    HttpResponse resp;
    CrackedUrl u;
    if (!Crack(url, u)) return resp;
    HINTERNET ses = WinHttpOpen(L"SA-COOP/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) ses = WinHttpOpen(L"SA-COOP/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) return resp;
    WinHttpSetTimeouts(ses, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    HINTERNET con = WinHttpConnect(ses, u.host.c_str(), u.port, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, Utf8ToWide(method).c_str(), u.path.c_str(), nullptr,
                                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             u.https ? WINHTTP_FLAG_SECURE : 0)
                        : nullptr;
    if (req) {
        std::wstring h = Utf8ToWide(headers);
        BOOL ok = WinHttpSendRequest(req, h.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : h.c_str(), (DWORD)-1L,
                                     (void*)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0) &&
                  WinHttpReceiveResponse(req, nullptr);
        if (ok) {
            DWORD status = 0, sz = sizeof(status);
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &sz,
                                nullptr);
            resp.status = (int)status;
            char buf[4096];
            DWORD n = 0;
            while (WinHttpReadData(req, buf, sizeof(buf), &n) && n > 0) {
                resp.body.append(buf, n);
                if (resp.body.size() > 256 * 1024) break;
            }
        }
        WinHttpCloseHandle(req);
    }
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return resp;
}


#else

static bool CurlReady() {
    static const bool ready =
        curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    return ready;
}

static void ConfigureCurl(CURL* curl, const std::string& url) {
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "SA-COOP/1.0");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
}

struct ResponseBuffer {
    std::string body;
    size_t limit;
};

static size_t ReceiveBody(
    char* data, size_t size, size_t count, void* user
) {
    auto& buffer = *static_cast<ResponseBuffer*>(user);
    const size_t bytes = size * count;

    if (bytes > buffer.limit - buffer.body.size())
        return 0;

    try {
        buffer.body.append(data, bytes);
    } catch (...) {
        return 0;
    }

    return bytes;
}

static HttpResponse CurlRequest(
    const std::string& method,
    const std::string& url,
    const std::string& body,
    const std::string& headers,
    int timeoutMs,
    bool direct,
    size_t bodyLimit
) {
    HttpResponse result;

    if (!CurlReady()) return result;

    CURL* curl = curl_easy_init();
    if (!curl) return result;

    ConfigureCurl(curl, url);

    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, (long)timeoutMs);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)timeoutMs);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());

    if (direct)
        curl_easy_setopt(curl, CURLOPT_PROXY, "");

    if (method != "GET" || !body.empty()) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                         static_cast<curl_off_t>(body.size()));
    }

    curl_slist* list = nullptr;

    for (const auto& raw : Split(headers, '\n')) {
        const auto line = Trim(raw);
        if (line.empty()) continue;

        auto* next = curl_slist_append(list, line.c_str());

        if (!next) {
            curl_slist_free_all(list);
            curl_easy_cleanup(curl);
            return result;
        }

        list = next;
    }

    ResponseBuffer buffer{{}, bodyLimit};

    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, ReceiveBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);

    if (curl_easy_perform(curl) == CURLE_OK) {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        result.status = static_cast<int>(status);
        result.body = std::move(buffer.body);
    }

    curl_slist_free_all(list);
    curl_easy_cleanup(curl);

    return result;
}

HttpResponse HttpRequest(
    const std::string& method,
    const std::string& url,
    const std::string& body,
    const std::string& headers,
    int timeoutMs
) {
    return CurlRequest(
        method, url, body, headers,
        timeoutMs, false, 256 * 1024
    );
}

#endif

bool SignalPublish(const std::string& baseUrl, const std::string& topic, const std::string& message) {
    auto r = HttpRequest("POST", baseUrl + "/" + topic, message, "Content-Type: text/plain\r\n", 6000);
    if (r.status != 200) LOGW("Сигнальный канал: публикация не удалась (HTTP %d)", r.status);
    return r.status == 200;
}

#ifdef _WIN32
void SignalSubscriber::Start(const std::string& baseUrl, const std::string& topic,
                             std::function<void(const std::string&)> onMessage) {
    Stop();
    m_url = baseUrl + "/" + topic + "/json";
    m_cb = std::move(onMessage);
    m_quit = false;
    m_thread = CreateThread(nullptr, 0, &SignalSubscriber::ThreadProc, this, 0, nullptr);
}

void SignalSubscriber::Stop() {
    if (!m_thread) return;
    m_quit = true;
    if (void* req = m_request.exchange(nullptr)) WinHttpCloseHandle((HINTERNET)req);  // aborts the read
    WaitForSingleObject((HANDLE)m_thread, 15000);
    CloseHandle((HANDLE)m_thread);
    m_thread = nullptr;
}

unsigned long __stdcall SignalSubscriber::ThreadProc(void* param) {
    auto* self = (SignalSubscriber*)param;
    CrackedUrl base;
    if (!Crack(self->m_url, base)) return 0;
    std::string lastTime;  // newest event seen: a reconnect asks for what it missed (?since=)
    bool reachable = true;
    while (!self->m_quit) {
        CrackedUrl u = base;
        if (!lastTime.empty()) u.path += L"?since=" + std::wstring(lastTime.begin(), lastTime.end());
        HINTERNET ses = WinHttpOpen(L"SA-COOP/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
        if (!ses) ses = WinHttpOpen(L"SA-COOP/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
        if (!ses) {
            Sleep(3000);
            continue;
        }
        // the stream sends keepalive events every ~45 s; Stop() closes the request to end a read early
        WinHttpSetTimeouts(ses, 8000, 8000, 8000, 60000);
        HINTERNET con = WinHttpConnect(ses, u.host.c_str(), u.port, 0);
        HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", u.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                 WINHTTP_DEFAULT_ACCEPT_TYPES, u.https ? WINHTTP_FLAG_SECURE : 0)
                            : nullptr;
        self->m_request = req;
        bool ok = req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) &&
                  WinHttpReceiveResponse(req, nullptr);
        // the channel down (or blocked in the host's network): friends behind a NAT never get their way in by the code
        if (ok != reachable) {
            reachable = ok;
            if (ok) LOGI("Канал связи для кода приглашения снова доступен");
            else LOGW("Нет связи с каналом кода приглашения %ls (ошибка %lu): друзья подключатся, только если порт сервера "
                      "открыт на роутере (UPnP или проброс)", base.host.c_str(), GetLastError());
        }
        std::string pending;
        while (ok && !self->m_quit) {
            // ask what arrived first: a plain read would wait for a full buffer of this slow stream
            DWORD avail = 0, n = 0;
            if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
            std::string chunk(avail, 0);
            if (!WinHttpReadData(req, chunk.data(), avail, &n) || n == 0) break;
            pending.append(chunk.data(), n);
            size_t nl;
            while ((nl = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, nl);
                pending.erase(0, nl + 1);
                size_t t = line.find("\"time\":");
                if (t != std::string::npos) lastTime = line.substr(t + 7, line.find_first_not_of("0123456789", t + 7) - t - 7);
                // {"id":"..","time":..,"event":"message","topic":"..","message":"punch 1.2.3.4:5"}
                if (line.find("\"event\":\"message\"") == std::string::npos) continue;
                size_t m = line.find("\"message\":\"");
                if (m == std::string::npos) continue;
                size_t e = line.find('"', m + 11);
                if (e == std::string::npos) continue;
                if (self->m_cb) self->m_cb(line.substr(m + 11, e - m - 11));
            }
        }
        if (void* open = self->m_request.exchange(nullptr)) WinHttpCloseHandle((HINTERNET)open);
        if (con) WinHttpCloseHandle(con);
        WinHttpCloseHandle(ses);
        for (int i = 0; i < 30 && !self->m_quit; ++i) Sleep(100);
    }
    return 0;
}


#else

void SignalSubscriber::Start(
    const std::string& baseUrl,
    const std::string& topic,
    std::function<void(const std::string&)> onMessage
) {
    Stop();
    m_url = baseUrl + "/" + topic + "/json";
    m_cb = std::move(onMessage);
    m_quit = false;
    m_thread = std::thread(&SignalSubscriber::ThreadProc, this);
}

void SignalSubscriber::Stop() {
    m_quit = true;

    if (m_thread.joinable())
        m_thread.join();
}

void SignalSubscriber::ThreadProc() {
    if (!CurlReady()) return;

    std::string lastTime;

    while (!m_quit) {
        CURL* curl = curl_easy_init();
        if (!curl) return;

        CURLM* multi = curl_multi_init();
        if (!multi) {
            curl_easy_cleanup(curl);
            return;
        }

        const std::string url =
            m_url + (lastTime.empty() ? "" : "?since=" + lastTime);

        ConfigureCurl(curl, url);

        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 8000L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 90L);

        struct Context {
            SignalSubscriber* self;
            CURL* curl;
            std::string pending;
            std::string& lastTime;
        };

        Context context{this, curl, {}, lastTime};

        auto receive = +[](
            char* data, size_t size, size_t count, void* user
        ) -> size_t {
            auto& ctx = *static_cast<Context*>(user);
            const size_t bytes = size * count;

            if (ctx.self->m_quit) return 0;

            long status = 0;
            curl_easy_getinfo(ctx.curl, CURLINFO_RESPONSE_CODE, &status);

            if (status != 200) return bytes;

            try {
                if (bytes > 256 * 1024 - ctx.pending.size())
                    return 0;

                ctx.pending.append(data, bytes);

                size_t nl;

                while ((nl = ctx.pending.find('\n')) != std::string::npos) {
                    std::string line = ctx.pending.substr(0, nl);
                    ctx.pending.erase(0, nl + 1);

                    size_t t = line.find("\"time\":");

                    if (t != std::string::npos) {
                        size_t begin = t + 7;
                        size_t end = line.find_first_not_of(
                            "0123456789", begin
                        );

                        auto value = line.substr(begin, end - begin);

                        if (!value.empty())
                            ctx.lastTime = value;
                    }

                    if (line.find("\"event\":\"message\"") ==
                        std::string::npos)
                        continue;

                    size_t m = line.find("\"message\":\"");
                    if (m == std::string::npos) continue;

                    size_t e = line.find('"', m + 11);
                    if (e == std::string::npos) continue;

                    if (ctx.self->m_cb)
                        ctx.self->m_cb(line.substr(m + 11, e - m - 11));
                }
            } catch (...) {
                return 0;
            }

            return bytes;
        };

        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &context);

        if (curl_multi_add_handle(multi, curl) == CURLM_OK) {
            int running = 0;
            CURLMcode code;

            do {
                code = curl_multi_perform(multi, &running);

                if (code != CURLM_OK || !running || m_quit)
                    break;

                code = curl_multi_poll(
                    multi, nullptr, 0, 100, nullptr
                );

            } while (code == CURLM_OK && !m_quit);

            curl_multi_remove_handle(multi, curl);
        }

        curl_easy_cleanup(curl);
        curl_multi_cleanup(multi);

        for (int i = 0; i < 30 && !m_quit; ++i)
            std::this_thread::sleep_for(
                std::chrono::milliseconds(100)
            );
    }
}

#endif

}  // namespace coop::nat
