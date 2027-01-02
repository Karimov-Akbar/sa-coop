# x86-64 layout and ABI audit (sa_modern v0.5.0)

This audit was made after two v0.5.0 live crashes were traced to x86-64 assumptions that the
legacy 32-bit target tolerated:

- `CTagManager::TagDesc` was accessed with the legacy 8-byte stride instead of the x64 16-byte layout.
- `CFireManager::StartFire(CVector, ...)` was hooked with three separate floats instead of a
  by-value `CVector` (Windows x64 passes it through a hidden pointer).

The same review looked for every remaining instance of those classes of problem.

## Root-cause classes checked

1. **Raw 32-bit field offsets** passed to `Field<...>()`, indexed from byte pointers, or used as
   `Ref<...>(ptr + n)`, bypassing `GAME_FIELD_OFFSET`.
2. **Raw 32-bit size/stride assumptions**: object pool strides, arrays of game structures, and
   local buffers passed to game constructors or copied with `memcpy`/`memset`. These bypass
   `GAME_CLASS_SIZE`; undersized buffers are stack/heap overflows and oversized/undersized strides
   read and write unrelated fields.
3. **Local view structures** (`Game.h`, `Types.h`) whose direct fields are at legacy offsets while
   their accessors use the layout tables.
4. **Function/hook ABI mismatches**: legacy `__fastcall` signatures with a dummy `edx` argument,
   value-type parameters (especially `CVector`), hidden structure-return pointers (sret), and
   wrong return types.
5. **Pointer arrays and structures containing pointers** whose element size grows on x64.
6. **Hard-coded x64 constants** that happened to match in v0.4.0/v0.5.0 were converted to
   layout queries where the PDB provides the class/field, to prevent drift.

## Concrete defects found and fixed

| Area | Legacy assumption | x64/v0.5.0 reality | Effect | Fix |
|---|---|---|---|---|
| `Fire.cpp` | `CPed::m_pFire` at `0x730`, `CVehicle::m_pFire` at `0x490` | `0x8F0` / `0x5F0` | synced/remote fires read the wrong pointer | layout field offsets |
| `Damage.cpp` | `CWanted` saved `0x21C` bytes | scanner starts at `0x308` | partial wanted/crime state restore | save up to `m_PoliceScannerAudioEntity` |
| `Damage.cpp` | `CTaskSimpleFight` local `0x28`, combo fields at `0x24`/`0x25` | size `0x40`, fields at `0x38`/`0x39` | stack overflow and wrong fight animation | runtime-sized storage and layout fields |
| `Objects.cpp` | `CPhysical::m_AttachQuat` at `0x118` | `0x168` | object ride comparison read damage/tracking fields | layout field offset |
| `Objects.cpp` | `CEventScriptCommand` local `0x18` | `0x28` | stack overflow in `GiveTask` | 128-byte aligned stack buffer initialized to runtime size |
| `OwnSkins.cpp` | `CPedModelInfo` allocated/copied `0x44` | `0x60` | heap overflow writing `m_pHitColModel` at `0x48` | allocate/copy `GAME_CLASS_SIZE` |
| `Players.cpp` | `CAEPedSpeechAudioEntity` saved `0x100` | `0x130` | incomplete speech entity restore | runtime-sized vector |
| `Players.cpp` | `CTaskSimpleCarSetPedInAsDriver` local `0x1C`, warping flag `0x18` | size `0x38`, flag `0x30` | stack overflow and wrong warp flag | runtime-sized storage and layout field |
| `Players.cpp` | camera interpolation vectors at `0x890/0x89C/0x8D8/0x8E4` | `0x8BC/0x8C8/0x904/0x910` | leaning-out camera touched unrelated camera fields | layout field offsets |
| `Players.cpp` | `CPlayerInfo` profile fields `playerState/money/displayMoney/maxHealth/maxArmour` at legacy offsets | all changed on x64 | profile saved/restored wrong fields | added `DisplayMoney()`, switched to layout accessors |
| `Progress.cpp` | same direct `CPlayerInfo` fields; `CCarGenerator` flag raw `0x0D` | layout offsets | wrong profile/penalty state; same for generator flag | layout accessors/field offset |
| `Missions.cpp` | `HasLadder` read `0x69C` | `CAutomobile::m_aCarNodes[21]` at `0x880` | ladder detection always wrong | layout base + `21 * sizeof(void*)` |
| `Missions.cpp` | `sRadarTrace` saved `0x28` bytes | size `0x30` | blip icon/flags not restored | runtime-sized vector |
| `Missions.cpp` | `CEntryExit` pool stride `0x3C` | size `0x40` | wrong entrance pointers/indices on x64 | `GAME_CLASS_SIZE` via `EnexSize()` |
| `Missions.cpp` | `building_swap_struct` stride 12, fields `+4/+8` | size 16, pointer 8-byte aligned (`NewModelIndex` 8, `OldModelIndex` 12) | wrong model indices and overlapping entries | runtime stride and layout fields |
| `Missions.cpp` | hidden-entity array entries 4 bytes | `invisibility_setting_struct` 8 bytes (one pointer) | overlapping pointers and undersized snapshot | runtime stride and layout field |
| `Peds.cpp` | `CAnimBlendAssocGroup` stride `0x14` | size `0x20` | walk-group readiness checked wrong group entries | `GAME_CLASS_SIZE` |
| `Game.cpp` | `AnimAssocDefinition` stride `0x30` | size `0x38` | walk group lookup compared wrong names | `GAME_CLASS_SIZE` |
| `Patches.cpp` | `CObject::ObjectCreatedBy` at `0x13C` | `0x198` | save filter modified unrelated object bytes | layout field offset |
| `Patches.cpp` | `AnimBlendFrameData` stride `0x18` | size `0x20` | animation velocity guard read wrong frame flags | `GAME_CLASS_SIZE` |
| `Patches.cpp` | `AnimBlendUpdateData` node-array pointer at `+4` | `+8` | animation-end guard skipped/read wrong bytes | layout field offset |
| `Patches.cpp` | `CStencilShadowObject::m_nNumShadowTriangles` at `+4` | `+8` | shadow guard never matched | layout field offset |
| `Patches.cpp` | first audit fix used a **free function returning `CVector`** for `HookDoorOffsets` (`2027-01-02 01:27` bike crash) | `CVector CVehicleAnimGroup::ComputeAnimDoorOffsets(int)` is a **member** function returning `CVector` by value: MSVC x64 uses `this` in RCX, hidden return buffer in RDX, `door` in R8, returns the buffer pointer in RAX. A free function returning `CVector` puts its hidden return buffer in RCX instead, swapping `this` and `out`; when `DoorAnimInMemory` took the fallback it wrote zeros into `CVehicleAnimGroup::m_firstGroup/m_secondGroup/m_flags` | riding/entering a bike corrupted `CVehicleAnimGroupData`, then `CTaskSimplePickUpBike` resolved group 0 with a null animation hierarchy and crashed in `CAnimManager::UncompressAnimation` (reproduced `20270102_013650`; user crash `01:27:39`) | x64 hook now uses raw member ABI `CVector* (__fastcall*)(void* self, CVector* out, int door)`; legacy hook kept for x86. Added `bike_anim_group_probe`, `tipped_bike_pickup_entry`, `bike_anim_group_preserved` and static `tools/modern/abi_audit.py` gate |
| `Skins.cpp` | `AnimBlendFrameData` stride `0x18` | `0x20` | cutscene skin pose wrote wrong frames | `GAME_CLASS_SIZE` |
| `Anims.cpp` | `CAnimBlendHierarchy::m_pSequences` at `+4` | `+8` | `HasBodyPose`/log checked wrong pointer | layout field offset |
| `Gps.cpp` | `CPathNode` stride `0x1C`, flood fill `0x17`, water bit `0x18` | stride `0x28`, `Group` `0x1F`, `WaterNode` `0x20` | waypoint route read wrong nodes/flags | layout size and field offsets |
| `Shots.cpp` | `CAEWeaponAudioEntity` minigun fields at `+0x7D/+0x7F/+0x90`; `CPed` audio entity `+0x394` | `+0x91/+0x93/+0xA4`; `CPed` offset from layout (`0x468`) | stuck-minigun handler read/wrote unrelated fields and passed wrong audio pointer | layout field offsets |
| `Pickups.cpp` | `CPickup::MonetaryValue` at `+8` | `+16` (pointer at `+8`) | pickup event sent pointer low word as ammo | layout field offset |
| `WorldObjects.cpp` | `CGlass::WindowRespondsToCollision` called with four scalar floats for two vectors | static function takes `(CEntity*, float, CVector, CVector, bool)` | broken glass shatter/collision call on x64 | x64 call passes `CVector` values; legacy branch unchanged |
| `Pickups.cpp` + catalog | legacy key `0x49CD30` mapped to public `CTagManager::SetAlpha(CEntity*, uint8)`; `ApplyState` passed an `RpAtomic*` | private `SetAlpha(RpAtomic*, uint8)` is inlined in sa_modern into `CVisibilityPlugins::SetUserValue(RpAtomic*, uint16)` | partner crash in `ApplyState` when syncing painted tag state (run 20270102_011919; crash at gta_sa.exe, RAX=C0 RDX=FF) | call `?SetUserValue@CVisibilityPlugins@@SAXPEAURpAtomic@@G@Z` on x64; map legacy `0x49CD30` and catalog manual entry to it |
| `Fire.cpp` | `Light(ON_SPOT)` called `CFireManager::StartFire` with `pos.x, pos.y, pos.z` | place overload takes `CVector` by value | remote ground fires called the fire manager with wrong registers | x64 call passes `CVector`; legacy branch unchanged |
| `Radio.cpp`, `Garages.cpp`, `VehicleState.cpp`, `Vehicles.cpp`, `Aboard.cpp`, `ScenePartner.cpp`, `Missions.cpp` | raw field offsets/constants for `tVehicleAudioSettings`, `CStoredCar`, script searchlights, `HeliSearchLight`, `CBox`, `C2dEffect`, `IplDef` | layout values in v0.5.0 | consistency hardening; no behavioral change in v0.5.0 | layout macros |

## Accepted remaining raw references (reviewed)

`tools/modern/audit.py` now reports 0 errors and 12 warnings for v0.5.0. Each remaining warning is
intentional and safe on x64:

- `ScenePartner.cpp` (`+0x30`): position field inside a 64-byte `RwMatrix`/animation matrix entry;
  `RwObject`/`RpAtomic`/`RwRaster`/`RwTexture` field accesses that are not warned already use
  `GAME_FIELD_OFFSET` from the PDB's RenderWare types.
- `Game.h` `CPed::PedFlags` (`+0x0..+0xC`) and `CVehicle` flag halves (`+0x0/+0x4`): sub-words of
  the 16-byte `CPedFlags` / 8-byte `CVehicleFlags` bitfield blocks (checked against layout
  boundaries).
- `Game.h` stats block offsets `0x380`: legacy profile/wire representation, not a game structure.
- `Memory.cpp` `+0x1000`: VirtualAlloc page granularity.
- `Patches.cpp:1304`: false positive caused by the nested `GAME_FIELD_OFFSET` inside `Field<...>`.
- `Patches.cpp:377`: direct `SwapVTable(vt, 8, ...)` on a dynamically obtained `IDirect3D9` COM
  vtable, which has no catalog key.

Classes whose x64 size matches their legacy size were also verified and kept (for example
`CColPoint` 44, `COnscreenTimer` 340, `COnscreenCounterEntry` 68, `IplDef` 52, `CStoredCar` 64,
`CTrainNode` 10, `CControllerState` 48, `CPad` 308, `CWeapon` 32, `CPedClothesDesc` 120).

## Why the earlier scenario suite missed these defects

The original suite passed because the synthesized worlds did not contain the triggering categories:

- **Tag state**: ordinary test worlds had no painted tags (`ms_numTags` empty or unpainted), so
  `SendState`/`ApplyState` never touched `TagDesc` slots or `CTagManager::SetAlpha`. The first version of the
  new two-tag regression check immediately crashed the partner in `ApplyState` and exposed the
  `0x49CD30` overload mapping bug listed above, before the check passed after the fix.
- **StartFire ABI**: tests exercised local/script explosions and one hook path, not the paired remote
  rocket explosion that reaches `CFireManager::StartFire(CVector, ...)` with a by-value `CVector`.
- **GPS route**: `gps_route_found` only asserted `nodes >= 2`; the wrong legacy `CPathNode` stride still
  produced a plausible node count while the coordinates were garbage. The new geometry assertion checks the
  first and last nodes against the requested endpoints plus step and total-length bounds.

## 2027-01-02 01:27 bike crash — regression in the audit fix itself

The 01:27 crash was **not** a new latent bug in the untouched game path: commit `bb69d49` replaced
the legacy `HookDoorOffsets` with a free function returning `CVector`, swapping the x64 member
return/`this` registers. When `DoorAnimInMemory` took its zero-fallback path it wrote the zero
`CVector` through the wrong register, overwriting `CVehicleAnimGroupData` fields for the vehicle's
animation group. The later bike pick-up then used group `0` whose association for
`ANIM_VEH_ALIGN_LHS` had a null hierarchy and crashed in `CAnimManager::UncompressAnimation`.
The old `feature-host`/`feature-paired` scenarios only used `warp_vehicle`, which bypasses
`CCarEnterExit::GetPositionToOpenCarDoor` and therefore never called the hooked function.

The corrected hook was verified by a paired reproduction (crash before fix, state-safe after) and by
the new `feature-host` checks: `bike_anim_group_probe` (group 91, four associations with hierarchy),
`tipped_bike_pickup_entry` (tip vehicle, real `TASK_ENTER_CAR_AS_DRIVER`, player ends in the bike),
and `bike_anim_group_preserved` (group fields and hierarchies unchanged after entry).
`tools/modern/abi_audit.py` now scans all active x64 hooks for aggregate-return / by-value-struct
ABI-sensitive catalog symbols and fails on any new unreviewed hook of that kind.

## Regression checks added to `testrun.py`

- `feature-host`: `gps_route_geometry` (CPathNode stride/offsets; reports endpoints, max step and length;
  current run: 81 nodes, start distance 5.6 m, target distance 8.1 m, max step 45.3 m, length 966.7 m).
- `feature-paired`:
  - `tag_objects_spawned`, `tag_layout_preconditions`, `tag_state_sync_layout`: two live `TagDesc` entries per
    side, host paints (alpha 255), partner applies the host's world state through the real network event,
    both alpha values become 255 and both clients remain alive.
  - `remote_rocket_explosion_fire_abi`: eight host rocket explosions (`ADD_EXPLOSION` type 2) with partner
    alive, both ready/online and no crash log.
  - `bike_anim_group_probe`, `tipped_bike_pickup_entry`, `bike_anim_group_preserved`: real vehicle
    entry through `GetPositionToOpenCarDoor` / `ComputeAnimDoorOffsets` and the tipped-bike pick-up task;
    checks the animation group fields and hierarchy pointers survive entry.
- Test-only `COOP_TESTBOT` commands: `tag_set`, `tag_get`, `tag_send_state`, expanded `gps_route` stats,
  `anim_probe`, `tip_vehicle`, `enter_driver`.
  No production behavior changes outside the `SetAlpha` quiet-call fix.

## Rules for future changes

- Every game object field access goes through `GAME_FIELD_OFFSET(cls, field, legacyOffset)`;
  every stride/allocation/copy of a game class goes through `GAME_CLASS_SIZE(cls, legacySize)`.
  The legacy offset/size argument must be the real 32-bit value (or a verified safe fallback).
- Never use raw pointer arithmetic, raw array subscripts, or fixed local buffers for structures
  containing pointers or those whose size can change between builds.
- When a game function takes or returns a structure by value on Windows x64, the hook/call
  signature must use the structure type, not split scalar components or a legacy output pointer.
- New or changed hooks must be checked against the v0.5.0 declaration/symbol for parameter order,
  hidden `sret` return pointer, return type, and member-vs-static convention.
- `audit.py` catches direct raw `Field` offsets and `+0x` arithmetic, but not raw array indexing,
  stride constants, buffer sizes, direct view-member accesses, or ABI signature errors; perform
  the additional searches/checks described above when auditing a new class of change.

## Verification after this audit

- `python tools/modern/audit.py`: 0 errors, 12 reviewed warnings, 0 layout field/class errors.
- `python tools/modern/abi_audit.py`: 0 errors, 0 warnings (20 ABI-sensitive symbols, 11 reviewed hooks).
- `python tools/modern/offline.py`: 0 errors, 0 warnings, missing refs 0.
- `python tools/fsd_check.py`, `python tools/i18n_check.py`: ok.
- Builds `client64`, `client`, `client64_test`, `client_test`, `dist`: OK.
- Runtime on isolated v0.5.0 dirs: `smoke-host`, `two-client`, `feature-host`, `feature-paired`,
  `cutscene-skin`, `save-load`, `mission-playthrough`, `reconnect` all passed (including
  `bike_anim_group_probe`, `tipped_bike_pickup_entry`, `bike_anim_group_preserved`,
  `gps_route_geometry`, `tag_state_sync_layout`, `remote_rocket_explosion_fire_abi`, vehicle
  enter/exit, pickup collection, overlay and crash-log checks). The 01:27 bike crash was reproduced in
  a paired run before the HookDoorOffsets register-layout correction (`20270102_013650`) and no
  longer reproduces after it (`20270102_0137*` and feature-host/paired runs).

## Deep whole-program audit additions (2027-01-02, goal 19e46de5)

`tools/modern/deep_audit.py` generalizes the checks beyond hand-selected fields:
- **abi_hooks**: every active x64 hook detour is compared with the target MSVC-decorated signature
  (member/static, arity, by-value aggregates/sret, ShiftHook dummy-edx, return category).
- **abi_vtable_hooks**: every `mem::SwapVTableKey` is resolved by reading the actual vtable slot
  pointer from the PE image and matching it to a PDB symbol, then checked against the raw x64 member
  ABI. This found a class the normal hook scanner could not see: direct vtable hooks still used
  legacy dummy-`edx` signatures. `HookObjectDelete` read the flags from R8 instead of RDX;
  `HookSetInDriver`/`HookSetInPassenger`/`HookSetOut` read `CPed*` from R8 instead of RDX. The
  original calls happened to forward RDX, hiding the bug, while hook-side flag/ped checks used
  garbage. Fixed with `#ifdef _WIN64` member signatures; legacy branches retained.
  `HookCsPreRender` likewise lost its dummy `edx` on x64.
- **abi_calls / abi_symbols / abi_c_api**: every `Call`/`CallMethod`/`CallStd` and direct
  `binding::Symbol` cast is checked for arity/member/static/return ABI; non-decorated RenderWare,
  Vorbis and Direct3D functions use `tools/modern/c_api_signatures.json` generated from sa_modern
  headers. Found and fixed:
  * `CCoronas::RegisterCorona` called with 21 args while the target has 22 (last `bFogDims = false`
    default is not materialized through a raw `Call<0x6FC580>`); now passes explicit `false`.
  * `CPad::LookAroundLeftRight/UpDown` called with an extra `(CPed*)` argument; removed.
  * `CKeyGen::GetKey` overload: legacy 0x53CED0 is the two-argument length-bounded function, but
    sa_modern emits only `?GetKey@CKeyGen@@SAIPEBD@Z` (one argument). `Cheats::Matched` was hashing
    the whole 29-byte string on every loop; now uses a local reflected CRC-32 `KeyGen(data, len)`
    verified by `feature-host` `cheat_key_length_semantics` (`cheat_match` TestBot command).
  * Return-type propagation: `HookKnockForces` now returns `int32_t` (`AnimationId`),
    `HookGameShutdown` bool, `HookScriptProcess` `uint8_t`, `HookLoadPedCount` bool,
    `HookDrawSphere` `C3dMarker*`, and `HookPlayerAllowed` carries its real
    `(CPlayerPed*, CVector, float)` signature.
  * `HookGenerateGameFilename` bounded copy (`strncpy(...,259)` + NUL); all-tree unbounded
    string scan is 0.
- **raw field cast-pointer offset**: scanning `(uint8_t*)x + literal` caught
  `Players.cpp` swim-to-boat passenger entry using `(uint8_t*)mind + 4` as the task manager;
  `CPedIntelligence::m_taskManager` is `+8` on x86-64. Replaced with `game::TaskManagerOf(mind)`.
  The same scan caught two script-array logs using `(const char*)script + 8` for script names;
  `CRunningScript::ScriptName` is `+16` on x86-64, now `game::ScriptLabel(script)`.
- **pool slot strides**: `WorldObjects.cpp` validated `CObject::m_pRelatedDummy` against the dummy pool
  with the legacy `0x38` stride; x86-64 `CDummy`/`CEntity` is 88 bytes (`0x58`). Now uses
  `GAME_CLASS_SIZE("CDummy", 0x38)`; the toolkit contract records `CDummy 88`.
- **raw_memory / memory_safe / script_vm / test_coverage**: class-sized fixed literal copies,
  raw Field/+0x offsets, ScriptSpace accesses and required regression checks are gated; reviewed
  entries carry explicit reasons in the tool. A separate clang-analyzer sweep found nullable-path
  hazards (`HookGangDriveByProcess`, `Props::Scan`, `Emotes::Key`, `Radio::DriverUpdate`,
  `Minigames::MoveGirl`, `ConnectMenuKey`), now guarded.
- Layout sizes that were still hardcoded x64/legacy (`CFontDetails` 64, `CFontRenderState` 52,
  `CMouseControllerState` 0x14, `COnscreenTimer` 0x154, `COnscreenCounterEntry` 0x44, `IplDef`
  0x34) now use `GAME_CLASS_SIZE`; two clang VLA extensions removed. Toolkit
  `check_layout_contract.py` now covers 45 classes and 109 fields.

`python tools/modern/deep_audit.py --json <path>` is the machine-readable ledger generator;
`docs/DEFECT_LEDGER.json` records the fixed issues from this pass.
