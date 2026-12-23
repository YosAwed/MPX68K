"""Compare the directly selectable mk1 GS banks and drum assignments."""
from pathlib import Path
import csv
import struct
import subprocess
import sys


def catalog(rom):
    path = rom / 'sc55_rom2.bin'
    if path.stat().st_size not in (0x40000, 0x80000):
        raise ValueError('Unexpected control ROM size')
    data = path.read_bytes()
    if len(data) == 0x80000 and data[:0x40000] != data[0x40000:]:
        raise ValueError('Mismatched ROM halves')

    def name(index):
        if not 0 <= index < 448:
            raise ValueError('Invalid instrument reference')
        pos = (1 + index // 224)*65536 + index % 224*216
        return data[pos:pos+12].decode('ascii', 'replace').strip()

    for slot, index in enumerate(struct.unpack_from('>16384H', data, 0x30000)):
        if index == 65535:
            continue
        for key in (48, 60, 72):
            yield (0, slot // 128, slot % 128, key, 100), name(index)
    for kit, number in enumerate(data[0x38000:0x38080]):
        if number == 255:
            continue
        if number >= 14:
            raise ValueError('Invalid kit reference')
        pos = 0x38080 + 1164*number
        for key, index in enumerate(struct.unpack_from('>128H', data, pos)):
            if data[pos+1024+key] & 16 and index != 65535:
                yield (9, 0, kit, key, 100), name(index)


def render(binary, rom, output, rows):
    manifest = ''.join(' '.join(map(str, event)) + '\n' for event, _ in rows)
    subprocess.run([binary, rom, output, 'catalog'], input=manifest.encode(),
                   check=True, stdout=subprocess.DEVNULL)
    if output.stat().st_size != len(rows)*512000:
        raise ValueError('Incomplete render')


def measure(analyzer, audio, count):
    lines = subprocess.check_output([analyzer, audio], text=True).splitlines()
    if len(lines) != count:
        raise ValueError('Unexpected take count')
    return [None if line == 'silent' else tuple(map(float, line.split())) for line in lines]


def report(root, rows, reference, candidate):
    groups = {}
    with (root / 'notes.csv').open('w', newline='') as out:
        writer = csv.writer(out)
        writer.writerow(['channel0', 'bank', 'program0', 'note', 'velocity', 'name',
                         'reference_db', 'native_db', 'delta_db', 'attack_delta_db'])
        for (event, name), ref, test in zip(rows, reference, candidate):
            channel, bank, program, key, velocity = event
            group = (bank, program, key if channel == 9 else '', name)
            errors = groups.setdefault(group, [])
            if ref is None or test is None:
                errors.append(None)
                writer.writerow([*event, name, ref[0] if ref else 'silent',
                                 test[0] if test else 'silent', '', ''])
            else:
                delta = test[0] - ref[0]
                errors.append(abs(delta))
                writer.writerow([*event, name, ref[0], test[0], round(delta, 6),
                                 round(test[1] - ref[1], 6)])
    ranking = []
    for group, errors in groups.items():
        valid = [e for e in errors if e is not None]
        missing = len(errors) - len(valid)
        mean = round(sum(valid)/len(valid), 6) if valid else None
        ranking.append([*group, missing, mean, round(max(valid), 6) if valid else None])
    ranking.sort(key=lambda r: (r[4], r[5] or 0), reverse=True)
    with (root / 'ranking.csv').open('w', newline='') as out:
        writer = csv.writer(out)
        writer.writerow(['bank', 'program0', 'drum_key', 'name', 'silent', 'mae_db', 'max_db'])
        writer.writerows(ranking)
    print(len(rows), 'takes,', len(ranking), 'entries,', sum(r[4] for r in ranking), 'silent takes')
    for row in ranking[:12]:
        print(*row)


if __name__ == '__main__':
    rom, root = map(Path, sys.argv[1:])
    cases = list(catalog(rom))
    results = []
    for engine in ('ref', 'native'):
        raw = root / (engine + '.raw')
        render(root / engine, rom, raw, cases)
        results.append(measure(root / 'bands', raw, len(cases)))
    report(root, cases, *results)
