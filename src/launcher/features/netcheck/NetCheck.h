#pragma once
#include <string>

namespace coop::launcher::netcheck {

// What decides whether friends get in by the invite code, checked from here the way the mod's server goes about it.
enum class Mark { Wait, Good, Warn, Bad };
struct Item {
    std::wstring value;
    Mark mark = Mark::Wait;
};
struct Result {
    Item internet;  // the signalling servers answer (the code's channel)
    Item upnp;      // the router opens a port when asked
    Item firewall;  // Windows lets coop-server.exe take connections
    Item outer;     // the address the internet sees: our own or shared (carrier NAT)
    Item tools;     // zapret and VPN adapters
    Item zerotier;  // ZeroTier's roots answer: the way left when nothing else opens
    std::wstring summary;
    Mark summaryMark = Mark::Wait;
    bool canAllow = false;  // Windows Firewall blocks the server: «Разрешить» asks for administrator rights
    bool done = false;
};

void Run();  // every check at once, on threads of their own
Result Get();
bool Running();
bool AllowServer();  // the firewall's rule for coop-server.exe (UAC prompt); true when it was asked

}  // namespace coop::launcher::netcheck
