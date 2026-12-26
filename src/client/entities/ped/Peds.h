#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>

#include "common/lib/buffer/Buffer.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"

namespace coop {

struct PedSyncState {
    uint32_t time = 0;
    game::CVector pos, vel;
    float heading = 0;
    uint8_t moveState = 1;
    uint8_t health = 100, armour = 0, weapon = 0;
    uint8_t flags = 0;  // F_*
    uint16_t vehNetId = 0;
    int8_t seat = -1;  // F_IN_VEHICLE: current seat, F_ENTERING: target seat (-1 driver)
    int8_t area = 0;
    game::CVector aim;  // F_AIMING: gun target relative to pos
    uint8_t aimKind = 0;  // F_AIMING: 0 the point above, 1 player aimId, 2 ped netId aimId
    uint16_t aimId = 0;
    // action animation (anything but locomotion): this game's IFP block, 0xFFFF = none, and its name's key (anim::NameKey)
    uint16_t animBlock = 0xFFFF, animFlags = 0;
    uint32_t animKey = 0;
    float animTime = 0;
    uint8_t walkGroup = 0xFF;  // CPed::m_nAnimGroup: its walk set (a script's SET_ANIM_GROUP_FOR_CHAR: drunk, old, ...)
    uint8_t extra = 0;         // X_*
    enum : uint8_t {
        X_WAVE = 1,  // a gang war's attacker (CPed::bPartOfAttackWave): on the radar
    };

    enum : uint8_t {
        F_DEAD = 1,
        F_DUCKING = 2,
        F_IN_VEHICLE = 4,
        F_AIMING = 8,
        F_FIRING = 16,
        F_ENTERING = 32,  // walking to / opening vehicle vehNetId
        F_LEAVING = 64,
        F_NO_DRAG = 128,  // its script keeps it at the wheel (SET_CHAR_CANT_BE_DRAGGED_OUT)
    };
};

// NPC known to both players. owner == my id: simulated here and announced; otherwise a mirror.
struct NetPed {
    uint16_t netId = 0;
    game::CPed* ped = nullptr;  // mirror: nullptr until it could be spawned (model streaming, vehicle missing)
    int handle = -1;
    uint8_t owner = 0;
    uint16_t model = 0;
    uint8_t pedType = 4;
    std::string special;  // model name for special character slots 290-299
    // owner side
    uint64_t lastSendMs = 0;
    int lastClip = -1;  // shots are detected by the clip emptying
    uint8_t lastWeapon = 0;
    uint64_t lastShotMs = 0;
    // mirror side
    bool hasState = false;
    PedSyncState state;
    uint64_t recvMs = 0;
    uint64_t lastTaskMs = 0;
    game::CVector lastTaskTarget;
    uint8_t lastTaskMove = 0;
    bool deadApplied = false;
    bool apart = false;         // hidden in a car that is not here for our player's school (Vehicles::Apart)
    uint64_t unshownSince = 0;  // alive in its owner's game and not made here since then (0: shown)
    int blip = 0;               // X_WAVE's radar blip here
    bool unshownTold = false;
    uint64_t corpseMs = 0;   // its body last moved to where its owner's lies
    uint64_t lastHitMs = 0;  // our player hit it (sent to the owner): its loot falls here if it dies of it
    uint64_t askedMs = 0;    // we asked its owner for it (a Grove member to recruit, a hooker by our car)
    uint8_t hitWeapon = 0, hitPiece = 0, hitDir = 0;  // that hit: it dies of the same one here
    bool dying = false;                               // its death goes through the game's damage (Damage lets it pass)
    uint64_t lastRamMs = 0;  // our player's car hit it (sent once per contact)
    uint8_t gunMode = 0;  // 0 none, 1 aiming, 2 shooting
    int gunTargetHandle = -1;  // ped aimed at, -1: gunTarget point
    game::CVector gunTarget;
    uint64_t gunTaskMs = 0;
    uint64_t weaponMs = 0;     // the last weapon change: its own timer, the walk tasks' held a walking mirror's gun back
    uint16_t enterVeh = 0;
    uint64_t enterTaskMs = 0, leaveTaskMs = 0;
    uint64_t jackWaitMs = 0;  // out of its car in its game while a player gets in here: since then the jack here pulls it out
    uint64_t duckMs = 0;  // its crouch last set as the owner's
    bool hanging = false;  // its owner is in the air there (a fall): the copy is held where it is
    int ropeHandle = -1;   // the copy (its script handle) that went down a SWAT rope of its own, until both are down
    float ropeTop = 0;     // the height that rope hangs from
    uint16_t animBlock = 0xFFFF, baseBlock = 0xFFFF;  // action animation replayed on the mirror, the full-body one under it
    uint32_t animKey = 0, baseKey = 0;                // (a fight stance under punches), by block and name
    uint16_t seatBlock = 0xFFFF;                // a script's animation its owner plays in a car, laid over the seat's here
    uint32_t seatKey = 0;
    float seatTime = 0;
    float animTime = 0;                         // owner's time of it in the latest state (restarts go back)
    bool animFull = false;                      // it is not partial: locomotion tasks must wait
    // mirror: its owner handed it to another player (not ours) and that game announces it under a number of its own in a
    // moment: kept until then for that announcement (TakeHanded), else it goes then
    uint64_t handedUntil = 0;
    uint8_t handedTo = 0xFF;
};

class Peds : public Module {
public:
    const char* Name() const override { return "Peds"; }
    void OnInstallHooks() override;
    void OnSessionEnd() override;
    void OnPeerLeave(uint8_t id) override;
    void OnGameStarted() override;
    void OnGameShutdown() override;
    void OnPreProcess() override;
    void OnPostProcess() override;

    static Peds& Instance();
    NetPed* Find(game::CPed* ped);
    game::CPed* FindOwned(uint16_t netId);  // our live ped announced under netId
    int HandleOf(uint16_t netId);            // script handle of the live ped (ours or a mirror), -1 if none
    uint8_t OwnerOf(uint16_t netId) const {  // the player whose game has it, 0xFF: no such ped here
        auto it = m_byId.find(netId);
        return it == m_byId.end() ? 0xFF : it->second.owner;
    }
    // special character slots (models 290-299) are filled by name at run time
    void RememberSpecialModel(int model, const char* name);
    std::string SpecialName(int model) const;  // what the slot was filled with here, "" if nothing
    // the model here of the special character `name`: its slot, or a free one asked for it, from the top (scripts and
    // cutscenes fill them from 290); -1 while it loads or with no slot free
    int SpecialModelFor(const std::string& name);
    void SpecialWorn(int model);  // a copy wears a special model we asked for: it is kept by that from now on
    // a script here fills that slot with another character: the copies wearing it are made again elsewhere (the game
    // drops the model from under script people, and a copy is one)
    void RespawnCopiesOf(int model);
    // a partner (re)started its game: announce our peds again
    void Reannounce();
    // our ped goes to player `to` (it takes the mirror over as its own) and ours is deleted
    void GiveAway(uint16_t netId, uint8_t to);
    // this game would drop the ped, the other player is nearer: it goes to that player's game (false: not ours to give)
    // noGround: this game has no ground under it any more (it would fall through the map), so its own view does not count
    bool QueueGiveAway(game::CPed* ped, uint8_t to, bool noGround = false);
    // a kind of ped the other game can take over (a mirror is a civilian there: no cops, medics or firemen)
    static bool CanGiveAwayType(const NetPed& np);
    static bool CanGiveAwayType(const NetPed& np, uint8_t to);  // a cop to the game of a wanted player, too
    // a script that runs in each game for its own player made this ped (a shop's seller, the range's shooters, a
    // casino's dealers, an airport's guard): it stays this game's own (sideJob: a side job's, kept local only indoors)
    void MarkLocal(game::CPed* ped, bool sideJob, bool inCarToo = false);
    // a ped fired a gun (CWeapon::Fire): ours shows as firing (F_FIRING), a copy's shot counts in the stats line
    void ShotFired(game::CPed* ped);
    // a copy of the other game's ped sits on this seat of the car in its owner's game, or goes for it (seat -1: the
    // driver's), while the copy here is not there yet: Ryder sat beside the host there, his copy still walked here, and
    // our player took his seat ("Ryder sank into the ground")
    bool SeatClaimed(game::CVehicle* v, int seat);

private:
    void ScanOwned();
    void HideTwins();
    void AskForTheirs();
    void Announce(NetPed& np);
    void SendState(NetPed& np);
    void HandleCreate(uint8_t from, Reader& r);
    void HandleRemove(uint8_t from, Reader& r);
    void HandleSync(uint8_t from, Reader& r);
    void HandleOwner(uint8_t from, Reader& r);
    void ApplyMirror(NetPed& np);
    bool EvictRandomCopy();
    game::CPed* SpawnMirror(NetPed& np);
    bool TakeHanded(NetPed& np);  // np's ped is the one its owner was just handed by another game: ours of it becomes np's
    void Forget(uint16_t netId, bool deletePed);
    void Adopt(NetPed& np);
    // keep: this game's own people now (it left: `left`), else deleted (it restarted)
    void DropMirrorsOf(uint8_t id, bool keep, bool left = false);
    PedSyncState Capture(NetPed& np);

    std::map<uint16_t, NetPed> m_byId;
    std::map<game::CPed*, uint16_t> m_byPtr;
    // a record's link goes only if it is still its own: a newer ped in the same pool slot keeps the one it got
    void Unlink(game::CPed* ped, uint16_t id) {
        if (auto it = m_byPtr.find(ped); it != m_byPtr.end() && it->second == id) m_byPtr.erase(it);
    }
    uint16_t m_nextId = 1;
    std::map<int, std::string> m_specialNames;
    std::set<int> m_ourSpecials;  // special slots SpecialModelFor asked for (no script or cutscene holds them)
    std::map<game::CPed*, uint8_t> m_giveAway;  // to hand over after the population code (ped -> player)
    std::map<int, bool> m_local;                // MarkLocal: script handle -> made by a side job
    std::set<int> m_localInCar;                 // of m_local: a girlfriend's, shown anywhere unless the other game has her (OwnGirl)
    bool OwnGirl(int model) const;
    std::set<int> m_hiddenTwins;                // of m_local: hidden while a copy of the host's mission person stands there
    uint64_t m_lastScan = 0, m_lastStatsMs = 0;
    bool m_wasReady = false;
    int m_mirrorShots = 0;  // diagnostics: shots fired by mirrors since the last stats line
};

// the interior a ped is in, by its area or, for the interiors' own people (they keep area 0), by a player near it
int8_t AreaOf(game::CPed* ped);

}  // namespace coop
