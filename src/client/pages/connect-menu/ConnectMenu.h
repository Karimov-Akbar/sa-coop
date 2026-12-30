#pragma once
#include <string>

namespace coop::ui {

// In-game "SA:COOP" window (F9 / shown automatically in the main menu): nickname, address,
// port, password, "Connect" and "Create server" (with save slot selection).
void SetConnectMenuVisible(bool visible);
bool IsConnectMenuVisible();
// the window on its list of open games, as its item opens it but without asking the servers (the stand's pictures fill
// the list themselves)
void ShowOpenGames();
// the launcher gives an invite link opened while the game runs: the window asks its host at once and
// shows how it goes. False: no link in the text.
bool OpenInviteLink(const std::string& text);
// a key pressed while its keys page waits for one: taken as that action's key (true: the key is used up)
bool ConnectMenuKey(int vk);
void ProcessConnectMenu();  // per frame, before rendering
void RenderConnectMenu();
#ifdef COOP_TESTBOT
int TestConnectPage();          // 0 join form, 1 host form, 2 keys page, 3 open games, 4 session/busy
void TestConnectTab(int tab);   // 0 join, 1 host
void TestConnectOpenGames();
#endif

}  // namespace coop::ui
