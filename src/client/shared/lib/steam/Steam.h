#pragma once
// Steam as a third way into a game, beside the invite code and ZeroTier (09.12.2026): a host's game makes a private Steam
// lobby with its invite code and password, the host invites a friend from Steam, and the friend's game joins by that
// code with the packets carried by Steam (ISteamNetworkingMessages: straight when it can, else Valve's relays).
// Steam knows SA:COOP as Valve's test application Spacewar (AppID 480), as the SA:United fork does: the players' Steam
// shows "Spacewar" while the game runs. Valve's coop\steam_api.dll is loaded by its full path; without it, or without a
// running Steam, nothing here starts and the other ways are as they were.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace coop::steam {

bool Start();  // the game's thread; true when Steam runs and took us as Spacewar
bool Ready();
// An invite the launcher took while the game was not running (it passes the lobby to the game it starts): joined as if
// accepted here.
void AcceptInvite(uint64_t lobby);
void Stop();   // at the game's exit
void Pump();   // the game's thread, every frame: Steam's callbacks
// Steam's overlay, which steam_api.dll loads itself in SteamAPI_Init: a start that brought it in leaves a mark till
// OverlayLived; a mark left by a start that died turns it off ([steam] overlay = 0) and steam_api.dll may not load it.
void OverlayLived();      // the game's thread, from its menu on: the mark goes 10 s after the overlay came in
bool OverlayTurnedOff();  // at this start

uint64_t Me();
std::string NameOf(uint64_t id);

// A lobby of ours for the hosted game: its invite code, password and protocol. The id is 0 till Steam made it.
void HostLobby(const std::string& code, const std::string& password, int places);
void LeaveLobby();
uint64_t Lobby();
bool InLobby(uint64_t player);  // a member of our lobby: its game may talk to our host's bridge
// Steam's own invite dialog over the game for our lobby; false without the overlay (the friend list's "Invite" then)
bool InviteDialog();

// A friend's invite this player accepted in Steam: the lobby's code and password and its owner (the host)
struct Invite {
    std::string code, password;
    uint64_t host = 0;
    int protocol = 0;
    bool closed = false;  // no game there: the lobby is gone or did not take us, or its host left it
};
void OnInvite(std::function<void(const Invite&)> handler);
// The way of a join by this code: through Steam to the host's id (net-client takes a tunnel), 0 for the code's own ways.
// Kept for the code while the player stays with it: a rejoin after a drop goes through Steam again.
void SetRoute(const std::string& code, uint64_t host);
uint64_t RouteFor(const std::string& code);
void LeaveFriendsLobby();  // its invite was not taken, or the join by it came to nothing

// Packets: a bridge thread's own (Steam's networking is called under one lock with the callbacks)
bool Send(uint64_t to, const void* data, uint32_t len);
struct Message {
    uint64_t from = 0;
    std::vector<uint8_t> data;
};
void Receive(std::vector<Message>& out);  // what came since the last call
void Forget(uint64_t peer);               // its session ends

}  // namespace coop::steam
