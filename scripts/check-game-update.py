"""After a game update: does the plugin still find everything it resolves from the game's binaries?

No game runs and nothing is written next to the game. Every signature, body pattern and recorded value is
read FROM THE PLUGIN SOURCE by symbol name, and each resolver in the plugin has a decode here that does the
same thing against the file on disk. Run it on the new binaries before players do, with the previous build
beside them: a value that differs between the two columns is one the plugin has to RESOLVE, and "= recorded"
marks the build whose value is the fallback written in the source.

Usage (python 3.9+, no packages needed):

    python -I scripts/check-game-update.py  old=<folder>  new=<folder>  [newstore=<folder> ...]  [--src src]

Each <folder> holds HaloCampaignEvolved.exe and/or HaloSimulation_tag_release.dll (either may be missing:
the Microsoft Store exe cannot be read off disk, its sim DLL can). COPY the binaries out of the game folder
first. Typical call after an update, with a kept copy of the previous build:

    python -I scripts/check-game-update.py  before=D:/keep/steam-prev  steam=D:/scratch/steam  store=D:/scratch/store

What the columns say
    0x...        the plugin's resolver finds it there on that build
    = recorded   ...and that is also the fallback value written in the source
    MISSING      the signature matches nowhere: the feature stays off on that build (it says so in the log)
    AMBIGUOUS n  n matches: the plugin refuses it, same effect
    LAYOUT k     the function was found, but its k-th layout pattern is gone: a struct field moved
    REFUSED      a lane that only runs on the build it was measured on, and this is not that build
    -            that binary was not given

Exit code 0 when every row resolves on every build given, 1 otherwise. A row that is MISSING or LAYOUT on a
new build is the work list: open the source named in the row, disassemble the old function at the reference
RVA and find its counterpart (the masked signature usually still matches most of it), then widen the
pattern or decode the moved value from the instruction that uses it. Add a row here for every new resolver.
"""
import argparse
import bisect
import os
import re
import struct
import sys

EXE = 'HaloCampaignEvolved.exe'
SIM = 'HaloSimulation_tag_release.dll'


# ------------------------------------------------------------------------------------------- the plugin source

class Source:
    def __init__(self, root):
        self.root = root
        self.cache = {}

    def text(self, rel):
        if rel not in self.cache:
            with open(os.path.join(self.root, rel), encoding='utf-8', errors='replace') as f:
                raw = f.read()
            raw = re.sub(r'/\*.*?\*/', ' ', raw, flags=re.S)
            self.cache[rel] = re.sub(r'//[^\n]*', ' ', raw)
        return self.cache[rel]

    def array(self, rel, name):
        m = re.search(r'\b%s\s*\[\]\s*=\s*\{(.*?)\}\s*;' % re.escape(name), self.text(rel), re.S)
        if not m:
            raise KeyError('%s: no byte array %s' % (rel, name))
        return bytes(int(x, 0) for x in re.findall(r'\b(0x[0-9A-Fa-f]{1,2}|\d{1,3})\b', m.group(1)))

    def mask(self, rel, name):
        m = re.search(r'\b%s\s*\[\]\s*=\s*((?:\s*"[^"]*")+)\s*;' % re.escape(name), self.text(rel), re.S)
        if not m:
            raise KeyError('%s: no mask %s' % (rel, name))
        return ''.join(re.findall(r'"([^"]*)"', m.group(1)))

    def const(self, rel, name):
        m = re.search(r'\b%s\s*=\s*(0x[0-9A-Fa-f]+|\d+)' % re.escape(name), self.text(rel))
        if not m:
            raise KeyError('%s: no constant %s' % (rel, name))
        return int(m.group(1), 0)

    def body_checks(self, rel, name):
        """A `constexpr BodyCheck NAME[] = {{BYTES, sizeof(BYTES)[, CARE]}, ...}` table -> [(bytes, care)]."""
        m = re.search(r'\bBodyCheck\s+%s\s*\[\]\s*=\s*\{(.*?)\}\s*;' % re.escape(name), self.text(rel), re.S)
        if not m:
            raise KeyError('%s: no BodyCheck table %s' % (rel, name))
        out = []
        for b, care in re.findall(r'\{\s*(\w+)\s*,\s*sizeof\(\w+\)\s*(?:,\s*(\w+)\s*)?\}', m.group(1)):
            out.append((self.array(rel, b), self.array(rel, care) if care else None))
        return out


# ------------------------------------------------------------------------------------------------ a PE on disk

class Image:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        d = self.data
        pe = struct.unpack_from('<I', d, 0x3C)[0]
        if d[pe:pe + 4] != b'PE\0\0':
            raise ValueError('not a PE file: ' + path)
        nsec, = struct.unpack_from('<H', d, pe + 6)
        opt_size, = struct.unpack_from('<H', d, pe + 20)
        opt = pe + 24
        if struct.unpack_from('<H', d, opt)[0] != 0x20B:
            raise ValueError('not a 64-bit image: ' + path)
        self.base, = struct.unpack_from('<Q', d, opt + 24)
        self.size_of_image, = struct.unpack_from('<I', d, opt + 56)
        self.stamp, = struct.unpack_from('<I', d, pe + 8)
        self.dirs = [struct.unpack_from('<II', d, opt + 112 + 8 * i) for i in range(16)]
        self.sections = []
        for i in range(nsec):
            s = opt + opt_size + 40 * i
            vsize, va, rsize, raw = struct.unpack_from('<IIII', d, s + 8)
            chars, = struct.unpack_from('<I', d, s + 36)
            self.sections.append((va, max(vsize, rsize), raw, rsize, chars))
        self._pdata = None

    def off(self, rva):
        for va, vsize, raw, rsize, _ in self.sections:
            if va <= rva < va + vsize:
                o = rva - va
                return raw + o if o < rsize else None
        return None

    def rva(self, off):
        for va, _, raw, rsize, _ in self.sections:
            if raw <= off < raw + rsize:
                return va + (off - raw)
        return None

    def read(self, rva, n):
        o = self.off(rva)
        return b'' if o is None else self.data[o:o + n]

    def is_writable_data(self, rva):
        for va, vsize, _, _, chars in self.sections:
            if va <= rva < va + vsize:
                return bool(chars & 0x80000000) and not (chars & 0x20000000)
        return False

    def scan(self, pattern, mask=None):
        """RVAs of every match in the executable sections ('x' = compare, anything else = any byte)."""
        if mask is None:
            mask = 'x' * len(pattern)
        if len(mask) != len(pattern):
            raise ValueError('signature and mask differ in length')
        rx = re.compile(b''.join(re.escape(bytes([b])) if m == 'x' else b'.' for b, m in zip(pattern, mask)), re.S)
        out = []
        for va, _, raw, rsize, chars in self.sections:
            if not chars & 0x20000000:
                continue
            pos = raw
            while True:
                m = rx.search(self.data, pos, raw + rsize)
                if not m:
                    break
                out.append(va + m.start() - raw)
                pos = m.start() + 1
        return out

    def tls_index_rva(self):
        va, size = self.dirs[9]
        blob = self.read(va, 40)
        if size == 0 or len(blob) < 40:
            return None
        return struct.unpack_from('<Q', blob, 16)[0] - self.base

    def _functions(self):
        if self._pdata is None:
            va, size = self.dirs[3]
            o = self.off(va)
            n = size // 12
            flat = struct.unpack_from('<%dI' % (n * 3), self.data, o)
            self._pdata = sorted((flat[i], flat[i + 1], flat[i + 2]) for i in range(0, n * 3, 3) if flat[i])
            self._starts = [e[0] for e in self._pdata]
        return self._pdata

    def function_entry(self, rva):
        fns = self._functions()
        i = bisect.bisect_right(self._starts, rva) - 1
        if i >= 0 and fns[i][0] <= rva < fns[i][1]:
            return fns[i]
        return None

    def owning_function(self, rva):
        """Start of the function that owns rva, following chained unwind entries back to the first part
        (what the plugin's owning_function does with RtlLookupFunctionEntry)."""
        entry = self.function_entry(rva)
        for _ in range(8):
            if entry is None:
                return None
            begin, _, unwind = entry
            if unwind & 1:
                entry = struct.unpack_from('<III', self.read(unwind & ~1, 12))
                continue
            info = self.read(unwind, 4)
            if len(info) < 4 or not (info[0] >> 3) & 4:
                return begin
            codes = (info[2] + 1) & ~1
            entry = struct.unpack_from('<III', self.read(unwind + 4 + codes * 2, 12))
        return None

    def function_body(self, start, limit=0x4000):
        entry = self.function_entry(start)
        size = entry[1] - entry[0] if entry and entry[0] == start else 0x1800
        return self.read(start, min(size, limit))

    def property_offsets(self, name):
        """Offsets the game's own reflection tables give a UPROPERTY called `name`: UE's generated
        property parameter block is {name pointer, ..., uint16 array dim, uint16 offset at +0x32}."""
        needle = b'\0' + name.encode() + b'\0'
        out = set()
        pos = 0
        while True:
            i = self.data.find(needle, pos)
            if i < 0:
                break
            pos = i + 1
            rva = self.rva(i + 1)
            if rva is None:
                continue
            pointer = struct.pack('<Q', self.base + rva)
            p = 0
            while True:
                j = self.data.find(pointer, p)
                if j < 0:
                    break
                p = j + 1
                if j % 8:
                    continue
                dim, offset = struct.unpack_from('<HH', self.data, j + 0x30)
                if dim == 1:
                    out.add(offset)
        return sorted(out)


def care_find(body, pattern, care):
    if care is None:
        return body.find(pattern)
    for i in range(len(body) - len(pattern) + 1):
        if all(body[i + k] & care[k] == pattern[k] for k in range(len(pattern))):
            return i
    return -1


# ------------------------------------------------------------------------------------------------- the checks
# Each returns (text, ok, value): `value` is what a recorded constant is compared with, None if there is none.

def unique_scan(img, sig, mask=None):
    hits = img.scan(sig, mask)
    if len(hits) == 1:
        return hits[0], None
    return None, 'MISSING' if not hits else 'AMBIGUOUS %d' % len(hits)


def check_signature(src, rel, sig_name, mask_name, alt=None):
    def run(img):
        at, why = unique_scan(img, src.array(rel, sig_name), src.mask(rel, mask_name) if mask_name else None)
        if at is None and why == 'MISSING' and alt:
            at, why = unique_scan(img, src.array(rel, alt[0]), src.mask(rel, alt[1]))
            if at is not None:
                return '0x%X (second signature)' % at, True, at
        return ('0x%X' % at, True, at) if at is not None else (why, False, None)
    return run


def check_headcull(src, lane, span):
    rel = 'HeadCull.cpp'

    def run(img):
        at, why = unique_scan(img, src.array(rel, lane + '_SIG'), src.mask(rel, lane + '_SIG_MASK'))
        if at is None:
            return why, False, None
        window = img.read(at, span)
        for k, (pattern, care) in enumerate(src.body_checks(rel, lane + '_BODY')):
            found, pos = False, 0
            while not found:
                i = care_find(window[pos:], pattern, care)
                if i < 0:
                    break
                found = img.owning_function(at + pos + i) == at
                pos += i + 1
            if not found:
                return '0x%X LAYOUT %d' % (at, k), False, at
        return '0x%X' % at, True, at
    return run


def check_capture(src):
    rel = 'core/WeaponObject.cpp'

    def run(img):
        prologue = src.array(rel, 'OBJ_CAPTURE_PROLOGUE')
        within = src.const(rel, 'OBJ_CAPTURE_WALK_WITHIN')
        at, why = unique_scan(img, src.array(rel, 'OBJ_CAPTURE_WALK_SIG'), src.mask(rel, 'OBJ_CAPTURE_WALK_MASK'))
        if at is None:
            return why, False, None
        entry = img.function_entry(at)
        if entry is None or at - entry[0] > within or img.read(entry[0], len(prologue)) != prologue:
            return 'walk at 0x%X is not in a function with the prologue' % at, False, None
        return '0x%X' % entry[0], True, entry[0]
    return run


def check_tls(img):
    rva = img.tls_index_rva()
    return ('0x%X' % rva, True, rva) if rva is not None else ('no TLS directory', False, None)


def palette_builder(src, img):
    rel = 'palettearm/PaletteHook.cpp'
    at, why = unique_scan(img, src.array(rel, 'kBuildSig'), src.mask(rel, 'kBuildMask'))
    return at, why


def check_palette_build(src):
    def run(img):
        at, why = palette_builder(src, img)
        return ('0x%X' % at, True, at) if at is not None else (why, False, None)
    return run


def check_palette_tls_offset(src, which):
    rel = 'palettearm/PaletteHook.cpp'

    def run(img):
        at, why = palette_builder(src, img)
        if at is None:
            return 'builder ' + why, False, None
        body = img.function_body(at)
        if which == 'bank':     # mov eax, imm32 ; imul r9, rcx, PLAYER_STRIDE
            tail = b'\x4C\x69\xC9' + struct.pack('<I', src.const(rel, 'PLAYER_STRIDE'))
            rx, imm_at = re.compile(b'\xB8(.{4})' + re.escape(tail), re.S), 1
        else:                   # mov r14d, imm32 ; cmp eax, -1 ; je rel32
            rx, imm_at = re.compile(b'\x41\xBE(.{4})\x83\xF8\xFF\x0F\x84', re.S), 2
        hits = [m.start() for m in rx.finditer(body)]
        if len(hits) != 1:
            return 'decode pattern matches %d times' % len(hits), False, None
        value, = struct.unpack_from('<I', body, hits[0] + imm_at)
        if value == 0 or value >= 0x10000 or value & 7:
            return 'decoded 0x%X is not a TLS-block offset' % value, False, None
        return '+0x%X' % value, True, value
    return run


def check_palette_capture_ptr(src):
    def run(img):
        at, why = palette_builder(src, img)
        if at is None:
            return 'builder ' + why, False, None
        body = img.function_body(at)
        loads = {b'\x48\x8B\x15': set(), b'\x4C\x8B\x05': set()}     # mov rdx,[rip+X] / mov r8,[rip+X]
        for i in range(len(body) - 7):
            op = body[i:i + 3]
            if op in loads:
                target = at + i + 7 + struct.unpack_from('<i', body, i + 3)[0]
                if img.is_writable_data(target):
                    loads[op].add(target)
        both = loads[b'\x48\x8B\x15'] & loads[b'\x4C\x8B\x05']
        if len(both) != 1:
            return 'decode finds %d candidates' % len(both), False, None
        value = both.pop()
        return '0x%X' % value, True, value
    return run


def check_palette_immediates(src):
    rel = 'palettearm/PaletteHook.cpp'
    names = ['PLAYER_STRIDE', 'WEAPON_SLOT_STRIDE', 'SLOT_MODEL_TAG_OFF', 'SOURCE_NODE_COUNT_OFF',
             'FINAL_NODE_COUNT_OFF', 'FINAL_PALETTE_OFF', 'CAPTURE_CONTEXT_STRIDE', 'CAPTURE_PLAYER_STRIDE',
             'CAPTURE_SLOT_STRIDE', 'CAPTURE_TAG_OFF', 'CAPTURE_COUNT_OFF', 'CAPTURE_PALETTE_OFF']

    def run(img):
        at, why = palette_builder(src, img)
        if at is None:
            return 'builder ' + why, False, None
        body = img.function_body(at)
        gone = [n for n in names if struct.pack('<I', src.const(rel, n)) not in body]
        return ('all %d present' % len(names), True, None) if not gone else ('gone: ' + ' '.join(gone), False, None)
    return run


def check_prologue_at(src, rel, rva_name, prologue_name, gate=None):
    """A lane hooked at a recorded address behind a prologue compare, with no resolver."""
    def run(img):
        if gate is not None and not gate(img):
            return 'REFUSED (not the measured build)', True, None
        rva = src.const(rel, rva_name)
        prologue = src.array(rel, prologue_name)
        if img.read(rva, len(prologue)) == prologue:
            return '0x%X' % rva, True, rva
        return 'not at 0x%X' % rva, False, None
    return run


def check_property(name):
    def run(img):
        offsets = img.property_offsets(name)
        if len(offsets) == 1:
            return '+0x%X' % offsets[0], True, offsets[0]
        return ('not in the property tables' if not offsets else 'several: ' + ' '.join('+0x%X' % o for o in offsets),
                False, None)
    return run


def build_rows(src):
    ak = 'core/reload/Engine_mag_anim_sound.inl'
    cfg = 'core/config/ConfigFields.inl'
    hook = 'palettearm/PaletteHook.cpp'
    wpn = 'features/palettewpn/BlamPalette.cpp'
    measured = lambda img: img.tls_index_rva() == src.const(wpn, 'RVA_TLS_INDEX')
    rec = lambda rel, name: (lambda: src.const(rel, name))
    rows = [
        # (id, binary, what breaks for the player, source, check, recorded value or None)
        ('headcull.objects', EXE, 'far objects pop in at the edge of view', 'HeadCull.cpp OBJ_SIG / OBJ_BODY',
         check_headcull(src, 'OBJ', 0x400), None),
        ('headcull.effects', EXE, 'effects culled by the aim, not the head', 'HeadCull.cpp FX_SIG / FX_BODY',
         check_headcull(src, 'FX', 0xA00), None),
        ('headcull.niagara', EXE, 'particles culled by the aim, not the head', 'HeadCull.cpp NIA_SIG / NIA_BODY',
         check_headcull(src, 'NIA', 0x200), None),
        ('tpbody.oodle', EXE, 'third-person body has no walk clips', 'features/tpbody/TpBodyClipLoad.cpp kDecompressSig',
         check_signature(src, 'features/tpbody/TpBodyClipLoad.cpp', 'kDecompressSig', 'kDecompressMask'), None),
        ('faultnames', EXE, 'crash reports show bare addresses', 'Plugin.cpp FNAME_TOSTRING_SIG',
         check_signature(src, 'Plugin.cpp', 'FNAME_TOSTRING_SIG', 'FNAME_TOSTRING_MASK'), None),
        ('persp.offset', EXE, 'on-foot / vehicle detection reads the wrong byte',
         'Rig.cpp PERSPECTIVE_OFFSET_EXPECTED (reflection first)',
         check_property('CurrentBlamCameraPerspective'), rec('Rig.cpp', 'PERSPECTIVE_OFFSET_EXPECTED')),
        ('ctlrot.offset', EXE, 'snap turn, aim and movement read the wrong rotation',
         'MotionAimControl.hpp CONTROL_ROTATION_OFFSET_EXPECTED (reflection first)',
         check_property('ControlRotation'), rec('MotionAimControl.hpp', 'CONTROL_ROTATION_OFFSET_EXPECTED')),
    ]
    for key, sig, hint, alt in [
            ('postevent', 'POST', 'ak_post_rva', None), ('setlisteners', 'LISTENERS', 'ak_setlisteners_rva', None),
            ('setswitch', 'SWITCH', 'ak_setswitch_rva', None), ('setrtpc', 'RTPC', 'ak_setrtpc_rva', None),
            ('setposition', 'POSITION', 'ak_setposition_rva', ('AKSIG_POSITION_GDK', 'AKMASK_POSITION_GDK')),
            ('register', 'REGISTER', 'ak_register_rva', None), ('unregister', 'UNREGISTER', 'ak_unregister_rva', None)]:
        rows.append(('ak.' + key, EXE, 'manual reload sounds doubled or wrong', '%s AKSIG_%s (hint %s)' % (ak, sig, hint),
                     check_signature(src, ak, 'AKSIG_' + sig, 'AKMASK_' + sig, alt), rec(cfg, hint)))
    rows += [
        ('sim.tls_index', SIM, '(the build fingerprint the Blam lanes compare)', 'PE TLS directory',
         check_tls, rec(hook, 'TLS_INDEX_RVA')),
        ('palette.build', SIM, 'Player IK arms fall back to the old arms', hook + ' kBuildSig',
         check_palette_build(src), rec(hook, 'FP_WEAPON_BUILD_RVA')),
        ('palette.player_bank', SIM, 'same', hook + ' resolve_chain',
         check_palette_tls_offset(src, 'bank'), rec(hook, 'TLS_PLAYER_BANK_OFF')),
        ('palette.capture_ctx', SIM, 'same', hook + ' resolve_chain',
         check_palette_tls_offset(src, 'context'), rec(hook, 'TLS_CAPTURE_CONTEXT_OFF')),
        ('palette.capture_ptr', SIM, 'same', hook + ' resolve_capture_ptr',
         check_palette_capture_ptr(src), rec(hook, 'SHARED_CAPTURE_PTR_RVA')),
        ('palette.struct_offsets', SIM, 'same', hook + ' check_builder_immediates',
         check_palette_immediates(src), None),
        ('slide.capture', SIM, 'palette-node slide rack does not render its pull',
         'core/WeaponObject.cpp OBJ_CAPTURE_WALK_SIG (also witnesses the object-table chain)',
         check_capture(src), rec('core/WeaponObject.cpp', 'RVA_OBJ_CAPTURE')),
        ('forcetube.create', SIM, 'ForceTube per-shot kicks off (off by default)',
         'features/forcetube/ForceTube.cpp FT_CREATE_PROLOGUE',
         check_signature(src, 'features/forcetube/ForceTube.cpp', 'FT_CREATE_PROLOGUE', None),
         rec('features/forcetube/ForceTube.cpp', 'FT_RVA_CREATE_PROJECTILE')),
        ('palettewpn.fpbuild', SIM, 'palette weapon lane (off by default) stays off', wpn + ' RVA_FP_BUILD',
         check_prologue_at(src, wpn, 'RVA_FP_BUILD', 'FP_BUILD_PROLOGUE', measured), None),
    ]
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('builds', nargs='+', metavar='label=folder')
    ap.add_argument('--src', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src'))
    args = ap.parse_args()
    src = Source(args.src)

    builds = []
    for spec in args.builds:
        label, _, folder = spec.partition('=')
        images = {}
        for name in (EXE, SIM):
            path = os.path.join(folder, name)
            if os.path.isfile(path):
                try:
                    images[name] = Image(path)
                except (OSError, ValueError) as e:
                    print('  %s: %s unreadable (%s)' % (label, name, e))
        builds.append((label, images))
        print('%-10s %s' % (label, '  '.join('%s stamp=0x%08X image=0x%X' % (n, i.stamp, i.size_of_image)
                                              for n, i in images.items()) or 'no binaries found in ' + folder))
    print()

    width = max(26, max(len(b[0]) for b in builds) + 2)
    print('%-24s' % 'check' + ''.join('%-*s' % (width, label) for label, _ in builds) + 'recorded')
    failures = []
    for rid, binary, effect, where, check, recorded in build_rows(src):
        try:
            want = recorded() if recorded else None
        except KeyError as e:
            want = None
            failures.append((rid, 'source', str(e)))
        line = '%-24s' % rid
        for label, images in builds:
            img = images.get(binary)
            if img is None:
                line += '%-*s' % (width, '-')
                continue
            try:
                text, ok, value = check(img)
            except KeyError as e:
                text, ok, value = 'SOURCE: %s' % e, False, None
            if ok and want is not None and value is not None:
                if value == want:
                    text += ' = recorded'
            if not ok:
                failures.append((rid, label, '%s -- player effect: %s -- source: %s' % (text, effect, where)))
            line += '%-*s' % (width, text[:width - 1])
        print(line + ('0x%X' % want if want is not None else ''))

    print()
    if not failures:
        print('PASS: every resolver finds its target on every build given.')
        return 0
    print('NEEDS ATTENTION (%d):' % len(failures))
    for rid, label, text in failures:
        print('  %-22s %-10s %s' % (rid, label, text))
    return 1


if __name__ == '__main__':
    sys.exit(main())
