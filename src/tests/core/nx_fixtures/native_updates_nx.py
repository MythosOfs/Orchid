import hashlib, struct, sys
from pathlib import Path

def pack(fmt, *v): return struct.pack('<' + fmt, *v)
def put(dst, off, fmt, *v): struct.pack_into('<' + fmt, dst, off, *v)
def sha(d): return hashlib.sha256(d).digest()
def crc(data):
    value = 0xffffffff
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0x82f63b78 if value & 1 else 0)
    return value ^ 0xffffffff
def pad(d): d.extend(bytes(-len(d) % 16))

title = 0x0400abcd00060000
absent = 0xffffffff
nso = bytearray(0x10c)
nso[0:4] = b'NSO0'
for segment in range(3):
    put(nso, 0x10 + 0x10 * segment, 'III', 0x100 + 4 * segment, 0x1000 * segment, 4)
put(nso, 0x100, 'I', 0x14000000)

def npdm(stack, program=title):
    n = bytearray(0x580)
    for off, fmt, vals in [
        (0, '4s', (b'META',)), (0xc, 'BBB', (7, 0, 44)), (0x1c, 'I', (stack,)),
        (0x70, 'IIII', (0x500, 0x40, 0x100, 0x340)), (0x400, '4s', (b'ACID',)),
        (0x420, 'II', (0x340, 0x2c)), (0x500, '4s', (b'ACI0',)), (0x510, 'Q', (program,)),
        (0x520, 'II', (0x40, 0x1c)), (0x530, 'I', (0x60,)), (0x53c, 'I', (8,)),
        (0x560, 'II', (0x30043f7, (64 << 16) | 0x7fff))]:
        put(n, off, fmt, *vals)
    return bytes(n)

update_id = title + 0x800
def meta(version):
    cnmt = bytearray(0x30)
    put(cnmt, 0, 'QIBBH', update_id, version, 0x81, 0, 16)
    name = b'update.cnmt\0'
    pfs = pack('4sIIIQQII', b'PFS0', 1, len(name), 0, 0, len(cnmt), 0, 0) + name + cnmt
    m = bytearray(0x1e00)
    put(m, 0x200, '4sBB', b'DNCA', 0, 1)
    put(m, 0x210, 'QII', update_id, 0, 0x000c0000)
    put(m, 0x240, 'II', 6, len(m) // 0x200)
    put(m, 0x400, 'HBBB', 2, 1, 2, 1)
    put(m, 0x428, 'IIQQQQ', 0x1000, 2, 0, 0x20, 0x1000, len(pfs))
    m[0x1c00:0x1c00 + len(pfs)] = pfs
    return bytes(m)

programs = [title]
snapshots = [
    (0, 0, 0, [(b'data.bin', b'base data')]),
    (0, 1, 65536, [(b'main', bytes(nso)), (b'main.npdm', npdm(0x5000)), (b'update.cnmt.nca', meta(65536))]),
    (0, 1, 131072, [(b'main', bytes(nso)), (b'main.npdm', npdm(0x6000)), (b'update.cnmt.nca', meta(131072))]),
]
def nca(program, content_type, entries):
    names = b''.join(name + b'\0' for name, _ in entries)
    pfs = pack('4sIII', b'PFS0', len(entries), len(names), 0)
    offset = 0
    for name, data in entries:
        pfs += pack('QQII', offset, len(data), names.index(name + b'\0'), 0)
        offset += len(data)
    pfs += names + b''.join(data for _, data in entries)
    m = bytearray(0x1c00) + pfs
    m.extend(bytes(-len(m) % 0x200))
    put(m, 0x200, '4sBB', b'DNCA', 0, content_type)
    put(m, 0x210, 'QII', program, 0, 0x000c0000)
    put(m, 0x240, 'II', 6, len(m) // 0x200)
    put(m, 0x400, 'HBBB', 2, 1, 2, 1)
    put(m, 0x428, 'IIQQQQ', 0x1000, 2, 0, 0x20, 0x1000, len(pfs))
    return bytes(m)

def native(program, n, stack):
    content = bytes([0x31 + n]) * 16
    cnmt = bytearray(0x68)
    put(cnmt, 0, 'QIBBHH', program, 0, 0x80, 0, 0x10, 1)
    cnmt[0x50:0x60] = content
    put(cnmt, 0x66, 'B', 1)
    code = nca(program, 0, [(b'main', bytes(nso)), (b'main.npdm', npdm(stack, program))])
    return [(content.hex().encode() + b'.nca', code),
            (b'meta%d.cnmt.nca' % n, nca(program, 1, [(b'Application.cnmt', bytes(cnmt))]))]

shape = ' '.join(sys.argv[2:])
title, second = {
    'two-programs': (title, title + 1),
    'mixed-tree': (0x0100abcd000a0000, 0x0400abcd000a0001),
    'native-programs': (0x0400abcd000b0000, 0x0400abcd000b0001),
    'native-programs mixed': (0x0100abcd000c0000, 0x0400abcd000c0001),
    'single-native': (0x0400abcd000d0000, 0x0400abcd000d0001),
    'single-native mixed': (0x0100abcd000e0000, 0x0400abcd000e0001),
}.get(shape, (title, title + 1))
shape = shape.removesuffix(' mixed')
if shape in ('two-programs', 'mixed-tree'):
    programs = [title, second]
    snapshots = [
        (0, 0, 0, [(b'main', bytes(nso)), (b'main.npdm', npdm(0x5000, title))]),
        (1, 3, 65536, [(b'exefs/main', bytes(nso)), (b'exefs/main.npdm', npdm(0x6000, second))]),
    ]
elif shape == 'native-programs':
    programs = [title, second]
    snapshots = [(0, 0, 0, native(title, 0, 0x5000)), (1, 0, 0, native(second, 1, 0x6000))]
elif shape == 'single-native':
    programs = [title]
    snapshots = [(0, 0, 0, native(title, 0, 0x5000) + native(second, 1, 0x6000))]
apps = [(title, 2, len(programs))]
if shape == 'two-platforms':
    programs = [0x0100abcd00100000, 0x0400abcd00100000, 0x0400abcd00100001]
    apps = [(programs[0], 1, 1), (programs[1], 2, 2)]
    snapshots = [
        (0, 0, 0, [(b'main', bytes(nso)), (b'main.npdm', npdm(0x5000, programs[0]))]),
        (1, 0, 0, [(b'main', bytes(nso)), (b'main.npdm', npdm(0x6000, programs[1]))]),
        (2, 3, 65536, [(b'exefs/main', bytes(nso)), (b'exefs/main.npdm', npdm(0x7000, programs[2]))]),
    ]
owner_of = [a for a, (_, _, count) in enumerate(apps) for _ in range(count)]
D = len(snapshots)
files = [f for _, _, _, fs in snapshots for f in fs]
F = len(files)

updates = [i for i, (_, kind, _, _) in enumerate(snapshots) if kind == 1]
P = len(programs)
program_offset = 128 + 80 * len(apps)
snapshot_offset = program_offset + 64 * P
deps_offset = snapshot_offset + D * 120
catalog = bytearray(deps_offset + 56 * len(updates))
put(catalog, 0, '4sHHQ7I', b'NXCT', 1, 128, len(catalog), 0, len(apps), P, D, 0, len(updates), 0)
put(catalog, 48, '3Q', 128, program_offset, snapshot_offset)
put(catalog, 80, 'Q', deps_offset if updates else 0)
put(catalog, 96, 'Q', len(catalog))
for a, (app_id, platform, count) in enumerate(apps):
    first = owner_of.index(a)
    owned = [i for i, s in enumerate(snapshots) if owner_of[s[0]] == a]
    put(catalog, 128 + 80 * a, 'QBBH15I', app_id, platform, 1, 0, first, count, owned[0], len(owned),
        absent, 0, absent, 0, absent, 0, 0, absent, 0, 0, absent)
for p, program in enumerate(programs):
    owned = [i for i, s in enumerate(snapshots) if s[0] == p]
    put(catalog, program_offset + 64 * p, 'QIBB', program, owner_of[p], 0, 0)
    put(catalog, program_offset + 32 + 64 * p, 'III', owned[0] if owned else absent, len(owned), absent)
identities = []
for i, (program, kind, version, fs) in enumerate(snapshots):
    app_id, platform, _ = apps[owner_of[program]]
    payload = b'NX-SNAPSHOT-ID\0' + pack('HBQQBI', 3, platform, app_id, programs[program], kind, version)
    folders = sorted({name.split(b'/')[0] for name, _ in fs if b'/' in name})
    payload += bytes(16) + pack('IBI', len(fs) + len(folders) + 1, 1, 0)
    for name, data in sorted([(f, None) for f in folders] + fs):
        payload += pack('BI', 1 if data is None else 2, len(name)) + name
        if data is not None:
            payload += pack('Q', len(data)) + sha(data)
    row = snapshot_offset + 120 * i
    put(catalog, row, 'IBBHIIQII', program, kind, 0, 0, version, i, sum(len(d) for _, d in fs), absent, 0)
    if kind == 1:
        put(catalog, row + 48, 'II', updates.index(i), 1)
    identities.append(sha(payload))
    catalog[row + 56:row + 88] = identities[-1]
for n in range(len(updates)):
    put(catalog, deps_offset + 56 * n, 'I', 1)
    catalog[deps_offset + 56 * n + 20:deps_offset + 56 * n + 52] = identities[0]

directories = [[] for _ in snapshots]
first_file = 0
for i, (_, _, _, fs) in enumerate(snapshots):
    folders = {}
    for n, (name, _) in enumerate(fs, first_file):
        folder, _, leaf = name.rpartition(b'/')
        if folder and folder not in folders:
            folders[folder] = len(directories)
            directories[i].append((folder, 1, len(directories)))
            directories.append([])
        directories[folders[folder] if folder else i].append((leaf, 2, n))
    first_file += len(fs)
entries = [entry for directory in directories for entry in sorted(directory)]
N = len(directories)
E = len(entries)
off_files = 96 + 16 * N
off_entries = off_files + 64 * F
off_order = off_entries + 24 * E
manifest = bytearray(off_order + 4 * F)
manifest.extend(bytes((-len(manifest)) % 8))
paths = len(manifest)
pool = b''.join(name for name, _, _ in entries)
manifest.extend(pool)
put(manifest, 0, '4sHHQ4I6Q', b'NXMF', 1, 96, len(manifest), N, F, E, F,
    96, off_files, off_entries, off_order, paths, len(pool))
first = 0
for i, directory in enumerate(directories):
    put(manifest, 96 + 16 * i, 'II', first, len(directory))
    first += len(directory)
for i, (name, kind, target) in enumerate(entries):
    put(manifest, off_entries + 24 * i, 'QIIB', paths, len(name), target, kind)
    paths += len(name)
archive = bytearray(8192)
index = bytearray()
integrity = bytearray()
for i, (name, data) in enumerate(files):
    put(manifest, off_files + 64 * i, 'QIIB', len(data), i, 1, 16)
    manifest[off_files + 64 * i + 20:off_files + 64 * i + 52] = sha(data)
    put(manifest, off_order + 4 * i, 'I', i)
    pad(archive)
    index.extend(pack('QIIB3xI', len(archive), len(data), len(data), 0, i))
    archive.extend(data)
    integrity.extend(pack('I', crc(data)))

data_size = len(archive) - 8192
offsets = []
for section in (catalog, manifest, index, integrity):
    pad(archive)
    offsets.append(len(archive))
    archive.extend(section)
put(archive, 0, '4sHHIHH13Q', b'NXAR', 0, 2, 256, 1, 0, len(archive),
    offsets[0], len(catalog), 0, 0, 8192, data_size, offsets[1], len(manifest),
    offsets[2], len(files), offsets[3], len(integrity))
archive[120:216] = sha(catalog) + sha(manifest) + sha(index + integrity)
put(archive, 224, 'I', 16384)
put(archive, 252, 'I', crc(archive[:252]))
Path(sys.argv[1]).write_bytes(archive)
