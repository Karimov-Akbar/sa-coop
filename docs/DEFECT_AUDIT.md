# Whole-program native-defect audit (2027-01-02)

Goal `19e46de5-4349-4854-9f48-216e8e80aec2`: find live and latent x86-64 integration
defects in SA:COOP against sa_modern v0.5.0 through generalized, code-first defect classes
rather than per-feature checks. Machine-readable records: `docs/DEFECT_LEDGER.json`.

## Generalized defect classes and scanners

`tools/modern/deep_audit.py` (with `tools/modern/msvc_sig.py` and
`tools/modern/c_api_signatures.json`) plus the existing gates cover:

| class | detection | current evidence |
|---|---|---|
| hook ABI (member/static, arity, by-value aggregates/sret, ShiftHook dummy, return) | all active x64 hook install sites vs catalog/PDB signatures | 215 sites: 212 ok, 2 reviewed, 0 unreviewed |
| direct vtable hook ABI | `SwapVTableKey` resolved by reading the real PE vtable slot and matching the function symbol, then comparing raw x64 member ABI | 5/5 ok |
| call ABI | every `Call`/`CallMethod`/`CallStd` arity, member/static, return/sret compatibility | 677 sites: 674 ok, 3 reviewed, 0 unreviewed |
| direct symbol casts | `binding::Symbol` casts vs PDB/header signatures | 83 symbol references, 15 typed casts reviewed |
| C API signatures | non-decorated RenderWare/Vorbis/D3D9 functions from `c_api_signatures.json` | 54 signatures |
| symbol/overload binding | named symbol existence, vtable slot symbol, wrong overload arguments | catches legacy two-arg `CKeyGen::GetKey` vs emitted one-arg |
| layout fields/sizes/strides | `GAME_FIELD_OFFSET`/`GAME_CLASS_SIZE` resolution; raw Field/+0x; cast-pointer literal offsets; class-sized fixed literal memops | 1,498 layout macro references, 0 unresolved |
| field binding | `field_binding`: pointer/float `Field<T>` reading a boolean-named (`m_bX`/`bX`) field whose lookup resolves to a valid but wrong x64 offset | 0 findings after fix (would catch both pre-fix `m_bIsFinished` sites) |
| memory safety | all-src unbounded string scan; normal and class-sized memops; clang-analyzer null/bounds sweep | 0 unbounded calls; analyzer findings guarded |
| script VM | ScriptSpace accesses (stock main.scm offsets or bounds-validated dynamic offsets) | 202 command ids, 37 reviewed offset sites, 0 unreviewed |
| network/state surface | registered handlers inventory and protocol references | 107 registered handlers |
| test blind spots | required real-path semantic checks and TestBot commands | cheat, tag, rocket, bike entry/state preservation, object delete, GPS geometry checks enforced |
| layout contract | toolkit `check_layout_contract.py` against the active v0.5.0 layout file | 51 classes / 119 fields |

## Defects found and fixed in this pass

1. **Direct vtable hook ABI** (`3c56195`): `HookObjectDelete` and
   `HookSetInDriver/Passenger/Out` were installed through `SwapVTableKey` with legacy
   `__fastcall` dummy-`edx` signatures. On x64 the real flags/`CPed*` arrive in RDX, but the hooks
   read R8; the original pass-through happened to forward RDX, hiding the bug while hook-side
   checks used garbage. `HookCsPreRender` also carried a dummy parameter. All now use x64 member
   signatures; legacy branches retained. The scanner resolves actual vtable slots from the PE image.
2. **Wrong overload binding** (`3c56195`): legacy `0x53CED0` is
   `CKeyGen::GetKey(const char*, int)` (legacy disassembly reads length at `[esp+0xC]`), while
   sa_modern emits only `?GetKey@CKeyGen@@SAIPEBD@Z`. `Cheats::Matched` was hashing the entire
   29-byte string each iteration and failed to match a buffer with an older suffix. Replaced with a
   local reflected CRC-32 `KeyGen(data, len)` and added `cheat_match` TestBot command +
   `feature-host` `cheat_key_length_semantics` (exact `MAYOSEH` -> 3, `MAYOSEHX` -> 3, `ZZZZZZ` -> -1).
3. **Raw call omits C++ default argument** (`3c56195`):
   `CCoronas::RegisterCorona` raw call passed 21 of 22 arguments; trailing `bFogDims` default is
   not materialized for a raw function-pointer call. Added explicit `false`.
4. **Call arity** (`3c56195`): `CPad::LookAroundLeftRight/UpDown` callers passed an extra
   `(CPed*)` argument; removed.
5. **Return propagation** (`3c56195`): `HookKnockForces` now returns `int32_t`
   (`AnimationId`), `HookGameShutdown` bool, `HookScriptProcess` `uint8_t`, `HookLoadPedCount`
   bool, `HookDrawSphere` `C3dMarker*`, and `HookPlayerAllowed` has its real
   `(CPlayerPed*, CVector, float)` signature.
6. **Unbounded copy** (`3c56195`): `HookGenerateGameFilename` used `strcpy` into the game's
   MAX_PATH filename buffer; now `strncpy(..., 259)` + NUL.
7. **Raw CPedIntelligence field offset** (`a1b830e`): swim-to-boat passenger entry used
   `(uint8_t*)mind + 4` as `CTaskManager*`; x86-64 `m_taskManager` is `+8`. Now
   `game::TaskManagerOf(mind)`.
8. **Raw CDamageManager offsets** (`a1b830e`): engine/door/panels offsets now resolve through
   `GAME_FIELD_OFFSET("CDamageManager", ...)`.
9. **Raw CRunningScript label offsets** (`76443cb`): two script array-bound logs read
   `(const char*)script + 8`; x86-64 `ScriptName` is `+16`. Now `game::ScriptLabel(script)`.
10. **Dummy pool stride** (`0791ade`): `WorldObjects.cpp` validated `m_pRelatedDummy` with the
    legacy `0x38` stride; x86-64 `CDummy`/`CEntity` is 88 bytes. Now `GAME_CLASS_SIZE("CDummy", 0x38)`.
11. **Hardcoded class sizes/strides** (`3c56195`, `0791ade`): font details/render state,
    mouse controller state, onscreen timer/counter, `IplDef`, `CMatrix`, `CPad`,
    `CPedClothesDesc` etc. now use layout macros or compile-time x64 `static_assert`s; removed
    clang VLA extensions; cleaned unused constants so all targets build warning-free.
12. **Null/bounds hardening** (`3c56195`): guards for `Passenger`, `HookGangDriveByProcess`,
    `Props::Scan` pool pointers, `Emotes::Key`, `Radio::DriverUpdate`, `Minigames::MoveGirl`
    level arrays and `ConnectMenuKey` capture index, from clang-analyzer findings.
13. **Field-name semantic mismatch** (`083ba87`, 2027-01-02 04:22 smoking emote crash):
    `GAME_FIELD_OFFSET("CTaskSimpleAnim", "m_bIsFinished", 0x08)` was intended for
    `CTaskSimpleAnim::m_pAnim` (legacy 0x08, x64 0x10). On x64 `RequiredFieldOffset` resolved the
    named field `m_bIsFinished` at 0x18 and `Field<void*>` read 8 bytes there, yielding garbage;
    `anim::CurrentTime` then read `a+0x38` and crashed. Fixed both `Emotes.cpp` INTRO/MAIN and the
    latent `Anims.cpp::CurrentActivity` site; added `field_binding` static guard and permanent
    menu-Play runtime checks (`emote_menu_started`, `emote_smoke_intro_to_main`,
    `emote_smoke_stop_cleanup`). Full details: `INCIDENT_2027-01-02.md`.

## Verification (final active v0.5.0 build)

- `deep_audit.py`: 0 errors, 0 unreviewed; 215 hooks (212 ok, 2 reviewed), 5/5 vtable hooks,
  677 calls (674 ok, 3 reviewed), 83 symbol refs, 107 network handlers, 202 command ids.
- `audit.py`: 0 errors, 12 reviewed warnings; `abi_audit.py`: 0/0; `offline.py`: 0/0
  (488 prologues decoded, 0 failures); `fsd_check.py`: ok; `i18n_check.py`: exit 0.
- `check_layout_contract.py`: ok (51 classes, 119 fields).
- Builds: client64, client, client64_test, client_test, dist all warning-free/BUILD OK.
- Runtime scenario suite: smoke-host, feature-host (incl. emote menu Play regression),
  feature-paired, two-client, cutscene-skin, save-load, mission-playthrough, reconnect,
  cross-target, legacy-smoke, legacy-features, fuzz-host seed 3 all PASS; launcher test PASS;
  active v0.5.0 DLLs synced to all six dirs; no stale processes.
- Active binaries: `coop64.dll` `b4c96051...`, `coop64_test.dll` `9df7e144...` (after `083ba87`).

## Residual risks / documented limits

- 10 partial and 2 gap catalog mechanics remain v0.4.0-audit findings to re-verify on v0.5.0
  (see `gta_toolkit/docs/ROADMAP.md` / `REMAINING_AUDIT.md`); not caused by this pass.
- Modded `main.scm` `FitScriptSpace` resize is unsupported by the x64 ScriptSpace catalog
  mapping; stock script offsets are reviewed as stock-layout assumptions.
- `clang-analyzer` is an offline sweep (not part of the fast default gate); remaining analyzer
  warnings are style/false-positive paths reviewed during this pass.
- RenderWare/Vorbis C API signatures are header-derived; update `c_api_signatures.json` if the
  sa_modern headers change.


## Second pass (2027-01-02, user-reported arrow and save-transfer focus)

Tools added: `tools/modern/causal_map.py` (`CODE_MAP.{json,md}`: 289 files, 145 protocol messages,
137 handled, 210 writers, 52 modules, 178 hooks, 87 TestBot commands, 157 semantic checks, 28
save blocks), `tools/modern/save_format.py` (`SAVE_FORMAT.{json,md}`: 28 blocks, 1,319 field
descriptors, 1,923 mutation cases), `tools/modern/profile_format.py` (`PROFILE_FORMAT.{json,md}`:
SCPF profile fields, 55 mutations), TestBot `arrow_angle`, `save_check`, `save_check_dir`,
`profile_apply`, `profile_capture`.

Fixes:
- **Pause-map arrow direction** (`Players.cpp`, `ArrowAngle`): map is north-up, but the remote
  arrow angle subtracted the stale gameplay-camera `gTransformHeading` (only `MODE_TOPDOWN` was
  checked). Added `CMenuManager::DisplayingMap` test and permanent paired geometry checks
  (`partner_arrow_heading_sync`, `partner_arrow_map_formula`).
- **Host save boundary** (`Game.cpp`, `SaveCheck.cpp`): `SaveRoom.scriptSpaceAt` truncated the x64
  `ScriptSpace` pointer instead of using PC's `0xA49960`, rejecting valid mission-base saves;
  `save::Check` now validates pickup collected ring index <20, radar sprite/type/tracking/pickup
  pool indexes, and radio news-banter index. Mutations (with checksum recomputed) prove 1,573
  hostile variants rejected; semantic accepted variant loads with money 123456 and tag alpha 55.
- **Partner profile boundary** (`Progress.cpp`): reject weapon count >13, out-of-range side
  counts, non-finite stats/fat/muscle floats, unknown body clothing keys; sanitize accessories,
  normalize perks, clamp weapon ammo. Valid/invalid profile apply tests preserve state.
- **Players-menu money-gift wording** corrected from weapon text.

Additional permanent regressions:
- `feature-paired`: `partner_arrow_heading_sync`, `partner_arrow_map_formula`,
  `money_sync_to_partner`, `money_gift_transfer`, `players_menu_gift_voice`,
  `weapon_gift_transfer`, `weapon_gift_second_slot`, `weapon_gift_occupied_slot_return`,
  `save_transfer_partner_tag_layout` (real host tag alpha 55 -> host snapshot -> server ->
  partner world reload; directly covers the tag-from-host-save path).
- `save-load`: `save_check_script_space_base`, `save_semantic_variant_load_accepted`,
  `save_semantic_valid_load` (money 123456, tag alpha 55), `save_check_rejects_hostile_fields`
  (8 hostile fields), `profile_capture_valid`, `profile_accepts_valid_variant`,
  `profile_rejects_malformed` (7 malformed cases), `profile_state_preserved`.
- Save format mutation sweep: 1,923 checksum-corrected mutations of all 28 blocks -> all 1,573
  expected-reject cases rejected by `save::Check`; 335 accepted observations reviewed; valid
  semantic variants loaded and verified in the game. Profile sweep: malformed cases rejected,
  valid money variant applied with state preserved.
- Builds: client64, client, client64_test, client_test, dist all warning-free; static gates all
  green (deep_audit 0/0, audit 0/12, abi_audit 0/0, offline 0/0, fsd/i18n ok, layout contract
  51/119); full runtime suite + fuzz-host seed 3 + launcher all PASS.

Final active binaries: `coop64.dll` `598aea89...`, `coop64_test.dll` `9231581a...` (synced to all six active v0.5.0 dirs; no stale processes).
