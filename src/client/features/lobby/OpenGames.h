#pragma once
#include <string>
#include <vector>

#include "common/api/lobby/Lobby.h"

namespace coop::opengames {

// The list of open games in the F9 window, as the launcher's «Подключиться» shows it (common/api/lobby): the hosts that
// let strangers in. A game is joined by a request the host answers in its game with Y; the code comes sealed for us alone.
using Game = lobby::Listed;

enum class State { Idle, Loading, Ready, Failed };
void Refresh();  // asks the signalling servers for the list; the window calls it at open and every 20 s
State Status();  // on the game's thread, each frame the list is shown: the servers' answers are taken here
std::vector<Game> List();

enum class Answer { None, Waiting, Yes, No, Silent };
void Ask(const Game& game, const std::string& nickname);
Answer Asked();
std::string Code();       // the invite code of a host that said yes
std::string Password();   // and its game's password
std::string AskedHost();  // its nickname (UTF-8)
void Forget();            // the request is over: the join started, or the list was left
// the list from these messages of kTopic as if the servers had sent them (the stand's pictures of the window)
void Fill(const std::vector<std::string>& messages);

}  // namespace coop::opengames
