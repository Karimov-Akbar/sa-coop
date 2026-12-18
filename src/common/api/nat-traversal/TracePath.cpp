#include "common/api/nat-traversal/TracePath.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <icmpapi.h>

#include <vector>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/lib/util/Util.h"

namespace coop::nat {

std::string TracePath(uint32_t ipNet, const std::atomic<bool>& quit) {
    HANDLE icmp = IcmpCreateFile();
    if (icmp == INVALID_HANDLE_VALUE) return "(no ICMP here)";
    char data[] = "SA-COOP";
    // the reply, the echoed data, and the quoted header of a router's "time exceeded", with room to spare
    alignas(8) unsigned char reply[sizeof(ICMP_ECHO_REPLY) + sizeof(data) + 64];
    std::string hops, end = "the address itself did not answer";
    for (int ttl = 1, silent = 0; ttl <= 20 && silent < 4; ++ttl) {
        if (quit) {
            end = "stopped";
            break;
        }
        IP_OPTION_INFORMATION opt{};
        opt.Ttl = (UCHAR)ttl;
        DWORD n = IcmpSendEcho(icmp, ipNet, data, sizeof(data), &opt, reply, sizeof(reply), 800);
        const auto* r = (const ICMP_ECHO_REPLY*)reply;
        hops += hops.empty() ? "" : ", ";
        if (!n) {
            hops += "*";
            ++silent;
            continue;
        }
        silent = 0;
        hops += IpForLog(r->Address);
        if (r->Status == IP_SUCCESS) {
            end = Format("reached in %d hops", ttl);
            break;
        }
        if (r->Status != IP_TTL_EXPIRED_TRANSIT) {
            end = Format("that router says the address is unreachable, status %lu", (unsigned long)r->Status);
            break;
        }
    }
    IcmpCloseHandle(icmp);
    return (hops.empty() ? "" : hops + " ") + "(" + end + ")";
}

std::string WayOut(uint32_t ipNet) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = ipNet;
    DWORD index = 0;
    if (GetBestInterfaceEx((sockaddr*)&to, &index) != NO_ERROR) return "unknown";
    ULONG size = 16 * 1024;
    std::vector<uint8_t> buf;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 3 && rc == ERROR_BUFFER_OVERFLOW; ++i) {
        buf.resize(size);
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                  (IP_ADAPTER_ADDRESSES*)buf.data(), &size);
    }
    if (rc != NO_ERROR) return Format("interface %lu", (unsigned long)index);
    for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next)
        if (a->IfIndex == index)
            return Format("%s (%s), type %lu", WideToUtf8(a->FriendlyName ? a->FriendlyName : L"").c_str(),
                          WideToUtf8(a->Description ? a->Description : L"").c_str(), (unsigned long)a->IfType);
    return Format("interface %lu", (unsigned long)index);
}

}  // namespace coop::nat
