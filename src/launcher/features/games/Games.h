#pragma once
#include <string>
#include <vector>

#include "common/api/lobby/Lobby.h"

namespace coop::launcher::games {

// The open games of common/api/lobby: the hosts that let strangers in. A game is joined by a request the host answers in
// its game; the code comes sealed for this launcher alone.
using Game = lobby::Listed;

enum class State { Idle, Loading, Ready, Failed };
void Refresh();  // asks the signalling servers for the list (on a thread); the page calls it at open and every 20 s
State Status();
std::vector<Game> List();

enum class Answer { None, Waiting, Yes, No, Silent };
void Ask(const Game& game, const std::string& nickname);
Answer Asked();
std::string Code();      // the invite code of a host that said yes
std::string Password();  // and its game's password
std::string AskedHost(); // its nickname (UTF-8)
void Forget();           // the request is over: the game started, or the page closed

}  // namespace coop::launcher::games
