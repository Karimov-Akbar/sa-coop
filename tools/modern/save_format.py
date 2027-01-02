#!/usr/bin/env python3
"""GTA SA PC save format survey and mutation generator for the SA:COOP world-transfer boundary.

Walks all 28 BLOCKs exactly as the game's PC-format loader / coop::save::Check reads them,
records the meaningful fields (counts, handles, models, weapons, slots, enums, indices, flags,
state blocks), writes docs/SAVE_FORMAT.{json,md}, and can generate a directory of boundary-valued
mutations plus manifest for bulk validation through TestBot's save_check_dir + save::Check.

Usage:
  python tools/modern/save_format.py --base <save.b>
  python tools/modern/save_format.py --base <save.b> --mutate-dir <dir>
"""
from __future__ import annotations
import argparse, json, math, struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BLOCKS = ["simple variables", "scripts", "pools", "garages", "game logic", "paths", "pickups",
          "phone", "restarts", "radar", "zones", "gangs", "car generators", "ped generators",
          "audio objects", "player info", "stats", "set pieces", "streaming", "ped types", "tags",
          "IPLs", "shopping", "gang wars", "stunt jumps", "entry exits", "radio", "3D markers"]
ROOM_RESOURCES = 26316
ROOM_IPL_SLOTS = 255
ROOM_POOLS = {'ped': 255, 'object': 1000, 'building': 32000, 'dummy': 16000, 'vehicle': 255,
              'enex': 1024, 'stunt': 1024}
# v0.5 runtime observed via TestBot save_check (theatalog defaults are 140/350/...; active build has room
# for these; use actual known active values in schema; mutations pass to the running game's own SaveRoom).
P_SIZE = 0x18C
PED_DATA = 0x84

class Walk:
    def __init__(self, d: bytes):
        self.d = d
        self.at = 0
        self.blocks = []
        self.muts = []
        self.schema = []

    def take(self, n):
        p = self.at
        if n < 0 or self.at + n > len(self.d):
            raise ValueError(f'save ends at {self.at}, need {n}')
        self.at += n
        return p

    def get(self, fmt):
        n = struct.calcsize(fmt)
        p = self.take(n)
        return struct.unpack_from(fmt, self.d, p)[0]

    def block(self, idx):
        tag = self.take(5)
        if self.d[tag:tag + 5] != b'BLOCK':
            raise ValueError(f'block {idx} ({BLOCKS[idx]}) has no BLOCK tag at {tag}: {self.d[tag:tag+5]!r}')
        b = {'index': idx, 'name': BLOCKS[idx], 'tag_offset': tag, 'start': self.at,
             'fields': []}
        self.blocks.append(b)
        return b

    def field(self, b, name, rel, fmt, value, values=None, expect='observe', desc='', mut=True):
        """Record a field at absolute offset; optionally add mutation descriptors.
        values: list of (suffix, raw_value) passed through struct.pack(fmt).
        """
        abs_off = (b['start'] if rel is None else None)
        if rel is not None:
            abs_off = b['start'] + rel if isinstance(rel, int) else rel
        jval = value.hex() if isinstance(value, bytes) else value
        b['fields'].append({'name': name, 'offset': abs_off, 'format': fmt, 'value': jval, 'description': desc})
        if mut and values:
            for suffix, v in values:
                if isinstance(v, bytes):
                    raw = v; width = len(v)
                else:
                    raw = struct.pack(fmt, v); width = len(raw)
                self.muts.append({'block': b['name'], 'block_index': b['index'], 'field': name,
                                  'offset': abs_off, 'width': width, 'suffix': suffix,
                                  'value': v if not isinstance(v, bytes) else v.hex(),
                                  'raw': raw, 'expect': expect, 'description': desc})
        return abs_off

    def record(self, b, name, rel, size, count_label='', desc=''):
        pass


def parse_walk(data: bytes) -> Walk:
    w = Walk(data); d = data

    # ---- 0 simple variables ----
    b = w.block(0); st = b['start']
    w.field(b, 'VersionNumber', 0x00, '<I', w.get('<I'), [('intmax', 0xFFFFFFFF)], 'accept', 'version key')
    w.take(100)  # MissionName
    w.field(b, 'MissionPackGame', w.at - st, '<B', d[w.at], None, desc='mission pack flag')
    w.get('<I')
    p = w.take(12)  # CameraPosition
    w.field(b, 'CurrLevel', w.at - st, '<i', w.get('<i'), [('99', 99), ('-1', -1)], 'observe', 'eLevelName index')
    w.field(b, 'MillisecondsPerGameMinute', w.at - st, '<I', w.get('<I'), None, desc='clock speed')
    w.field(b, 'LastClockTick', w.at - st, '<I', w.get('<I'), None, desc='clock tick')
    w.field(b, 'GameClockMonths', w.at - st, '<B', w.get('<B'), [('13', 13), ('255', 255)], 'observe', 'clock month')
    w.field(b, 'GameClockDays', w.at - st, '<B', w.get('<B'), [('32', 32)], 'observe', 'clock day')
    w.field(b, 'GameClockHours', w.at - st, '<B', w.get('<B'), [('24', 24), ('255', 255)], 'observe', 'clock hour; game Extract rejects >=24')
    w.field(b, 'GameClockMinutes', w.at - st, '<B', w.get('<B'), [('60', 60)], 'observe', 'clock minute; game Extract rejects >=60')
    w.field(b, 'CurrentDay', w.at - st, '<B', w.get('<B'), [('255', 255)], 'observe', 'clock day')
    for i in range(4): w.get('<B')  # stored clock M,D,H,M
    w.field(b, 'ClockStored', w.at - st, '<B', w.get('<B'), None, desc='stored clock flag')
    w.field(b, 'PadMode', w.at - st, '<H', w.get('<H'), [('99', 99), ('65535', 65535)], 'observe', 'CPad::Mode')
    w.field(b, 'HasPlayerCheated', w.at - st, '<B', w.get('<B'), None, desc='cheat flag')
    w.take(3)  # padding 0x91..93
    w.field(b, 'TimeInMilliseconds', w.at - st, '<I', w.get('<I'), [('4294967295', 0xFFFFFFFF)], 'observe', 'timer > wrap handled')
    w.field(b, 'TimeScale', w.at - st, '<f', w.get('<f'), None, desc='time scale')
    w.field(b, 'TimeStep', w.at - st, '<f', w.get('<f'), [('nan', float('nan')), ('inf', float('inf'))], 'observe', 'physics step')
    w.field(b, 'TimeStepNonClipped', w.at - st, '<f', w.get('<f'), None, desc='physics step')
    w.field(b, 'FrameCounter', w.at - st, '<I', w.get('<I'), None, desc='frame counter')
    w.field(b, 'OldWeatherType', w.at - st, '<H', w.get('<H'), [('99', 99), ('65535', 65535)], 'observe', 'CWeather index; game Extract rejects >=WEATHER_LAST')
    w.field(b, 'NewWeatherType', w.at - st, '<H', w.get('<H'), [('99', 99), ('65535', 65535)], 'observe', 'CWeather index; game Extract rejects >=WEATHER_LAST')
    w.field(b, 'ForcedWeatherType', w.at - st, '<H', w.get('<H'), [('99', 99), ('65535', 65535)], 'observe', 'force weather; game Extract rejects out of -1..WEATHER_LAST-1')
    w.take(2)
    w.field(b, 'InterpolationValue', w.at - st, '<f', w.get('<f'), None, desc='weather interpolation')
    w.field(b, 'WeatherTypeInList', w.at - st, '<i', w.get('<i'), [('100000', 100000), ('-1', -1)], 'observe', 'weather list index (modulo use)')
    w.field(b, 'Rain', w.at - st, '<f', w.get('<f'), None, desc='rain level')
    w.field(b, 'CarZoom', w.at - st, '<i', w.get('<i'), [('999', 999)], 'observe', 'camera car zoom')
    w.field(b, 'PedZoom', w.at - st, '<i', w.get('<i'), [('0', 0), ('999', 999)], 'observe', 'camera ped zoom; game Extract rejects outside 1..3')
    w.field(b, 'CurrArea', w.at - st, '<i', w.get('<i'), [('9999', 9999), ('-1', -1)], 'observe', 'CGame::currArea interior index')
    w.field(b, 'InvertLook4Pad', w.at - st, '<B', w.get('<B'), None, desc='pad invert')
    w.take(3)
    w.field(b, 'ExtraColour', w.at - st, '<i', w.get('<i'), [('100', 100)], 'observe', 'timecycle extra colour; game Extract rejects >=NUM_TIMECYCLE_HOURS')
    w.field(b, 'ExtraColourOn', w.at - st, '<B', w.get('<B'), None, desc='extra colour flag')
    w.take(3)
    w.field(b, 'ExtraColourInter', w.at - st, '<f', w.get('<f'), None, desc='extra colour interpolation')
    w.field(b, 'ExtraColourWeatherType', w.at - st, '<i', w.get('<i'), [('100', 100)], 'observe', 'timecycle weather index; game Extract rejects >=WEATHER_LAST')
    w.field(b, 'WaterConfiguration', w.at - st, '<i', w.get('<i'), None, desc='water configuration')
    w.field(b, 'LARiots', w.at - st, '<B', w.get('<B'), None, desc='riot flag')
    w.field(b, 'LARiotsNoPoliceCars', w.at - st, '<B', w.get('<B'), None, desc='riot flag')
    w.take(2)
    w.field(b, 'MaximumWantedLevel', w.at - st, '<i', w.get('<i'), [('99', 99), ('-1', -1)], 'observe', 'wanted enum cap')
    w.field(b, 'nMaximumWantedLevel', w.at - st, '<i', w.get('<i'), [('2147483647', 0x7fffffff)], 'observe', 'wanted points cap')
    w.field(b, 'frenchGame', w.at - st, '<B', w.get('<B'), None, desc='locale flag')
    w.field(b, 'germanGame', w.at - st, '<B', w.get('<B'), None, desc='locale flag')
    w.field(b, 'nastyGame', w.at - st, '<B', w.get('<B'), None, desc='locale flag')
    w.take(1)  # pad 0xef
    w.take(44)  # SavedRadioPosition[11]
    w.field(b, 'CineyCamMessageDisplayed', w.at - st, '<B', w.get('<B'), None, desc='help flag')
    w.take(1)  # pad 0x11d
    w.take(16)  # SaveTime
    w.take(2)   # padding 0x12e..0x12f
    w.field(b, 'waypoint_blip', w.at - st, '<i', w.get('<i'), [('invalid_index_999', 0x000003E7), ('min', -2147483648)], 'observe', 'map target blip handle; low16 must be <175')
    w.field(b, 'HasDisplayedQuitEnterCarHelp', w.at - st, '<B', w.get('<B'), None, desc='help flag')
    w.field(b, 'TaxiNitroCheat', w.at - st, '<B', w.get('<B'), None, desc='cheat flag')
    w.field(b, 'PimpCheat', w.at - st, '<B', w.get('<B'), None, desc='cheat flag')
    w.take(1)  # trailing pad 0x137
    if w.at - st != 0x138: raise ValueError(f'block0 size {w.at-st:#x}')

    # ---- 1 scripts ----
    b = w.block(1); st = b['start']
    vars_n = w.get('<I')
    w.field(b, 'global_variables_bytes', 0, '<I', vars_n, [('past_main', 9999999), ('negative', 0xFFFFFFFF)], 'reject', 'script global byte count <= main.scm vars')
    w.take(vars_n)
    # 70 script brains, 0x14 each; first field at 0 is ScriptID (int16)
    brains_start = w.at - st
    for i in range(70):
        rel = w.at - st
        sid = w.get('<h')
        if i in (0, 69) or (sid != -1 and i < 3):
            w.field(b, f'brain[{i}].ScriptBrainSlot', rel, '<h', sid,
                    [('invalid_id', 3000), ('negative_2', -2)], 'reject', 'streamed script id, -1 none, <86')
        w.take(0x14 - 2)
    w.field(b, 'OnAMissionFlag', w.at - st, '<I', w.get('<I'),
            [('past_vars', max(0, vars_n - 3) if vars_n else 9999999)], 'observe', 'offset of $ONMISSION global; game rejects past vars')
    w.field(b, 'LastMissionPassedTime', w.at - st, '<I', w.get('<I'), None, desc='mission passed timestamp')
    swaps_start = w.at - st
    for i in range(25):
        rel = w.at - st
        typ = w.get('<I'); ref = w.get('<I'); now = w.get('<i'); was = w.get('<i')
        if i < 3 or typ == 2:
            w.field(b, f'buildingSwap[{i}].type', rel, '<I', typ,
                    [('type2', 2)], 'observe', '0 none,1 unused,2 building')
            w.field(b, f'buildingSwap[{i}].ref', rel + 4, '<I', ref,
                    [('ref0_with_type2', 0), ('past_pool', 32001)], 'reject', 'building pool index + 1 when type 2')
            w.field(b, f'buildingSwap[{i}].newModel', rel + 8, '<i', now,
                    [('invalid_model', 65000), ('negative', -2)], 'reject', 'model id, checked with type 2')
            w.field(b, f'buildingSwap[{i}].oldModel', rel + 12, '<i', was,
                    [('invalid_model', 65000)], 'reject', 'model id, checked with type 2')
    for i in range(20):
        rel = w.at - st
        typ = w.get('<I'); ref = w.get('<I')
        if i < 3:
            w.field(b, f'invisibility[{i}].type', rel, '<I', typ, [('pool_type', 3)], 'observe', '2 building,3 object,4 dummy')
            w.field(b, f'invisibility[{i}].ref', rel + 4, '<I', ref, [('ref0', 0), ('past_pool', 1001)], 'reject', 'pool index + 1 (mutation also sets type=OBJECT)')
    blocked_start = w.at - st
    for i in range(20):
        rel = w.at - st; v = w.get('<i')
        if i < 2: w.field(b, f'vehicleModelsBlocked[{i}]', rel, '<i', v, [('invalid_model', 65000)], 'observe', 'model id list')
    lods_start = w.at - st
    for i in range(10):
        rel = w.at - st
        h1 = w.get('<i'); h2 = w.get('<i')
        if i < 2:
            w.field(b, f'connectLods[{i}].obj1', rel, '<i', h1, [('past_pool', 256256), ('min', -2147483648)], 'reject', 'object handle or -1')
            w.field(b, f'connectLods[{i}].obj2', rel + 4, '<i', h2, [('past_pool', 256256)], 'reject', 'object handle or -1')
    anims_start = w.at - st
    for i in range(8):
        rel = w.at - st
        model = w.get('<i'); name = d[w.at - st:w.at - st + 16]; w.take(16)
        if i < 2:
            w.field(b, f'animGroup[{i}].model', rel, '<i', model, [('invalid_ped_model', 65000)], 'reject', 'ped model or -1')
            w.field(b, f'animGroup[{i}].name', rel + 4, '16s', name, [('no_nul', b'A' * 16)], 'reject', 'IFP name, NUL required in 16 bytes')
    w.take(2 + 4 + 4 + 2 + 2 + 4)
    nscripts = w.get('<I')
    w.field(b, 'active_scripts_count', w.at - st - 4, '<I', nscripts,
            [('past_array', 1000), ('negative', 0xFFFFFFFF)], 'reject', 'active script count <= 96')
    first_slot = None
    for i in range(nscripts):
        rel = w.at - st
        slot = w.get('<H')
        if first_slot is None: first_slot = slot
        srel = w.at - st
        s = d[w.at:w.at + 0xE0]
        w.take(0xE0)
        base = struct.unpack_from('<I', s, 0x10)[0]
        stackdepth = struct.unpack_from('<H', s, 0x38)[0]
        if i < 4:
            slot_vals = [('past_array', 96)]
            if i > 0 and first_slot is not None: slot_vals.append(('duplicate', first_slot))
            w.field(b, f'script[{i}].slot', rel, '<H', slot,
                    slot_vals, 'reject', 'ScriptsArray slot, unique <96')
            w.field(b, f'script[{i}].base', srel + 0x10, '<I', base,
                    [('outside_script', 0x100000), ('below_pc_base', 0x1234)], 'reject', 'BaseAddressOfThisScript in 0xA49960..+269000')
            w.field(b, f'script[{i}].stackdepth', srel + 0x38, '<H', stackdepth,
                    [('past_max', 9)], 'reject', 'PCStack depth <= 8')
        ip = w.get('<I')
        backs = [w.get('<I') for _ in range(8)]
        if i < 4:
            w.field(b, f'script[{i}].ip_offset', w.at - st - 36, '<I', ip,
                    [('outside', 300000), ('in_vars', 0)], 'reject', 'script offset inside code [varSpace, scriptSpace)')
            w.field(b, f'script[{i}].return0', w.at - st - 32, '<I', backs[0],
                    [('outside', 300000)], 'reject', 'GOSUB return offset inside code or 0')
    if w.at - st != 52677:
        # variable length depending vars; only check it matches next tag later
        pass

    # ---- 2 pools ----
    b = w.block(2); st = b['start']
    npeds = w.get('<i')
    w.field(b, 'ped_count', 0, '<i', npeds, [('past_pool', 1000), ('negative', -1)], 'reject', '<= ped pool size')
    for i in range(npeds):
        rel = w.at - st
        ref = w.get('<i'); model = w.get('<i'); ptype = w.get('<i')
        w.field(b, f'ped[{i}].ref', rel, '<i', ref, [('past_pool', 0xFFFF), ('duplicate', ref if i == 1 else 0xFFFF)], 'reject', 'ped pool handle')
        w.field(b, f'ped[{i}].model', rel + 4, '<i', model, [('invalid_model', 65000)], 'observe', 'model (currently loaded model not checked by SaveCheck)')
        w.field(b, f'ped[{i}].pedType', rel + 8, '<i', ptype, [('wrong_type', 1)], 'reject', 'must be PEDTYPE_PLAYER1 (0)')
        w.field(b, f'ped[{i}].size', rel + 12, '<I', w.get('<I'), None, desc='CPed save structure size header')
        p = w.at; w.take(P_SIZE); prep = p - st
        # CPedSaveStructure fields from SaveLayout
        for slot in range(13):
            off = 0x14 + slot * 0x1C
            gun = struct.unpack_from('<i', d, p + off)[0]
            if slot in (0, 12) or gun != 0:
                w.field(b, f'ped[{i}].weaponSlot[{slot}].type', prep + off, '<i', gun,
                        [('invalid_weapon', 65000), ('negative', -1)], 'reject', 'weapon id 0 or valid table entry')
        w.field(b, f'ped[{i}].currentWeapon', prep + 0x181, '<B', d[p + 0x181],
                [('past_max', 13)], 'reject', 'weapon slot index -1..12')
        w.field(b, f'ped[{i}].areaCode', prep + 0x182, '<B', d[p + 0x182], [('255', 255)], 'observe', 'interior area code')
        w.field(b, f'ped[{i}].lastEntryExit', prep + 0x184, '<i', struct.unpack_from('<i', d, p + 0x184)[0],
                [('past_enex', 0xFFFF)], 'reject', 'entry exit pool index or -1')
        w.field(b, f'ped[{i}].extraMeleeCombo', prep + 0x188, '<B', d[p + 0x188],
                [('past_style', 17)], 'reject', 'fighting style 4..16')
        w.field(b, f'ped[{i}].extraMeleeComboFlags', prep + 0x189, '<B', d[p + 0x189], None, desc='attack moves byte')
        w.field(b, f'ped[{i}].dataSize', w.at - st, '<I', w.get('<I'), None, desc='CPlayerPedData save size header')
        q = w.at; w.take(PED_DATA); drel = q - st
        want = struct.unpack_from('<i', d, q)[0]; wl = d[q + 4]
        w.field(b, f'ped[{i}].wantedLevel', drel, '<i', want, [('99', 99)], 'observe', 'wanted level point value')
        w.field(b, f'ped[{i}].wantedByte', drel + 4, '<B', wl, [('past6', 7), ('255', 255)], 'reject', 'wanted enum 0..6')
        # clothes keys: 10 model keys at +8, 18 texture keys at +0x30, fat/muscle at +0x78/+0x7c
        c0 = struct.unpack_from('<I', d, q + 8)[0]
        c1 = struct.unpack_from('<I', d, q + 0x30)[0]
        w.field(b, f'ped[{i}].clothesModel0', drel + 8, '<I', c0, [('unknown_key', 0xDEADBEEF)], 'observe', 'clothing model key; game Extract checks player.img')
        w.field(b, f'ped[{i}].clothesTex0', drel + 0x30, '<I', c1, [('unknown_key', 0xDEADBEEF)], 'observe', 'clothing texture key; game Extract checks player.img')
        w.field(b, f'ped[{i}].clothesFat', drel + 0x78, '<f', struct.unpack_from('<f', d, q + 0x78)[0], None, desc='fat stat')
        w.field(b, f'ped[{i}].clothesMuscle', drel + 0x7C, '<f', struct.unpack_from('<f', d, q + 0x7C)[0], None, desc='muscle stat')
        w.field(b, f'ped[{i}].chosenWeapon', drel + 0x80, '<b', struct.unpack_from('<b', d, q + 0x80)[0],
                [('past12', 13), ('min', -128)], 'reject', 'chosen weapon <=12')
    nobj = w.get('<i')
    w.field(b, 'object_count', w.at - st - 4, '<i', nobj, [('past_pool', 5000), ('negative', -1)], 'reject', 'object count <= pool')
    for i in range(nobj):
        rel = w.at - st
        ref = w.get('<i'); model = w.get('<i')
        w.field(b, f'object[{i}].ref', rel, '<i', ref, [('past_pool', 256256), ('duplicate', 256257)], 'reject', 'object pool handle')
        w.field(b, f'object[{i}].model', rel + 4, '<i', model, [('invalid_model', 65000)], 'reject', 'object model')
        sz = w.get('<I')
        w.field(b, f'object[{i}].size', rel + 8, '<I', sz, None, desc='object save structure size')
        o = w.at; w.take(0x30); orel = o - st
        w.field(b, f'object[{i}].createdBy', orel + 0x2c, '<B', d[o + 0x2c], [('value6', 6)], 'observe', 'object origin category')
        w.field(b, f'object[{i}].flagsNeeded', orel + 0x2f, '<B', d[o + 0x2f], [('all', 255)], 'observe', 'physical flag bits')

    # ---- 3 garages ----
    b = w.block(3); st = b['start']
    ng = w.get('<I')
    w.field(b, 'garage_count', 0, '<I', ng, [('past_max', 51), ('negative', 0xFFFFFFFF)], 'reject', '<= garages room (50/mods)')
    w.field(b, 'BombsAreFree', 4, '<B', d[st + 4], None, desc='garage flag')
    w.field(b, 'RespraysAreFree', 5, '<B', d[st + 5], None, desc='garage flag')
    w.field(b, 'NoResprays', 6, '<B', d[st + 6], None, desc='garage flag')
    w.take(3 + 12 + 16 + 4)
    cars_start = w.at - st
    for ci in range(80):
        rel = w.at - st
        rec = d[w.at:w.at + 0x40]; w.take(0x40)
        model = struct.unpack_from('<H', rec, 0x12)[0]
        # mutate every stored car's model (nonzero invalid) and first record parts/colors
        if ci in (0, 79) or model != 0:
            w.field(b, f'storedCar[{ci}].model', rel + 0x12, '<H', model,
                    [('invalid_vehicle_model', 0xFFFE)], 'reject', '0 none else valid vehicle model')
        if ci == 0:
            # set valid model + invalid part; combined mutation on part field with model forced? add separate byte string mutation
            w.field(b, f'storedCar[{ci}].modelValidForPart', rel + 0x12, '<H', model, [('valid_411', 411)], 'observe', 'valid vehicle model')
            for part in range(15):
                off = rel + 0x14 + part * 2
                val = struct.unpack_from('<h', rec, 0x14 + part * 2)[0]
                if part in (0, 14):
                    w.field(b, f'storedCar[{ci}].part[{part}]', off, '<h', val, [('invalid_upgrade', 0x7FFE)], 'reject', 'upgrade model or 0/-1')
            w.field(b, f'storedCar[{ci}].colour1', rel + 0x32, '<B', rec[0x32], [('255', 255)], 'observe', 'vehicle colour')
            w.field(b, f'storedCar[{ci}].paintJob', rel + 0x3A, '<B', rec[0x3A], [('255', 255)], 'observe', 'paint job')
    for gi in range(ng):
        rel = w.at - st
        if gi < 2:
            w.field(b, f'garage[{gi}].type', rel, '<B', d[w.at], [('255', 255)], 'observe', 'CGarage type')
            w.field(b, f'garage[{gi}].state', rel + 1, '<B', d[w.at + 1], [('255', 255)], 'observe', 'CGarage state')
        w.take(0x50)

    # ---- 4 game logic ----
    b = w.block(4); st = b['start']
    n = w.get('<i')
    w.field(b, 'death_point_count', 0, '<i', n, [('past_max', 17), ('negative', -1)], 'reject', '<= 16')
    w.field(b, 'penaltyDeath', 4, '<B', d[st + 4], None, desc='flag')
    w.field(b, 'penaltyArrest', 5, '<B', d[st + 5], None, desc='flag')
    w.field(b, 'GameState', 6, '<B', d[st + 6], [('255', 255)], 'observe', 'CGameLogic::GameState')
    w.take(3)
    w.get('<i')
    w.take(n * 16)
    # ---- 5 paths ----
    b = w.block(5); st = b['start']
    n = w.get('<I')
    w.field(b, 'node_switch_count', 0, '<I', n, [('past_max', 65), ('negative', 0xFFFFFFFF)], 'reject', '<= 64')
    w.take(n * 0x1C)
    if n:
        w.field(b, 'nodeSwitch[0].minX', 4, '<f', struct.unpack_from('<f', d, st + 4)[0], [('nan', float('nan'))], 'observe', 'path node switch box')
        w.field(b, 'nodeSwitch[0].bOff', 4 + 24, '<B', d[st + 4 + 24], [('255', 255)], 'observe', 'node switch bool')
    # ---- 6 pickups ----
    b = w.block(6); st = b['start']
    active = 0
    for i in range(620):
        rel = w.at - st
        rec = d[w.at:w.at + 0x20]; w.take(0x20)
        typ = rec[0x1C]; pobj = struct.unpack_from('<I', rec, 4)[0]; mi = struct.unpack_from('<H', rec, 0x18)[0]
        if typ != 0:
            active += 1
            if active <= 12 or mi == 0:
                w.field(b, f'pickup[{i}].model', rel + 0x18, '<H', mi, [('invalid_model', 0xFFFE)], 'reject', 'MP pickup model')
                w.field(b, f'pickup[{i}].type', rel + 0x1C, '<B', typ, [('invalid_type', 255)], 'observe', 'pickup type')
                w.field(b, f'pickup[{i}].monetary', rel + 8, '<i', struct.unpack_from('<i', rec, 8)[0], [('intmax', 0x7FFFFFFF)], 'observe', 'money/pickup value')
        else:
            if i in (0, 1, 619):
                w.field(b, f'pickup[{i}].unused_pObject', rel + 4, '<I', pobj, [('stale_nonzero', 1)], 'reject', 'unused pickup must not keep an object pointer')
                w.field(b, f'pickup[{i}].unused_type', rel + 0x1C, '<B', typ, [('nonzero_type', 15)], 'observe', 'enable pickup slot')
    w.field(b, 'collected_pickup_index', w.at - st, '<H', w.get('<H'),
            [('past_array', 20), ('max', 65535)], 'reject', 'ring index into aPickUpsCollected[20]')
    w.field(b, 'display_help_message', w.at - st, '<B', w.get('<B'), None, desc='help flag')
    for i in range(20):
        rel = w.at - st; v = w.get('<i')
        if i in (0, 19):
            w.field(b, f'collected_pickup[{i}]', rel, '<i', v, [('invalid_id', 0x7FFFFFFF)], 'observe', 'collected pickup id list')
    # ---- 7 phone ----
    b = w.block(7); st = b['start']
    # no payload
    # ---- 8 restarts ----
    b = w.block(8); st = b['start']
    n = w.get('<H')
    w.field(b, 'hospital_count', 0, '<H', n, [('past_max', 11)], 'reject', '<= 10')
    w.take(n * 20)
    n = w.get('<H')
    w.field(b, 'police_count', w.at - st - 2, '<H', n, [('past_max', 11)], 'reject', '<= 10')
    w.take(n * 20)
    w.take(55)
    # ---- 9 radar ----
    b = w.block(9); st = b['start']
    for i in range(175):
        rel = w.at - st
        rec = d[w.at:w.at + 0x28]; w.take(0x28)
        flags = rec[0x25]; typb = rec[0x26]
        tracking = (flags >> 1) & 1
        display = typb & 3
        btype = (typb >> 2) & 0xF
        sprite = struct.unpack_from('<b', rec, 0x24)[0]
        pool = struct.unpack_from('<i', rec, 4)[0]
        pentry = struct.unpack_from('<I', rec, 0x20)[0]
        if i < 3 or tracking or pentry:
            w.field(b, f'radar[{i}].sprite', rel + 0x24, '<b', sprite,
                    [('past_max', 64), ('negative', -1)], 'reject', 'RADAR_SPRITE_* index <64')
            w.field(b, f'radar[{i}].tracking', rel + 0x25, '<B', flags,
                    [('set_tracking', (flags & ~6) | 2)], 'observe', 'bTrackingBlip bit1')
            w.field(b, f'radar[{i}].display_type', rel + 0x26, '<B', typb,
                    [('car_tracking', (1 << 2) | 1), ('pickup_tracking', (7 << 2) | 3)], 'reject', 'combined: display flag + BlipType bitfield; mutation also sets tracking and pickup pool 0xffff')
            if tracking or i < 3:
                w.field(b, f'radar[{i}].poolIndex', rel + 4, '<i', pool,
                        [('past_pickup', 0xFFFF)], 'reject', 'combined: BlipType=PICKUP non-tracking with out-of-range pickup handle')
            w.field(b, f'radar[{i}].entryExit', rel + 0x20, '<I', pentry,
                    [('past_pool', 1025), ('max', 0xFFFFFFFF)], 'reject', 'entry exit pool index + 1 >= runtime pool 1024')
    # ---- 10 zones ----
    b = w.block(10); st = b['start']
    level = w.get('<i')
    w.field(b, 'level', 0, '<i', level, [('invalid', 99)], 'observe', 'eLevelName')
    nav = w.get('<H'); infos = w.get('<H'); mapz = w.get('<H')
    w.field(b, 'nav_count', 4, '<H', nav, [('past_max', 381)], 'reject', '<= 380')
    w.field(b, 'info_count', 6, '<H', infos, [('past_max', 381)], 'reject', '<= 380')
    w.field(b, 'map_count', 8, '<H', mapz, [('past_max', 40)], 'reject', '<= 39')
    zstart = w.at - st
    for i in range(nav + infos + mapz):
        rel = w.at - st
        if infos <= i < infos + infos:
            rec = d[w.at:w.at + 0x11]; w.take(0x11)
            if i in (infos, infos + infos - 1):
                w.field(b, f'zoneInfo[{i-infos}].populationType', rel + 0x10, '<B', rec[0x10],
                        [('past_type', 255)], 'observe', 'ZonePopulationType bits')
        else:
            rec = d[w.at:w.at + 0x20]; w.take(0x20)
            zi = struct.unpack_from('<H', rec, 0x1C)[0]
            if i in (0, 1, nav + infos + mapz - 1) or zi >= infos:
                w.field(b, f'zone[{i}].infoIndex', rel + 0x1C, '<H', zi,
                        [('past_infos', 381)], 'reject', 'zone info index < runtime zoneInfos 380')
                w.field(b, f'zone[{i}].level', rel + 0x1E, '<B', rec[0x1E],
                        [('past_level', 255)], 'observe', 'zone level')
    w.take(104)
    # ---- 11 gangs ----
    b = w.block(11); st = b['start']
    for i in range(10):
        rel = w.at - st
        rec = d[w.at:w.at + 0x10]; w.take(0x10)
        for k in range(3):
            g = struct.unpack_from('<i', rec, 4 + k * 4)[0]
            w.field(b, f'gang[{i}].weapon{k}', rel + 4 + k * 4, '<i', g,
                    [('invalid_weapon', 65000), ('negative', -1)], 'reject', '0 or valid weapon table id')
    # ---- 12 car generators ----
    b = w.block(12); st = b['start']
    n = w.get('<I')
    w.field(b, 'car_generator_count', 0, '<I', n, [('past_max', 501), ('negative', 0xFFFFFFFF)], 'reject', '<= room.carGenerators')
    w.field(b, 'processCounter', 4, '<B', d[st + 4], None, desc='generator counter')
    w.field(b, 'generateEvenIfClose', 5, '<B', d[st + 5], None, desc='generator flag')
    w.take(2)
    for i in range(n):
        idx = w.get('<H')
        if idx >= 500:
            continue
        rel = w.at - st
        rec = d[w.at:w.at + 0x20]; w.take(0x20)
        model = struct.unpack_from('<h', rec, 0)[0]
        carid = struct.unpack_from('<i', rec, 0x18)[0]
        if i < 8 or model != -1:
            w.field(b, f'carGenerator[{i}].model', rel, '<h', model,
                    [('invalid_model', 30000), ('negative_invalid', -30000)], 'reject', 'vehicle model, -1 any, or negated last')
            w.field(b, f'carGenerator[{i}].latestCar', rel + 0x18, '<h', struct.unpack_from('<h', rec, 0x18)[0],
                    [('invalid_negative', -2), ('past_max_neg', -32000)], 'reject', 'int16 vehicle handle: -1 none, other negatives invalid')
    plates = w.get('<I')
    w.field(b, 'special_plate_count', w.at - st - 4, '<I', plates, [('past_max', 16)], 'observe', 'special plates count')
    w.take(15 * 0x10)
    # ---- 13,14 empty ----
    w.block(13); w.block(14)
    # ---- 15 player info ----
    b = w.block(15); st = b['start']
    w.field(b, 'size_header', 0, '<I', w.get('<I'), None, desc='size of CPlayerInfoSaveStructure (0x28)')
    p = w.at - st
    w.field(b, 'score', p, '<i', w.get('<i'), [('negative', -1)], 'observe', 'money/score')
    w.field(b, 'carDensity', p + 4, '<H', w.get('<H'), None, desc='density')
    w.field(b, 'playerState', p + 6, '<B', w.get('<B'), [('invalid', 99)], 'observe', 'PLAYERSTATE enum')
    w.take(1)
    w.field(b, 'roadDensity', p + 8, '<f', w.get('<f'), None, desc='density')
    w.field(b, 'displayScore', p + 12, '<i', w.get('<i'), None, desc='HUD money')
    w.field(b, 'timeLastEaten', p + 16, '<B', w.get('<B'), None, desc='hunger time')
    w.take(3)
    w.field(b, 'collectablesPickedUp', p + 20, '<i', w.get('<i'), [('negative', -1)], 'observe', 'stat')
    w.field(b, 'totalCollectables', p + 24, '<i', w.get('<i'), [('negative', -1)], 'observe', 'stat')
    w.field(b, 'doesNotGetTired', p + 28, '<B', w.get('<B'), [('two', 2)], 'observe', 'perk bool')
    w.field(b, 'fastReload', p + 29, '<B', w.get('<B'), None, desc='perk bool')
    w.field(b, 'fireProof', p + 30, '<B', w.get('<B'), None, desc='perk bool')
    w.field(b, 'maxHealth', p + 31, '<B', w.get('<B'), [('zero', 0), ('max', 255)], 'observe', 'max health')
    w.field(b, 'maxArmour', p + 32, '<B', w.get('<B'), [('max', 255)], 'observe', 'max armour')
    w.field(b, 'getOutOfJailFree', p + 33, '<B', w.get('<B'), None, desc='perk')
    w.field(b, 'freeHealthCare', p + 34, '<B', w.get('<B'), None, desc='perk')
    w.field(b, 'canDoDriveBy', p + 35, '<B', w.get('<B'), None, desc='perk')
    w.field(b, 'bustedAudioStatus', p + 36, '<B', w.get('<B'), [('max', 255)], 'observe', 'audio status')
    w.take(1)  # padding 0x25
    w.field(b, 'lastBustMessageNumber', p + 38, '<H', w.get('<H'), [('max', 65535)], 'observe', 'bust message index (modded)')
    # ---- 16 stats ----
    b = w.block(16); st = b['start']
    # floats 328, ints 892, kills 128, name 8, favorite radio 56, attempts 400, messages 128
    fstart = st
    w.field(b, 'statFloat[0]', 0, '<f', struct.unpack_from('<f', d, st)[0], [('nan', float('nan')), ('huge', 1e30)], 'observe', 'CStats float stat')
    w.field(b, 'statFloat[1]', 4, '<f', struct.unpack_from('<f', d, st + 4)[0], [('inf', float('inf'))], 'observe', 'CStats float stat')
    w.take(328)
    w.field(b, 'statInt[0]', 328, '<i', struct.unpack_from('<i', d, st + 328)[0], [('intmin', -2147483648), ('max', 0x7fffffff)], 'observe', 'CStats int stat')
    w.take(892)
    w.field(b, 'pedsKilled[0]', 328 + 892, '<i', struct.unpack_from('<i', d, st + 328 + 892)[0], [('negative', -1)], 'observe', 'kill counter')
    w.take(128)
    w.field(b, 'lastMissionPassedName', 328 + 892 + 128, '8s', d[w.at:w.at + 8], [('no_nul', b'ABCDEFGH')], 'observe', 'GXT key 8 bytes')
    w.take(8)
    w.field(b, 'favoriteRadioStation[0]', w.at - st, '<i', struct.unpack_from('<i', d, w.at)[0], [('invalid', 999), ('negative', -1)], 'observe', 'radio station index in menu')
    w.take(56)
    w.field(b, 'missionAttempts[0]', w.at - st, '<i', struct.unpack_from('<i', d, w.at)[0], [('negative', -1)], 'observe', 'attempt counter')
    w.take(400)
    w.field(b, 'statMessages', w.at - st, '<B', d[w.at], [('allones', 255)], 'observe', 'stat message processed flags')
    w.take(128)
    # ---- 17 set pieces ----
    b = w.block(17); st = b['start']
    n = w.get('<i')
    w.field(b, 'set_piece_count', 0, '<i', n, [('past_max', 211), ('negative', -1)], 'reject', '<= 210')
    w.field(b, 'setPiece[0].type', 4 + 0x1C, '<B', d[st + 4 + 0x1C], [('invalid_type', 255)], 'observe', 'set piece type')
    w.take(210 * 0x20)
    # ---- 18 streaming ----
    b = w.block(18); st = b['start']
    w.field(b, 'resourceFlags[0]', 0, '<B', d[st], [('allones', 255)], 'observe', 'streaming flags byte')
    w.field(b, 'resourceFlags[last]', ROOM_RESOURCES - 1, '<B', d[st + ROOM_RESOURCES - 1], [('allones', 255)], 'observe', 'streaming flags byte')
    w.take(ROOM_RESOURCES)
    # ---- 19 ped types ----
    b = w.block(19); st = b['start']
    w.field(b, 'acquaintance[0]', 0, '<I', struct.unpack_from('<I', d, st)[0], [('allones', 0xFFFFFFFF)], 'observe', 'acquaintance bitset')
    w.take(32 * 5 * 4)
    # ---- 20 tags ----
    b = w.block(20); st = b['start']
    n = w.get('<I')
    w.field(b, 'tag_count', 0, '<I', n, [('mismatch', 99), ('max', 0xFFFFFFFF)], 'reject', 'must equal room.tags (100)')
    w.field(b, 'tag[0].alpha', 4, '<B', d[st + 4], [('allones', 255)], 'observe', 'tag alpha/status byte')
    w.field(b, 'tag[last].alpha', 4 + 99, '<B', d[st + 4 + 99], [('zero', 0)], 'observe', 'tag alpha/status byte')
    w.take(100)
    # ---- 21 IPLs ----
    b = w.block(21); st = b['start']
    pool = w.get('<I')
    w.field(b, 'iplPoolSize', 0, '<I', pool, [('mismatch', 999), ('max', 0xFFFFFFFF)], 'observe', 'pool size header (ignored by loader)')
    w.field(b, 'ipl[1]', 4, '<B', d[w.at], [('true', 1)], 'observe', 'IPL slot load flag')
    w.field(b, 'ipl[last]', 4 + 254, '<B', d[w.at + 254], [('true', 1)], 'observe', 'IPL slot load flag')
    w.take(255)
    # ---- 22 shopping ----
    b = w.block(22); st = b['start']
    n = w.get('<i')
    w.field(b, 'price_modifier_count', 0, '<i', n, [('past_max', 21), ('negative', -1)], 'reject', '<= 20')
    w.take(n * 8)
    n = w.get('<I')
    w.field(b, 'bought_count', w.at - st - 4, '<I', n, [('past_max', 2801), ('max', 0xFFFFFFFF)], 'reject', '<= room.boughtItems')
    w.take(n)
    # ---- 23 gang wars ----
    b = w.block(23); st = b['start']
    w.field(b, 'gangwar_size', 0, '<I', w.get('<I'), None, desc='size header')
    gwrel = w.at - st
    # fields from CGangWarsSaveStructure: zoneInfo 12, nav 16, gang1 32, gang2 36, blip 72
    for name, off, fmt, vals in [
            ('zoneInfoToFightOver', 12, '<i', [('past_infos', 381), ('min', -100)]),
            ('zoneToFightOver', 16, '<i', [('past_nav', 381), ('min', -100)]),
            ('gang1', 32, '<I', [('past_gangs', 10)]),
            ('gang2', 36, '<I', [('past_gangs', 10)]),
            ('radarBlip', 72, '<i', [('invalid_blip', 0x000000FF)])]:
        w.field(b, name, gwrel + off, fmt, struct.unpack_from(fmt, d, st + gwrel + off)[0], vals, 'reject', 'gang war field bounds')
    w.take(0x58)
    # ---- 24 stunt jumps ----
    b = w.block(24); st = b['start']
    n = w.get('<i')
    w.field(b, 'stunt_jump_count', 0, '<i', n, [('past_array', 257), ('negative', -1)], 'reject', '<= 256')
    w.take(n * 0x44)
    if n:
        w.field(b, 'stuntJump[0].score', 4 + 0x3C, '<i', struct.unpack_from('<i', d, st + 4 + 0x3C)[0], [('intmax', 0x7fffffff)], 'observe', 'jump score')
        w.field(b, 'stuntJump[0].passed', 4 + 0x40, '<B', d[st + 4 + 0x40], [('true', 1)], 'observe', 'jump passed flag')
    # ---- 25 entry exits ----
    b = w.block(25); st = b['start']
    sn = w.get('<I')
    w.field(b, 'enex_stack_count', 0, '<I', sn, [('past_max', 5), ('negative', 0xFFFFFFFF)], 'reject', '<= 4')
    for i in range(sn):
        w.field(b, f'enex_stack[{i}]', w.at - st, '<H', w.get('<H'), [('past_pool', 401)], 'reject', 'entry exit pool index')
    # list of door/flags/link pairs terminated by -1; parse for offsets
    pair_index = 0
    while True:
        rel = w.at - st
        door = w.get('<h')
        if door == -1:
            break
        flags = w.get('<h'); link = w.get('<h')
        if pair_index < 6 or door >= 400:
            w.field(b, f'enex_list[{pair_index}].door', rel, '<h', door, [('past_pool', 401)], 'observe', 'door index')
            w.field(b, f'enex_list[{pair_index}].link', rel + 4, '<h', link,
                    [('past_pool', 401), ('min2', -2)], 'observe', 'linked door index or -1')
        pair_index += 1
    # ---- 26 radio ----
    b = w.block(26); st = b['start']
    # 14 stations x 272: music 20, ident 8x4, advert 40x4, banter 15x4
    for st_i in range(14):
        base = st_i * 272
        if st_i in (0, 13):
            w.field(b, f'radio[{st_i}].musicHistory[0]', base, '<b', struct.unpack_from('<b', d, st + base)[0],
                    [('127', 127)], 'observe', 'music track history byte')
            w.field(b, f'radio[{st_i}].identHistory[0]', base + 20, '<i', struct.unpack_from('<i', d, st + base + 20)[0],
                    [('max', 0x7fffffff)], 'observe', 'ident history id')
    w.take(14 * 272)
    tail = 14 * 272
    # trailing: 24 one-byte stats? compute 28 bytes; last two are pending/index
    w.field(b, 'radio.specialDJBanterPending', tail + 26, '<B', d[st + tail + 26],
            [('news_with_current_index', 2), ('invalid', 255)], 'observe', '0 bridge closed,1 bridge open,2 news,3 none')
    w.field(b, 'radio.specialDJBanterIndex', tail + 27, '<B', d[st + tail + 27],
            [('past_triggers', 100), ('negative', 0x80)], 'reject', 'combined: pending=NEWS with index outside 0..21')
    w.take(28)
    # ---- 27 markers ----
    b = w.block(27); st = b['start']
    for i in range(5):
        rel = w.at - st
        rec = d[w.at:w.at + 0x1c]; w.take(0x1c)
        if i in (0, 4):
            w.field(b, f'user3dMarker[{i}].active', rel, '<B', rec[0], [('two', 2)], 'observe', 'marker active bool')
            w.field(b, f'user3dMarker[{i}].pos', rel + 4, '<f', struct.unpack_from('<f', rec, 4)[0], [('nan', float('nan'))], 'observe', 'marker x')
            w.field(b, f'user3dMarker[{i}].r', rel + 0x10, '<i', struct.unpack_from('<i', rec, 0x10)[0], [('max', 0x7fffffff)], 'observe', 'marker red')
    if w.at < len(d) and len(d) - w.at > 4096:
        # trailing padding/extension; verify counts
        pass
    return w


def fix_checksum(data: bytearray) -> None:
    """GTA SA's PC checksum: int32 sum of every byte before the final 4 bytes."""
    if len(data) < 4:
        return
    total = sum(data[:-4]) & 0xFFFFFFFF
    struct.pack_into('<I', data, len(data) - 4, total)


def mutation_files(base: bytes, m, outdir: Path):
    outdir.mkdir(parents=True, exist_ok=True)
    manifest = []
    seen = {}
    for idx, x in enumerate(m.muts):
        off = x['offset']; raw = x['raw']
        if off < 0 or off + len(raw) > len(base):
            continue
        key = (off, raw)
        # semantic override mutations (e.g. radar tracking type also set pool/sprite fields)
        slug = f"b{x['block_index']:02d}_{idx:04d}_{x['field']}_{x['suffix']}".replace('/', '_').replace('.', '_')
        mutate = bytearray(base)
        mutate[off:off + len(raw)] = raw
        # Special combined state probes: attach a preceding type field so SaveCheck sees the invalid index.
        if x['block_index'] == 1 and x['field'].startswith('buildingSwap[') and not x['field'].endswith('.type'):
            # type is the first field of the 16-byte record; derive it from the field offset
            if x['field'].endswith('.ref'): struct.pack_into('<I', mutate, off - 4, 2)
            elif x['field'].endswith('.newModel'): struct.pack_into('<I', mutate, off - 8, 2)
            elif x['field'].endswith('.oldModel'): struct.pack_into('<I', mutate, off - 12, 2)
        if x['block_index'] == 1 and x['field'].startswith('invisibility[') and x['field'].endswith('.ref'):
            struct.pack_into('<I', mutate, off - 4, 3)
        if x['block_index'] == 1 and x['field'].startswith('animGroup[') and x['field'].endswith('.name'):
            struct.pack_into('<i', mutate, off - 4, 0)
        if x['block_index'] == 9 and x['field'].endswith('.display_type') and x['suffix'] in ('car_tracking', 'pickup_tracking'):
            mutate[off - 1] |= 2
            if x['suffix'] == 'pickup_tracking':
                struct.pack_into('<i', mutate, off - 0x22, 0xFFFF)
        if x['block_index'] == 9 and x['field'].endswith('.poolIndex') and x['suffix'] == 'past_pickup':
            # non-tracking pickup blip with invalid pickup pool index; clear tracking bit, set BlipType=PICKUP
            mutate[off - 0x21] &= ~2  # byte 0x25, clear bTrackingBlip
            mutate[off + 0x22] = (7 << 2) | (mutate[off + 0x22] & 3)
        if x['block_index'] == 26 and x['field'] == 'radio.specialDJBanterIndex':
            mutate[off - 1] = 2  # pending = DJ_BANTER_TYPE_NEWS
        # stored car part needs a valid model so SaveCheck reaches the part check
        if '.part[' in x['field']:
            # model relative = block base + 39 + (ci*0x40) + 0x12; descriptor offset part; find car rec start
            block = x['block_index']
            # derive model offset from field offset: part offset - (0x14 + part*2) + 0x12
            import re
            mm = re.search(r'part\[(\d+)\]', x['field'])
            ci = int(re.search(r'storedCar\[(\d+)\]', x['field']).group(1))
            part = int(mm.group(1))
            # find block start from parsed block offsets in manifest? use known m.blocks
            bstart = next(b['start'] for b in m.blocks if b['index'] == block)
            model_off = bstart + 39 + ci * 0x40 + 0x12
            struct.pack_into('<H', mutate, model_off, 411)
        fix_checksum(mutate)
        fn = slug + '.b'
        (outdir / fn).write_bytes(mutate)
        rec = dict(x)
        rec.pop('raw', None)
        rec['file'] = fn
        manifest.append(rec)
    return manifest


def write_docs(w: Walk, base: bytes, manifest, base_path: str):
    doc = {
        'schema': 1,
        'source': 'GTA SA PC 1.0 save format (28 BLOCK-prefixed blocks), mirrored by coop::save::Check and sa_modern savegame loaders',
        'base': {'path': Path(base_path).name, 'size': len(base)},
        'rooms_assumed_active_v050': {
            'scriptSpaceAt': 0xA49960, 'scriptSpace': 269000, 'resources': ROOM_RESOURCES,
            'iplSlots': ROOM_IPL_SLOTS, 'tags': 100, 'pools': ROOM_POOLS,
            'garages': 50, 'navZones': 380, 'zoneInfos': 380, 'mapZones': 39, 'carGenerators': 500, 'boughtItems': 2800,
        },
        'blocks': [{'index': b['index'], 'name': b['name'], 'tag_offset': b['tag_offset'],
                    'start': b['start'], 'end': w.at if b is w.blocks[-1] else None,
                    'fields': b['fields']} for b in w.blocks],
        'trailing_bytes_after_blocks': len(base) - w.at,
        'mutation_families': sorted({(m['block'], m['field'].split('[')[0]) for m in w.muts}),
        'mutation_count': len(w.muts),
        'generated_manifest': manifest is not None,
    }
    # compute per-block end from next block tag or next start
    for i, b in enumerate(doc['blocks']):
        if i + 1 < len(doc['blocks']):
            b['end'] = doc['blocks'][i + 1]['tag_offset']
        else:
            b['end'] = w.at
    Path('docs/SAVE_FORMAT.json').write_text(json.dumps(doc, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    md = ['# GTA SA save format decomposition (SA:COOP host world transfer boundary)', '',
          'Generated by `tools/modern/save_format.py` from the actual save file and the PC/ sa_modern loader layout.',
          'Every block is prefixed by 5 bytes `BLOCK`. The host uploads these bytes; the partner runs `coop::save::Check`',
          'before `LoadHostWorld` writes and loads them in its own game. Trailing bytes after block 27 are padding/extension; the last 4 bytes are the plain int32 sum of all preceding bytes (recomputed on every mutation, as a hostile host can do trivially).', '']
    md.append(f"- Base save: `{Path(base_path).name}` ({len(base)} bytes); trailing after block 27: {len(base) - w.at} bytes")
    md.append(f"- Meaningful field descriptors: {sum(len(b['fields']) for b in w.blocks)}; mutation cases: {len(w.muts)}")
    md += ['', '## Blocks and meaningful fields', '']
    for b in doc['blocks']:
        md.append(f"### {b['index']}. {b['name']} (tag @0x{b['tag_offset']:X}, payload 0x{b['start']:X}..0x{b['end']:X})")
        md.append('')
        md.append('| offset | size | field | current | format | notes |')
        md.append('|---:|---:|---|---:|---|---|')
        for f in b['fields']:
            sz = struct.calcsize(f['format']) if f['format'] != '16s' else 16
            cur = f['value']
            if isinstance(cur, float): cur = round(cur, 4)
            cur = str(cur)
            if len(cur) > 24: cur = cur[:21] + '...'
            md.append(f"| 0x{f['offset']:X} | {sz} | {f['name']} | {cur} | `{f['format']}` | {f['description']} |")
        md.append('')
    md += ['## Mutation families', '']
    fams = sorted({(m['block'], m['field'].split('[')[0]) for m in w.muts})
    for blk, field in fams:
        n = sum(1 for m in w.muts if m['block'] == blk and m['field'].split('[')[0] == field)
        md.append(f'- {blk}: `{field}` ({n} mutations)')
    Path('docs/SAVE_FORMAT.md').write_text('\n'.join(md) + '\n', encoding='utf-8')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--base', required=True)
    ap.add_argument('--mutate-dir')
    args = ap.parse_args()
    base = Path(args.base).read_bytes()
    w = parse_walk(base)
    manifest = None
    if args.mutate_dir:
        out = Path(args.mutate_dir)
        manifest = mutation_files(base, w, out)
        (out / 'manifest.json').write_text(json.dumps({'base': str(Path(args.base).name), 'mutations': manifest}, indent=2) + '\n', encoding='utf-8')
    write_docs(w, base, manifest, args.base)
    print(f"save format: {len(w.blocks)} blocks, {sum(len(b['fields']) for b in w.blocks)} fields, {len(w.muts)} mutations; end {w.at}, file {len(base)}; wrote docs/SAVE_FORMAT.{{json,md}}")
    if manifest is not None:
        by = {}
        for m in manifest:
            by[m['expect']] = by.get(m['expect'], 0) + 1
        print(f"wrote {len(manifest)} mutated saves to {args.mutate_dir}: {by}")

if __name__ == '__main__':
    main()
