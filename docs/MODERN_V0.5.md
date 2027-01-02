# sa_modern v0.5.0 x64 compatibility (Windows)

Supported build: sa_modern v0.5.0 Windows x64 release, executable SHA-256
`0ecdc6be3952128f7128e360977aff49548f51c66819f4da8c81e81e64427433`.

## Layout and symbol generation

- `tools/modern/layouts.py` accepts PDB type record indentation with any leading whitespace; v0.5.0 PDB type indices >=
  `0x10000` use three spaces instead of four. Without the fix, roughly half the PDB classes/fields are dropped.
- `tools/modern/symbols.py` generates the supplemental symbols file from PDB public symbols and data globals using the
  executable's PE section table. The generated files are keyed by the executable SHA-256 under
  `package/coop/layouts/` and `package/coop/symbols/`.
- `tools/modern/offline.py` selects the supplemental symbols file matching the executable SHA-256.

## v0.5.0 layout/semantic adaptations

- `CStreamingInfo` is 0x20 bytes in v0.5.0 (PC/v0.4: 0x14), with `m_status` at offset 0x18; all streaming-table
  indexing uses `GAME_CLASS_SIZE`/`GAME_FIELD_OFFSET`.
- `CTagManager::TagDesc` is 16 bytes on x86-64 (pointer at 0, alpha at 8; the old code used a legacy 8-byte stride/alpha+4).
  All tag scans now use `GAME_CLASS_SIZE`/`GAME_FIELD_OFFSET`; `CPickup` snapshot copies also use the runtime class size.
  This fixes the partner crash in `Pickups::ApplyState` when joining a server whose world has painted tags (BLACKADAM
  open-server join, 2027-01-02).
- `CFireManager::StartFire(CVector, ...)` passes its 12-byte `CVector` by hidden pointer in the Windows x64 ABI;
  the place-fire hook now uses the exact by-value `CVector` signature instead of the legacy 32-bit register layout.
  This fixes the partner crash in the explosion path when a remote rocket sets off ground fires.
- `CTheScripts::MissionCleanUp` holds 256 entries in v0.5.0 (PC: 75); cleanup scans use the layout-derived slot count.
- `ProcObjectMan_c` limits changed (256 surface kinds, 8192 entity items); procedural-object list access uses layout
  field offsets/class sizes instead of 32-bit offsets.
- v0.5.0 expands model/resource counts (`NUM_MODEL_INFOS` 32768, `NUM_RESOURCE_IDS_ALL` 51685) and
  `UsedObjectArray` up to 4096; model/resource bounds and `NumberOfUsedObjects` use the v0.5.0 values via layout/symbol
  lookup (stock legacy resource numbering is kept for cross-target save rooms).
- `CTheScripts::ScriptSpace` is a pointer to `CTheScripts::ms_aPcScriptSpace` in v0.5.0. The catalog maps the legacy
  `0xA49960` key to `ms_aPcScriptSpace`, which is correct for the stock v1.0 `main.scm`. A modded `main.scm` that makes
  `FitScriptSpace` allocate a larger buffer is not supported by this target yet.
- `CWorld::TestSphereAgainstWorld`, `InteriorManager_c::GetPedsInteriorGroup`, `CAEStreamThread::MainLoop`,
  `CCutsceneMgr::ms_pCutsceneObjects` and the `CGtasamfUi::Entries` render-state helpers use the v0.5.0 symbol names.
- The overlay renderer uses the game's Direct3D 9 device; use `Renderer=d3d9` in `sa.ini` when running with the overlay.


## Incident and regression record

See [INCIDENT_2027-01-02.md](INCIDENT_2027-01-02.md) for the full 2027-01-02 crash timeline, the
x64 member/free struct-return ABI root cause, fixed commits, regression checks and residual risks.

## x86-64 layout and ABI audit

See [X64_LAYOUT_ABI_AUDIT.md](X64_LAYOUT_ABI_AUDIT.md) for the follow-up audit of raw legacy
field offsets, structure strides/buffers, pointer arrays, and hook/call ABI signatures across the
v0.5.0 codebase, including the concrete defects fixed, the regression checks added to
`testrun.py` (`gps_route_geometry`, `tag_state_sync_layout`, `remote_rocket_explosion_fire_abi`,
`bike_anim_group_probe`/`tipped_bike_pickup_entry`/`bike_anim_group_preserved`), and the reviewed
remaining audit warnings. The 2027-01-02 01:27 bike crash itself was a regression in the first
`HookDoorOffsets` x64 ABI fix (member vs free struct-return convention); it is fixed and guarded by
`tools/modern/abi_audit.py` plus the real vehicle-entry regression checks.

## Validation

`tools/modern/audit.py` and `tools/modern/offline.py` report 0 errors for the v0.5.0 executable with the shipped
layout/symbol files. The x64 test scenarios (smoke, feature-host, two-client, feature-paired, reconnect, save-load,
cutscene-skin, mission-playthrough, fuzz seeds 1/2, cross-target) and legacy smoke/features are exercised against
isolated game directories, including a four-instance 2x2 windowed run (`feature-host`, `save-load`,
`cutscene-skin`, `mission-playthrough`) with distinct `WindowRect` values and isolated user dirs; all passed.

The regression suite now includes vehicle-entry/door-offset checks (`bike_anim_group_probe`, `tipped_bike_pickup_entry`, `bike_anim_group_preserved`), GPS geometry, tag state sync and remote rocket fire ABI checks, plus `tools/modern/abi_audit.py`.


## Whole-program deep audit (2027-01-02)

`tools/modern/deep_audit.py` adds generalized x86-64 contract checks over the whole client:
hook and direct-vtable hook ABI against PDB/vtable-slot signatures, Call/CallMethod arity and
return/sret, direct `binding::Symbol` casts, header-derived C API signatures for RenderWare/Vorbis,
class-sized fixed literal memory operations, raw Field/+0x, ScriptSpace accesses, unbounded string
calls across all src trees, and required semantic regression checks. `docs/DEFECT_LEDGER.json`
records the defects found/fixed in this pass and the explicit reviewed exceptions. Run with:

    python tools/modern/deep_audit.py --json ../../scratch/deep_audit.json

It must report 0 errors and 0 unreviewed findings alongside `audit.py`, `abi_audit.py`,
`offline.py`, `fsd_check.py`, `i18n_check.py`, and the toolkit layout contract (51 classes/119 fields).

Full evidence summary: [DEFECT_AUDIT.md](DEFECT_AUDIT.md).

The 04:22 smoking-emote field-binding crash and its regression checks are recorded in
[DEFECT_AUDIT.md](DEFECT_AUDIT.md) and [INCIDENT_2027-01-02.md](INCIDENT_2027-01-02.md).

Code-first causal study and save/profile format decompositions: [CODE_FIRST_CAUSAL_STUDY.md](CODE_FIRST_CAUSAL_STUDY.md), [CODE_MAP.md](CODE_MAP.md), [SAVE_FORMAT.md](SAVE_FORMAT.md), [PROFILE_FORMAT.md](PROFILE_FORMAT.md).
