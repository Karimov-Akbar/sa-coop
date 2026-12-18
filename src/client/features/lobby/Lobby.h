#pragma once
// The host's side of the list of open games (common/api/lobby, the launcher's «Подключиться»): with [lobby] public = 1
// the hosted game is announced on the list's topic at its start, on a change and every two and a half minutes; a player's
// request shows in the middle of the screen, and Y sends that player the invite code and the password, sealed for its key
// alone. The invite link (15.12.2026) brings the same requests to a game that is not in the list.
#include <string>

namespace coop::lobbyhost {

// the request in the middle of the screen (Overlay, after every other question) or in the F9 window, empty when there is none
std::string Text(std::string& hint);
// it was drawn this frame: Y and N take it a second after it came on screen
void Shown();
// Y or N to it; false when no request is on screen
bool Key(bool yes);
// the game closes: its end goes to the list's servers now, a second and a half at most
void Leave();
// F9's «Скопировать ссылку»: the invite link of this hosting, its requests taken until this server ends; empty without a
// server with a code
std::string ShareLink();

}  // namespace coop::lobbyhost
