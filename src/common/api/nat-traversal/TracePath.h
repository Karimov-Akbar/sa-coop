#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace coop::nat {

// The routers on the way to an address, as tracert finds them (ICMP echo with a growing TTL), for the log: where the
// packets of one player to another stop when none of them reach him (07.12.2026: a friend's probes reached the host,
// and nothing of the host's reached the friend, UDP or TCP, zapret off). Public hops without their last two numbers,
// "*" for a silent one. Ends at the address, at a router that says it is unreachable, after four silent hops in a row or
// 20 hops, or when `quit` is set (0.8 s at most per hop).
std::string TracePath(uint32_t ipNet, const std::atomic<bool>& quit);

// The adapter this PC sends packets to an address through ("Ethernet (Realtek PCIe GbE), type 6"): a VPN's own adapter
// shows here when it carries them
std::string WayOut(uint32_t ipNet);

}  // namespace coop::nat
