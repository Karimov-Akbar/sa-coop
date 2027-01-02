#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "common/lib/util/Util.h"
#include "entities/player/PlayerState.h"
#include "entities/player/SprintKeep.h"
#include "entities/vehicle/VehicleState.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"

namespace coop {

// The other player as seen on this machine: a real CPlayerPed (needed for clothes, fat/muscle
// and player animations) driven by the remote pad/camera through context switching.
struct RemotePlayer {
    enum class Mode { OnFoot, Driver, Passenger };

    uint8_t id = 0;
    game::CPlayerPed* ped = nullptr;
    int pedHandle = -1;
    int blip = 0;
    std::string markColour;  // the colour its owner chose for its mark here (G_MARK_COLOUR; empty: the allies' blue)

    bool hasState = false;
    OnFootState state;          // latest received state (pad/camera/health are also filled in vehicles)
    uint64_t stateRecvMs = 0;   // local time of reception
    uint32_t lastStateTime = 0; // sender time of the latest applied state (drops reordered packets)
    game::CControllerState padNew{}, padOld{};
    bool padFresh = false;      // a new pad state arrived since the last frame
    uint64_t lastWeaponTry = 0;

    Mode mode = Mode::OnFoot;
    uint16_t vehNetId = 0;
    int8_t seat = -1;           // -1 driver, 0.. passenger seats
    uint64_t enterTaskMs = 0;   // when we started the enter-car animation for this player
    uint16_t enterNetId = 0;    // an enter that came before its vehicle's copy here (its model loading), and when
    int8_t enterSeat = -1;
    uint64_t enterAskedMs = 0;
    uint64_t exitTaskMs = 0;
    uint64_t offBikeMs = 0;     // since when it is off the bike our player still rides behind it (ApplyState)
    bool deadShown = false;     // the owner reported death and the local ped plays it
    uint64_t deadSinceMs = 0;   // the owner's state said dead (its death animation may come a moment later)
    int16_t dieAnim = -1;       // the default group's animation its player fell with (G_PLAYER_DEATH), and when
    uint64_t dieMs = 0;
    game::CVector streetPos;  // where its owner was last seen in the street (its door into an interior: F8)
    int8_t doorArea = 0;      // the area its door (CPed::m_pEnex) was set for, and on which ped
    game::CPed* doorPed = nullptr;
    bool faceHeld = false;      // HoldWayfarerFace
    uint8_t seatAboard = 0;     // the pose of its seat aboard (features/aboard, G_PED_ATTACH): 0, 1 a car's seat, 2 a bench
    int aboardTask = -2;        // its copy's leading task while tied on, as last logged (ApplyState), and when it was
    uint64_t aboardOffMs = 0;   // last told off its place there
    uint64_t jetpackMs = 0;     // when it was last given the jetpack
    std::vector<uint8_t> stats; // owner's CStats block (G_PLAYER_STATS): used while the ped is processed
    uint8_t armourFull = 100;   // the most armour seen on it: a full one is 150 after the vigilante missions
    uint64_t heardMs = 0;       // its last voice frame was played (set by the voice feature)
    bool lookStale = false;     // a script here took its special character's slot: it went back to CJ, the look again
    uint64_t duckOffMs = 0;     // since when the copy's crouch differs from its owner's (a lost crouch press)
    uint64_t climbMs = 0;       // the copy climbed a wall by itself (CTaskSimpleClimb) last then
    bool animHeld = false;      // a full-body activity of its owner plays on it (Anims): its own tasks keep off it
    uint64_t overlapMs = 0;     // since when it stands inside our player (KeepApart)
    bool hiddenOnSpot = false;  // hidden while both stand on one scripted spot (or gone in through a door)
    uint64_t doorMs = 0;        // its owner goes through a door since (F2_DOOR), facing doorHeading then
    float doorHeading = 0;
    int8_t doorFromArea = 0;  // the area it was in then
    bool goneInDoor = false;    // it turned from the door on its way in: out of sight until it is inside
    uint64_t walkSetMs = 0;     // its body's walk set last asked for (KeepWalkSet)
    // a person of a script here whose place and animation it takes instead of its owner's (the bar's opponent at a pool
    // table when its owner plays there as the second player, Pool.cpp), by handle; -1: none
    int avatar = -1;
    void* avatarAnim = nullptr;  // the animation it plays of that person's
    uint16_t toyNetId = 0;       // the remote-controlled toy its player drives (RcToys), spared by our guns without
                                 // friendly fire; 0 none
    uint8_t canDriveBy = 1;      // its CPlayerInfo::m_bCanDoDriveBy: the copies take turns in the one slot
    sprint::Keep sprintKeep;     // its sprint kept to its owner's (ApplyRemote)
};

class Players : public Module {
public:
    const char* Name() const override { return "Players"; }
    void OnInstallHooks() override;
    void OnSessionStart() override;
    void OnSessionEnd() override;
    void OnPeerLeave(uint8_t id) override;
    void OnGameStarted() override;
    void OnGameShutdown() override;
    void OnPreProcess() override;
    void OnPostProcess() override;
    void OnRender() override;
    void DrawWeaponIcons();  // during the game's HUD
    bool OnCommand(const std::string& cmd, const std::vector<std::string>& args) override;

    RemotePlayer* FindByPed(game::CPed* ped);
    RemotePlayer* Get(uint8_t id);
    // the copy's model as SET_PLAYER_MODEL changes a player's (0: CJ in his clothes); false if it cannot be loaded
    static bool SetModel(game::CPlayerPed* ped, int model);
    const std::map<uint8_t, RemotePlayer>& All() const { return m_remote; }
    // our own mark in this colour on the other players' radar (BlipColour's names, empty: the allies' blue), saved in
    // coop.ini and sent to them
    void SetMarkColour(const std::string& colour);
    // the other players as arrows turned with their heading, at the end of CRadar::DrawBlips (the radar and the menu
    // map): Waypoints' hook of it calls this, and says whether it is in (MinHook takes one hook per function)
    void DrawRadarArrows();
    static void SetRadarArrowsHooked(bool hooked);
    // "G": enter the nearest vehicle as a passenger (prefers the partner's car). False: no free seat near, and then
    // onNoSeat (features/aboard: a vehicle with no seat for us) has its try. `only`: that vehicle (the host's, where its
    // mission put the host, Missions), else the nearest
    bool TryEnterAsPassenger();
    bool (*onNoSeat)(game::CVehicle* only) = nullptr;
    // features/aboard: standing on a car's bed or roof, G ties our player on it there (#183). True: done, no seat is
    // looked for
    bool (*onStandingOn)() = nullptr;
    // The host's mission moved the host and takes our player along (Missions, CS_FOLLOW), `indoors`: into an interior,
    // `onFoot`: to a start point where the host started now (StartNow), off any vehicle.
    // features/aboard, when he rides a vehicle with no seat for him. True: he stays on it, it brings him (as a seat does);
    // false: he is off it where he is, free to be moved, or was on none.
    bool (*onHostMove)(bool indoors, bool onFoot) = nullptr;
    // our states went out within the last seconds: the other games count our player as in the game (WeInherit)
    bool SentLately() const;
    // the vehicle this game's player drove last, while it exists (by handle: a reused pool slot is another car)
    game::CVehicle* LastCar() const { return game::GetVehicle(m_lastCar); }
    // our player to a spot by another player, as /tp: into that player's area (its interior's door used as a door),
    // out of its vehicle first when onFoot (else the vehicle goes along)
    void GoTo(const RemotePlayer& by, const game::CVector& spot, bool onFoot = false);
    // /tp (go over to that player) and /tphere (bring it over) once it said yes (Teleport.cpp): allowed now? (if not,
    // the chat says why: buildings are entered through their doors), and done
    bool TeleportAllowed(const RemotePlayer& other, bool bring);
    void GoToPlayer(const RemotePlayer& other);
    void Bring(uint8_t id);
    // our yes to that player's /tphere: its game may move our player once in the next 15 s (HandleTeleport)
    void AllowBring(uint8_t id) { m_bringFrom = id, m_bringUntil = NowMs() + 15000; }
    // a vehicle of this model beside our player on free ground: its handle (the script's: MARK_CAR_AS_NO_LONGER_NEEDED
    // is the caller's), -1 not yet (its model comes in the background, the pool is full), -2 no room around us
    int VehicleBeside(int model);
    // our player with another one in its vehicle: in a free seat of it (asSeat), else at the wheel of one like it beside
    // us. Later: try again (its copy not seated here yet, the model loading, no room); None: nothing for us (it walks,
    // or it is in a boat, a plane, a train)
    enum class Ride { Later, Seat, OwnVehicle, None };
    Ride RideWith(const RemotePlayer& leader, bool asSeat);
    // that player's copy takes a script person's place and animation (RemotePlayer::avatar); -1 gives it back its own
    void SetAvatar(uint8_t id, int pedHandle);
    // the vehicle FollowHost gave us for the host's full one stayed behind (a move of the host's brought us on foot): one
    // again for the same vehicle of the host's
    void ForgetOwnRide() { m_bikeFor = -1; }
    // the game throws that ped off a bike with that event (the hook of CEventKnockOffBike::CalcForcesAndAnims): another
    // player's copy behind our rider is told so (G_KNOCK_OFF)
    void TellKnockOff(void* event, game::CPed* ped);

    static Players& Instance();

private:
    void SendLocalState();
    void SendVehicleState(game::CVehicle* v);
    void DetectCarTasks();
    void FollowHost();
    void HoldForPassengerSeat();
    void GroupRides(game::CPlayerPed* me);
    void YieldClaimedSeat(game::CPlayerPed* me);
    void TakeWheelForScript(game::CPlayerPed* me);
    void HandleTakeWheel(uint8_t from, Reader& r);
    void HandleKnockOff(uint8_t from, Reader& r);
    void PutAwayStuckPhone(game::CPlayerPed* me);
    void PassengerWeaponWheel(game::CPlayerPed* me);
    void HandleOnFoot(uint8_t from, Reader& r);
    void HandleDriver(uint8_t from, Reader& r);
    void HandlePassenger(uint8_t from, Reader& r);
    void HandleEnterCar(uint8_t from, Reader& r);
    void HandleExitCar(uint8_t from, Reader& r);
    void HandleTeleport(uint8_t from, Reader& r);
    void SpawnRemote(RemotePlayer& rp);
    void DestroyRemote(RemotePlayer& rp);
    void ApplyState(RemotePlayer& rp);
    void ApplyVehicleSeat(RemotePlayer& rp);
    void DrawNameTag(RemotePlayer& rp);
    void KeepApart(RemotePlayer& rp);
    void KeepWalkSet(RemotePlayer& rp);
    void RideTrain(RemotePlayer& rp);
    bool TagAnchor(RemotePlayer& rp, float& sx, float& sy, float& alpha);
    bool SeatWithFirst(int model, int rank);
    RemotePlayer& Touch(uint8_t from);

    std::map<uint8_t, RemotePlayer> m_remote;
    uint64_t m_lastSend = 0;
    uint64_t m_markSentMs = 0;  // our mark's colour went out last then
    PadState m_lastSentPad;
    game::CVehicle* m_enterReported = nullptr;
    uint8_t m_bringFrom = 0xFF;  // AllowBring
    uint64_t m_bringUntil = 0;
    bool m_exitReported = false;
    uint64_t m_followAt = 0;
    int m_bikeFor = -1;  // the host's vehicle (no seat left in it) the partner got one for, by handle: a later car in its slot is another
    int m_firstWaitFor = -1;     // the second or third partner: the host's full vehicle it waits for the first partner's for,
    uint64_t m_firstWaitMs = 0;  // since then (SeatWithFirst)
    bool m_jetpackGiven = false;  // the partner got a jetpack for the one the host has on (Zero's and Toreno's missions)
    int m_lastCar = -1;
    int8_t m_knockOffSaved = -1;
    uint64_t m_enterHeldSince = 0;  // the enter button (triangle) held on foot since
    bool m_enterHeldUsed = false;
    bool m_deathSent = false;  // our player's death animation went out (G_PLAYER_DEATH)  // our player's own knock-off setting while it rides behind on the other player's bike
    uint64_t m_selfBrakeLogMs = 0;  // our car braking with no brake pressed, last told then
    uint64_t m_groupRideMs = 0;
    uint64_t m_yieldMs = 0;
    uint64_t m_wheelAskMs = 0;      // TakeWheelForScript asked the driver's game for the wheel then (0: not asking)
    int m_rideCar = -1;             // the other player's car we ride in, by handle, and since when
    uint64_t m_rideSinceMs = 0;
    std::vector<int> m_riders;      // our followers we sent into it
};

// helpers shared with other modules
int ActivePrimaryTaskType(game::CPed* ped, void** taskOut = nullptr);
// a player seated aboard with no seat of the game's (features/aboard): the seat's pose on him (1 a car's seat, 2 a bench),
// or 0 off
void HoldSeat(game::CPed* ped, uint8_t pose);
bool TaskWalks(game::CPed* ped);  // a go-to task walks it (a door's walk-in, a script's), not its pad
// our player was put into interior `area` at `inside` by the mod (a teleport, a follow): the street door it came
// through, as a door's use sets it (SET_CHAR_HAS_USED_ENTRY_EXIT); `from`: where it stood before
void UseStreetDoor(int area, const game::CVector& inside, const game::CVector& from);
// The people on their way into v stop, before v is deleted: some of their tasks use it unchecked once it is gone (the
// door opened from outside, MTA guards 0x646026).
void StopEntering(game::CVehicle* v);
int PassengerSeatOf(game::CVehicle* v, game::CPed* ped);
// another player sits in this passenger seat of v in its own game (its state says so, its copy here may not be in yet);
// beforeUs: only one who goes before ours in PartnerRank's order (the host first), who keeps the seat when both took it
bool PlayerInSeat(game::CVehicle* v, int seat, bool beforeUs = false);
// An enter-car task keeps the door it goes to (node 8..11), not the passenger seat (the script command turns a seat
// into a door): the seat back for the network.
int SeatOfTargetDoor(int door);
// a passenger seat this vehicle has, or -1 (any): a seat it does not have gives the game a garbage door and a crash
int SeatOrAny(game::CVehicle* v, int seat);
// this game keeps what a player who leaves had in the others' sight, its cars and people: with more games left each would
// keep its own copy of them, and show the others' on top of it. The host's, or with the host gone the first one's in line.
bool WeInherit(uint8_t leaving);
// the partners in an order all games share: 0 the first, 1, 2; the host -1
int PartnerRank(uint8_t id);
// that player's place around a leader in the middle (0 the first partner's, 1, 2): its rank, and the host beside a partner
// (in its activity, aboard its vehicle) the leader's own place
int PlaceRank(uint8_t id, uint8_t leader = 0xFF);
// from someone facing heading, `apart` away: the first partner at its right hand, the second at its left, the third behind
// it (leader: who that is, when it may be a partner)
game::CVector PartnerSide(float heading, uint8_t id, float apart, uint8_t leader = 0xFF);
// distance to the nearest remote player in the same interior (huge when there is none), and who it is
float RemoteDistance(const game::CVector& p, int8_t area, uint8_t* who = nullptr);
// Three or four players: a game shows the others what stands near any of them, also near a third player far from ours. That
// stays out of this game's pools, as it would with two players, until it comes `within` of our player or its toy
bool FarFromUs(const game::CVector& at, int8_t area, float within);
// the same to what a remote player sees from: its CJ or its remote-controlled toy (RcToys)
float RemoteViewDistance(const game::CVector& p, int8_t area);
// the copy here of the remote-controlled toy that player drives (RcToys), or null
game::CVehicle* RemoteToy(const RemotePlayer& rp);
// Direction the radar/map arrow of a remote player is drawn at: top-down radar and the pause map are north-up;
// only the rotating gameplay radar subtracts the radar transform heading. Exposed for the semantic regression.
float ArrowAngle(float heading, bool topDown, bool mapShown, float transformHeading);

// the colour that player chose for its mark on the others' radar (its arrow), the allies' blue for none
game::CRGBA MarkRgba(const RemotePlayer& rp);
game::CRGBA MarkRgba(const std::string& colour);
// a player's nickname in the chat and over its head (ARGB): in the colour it chose for its mark, the host's too
uint32_t NameColour(uint8_t id);
// one of the colours a mark can have (a name of the game's or RRGGBB): one chosen, not empty or garbage
bool MarkColourChosen(const std::string& colour);
// our CJ sits in a vehicle a mission froze in place (FREEZE_CAR_POSITION), parked out of the world: ZERO4's RC part
// keeps it on a BMX in the air of area 10, ZERO2 in a van under Zero's shop. No place for another player to come to.
bool OwnCarFrozen();

}  // namespace coop
