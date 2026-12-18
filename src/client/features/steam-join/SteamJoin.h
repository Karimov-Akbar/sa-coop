#pragma once
// Joining through Steam (shared/lib/steam): a hosting game keeps a private Steam lobby with its invite code and password
// and a gate for its members' packets; a friend who accepts the host's Steam invite joins by that code at once, the way
// through Steam. With [steam] enabled = 0, no coop\steam_api.dll or no running Steam the other ways stay as they were.
namespace coop::steamjoin {

void Frame();      // every frame, the main menu's too (core::CommonFrame): Steam's callbacks, the lobby, the gate
bool CanInvite();  // F9: a hosted game with its lobby made
void Invite();     // F9's button: Steam's invite dialog, or how to invite from the friend list

}  // namespace coop::steamjoin
