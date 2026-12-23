#include "features/netcheck/NetCheck.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <shlwapi.h>

#include <algorithm>
#include <array>
#include <memory>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/api/nat-traversal/ZtLink.h"
#include "common/lib/firewall/Firewall.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/game/Game.h"
#include "shared/lib/i18n/Lang.h"
#include "shared/lib/paths/Paths.h"
#include "shared/lib/task/Task.h"

namespace coop::launcher::netcheck {

void Conclude();  // the outside address and the summary, once every check has answered

namespace {

Result g_result;
int g_pending = 0;  // checks still running
int g_run = 0;      // a check of an earlier run that comes late is dropped
std::string g_routerIp;  // what UPnP said the router's outside is
std::vector<nat::Endpoint> g_seen;

constexpr uint16_t kTestPort = 27788;  // not the game's: a server running now keeps its own mapping

void Put(int run, Item Result::*field, Item item) {
    task::Post([run, field, item] {
        if (run != g_run) return;
        g_result.*field = item;
        if (--g_pending == 0) {
            g_result.done = true;
            Conclude();  // the outside address needs both the router's and STUN's answers
        }
    });
}

bool Resolve(const std::string& hostPort, sockaddr_in& out) {
    size_t colon = hostPort.rfind(':');
    if (colon == std::string::npos) return false;
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(hostPort.substr(0, colon).c_str(), hostPort.substr(colon + 1).c_str(), &hints, &res) != 0 || !res) return false;
    out = *(const sockaddr_in*)res->ai_addr;
    freeaddrinfo(res);
    return true;
}

// where three STUN servers see one socket of ours
std::vector<nat::Endpoint> AskStun() {
    std::vector<nat::Endpoint> seen;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return seen;
    sockaddr_in any{};
    any.sin_family = AF_INET;
    bind(s, (sockaddr*)&any, sizeof any);
    const auto& servers = nat::StunServers();
    std::vector<std::array<uint8_t, 12>> ids;
    for (size_t i = 0; i < servers.size() && i < 3; ++i) {
        sockaddr_in to{};
        uint8_t req[20], id[12];
        nat::BuildStunRequest(req, id);
        ids.push_back({});
        memcpy(ids.back().data(), id, 12);
        if (Resolve(servers[i], to)) sendto(s, (const char*)req, sizeof req, 0, (sockaddr*)&to, sizeof to);
    }
    seen.assign(ids.size(), nat::Endpoint{});
    ULONGLONG until = GetTickCount64() + 2500;
    while (GetTickCount64() < until) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(s, &set);
        timeval tv{0, 200000};
        if (select(0, &set, nullptr, nullptr, &tv) <= 0) continue;
        uint8_t buf[512];
        int n = recv(s, (char*)buf, sizeof buf, 0);
        for (size_t i = 0; n > 0 && i < ids.size(); ++i) {
            nat::Endpoint ep;
            if (nat::ParseStunResponse(buf, (size_t)n, ids[i].data(), ep)) seen[i] = ep;
        }
        if (std::all_of(seen.begin(), seen.end(), [](const nat::Endpoint& e) { return e.Valid(); })) break;
    }
    closesocket(s);
    return seen;
}

// the adapters of VPNs that take the traffic's way; Radmin VPN, ZeroTier and Hamachi are ways the mod tries itself
std::wstring VpnAdapters() {
    std::wstring out;
    ULONG size = 64 * 1024;
    std::vector<uint8_t> buf(size);
    auto* list = (IP_ADAPTER_ADDRESSES*)buf.data();
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, list, &size) != NO_ERROR)
        return out;
    static const wchar_t* const kVpn[] = {L"WireGuard", L"Wintun", L"OpenVPN", L"TAP-Windows", L"NordLynx", L"Tailscale", L"ProtonVPN",
                                          L"Outline", L"AmneziaVPN", L"Hiddify", L"sing-box", L"v2ray", L"Clash"};
    for (auto* a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->Description) continue;
        std::wstring d = a->Description;
        for (const wchar_t* k : kVpn)
            if (StrStrIW(d.c_str(), k)) {
                if (out.find(k) == std::wstring::npos) out += (out.empty() ? L"" : L", ") + std::wstring(k);
                break;
            }
    }
    return out;
}

}  // namespace

void Conclude() {
    Result& r = g_result;
    // the outside: STUN's answer against the adapters and the router's own outside
    if (g_seen.empty() || std::none_of(g_seen.begin(), g_seen.end(), [](const nat::Endpoint& e) { return e.Valid(); })) {
        r.outer = {TR(L"Неизвестно", L"Unknown"), Mark::Warn};
    } else {
        bool onePort = true, stepping = false;
        nat::OuterAddresses(g_seen.data(), (int)g_seen.size(), onePort, stepping);
        uint32_t ip = 0;
        for (auto& e : g_seen)
            if (e.Valid()) ip = e.ip;
        std::vector<uint32_t> own = nat::LocalAddresses();
        in_addr router{};
        bool routerKnown = !g_routerIp.empty() && inet_pton(AF_INET, g_routerIp.c_str(), &router) == 1;
        if (std::find(own.begin(), own.end(), ip) != own.end()) r.outer = {TR(L"Свой, напрямую",
                                                            L"Your own, direct"), Mark::Good};
        else if (routerKnown && nat::IsPrivateIp(router.s_addr)) r.outer = {TR(L"Общий, от провайдера",
                                                            L"Shared by the provider"), Mark::Warn};
        else if (!onePort) r.outer = {TR(L"Роутер меняет порт", L"The router changes the port"), Mark::Warn};
        else r.outer = {TR(L"Свой", L"Own"), Mark::Good};
    }
    if (r.internet.mark == Mark::Bad) {
        r.summary = TR(L"Нет интернета, поэтому войти по коду не получится. В одной сети можно войти по адресу.",
                       L"There is no internet, so joining by code will not work. On the same network you can join by "
                       L"address.");
        r.summaryMark = Mark::Bad;
    } else if (r.firewall.mark == Mark::Bad) {
        r.summary = TR(L"Брандмауэр Windows не пустит друзей в вашу игру. Нажмите «Разрешить в брандмауэре».",
                       L"Windows Firewall will keep friends out of your game. Press \"Allow in the firewall\".");
        r.summaryMark = Mark::Bad;
    } else if (r.upnp.mark == Mark::Good && r.outer.mark == Mark::Good) {
        r.summary = TR(L"Друзья смогут войти по коду.", L"Friends can join by code.");
        r.summaryMark = Mark::Good;
    } else {
        r.summary = r.zerotier.mark == Mark::Good
                        ? TR(L"Возможно, напрямую друзья не подключатся. Тогда мод сам соединит вас через ZeroTier. "
                             L"Устанавливать ничего не нужно.",
                             L"Friends may not be able to connect directly. In that case the mod connects you through "
                             L"ZeroTier by itself. There is nothing to install.")
                        : TR(L"Возможно, напрямую друзья не подключатся, а запасной путь через ZeroTier сейчас "
                             L"недоступен. Тогда установите Radmin VPN на оба ПК.",
                             L"Friends may not be able to connect directly, and the backup route through ZeroTier is "
                             L"not available now. In that case install Radmin VPN on both PCs.");
        r.summaryMark = Mark::Warn;
    }
    if (r.tools.mark == Mark::Warn) r.summary += TR(L" Если сетевая игра не работает, выключите VPN и zapret.",
                                                    L" If the network game does not work, turn off VPN and zapret.");
    LOGI("Network check: %s", WideToUtf8(r.summary).c_str());
}

void Run() {
    if (Running()) return;
    // Winsock before the checks' threads: the ZeroTier node's socket came first once and failed for want of it (09.12)
    static bool winsock = [] {
        WSADATA wsa;
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    (void)winsock;
    int run = ++g_run;
    g_result = Result{};
    g_routerIp.clear();
    g_seen.clear();
    g_pending = 6;
    std::wstring server = game::CurrentDir().empty() ? L"" : game::CoopDir(game::CurrentDir()) + L"coop-server.exe";

    task::Async([run] {
        int ok = 0;
        for (const std::string& base : nat::SignalServers())
            if (nat::HttpRequest("GET", base + "/v1/health", "", "", 5000).status == 200) ++ok;
        Put(run, &Result::internet, ok ? Item{TR(L"Есть", L"Yes"), Mark::Good} : Item{TR(L"Нет", L"No"), Mark::Bad});
    });
    task::Async([run] {
        nat::UpnpResult r = nat::UpnpMapPort(kTestPort, "SA-COOP check");
        if (r.ok) nat::UpnpUnmapPort(r, kTestPort);
        std::string router = r.externalIp;
        task::Post([run, router] {
            if (run == g_run) g_routerIp = router;
        });
        Put(run, &Result::upnp, r.ok ? Item{TR(L"Открыт", L"Open"), Mark::Good} : Item{TR(L"Нет UPnP", L"No UPnP"), Mark::Warn});
    });
    task::Async([run, server] {
        Item item;
        bool allow = false;
        if (server.empty() || !FileExists(server)) {
            item = {TR(L"Мод не установлен", L"Mod not installed"), Mark::Warn};
        } else if (firewall::BlocksAllInbound()) {
            item = {TR(L"Блокирует всё", L"Blocks all"), Mark::Bad};
        } else {
            switch (firewall::Check(server)) {
            case firewall::State::Allowed: item = {TR(L"Разрешено", L"Allowed"), Mark::Good}; break;
            case firewall::State::Blocked: item = {TR(L"Блокирует", L"Blocks"), Mark::Bad}, allow = true; break;
            case firewall::State::NoRule: item = {TR(L"Спросит при создании игры",
                                                     L"Will ask when you host"), Mark::Warn}, allow = true; break;
            case firewall::State::Unknown: item = {TR(L"Неизвестно", L"Unknown"), Mark::Warn}; break;
            }
        }
        task::Post([run, allow] {
            if (run == g_run) g_result.canAllow = allow;
        });
        Put(run, &Result::firewall, item);
    });
    task::Async([run] {
        std::vector<nat::Endpoint> seen = AskStun();
        task::Post([run, seen] {
            if (run == g_run) g_seen = seen;
        });
        Put(run, &Result::outer, Item{L"...", Mark::Wait});  // Conclude names it
    });
    task::Async([run] {
        std::wstring found;
        if (!firewall::PacketChangers().empty()) found = L"zapret";
        std::wstring vpn = VpnAdapters();
        if (!vpn.empty()) found += (found.empty() ? L"" : L", ") + vpn;
        Put(run, &Result::tools, found.empty() ? Item{TR(L"Не найдены", L"None found"), Mark::Good} : Item{found, Mark::Warn});
    });
    task::Async([run] {
        auto link = std::make_unique<nat::ZtLink>();
        std::wstring dir = paths::Data() + L"zerotier\\";
        EnsureDirectory(dir);
        bool started = link->Start(dir, [](uint64_t, uint64_t, const uint8_t*, size_t) {});
        for (int i = 0; started && i < 200 && !link->Online() && !link->Failure(); ++i) Sleep(100);
        bool online = started && link->Online();
        if (!online) LOGI("Network check: ZeroTier %s", link->Failure() ? link->Failure() : "no root answered in 20 s");
        link->Stop();
        Put(run, &Result::zerotier, online ? Item{TR(L"Доступен",
                                                     L"Available"), Mark::Good} : Item{TR(L"Недоступен",
                                                            L"Not available"), Mark::Warn});
    });
}

Result Get() { return g_result; }
bool Running() { return g_pending > 0; }

bool AllowServer() {
    if (game::CurrentDir().empty()) return false;
    return firewall::AllowElevated(game::CoopDir(game::CurrentDir()) + L"coop-server.exe");
}

}  // namespace coop::launcher::netcheck
