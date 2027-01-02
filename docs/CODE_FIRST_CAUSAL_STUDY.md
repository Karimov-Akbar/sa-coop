# Code-first causal study protocol

This file is a standing engineering rule for SA:COOP on sa_modern (and the toolkit campaigns that
touch it). It was adopted after the 2027-01-02 smoking-emote crash, where one untested member
binding (`GAME_FIELD_OFFSET("CTaskSimpleAnim", "m_bIsFinished", 0x08)` instead of `m_pAnim`) had
been sitting in an unexercised animation menu path.

## The law

A game/mod is finite code, not folklore. Every mechanic, menu action, network message, save block,
animation, marker or transfer has:

- **producers** (input handlers, hooks, scripts, timers, UI actions, network senders),
- **conditions and triggers** (flags, states, ranges, table entries, protocol fields),
- **data model** (structure layout, field names/types, valid enum/table ranges, defaults),
- **consumers** (receiver validation, deserializer, game function/hook, renderer),
- **collisions** (what else touches the same memory, pool slot, entity, global, save field or
  network stream),
- **failure modes** (out-of-range index, missing table entry, null/dangling pointer, cross-target
  layout/ABI mismatch, wrong field name, unvalidated peer input, stale state).

Source and the real binary symbols/disassembly are authoritative. "I did not know X could be in
a save/network message" means the inventory step was skipped: enumerate the code path first.
Do not substitute brute-force replication of human input for reading the state machine and
synthesizing the required precondition/outcome through the game's own code paths.

## Required causal map before testing or fixing

1. Build/update the machine-readable map: `tools/modern/causal_map.py` ->
   `docs/CODE_MAP.json` + `docs/CODE_MAP.md`. It enumerates every protocol message with its
   handlers/writers, module classes and callbacks, hooks/redirects, TestBot commands, semantic
   checks and save blocks. `deep_audit.py` covers hooks/calls/layout/ABI; `save_format.py` covers
   the 28 save blocks and field-level mutations.
2. For the subsystem in question, write the chain explicitly:
   `UI/script/peer -> message id/writer -> handler/validator -> state update -> game call/hook ->
   serializer -> save/receiver -> loader -> game apply -> renderer/observable`.
   Include every branch: host vs partner, single vs paired, menu vs in-game, reconnect, load/save.
3. Enumerate all values/types supported by the code for every field in the chain (enums, bitfields,
   table IDs, ranges, optional/legacy protocol fields, save block arrays). Note what is validated
   at the boundary vs assumed valid.
4. Check collisions: object pools, script variables, animation blocks, entity/model IDs, save
   arrays, byte-vs-16-bit protocol fields, layouts that differ between x86 and x64, ABI/sret,
   callbacks registered on game functions.
5. Only then choose a minimal synthetic test (real path where possible; state/VM synthesis for
   hard preconditions), with semantic assertions and fail-before/pass-after evidence where
   practical. Optimize existing scripts instead of adding duplicate probes.

## Transfer boundaries that must be treated as hostile input

- **Host world save** (`C_WORLD_*` -> partner `LoadHostWorld` -> `save::Check` -> game
  `GenericLoad`): every one of the 28 blocks and every variable-length record is remote input.
  Do not rely on a host being well-behaved; enumerating fields is the only way to see what the
  loader can touch.
- **Partner profile** (`C_PROFILE_SAVE` -> server -> `S_PROFILE` -> `Progress::ApplyProfile`):
  money, stats block, clothes block, weapon slots, fighting style, health/armour/perk bytes, side
  progress lists, bought-item keys. Validate every count/range before applying to game memory.
- **Live game messages** (`G_*` handlers): every message is parsed from `Reader`; check
  `r.Ok()`, lengths, handles, pool IDs, models/weapons, flags, coordinates and ownership before
  mutating local game state. Unknown/obsolete messages must be ignored safely.
- **Saves on disk** (slots, launcher save list, `SaveTitle`/`SaveCheck`): same parser/view rules on
  both sides.

## Visual/geometry semantics

Markers, radar arrows, blips, camera directions and waypoint math must be verified against the
game's own formulas (`CPlaceable::GetHeading`, `CRadar::DrawRotatingRadarSprite`,
`TransformRealWorldPointToRadarSpace`, etc.) and against actual positions/headings/velocities in a
paired session. A geometry test asserts direction/angle/position within tolerance, not merely
"no crash" or "arrow exists".

## Coverage and workflow gates

- Every active protocol message needs a handler and a writer; every handler/writer pair should map
  to an operation and a permanent test path. Retired/unused protocol ids are explicit allowlists in
  `causal_map.py`, never silent gaps.
- Every menu/TestBot action that reaches game state or a transfer must have a semantic test in
  `testrun.py` or a documented reason/campaign entry. `TESTBOT_COMMANDS` without tests are a
  to-review list generated in `docs/CODE_MAP.md`.
- Every fixed defect gets a permanent check: runtime semantic regression where reachable, static
  scanner guard where mechanically detectable, and a ledger entry in `DEFECT_LEDGER.json`.
- Re-generate `CODE_MAP.json`/`save_format.json` whenever messages, modules, hooks or save fields
  change; update `DEFECT_AUDIT.md`, `PROGRESS.md`, PR #254 evidence and the toolkit
  `REGRESSION_SYNTHESIS.md` / `WORKFLOW.md` rules.
