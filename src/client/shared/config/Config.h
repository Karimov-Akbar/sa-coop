#pragma once
#include <string>

#include "common/lib/i18n/I18n.h"

namespace coop {

// Client settings, coop\coop.ini (written by the launcher, editable by hand).
struct ClientConfig {
    // [player]
    std::string nickname = "Player";
    std::string skin;                 // worn instead of CJ (features/skins): a model's number or an own skin's file, empty: CJ

    // [connect]
    bool autoConnect = false;  // the F9 menu by default; launchers and test setups switch it on
    std::string host = "127.0.0.1";
    int port = 7788;
    std::string password;
    bool wantsHost = false;   // started from "Create server" in the launcher
    int loadSlot = 0;         // host: save slot (1..8) to load automatically, -1 a new game, 0 = choose in the menu
    bool friendlyFire = false;  // host: the players can hurt each other
    bool partnerTeleport = true;  // host: the partners may use /tp and /tphere
    bool sharedLife = false;      // host: a partner's death fails the host's story mission
    bool partnerCheats = true;    // host: cheat codes work (0 bans everyone's, the host's too)
    int maxPlayers = 2;           // host: how many play, 2 to 4
    std::string lobbyLanguage;    // host: [lobby] language, one of lobby::kLanguages the list names the game with (empty: the mod's)
    bool lobbyPublic = false;     // host: [lobby] public, the game is in the launcher's list of open games (features/lobby)
    // partner: the last game it got into (F9's «Вернуться»): the host's name and what the join took. Apart from host and
    // password, which every attempt writes, a code typed wrong among them
    std::string lastHost, lastJoin, lastPassword;
    int lastPort = 7788;
    // partner: the code a host of the list of open games gave last (this window's list or the launcher's). That host is a
    // stranger, however the code is used again: its world loads only past the check (flow::CanLoadAnyway)
    std::string listedCode;

    // [game]
    bool windowed = false;
    bool windowedStrict = false;      // test setups: quit at once if windowed mode could not be applied
    int windowX = -1, windowY = -1;   // -1 = centre
    int width = 0, height = 0;        // 0 = use the game's video mode
    bool borderless = false;          // windowed without a frame, up to the whole screen (a fullscreen look)
    std::string windowTitle;          // the window's caption (empty: the game's): tells two copies apart to a recorder
    bool multiInstance = false;       // allow several game copies (testing)
    bool runInBackground = true;      // keep simulating when the window is not focused
    bool streamCache = true;          // the game's files read through Windows' cache (off: past it, as the game does)
    bool noPauseMenu = true;          // the world keeps running while the pause menu is open
    std::string userDir;              // custom "GTA San Andreas User Files" directory (empty = auto)
    bool skipIntro = true;
    bool partnerBlip = true;          // the other players' marks on the radar and the map
    std::string markColour;           // our own mark's colour there, as the other players see it: white, red, green,
                                      // blue, yellow or RRGGBB (empty: the allies' blue)
    bool partnerArrow = true;         // ...drawn as an arrow turned with their heading, as the game draws its player
    enum : int { TAGS_NONE = 0, TAGS_ALL = 1, TAGS_HEALTH = 2 };
    int nameTags = TAGS_ALL;          // over the players' heads: name, health and armour; the bars alone (#219); nothing
    bool gps = true;                  // the road route to the map target on the radar while driving

    // [voice]
    bool voiceEnabled = true;
    int voiceKey = 0x42;              // VK_B, push to talk
    bool voiceAlwaysOn = false;
    bool voiceToggle = false;         // a press of the key turns the microphone on, the next one off
    float voiceVolume = 1.0f;
    float micGain = 1.0f;
    int voiceProximity = 1;           // 0 one volume, 1 fades with distance to a floor, 2 silent past 60 m or in another interior
    int micDevice = -1;               // WAVE_MAPPER
    int speakerDevice = -1;

    // [discord]
    bool discordStatus = true;        // enabled: the player's status in Discord (features/discord)
    // [steam]
    bool steamWay = true;             // enabled: invites and joins through Steam as Spacewar (features/steam-join)
    bool steamOverlay = true;         // overlay: Steam's overlay in the game; off by itself after a start it did not live

    // [keys]
    int chatKey = 0x54;               // T
    int passengerKey = 0x47;          // G
    int playerListKey = 0x71;         // F2
    int skinsKey = 0x73;              // F4: not a letter, a cheat code being typed never opens the skins

    // [debug]
    bool debugOverlay = false;
    bool cleanScreen = false;         // the mod draws nothing over the game (chat, names, menus): video recording
    bool verboseLog = false;
    bool forceRelay = false;          // invite codes: skip the direct attempt (relay tests)
    bool firewallPrompt = true;       // hosting: ask Windows to let the server through its firewall (off in test setups)
    std::string serverData = "server-data";  // the hosted server's folder in coop\ (test setups keep theirs apart)

    std::wstring coopDir;             // directory with coop.dll (…\coop\)
    std::wstring gameDir;             // directory with gta_sa.exe
    std::wstring iniPath;

    bool Load(const std::wstring& coopDirectory);
};

ClientConfig& Cfg();

}  // namespace coop

// A text of the interface where it is used, in Russian and English: TR("Подключиться", "Connect"). The other languages
// are found by the English one (common/lib/i18n), the language is [player] language.
#define TR(ru, en) (::coop::i18n::Tr(ru, en))
