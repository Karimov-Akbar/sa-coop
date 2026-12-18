#pragma once
#include <string>

namespace coop::launcher::invitelink {

// The invite link (lobby::Link) opened in the browser: the site's page turns it into sacoop://join?g=<id>&k=<key>, and
// Windows starts the launcher with it (--link). The «Подключиться» page opens with the link in its field, and the host is
// asked only when the player presses the button: any page on the internet can open such a link, and an answered request
// starts the game and connects it.
void Register();  // sacoop: links of this Windows user open in this SA-COOP.exe from now on

constexpr const wchar_t* kGameWindow = L"Grand theft auto San Andreas";  // the window class of the game (0x8716D8)
// To the window of that class, a running game's or another launcher's: true when it took the link, and it comes forward
bool Send(const wchar_t* windowClass, const std::string& link);

// for the «Подключиться» page of this launcher: the page takes it once
void Keep(const std::string& link);
bool Waiting();
std::string Take();

}  // namespace coop::launcher::invitelink
