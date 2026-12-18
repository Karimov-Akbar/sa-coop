#include "common/api/nat-traversal/ZtLink.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>

#include <ZeroTierOne.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::nat {

namespace {
// The core's clock: milliseconds of the calendar, as ZeroTier One's own service gives it
int64_t ZtNow() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = (uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime;
    return (int64_t)((t - 116444736000000000ull) / 10000);
}

// Nothing is kept on disk (08.12): the core took a stored roots' list unchecked at its start (Topology::Topology adds the
// cached planet first, and World::shouldBeReplacedBy accepts anything over an empty one; only later updates must be
// signed by the list in use), so a game folder handed round with its own `planet` sent that player's node through
// somebody's servers. Each start begins from the list built into the core; ZeroTier's signed updates live in memory. The
// identity is not kept either (ZtLink.h), the peers are asked again, and there are no networks.
const wchar_t* StateFile(ZT_StateObjectType) { return nullptr; }
}  // namespace

std::string ZtMessage(uint64_t node) { return Format("ZT %010llx", (unsigned long long)node); }

bool ParseZtMessage(const std::string& message, uint64_t& node) {
    if (message.size() != 13 || message.rfind("ZT ", 0) != 0) return false;
    char* end = nullptr;
    unsigned long long n = strtoull(message.c_str() + 3, &end, 16);
    // 40 bits, and not of the reserved 0xff.. range
    if (end != message.c_str() + 13 || !n || n >> 40 || (n >> 32) == 0xff) return false;
    node = n;
    return true;
}

std::string ZtForLog(uint64_t node) { return Format("%04llx...", (unsigned long long)(node >> 24 & 0xFFFF)); }

struct ZtLink::Hooks {
    static ZtLink* Self(void* uptr) { return static_cast<ZtLink*>(uptr); }

    // Two nodes of one folder (the windows of one PC) write it in turns: a write goes through a file of its own
    static void StatePut(ZT_Node*, void* uptr, void*, ZT_StateObjectType type, const uint64_t[2], const void* data, int len) {
        ZtLink* self = Self(uptr);
        const wchar_t* name = StateFile(type);
        if (!name || self->m_dir.empty()) return;
        std::wstring path = self->m_dir + name;
        if (len < 0) DeleteFileW(path.c_str());
        else WriteFileBytes(path, data, (size_t)len, false);
    }

    static int StateGet(ZT_Node*, void* uptr, void*, ZT_StateObjectType type, const uint64_t[2], void* data, unsigned int max) {
        ZtLink* self = Self(uptr);
        const wchar_t* name = StateFile(type);
        std::vector<uint8_t> bytes;
        if (!name || self->m_dir.empty() || !ReadFileBytes(self->m_dir + name, bytes) || bytes.empty() || bytes.size() > max)
            return -1;
        memcpy(data, bytes.data(), bytes.size());
        return (int)bytes.size();
    }

    static int WireSend(ZT_Node*, void* uptr, void*, int64_t, const sockaddr_storage* to, const void* data, unsigned int len,
                        unsigned int) {
        ZtLink* self = Self(uptr);
        if (to->ss_family != AF_INET) return -1;  // our socket is IPv4: the roots' IPv4 addresses take it
        int sent = sendto((SOCKET)self->m_socket, (const char*)data, (int)len, 0, (const sockaddr*)to, sizeof(sockaddr_in));
        return sent == (int)len ? 0 : -1;
    }

    static void Frame(ZT_Node*, void*, void*, uint64_t, void**, uint64_t, uint64_t, unsigned int, unsigned int, const void*,
                      unsigned int) {}
    static int NetworkConfig(ZT_Node*, void*, void*, uint64_t, void**, ZT_VirtualNetworkConfigOperation,
                             const ZT_VirtualNetworkConfig*) {
        return 0;
    }
    static int PathCheck(ZT_Node*, void*, void*, uint64_t, int64_t, const sockaddr_storage*) { return 1; }
    static int PathLookup(ZT_Node*, void*, void*, uint64_t, int, sockaddr_storage*) { return 0; }

    static void Event(ZT_Node*, void* uptr, void*, ZT_Event event, const void* payload) {
        ZtLink* self = Self(uptr);
        switch (event) {
            case ZT_EVENT_ONLINE:
                if (!self->m_online.exchange(true)) LOGI("ZeroTier: node %s reached a root", ZtForLog(self->m_address).c_str());
                break;
            case ZT_EVENT_OFFLINE:
                if (self->m_online.exchange(false)) LOGI("ZeroTier: node %s lost the roots", ZtForLog(self->m_address).c_str());
                break;
            case ZT_EVENT_FATAL_ERROR_IDENTITY_COLLISION:
                LOGW("ZeroTier: another node has the identity of ours");
                break;
            case ZT_EVENT_USER_MESSAGE: {
                const ZT_UserMessage* m = static_cast<const ZT_UserMessage*>(payload);
                if (m && m->length <= kZtMaxDatagram && self->m_onMessage)
                    self->m_onMessage(m->origin, m->typeId, static_cast<const uint8_t*>(m->data), m->length);
                break;
            }
            default:
                break;
        }
    }
};

bool ZtLink::Start(const std::wstring& dir, OnMessage onMessage) {
    Stop();
    m_quit = false, m_online = false, m_address = 0, m_failure = nullptr;
    m_deadline = 0;
    m_onMessage = std::move(onMessage);
    m_dir = dir;
    if (!m_dir.empty() && m_dir.back() != L'\\') m_dir += L'\\';
    if (!m_dir.empty()) DeleteFileW((m_dir + L"planet").c_str());  // kept by 0.3.6's 11th test build, read no more
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in any{};
    any.sin_family = AF_INET;
    if (s == INVALID_SOCKET || bind(s, (sockaddr*)&any, sizeof(any)) != 0) {
        if (s != INVALID_SOCKET) closesocket(s);
        m_failure = "no socket";
        return false;
    }
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
    BOOL off = FALSE;  // a datagram towards a closed port brings an ICMP answer, and Windows fails the next receive with it
    DWORD got = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &got, nullptr, nullptr);
    int size = 256 * 1024;  // a game's bursts (a world's snapshot) through the node at once
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char*)&size, sizeof(size));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char*)&size, sizeof(size));
    m_socket = (uintptr_t)s;
    m_thread = std::thread(&ZtLink::Thread, this);
    return true;
}

void ZtLink::Stop() {
    m_quit = true;
    if (m_thread.joinable()) m_thread.join();
    if (m_socket != ~(uintptr_t)0) closesocket((SOCKET)m_socket);
    m_socket = ~(uintptr_t)0;
    m_online = false;
    std::lock_guard<std::mutex> lock(m_outMutex);
    m_out.clear();
}

void ZtLink::Send(uint64_t to, uint64_t type, const void* data, size_t len) {
    if (!to || len > kZtMaxDatagram) return;
    if (GetCurrentThreadId() == m_threadId) {  // inside the node's own callback: after it
        std::lock_guard<std::mutex> lock(m_outMutex);
        if (m_out.size() < 256) m_out.push_back({to, type, std::vector<uint8_t>((const uint8_t*)data, (const uint8_t*)data + len)});
        return;
    }
    std::lock_guard<std::mutex> lock(m_nodeMutex);
    if (m_node) ZT_Node_sendUserMessage((ZT_Node*)m_node, nullptr, to, type, data, (unsigned)len);
}

std::string ZtLink::WayTo(uint64_t peer) {
    std::lock_guard<std::mutex> lock(m_nodeMutex);
    if (!m_node) return "no node";
    ZT_PeerList* list = ZT_Node_peers((ZT_Node*)m_node);
    if (!list) return "not known";
    std::string way = "not known to our node";
    for (unsigned long i = 0; i < list->peerCount; ++i) {
        const ZT_Peer& p = list->peers[i];
        if (p.address != peer) continue;
        bool straight = false;
        for (unsigned j = 0; j < p.pathCount; ++j) straight |= p.paths[j].preferred && !p.paths[j].expired;
        way = straight ? Format("straight, %d ms", p.latency) : "through ZeroTier's servers";
    }
    ZT_Node_freeQueryResult((ZT_Node*)m_node, list);
    return way;
}

void ZtLink::Thread() {
    m_threadId = GetCurrentThreadId();
    ZT_Node_Callbacks cb{};
    cb.version = 0;
    cb.statePutFunction = &Hooks::StatePut;
    cb.stateGetFunction = &Hooks::StateGet;
    cb.wirePacketSendFunction = &Hooks::WireSend;
    cb.virtualNetworkFrameFunction = &Hooks::Frame;
    cb.virtualNetworkConfigFunction = &Hooks::NetworkConfig;
    cb.eventCallback = &Hooks::Event;
    cb.pathCheckFunction = &Hooks::PathCheck;
    cb.pathLookupFunction = &Hooks::PathLookup;
    ZT_Node_Config cfg{};
    ZT_Node* node = nullptr;
    uint64_t made = NowMs();
    if (ZT_Node_new(&node, &cfg, this, nullptr, &cb, ZtNow()) != ZT_RESULT_OK || !node) {
        m_failure = "the node did not start";
        LOGW("ZeroTier: the node did not start");
        return;
    }
    m_address = ZT_Node_address(node);
    {
        std::lock_guard<std::mutex> lock(m_nodeMutex);
        m_node = node;
    }
    LOGI("ZeroTier: node %s ready in %u ms", ZtForLog(m_address).c_str(), (unsigned)(NowMs() - made));
    SOCKET s = (SOCKET)m_socket;
    std::vector<uint8_t> buf(16384);  // the core's packets are under 1500 bytes, fragments of bigger ones too
    while (!m_quit) {
        int64_t wait = std::clamp<int64_t>(m_deadline - ZtNow(), 1, 100);
        fd_set r;
        FD_ZERO(&r);
        FD_SET(s, &r);
        timeval tv{0, (long)(wait * 1000)};
        int ready = select(0, &r, nullptr, nullptr, &tv);
        if (ready < 0) Sleep(10);  // not seen to happen: no loop at full speed meanwhile
        for (int i = 0; ready > 0 && i < 64; ++i) {  // what came meanwhile, a bounded batch: the node's timers wait for it
            sockaddr_storage from{};
            int fromLen = sizeof(from);
            int n = recvfrom(s, (char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&from, &fromLen);
            if (n <= 0) break;
            ZT_Node_processWirePacket(node, nullptr, ZtNow(), 1, &from, buf.data(), (unsigned)n, &m_deadline);
        }
        int64_t now = ZtNow();
        if (now >= m_deadline) ZT_Node_processBackgroundTasks(node, nullptr, now, &m_deadline);
        std::vector<Out> out;
        {
            std::lock_guard<std::mutex> lock(m_outMutex);
            out.swap(m_out);
        }
        for (const Out& o : out) ZT_Node_sendUserMessage(node, nullptr, o.to, o.type, o.data.data(), (unsigned)o.data.size());
    }
    {
        std::lock_guard<std::mutex> lock(m_nodeMutex);
        m_node = nullptr;
    }
    ZT_Node_delete(node);
    m_threadId = 0;
}

}  // namespace coop::nat
