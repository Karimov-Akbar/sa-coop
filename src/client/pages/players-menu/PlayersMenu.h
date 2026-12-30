#pragma once
#include <cstdint>
#include <string>

namespace coop::ui {

// The F2 window: the players with their role, money and ping; another player's row gives that player a weapon of ours (the
// pistol) or money (the game's $ sign), and its speaker opens a strip of how loud we hear that player's voice (17.12). It
// takes the mouse and the keys while open, as F9 does.
void SetPlayersMenuVisible(bool visible);
bool IsPlayersMenuVisible();
void TogglePlayersMenu();  // F2: opened online and in the game only
void RenderPlayersMenu();
// Esc: the voice strip open under a player's row closes first, the window stays; false: none was open
bool ClosePlayersMenuStrip();
// tests (the debug bot): the window open with the gift row for that player, the amount typed in
void TestGift(uint8_t to, const std::wstring& amount);
// the window open with that player's voice strip, its volume set (none: below 0)
void TestVoiceStrip(uint8_t of, int percent);
#ifdef COOP_TESTBOT
int TestPlayersGiftTo();
int TestPlayersVoiceFor();
#endif

}  // namespace coop::ui
