#pragma once
// Internet play without VPN:
//  * UPnP IGD port mapping (SSDP discovery + SOAP), no external libraries;
//  * STUN (RFC 5389) helpers to learn the public address of an ENet socket;
//  * invite codes ("XXXX-XXXX-XXXX") carrying the host's public endpoint;
//  * a tiny HTTP pub/sub signalling channel (ntfy-compatible) used for UDP hole punching
//    when the router has no UPnP.
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#ifndef _WIN32
#include <thread>
#endif

namespace coop::nat {

struct Endpoint {
    uint32_t ip = 0;  // network byte order (as in ENetAddress.host)
    uint16_t port = 0;
    bool Valid() const { return ip != 0 && port != 0; }
    std::string ToString() const;
    std::string ForLog() const;  // a public address without its last two numbers: players post their logs
    static bool Parse(const std::string& s, Endpoint& out);  // "1.2.3.4:5678"
};

// ---------------------------------------------------------------- local network
uint32_t LocalIp();                     // IPv4 of the default-route interface (network order)
bool IsPrivateIp(uint32_t ipNet);       // 10/8, 172.16/12, 192.168/16, 100.64/10 (CGNAT), 127/8
bool IsPublicIp(uint32_t ipNet);        // one host's address on the internet: not private, link-local, multicast or broadcast
std::string IpToString(uint32_t ipNet);
std::string IpForLog(uint32_t ipNet);   // "203.0.x.x" for a public address, a private one whole
std::string IpForLog(const std::string& ip);  // the same of its text; not an address: the text as it is

// ---------------------------------------------------------------- UPnP
struct UpnpResult {
    bool ok = false;
    std::string error;
    std::string externalIp;  // router WAN address, may be private when the ISP uses CGNAT
    std::string controlUrl, serviceType;
    int leaseSeconds = 0;    // 0 = permanent (the router supports nothing else)
};
// Blocking (2-6 s). Maps UDP `port` on the router to this machine.
UpnpResult UpnpMapPort(uint16_t port, const std::string& description);
void UpnpUnmapPort(const UpnpResult& r, uint16_t port);

// ---------------------------------------------------------------- STUN
// Default public STUN servers ("host:port").
const std::vector<std::string>& StunServers();
// Fills a 20-byte binding request; txid receives the 12-byte transaction id.
void BuildStunRequest(uint8_t out[20], uint8_t txid[12]);
// Parses a binding success response; returns false if `data` is not a STUN response for txid.
bool ParseStunResponse(const uint8_t* data, size_t len, const uint8_t txid[12], Endpoint& mapped);
bool IsStunPacket(const uint8_t* data, size_t len);

// ---------------------------------------------------------------- invite code
// 20 characters of Crockford base32 ("XXXXX-XXXXX-XXXXX-XXXXX"): 4 bits version, 32 bits IPv4, 16 bits port, 48 bits
// secret. The secret names the signalling channel: up to 0.3.4 the code had 8 bits of a key, and who knew the host's
// address found the channel among 256, read the joiners' addresses there and could name a relay of its own.
std::string MakeInviteCode(const Endpoint& ep, uint64_t secret);
bool ParseInviteCode(const std::string& code, Endpoint& ep, uint64_t& secret);
bool IsOldInviteCode(const std::string& code);  // a code of 0.3.4 or older (12 characters)
std::string SignalTopic(uint64_t secret);       // the channel's name: whoever has the code finds it, nobody else

// ---------------------------------------------------------------- HTTP / signalling
struct HttpResponse {
    int status = 0;
    std::string body;
};
// Plain HTTP(S) request through WinHTTP. `url` = http(s)://host[:port]/path
HttpResponse HttpRequest(const std::string& method, const std::string& url, const std::string& body = "",
                         const std::string& headers = "", int timeoutMs = 5000);

// Subscribes to `baseUrl/topic` (ntfy JSON stream) on a background thread and calls `onMessage`
// for every published message text. Stop() ends the subscription.
class SignalSubscriber {
public:
    ~SignalSubscriber() { Stop(); }
    void Start(const std::string& baseUrl, const std::string& topic, std::function<void(const std::string&)> onMessage);
    void Stop();

private:
#ifdef _WIN32
    void* m_thread = nullptr;
#else
    std::thread m_thread;
#endif
    std::atomic<bool> m_quit{false};
#ifdef _WIN32
    std::atomic<void*> m_request{nullptr};
#endif
    // Platform-specific request lifetime.  // the open stream, closed by Stop() to end a blocking read
    std::string m_url;
    std::function<void(const std::string&)> m_cb;
#ifdef _WIN32
    static unsigned long __stdcall ThreadProc(void* self);
#else
    void ThreadProc();
#endif
};

bool SignalPublish(const std::string& baseUrl, const std::string& topic, const std::string& message);

constexpr const char* kDefaultSignalUrl = "https://ntfy.sh";
constexpr const char kPunchMagic[] = "SACOOP-PUNCH";
// LAN discovery for a joiner behind the same public address as the host (same flat, same carrier NAT):
// broadcast kDiscoverMagic to the server port, the server answers kHereMagic + "<port>"
constexpr const char kDiscoverMagic[] = "SACOOP-DISCOVER";
constexpr const char kHereMagic[] = "SACOOP-HERE ";

}  // namespace coop::nat
