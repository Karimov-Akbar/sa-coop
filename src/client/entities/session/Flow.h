#pragma once
// Internal: co-op session flow (host / join / world loading) shared by Core and the connect menu.
#include <cstdint>
#include <string>
#include <vector>

namespace coop::flow {

enum class Phase {
    Idle,            // not in a session
    StartingServer,  // local server process is starting
    Connecting,
    WaitingWorld,    // joined as partner, waiting for the host's save
    LoadingWorld,    // a save is being loaded
    Playing,         // in the shared world
};

struct SaveSlotInfo {
    int slot = 0;          // 1..8
    bool exists = false;
    std::string title;     // date and in-game info
};

Phase GetPhase();
std::string StatusText();          // human readable status for the UI
const std::string& LastError();

void Host(int slot, uint16_t port, const std::string& password);  // slot 0 = current game (in-game hosting)
// steamHost: through Steam to that player's game (a Steam invite, features/steam-join); 0: by the code's or the address's own
// ways
void Join(const std::string& host, uint16_t port, const std::string& password, uint64_t steamHost = 0);
// partner: the last join ended because the host's world did not pass the check (save::Check), and its player may take that
// world all the same: it came by a code, an address or Steam, so the player knows the host. A host of the list of open
// games is a stranger: no such offer. LoadAnyway joins the same way again, and that session's worlds load unchecked.
bool CanLoadAnyway();
void LoadAnyway();
void Leave();
void SaveConnectSettings();  // the menu's choices (nickname, mode, address, language, the host's options, keys) to coop.ini

std::vector<SaveSlotInfo> ListSaveSlots();
void Update();             // per frame
void OnGameStarted();
void OnGameShutdown();
// progress: the game we play, later (the host's story moved on, or a fresh snapshot after the server's stored one): it
// loads at the next mission's start point; else it is another world than ours (the host loaded a save) and loads as soon
// as it can
void OnWorldReceived(const std::vector<uint8_t>& data, bool progress);
// The game's own load of a save starts (CGenericGameStorage::GenericLoad): false when it is a host's world that does not
// fit this game. A world that came while the game had none of its own (the main menu before the first game: no models,
// no pools, no tags yet) is checked here, where the game has them.
bool LoadMayStart();
// partner: a garage's number in the host's game by its number here and back (the host's mods may have more of them, and the
// numbers on the network are the host's). -1: this game has no such garage.
int HostGarage(int own);
int OwnGarage(int host);
// the game closes: the host's server stops as on a disconnect
void OnGameExit();
void RequestFreshWorld();  // host: the server asked for a fresh snapshot
void OnHostInPrologue();   // partner: the host plays a new game's prologue alone, the partner waits for its end
void OnWorldNone();        // partner: no world to load yet, the server sends it when the host has its game
void OnNewGameFromHost();  // partner: the prologue is over (no save of it yet): a new game of its own, next to the host
bool IsFollower();         // partner: in that new game until the host's first save arrives
bool InHostWorld();
// partner: the host plays on a phone, whose world comes as no PC save: we play our own, with the host's story in it
// (features/host-vars). The world's numbered things differ there (pickups, tags, purchases): those are each player's.
bool PhoneHost();
// partner of a phone host: while the host's story values are on ours (host-vars says so), our own world's story threads
// stand still (Missions' HookScriptProcess asks)
void SetHostStoryOn(bool on);
bool HoldsOwnStory(const void* script);
bool HostWorldWaiting();  // partner: the host's world after its progress waits to load (at the next mission's start point)
bool HostWorldLoading();  // partner: and loads now (the screen going dark for it, or the load itself)
// online and in the world both games share: the host always, a partner once it plays the host's world (before that
// its pickups, purchases, cheats and the host's ones belonged to two different worlds)
bool InSharedWorld();        // partner: playing the host's world (not its own game while it waits, not during a prologue)
void WorldProgressed();    // host: the story moved on, the partners in the game get the world again

// partner: where it stood before a reload of the host's world after its progress, put back after the load
struct SavedSpot {
    float x = 0, y = 0, z = 0, heading = 0, health = 100, armour = 0;
    int8_t area = 0;
    bool byDoor = false;  // indoors: the street door it came in by (one room has many: all the Bincos)
    float doorX = 0, doorY = 0;
    int activeWeapon = 0;
    int weapons[13] = {}, ammo[13] = {};
    // the car the partner drove last, when it stands close by: it is in the new world too
    int carModel = 0;
    float carX = 0, carY = 0, carZ = 0, carHeading = 0, carHealth = 1000;
    uint8_t carColors[4] = {};
};
bool TakeSavedSpot(SavedSpot& out);

// Path of the local world copy used by the partner (written into the redirected save slot).
std::wstring PartnerWorldPath();
constexpr int kRedirectSlot = 7;   // 0-based slot index whose file name is redirected (slot 8 in the menu)

}  // namespace coop::flow
