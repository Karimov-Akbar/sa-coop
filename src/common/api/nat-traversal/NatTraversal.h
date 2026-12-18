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
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "common/lib/crypto/Crypto.h"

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
// IPv4 of every adapter of this machine (network order): its LAN, a Radmin VPN, ZeroTier or Hamachi one. Neither
// loopback nor link-local ones.
std::vector<uint32_t> LocalAddresses();
// An internet IPv6 address of this machine (2000::/3, no Teredo or 6to4 tunnel), for the log of a failed join: a way
// over IPv6 needs one on both sides (07.12.2026: no IPv4 packet of the host reached a friend)
bool HasGlobalIpv6();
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
// The same router maps `port` of another protocol ("TCP") too: one request, no discovery
bool UpnpMapAlso(const UpnpResult& r, uint16_t port, const char* protocol, const std::string& description);
void UpnpUnmapPort(const UpnpResult& r, uint16_t port, const char* protocol = "UDP");

// ---------------------------------------------------------------- STUN
// Default public STUN servers ("host:port").
const std::vector<std::string>& StunServers();
// Fills a 20-byte binding request; txid receives the 12-byte transaction id.
void BuildStunRequest(uint8_t out[20], uint8_t txid[12]);
// Parses a binding success response; returns false if `data` is not a STUN response for txid.
bool ParseStunResponse(const uint8_t* data, size_t len, const uint8_t txid[12], Endpoint& mapped);
bool IsStunPacket(const uint8_t* data, size_t len);
// Where the internet sees one socket, from STUN servers asked in turn (`seen`: what each said, an invalid one for a server
// that did not answer): each address once. A NAT that gives each address the next port of its own (a steady step between
// three servers) gives the next address the one after: the next six ports go along then.
std::vector<Endpoint> OuterAddresses(const Endpoint* seen, int count, bool& onePort, bool& stepping);

// ---------------------------------------------------------------- invite code
// 20 characters of Crockford base32 ("XXXXX-XXXXX-XXXXX-XXXXX"): 4 bits version, 32 bits IPv4, 16 bits port, 48 bits
// secret. The secret gives the keys of everything the code opens (crypto::KeysOfCode, protocol 68): the signalling
// channel's name, the signatures on it, the probes' proofs and the connection's keys. Up to 0.3.4 the code had 8 bits
// of a key, and who knew the host's address found the channel among 256; up to 0.3.6's 12th test build the channel's
// name was the secret itself, which the signalling servers saw.
std::string MakeInviteCode(const Endpoint& ep, uint64_t secret);
bool ParseInviteCode(const std::string& code, Endpoint& ep, uint64_t& secret);
bool IsOldInviteCode(const std::string& code);  // a code of 0.3.4 or older (12 characters)

// The server's current code's keys for its threads: the worker sets them once the code is made, the gates and the
// probes' answer read them (before that nothing is answered)
class CodeKeyBox {
public:
    void Set(const crypto::CodeKeys& keys);
    bool Get(crypto::CodeKeys& out) const;

private:
    mutable std::mutex m_mutex;
    crypto::CodeKeys m_keys;
};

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
    void* m_thread = nullptr;
    std::atomic<bool> m_quit{false};
    std::atomic<void*> m_request{nullptr};  // the open stream, closed by Stop() to end a blocking read
    std::string m_url;
    std::function<void(const std::string&)> m_cb;
    static unsigned long __stdcall ThreadProc(void* self);
};

bool SignalPublish(const std::string& baseUrl, const std::string& topic, const std::string& message);

constexpr const char* kDefaultSignalUrl = "https://ntfy.sh";
// Public ntfy servers that take messages without an account. A joiner and its host use all of them at once: a network
// that blocks one (ntfy.sh in #129) still has the others. ntfy.sh first, versions up to 0.3.5 use only it.
const std::vector<std::string>& SignalServers();

// Requests to every signalling server at once, each on a thread of its own. Shared, so a caller that stops waiting (a
// cancelled join) leaves the threads their state.
struct SignalReplies {
    std::mutex mutex;
    std::vector<std::string> messages;  // the message texts a poll got, in the order they came
    std::vector<long long> times;       // and when each reached its server (seconds)
    std::atomic<int> done{0}, ok{0};    // servers that answered at all, and with success
    int total = 0;
    bool Finished() const { return done.load() >= total; }
    // The messages by the servers' clocks, the oldest first: a server that missed the last one or answers after the others
    // puts an older message at the end of the order they came in.
    std::vector<std::string> ByTime();
};
std::shared_ptr<SignalReplies> SignalPublishAsync(const std::string& topic, const std::string& message);
// what the servers keep on the topic: all of it, or of the last "150s" (ntfy's since=)
std::shared_ptr<SignalReplies> SignalPollAsync(const std::string& topic, const std::string& since = "all");
int SignalPublishAll(const std::string& topic, const std::string& message);  // waits; how many servers took it

// The topic on every signalling server; a message that came through several of them is passed on once
class SignalHub {
public:
    ~SignalHub() { Stop(); }
    void Start(const std::string& topic, std::function<void(const std::string&)> onMessage);
    void Stop();

private:
    std::vector<std::unique_ptr<SignalSubscriber>> m_subs;
    std::function<void(const std::string&)> m_cb;
    std::mutex m_mutex;
    std::vector<std::pair<std::string, uint64_t>> m_recent;  // text, when it came
};

// "ip:port ip:port ...", the addresses of a signalling message: at most `max`, nothing that is not an address
std::vector<Endpoint> ParseEndpoints(const std::string& text, size_t max = 16);
std::string FormatEndpoints(const std::vector<Endpoint>& list);

// Signalling messages: "PUNCH ip:port" (a joiner's address as STUN saw it, every version), "PUNCHES ip:port ..." (all
// of its addresses with the ones its NAT will likely give the host, 0.3.6), "HOST ip:port ..." (the host's own
// addresses besides the code's: LAN, VPN adapters, the one inside a carrier's NAT, 0.3.6), "RELAY ip:port".
//
// A joiner checks a way with a probe the server answers: magic + nonce (16) + proof (16) both ways (protocol 68). The
// probe's proof is the code's ('P'), the answer's too ('A', crypto::Proof): only the code's server answers, only its
// answer counts (a LAN can hold another game's server), and one seen on the way proves nothing for the next probe. Up
// to 0.3.6's 12th test build both carried a tag of the secret, the same in every probe: whoever saw one answered for
// the host.
constexpr const char kProbeMagic[] = "SACOOP-PROBE3";
constexpr const char kAckMagic[] = "SACOOP-ACK3";
constexpr size_t kProbeLen = sizeof(kProbeMagic) - 1 + crypto::kNonceLen + crypto::kMacLen;
constexpr size_t kAckLen = sizeof(kAckMagic) - 1 + crypto::kNonceLen + crypto::kMacLen;
// what marks the server's packets of each look for the code's joiner (PacketShapes.h)
uint64_t ShapeTagOf(const crypto::CodeKeys& keys);
constexpr const char kPunchMagic[] = "SACOOP-PUNCH";
// LAN discovery for a joiner behind the same public address as the host (same flat, same carrier NAT):
// broadcast kDiscoverMagic to the server port, the server answers kHereMagic + "<port>"
constexpr const char kDiscoverMagic[] = "SACOOP-DISCOVER";
constexpr const char kHereMagic[] = "SACOOP-HERE ";

}  // namespace coop::nat
