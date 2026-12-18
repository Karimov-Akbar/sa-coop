#pragma once

#include <string>

namespace coop::firewall {

// Windows Firewall towards a program that takes connections, on the network profiles in use now. Blocked: a rule blocks
// it (a "Windows Security Alert" cancelled, or never seen behind the full-screen game, leaves block rules). NoRule:
// nothing allows it there (only Private networks were ticked while the network is Public). Unknown: not readable.
enum class State { Allowed, Blocked, NoRule, Unknown };
State Check(const std::wstring& program);

// Asks Windows for administrator rights (its UAC prompt) to replace the program's rules with one that allows it on
// every network. False when the player refused or it could not be asked; the rules change a moment after true.
bool AllowElevated(const std::wstring& program);

// Windows Firewall blocks every incoming connection on a network in use now ("Block all incoming connections, including
// those in the list of allowed apps"): the rules above do not matter then
bool BlocksAllInbound();
// The firewalls Windows Security Center knows, its own among them, "name (on)" joined by commas: an antivirus's own
// firewall can keep friends out where Windows lets them in. Empty when it cannot tell (server editions)
std::string Firewalls();

// zapret runs here (winws.exe): it takes the outgoing packets of the ports it is set to and sends them on its own way
// (WinDivert). Suspected when a host's answers reached no friend (07.12.2026), the same came with it off later. Empty
// when it does not run, else what runs
std::string PacketChangers();

// The antivirus products Windows Security Center knows, with their state: one with a network attack blocker may keep a
// host's packets out though Windows lets them in (08.12.2026). Empty when it tells none
std::string Antiviruses();

}  // namespace coop::firewall
