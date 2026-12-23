"""Compare independent render_compare builds at identical MIDI timestamps."""
from array import array
from math import log10
from pathlib import Path
import sys
import wave

PATCHES = ('Piano', 'Violin', 'Strings', 'Flute', 'Ocarina', 'Saw', 'SynthDrum',
           'NylonGt', 'Trumpet', 'Organ')
RATE = 64000


def read(path):
    data = array('f')
    with path.open('rb') as stream:
        data.fromfile(stream, RATE * 2 * len(PATCHES))
        if stream.read(1):
            raise ValueError(f'Unexpected length: {path}')
    return [data[i:i+2*RATE] for i in range(0, len(data), 2*RATE)]


def metrics(segment):
    # Fixed 600 ms gate from note-on, including onset latency. Do not normalize.
    gate = segment[6400:83200]
    power = sum(x*x for x in gate)
    if power <= 0:
        raise ValueError('Silent patch')
    peak = max(map(abs, gate))
    start = next(i for i, x in enumerate(gate) if abs(x) >= 0.01*peak)
    # First difference energy relative to signal energy is a brightness proxy.
    diff = sum((x-y)**2 for x, y in zip(gate[2:], gate))
    return (10*log10(power/len(gate)), (start//2)/64, 10*log10(diff/power))


def compare(reference, candidate):
    rows = []
    for name, ref, test in zip(PATCHES, reference, candidate):
        a, b = metrics(ref), metrics(test)
        rows.append(tuple(y-x for x, y in zip(a, b)))
        print(f'{name:11} {a[0]:7.2f} {b[0]:7.2f} ' +
              ' '.join(f'{v:+7.2f}' for v in rows[-1]))
    print('Mean absolute differences (dB, ms, dB):',
          *(f'{sum(map(abs, col))/len(rows):.2f}' for col in zip(*rows)))


def audition(reference, candidate, destination):
    # Common gain for every patch and both engines. No per-engine normalization.
    peak = max(max(map(abs, x)) for x in reference + candidate)
    gain = 0.9 * 32767 / peak
    with destination.open('xb') as output, wave.open(output, 'wb') as wav:
        wav.setparams((2, 2, RATE, 0, 'NONE', 'NONE'))
        for pair in zip(reference, candidate):
            for samples in pair:
                pcm = array('h', (round(gain*x*min(1, (RATE-i//2)/640))
                                  for i, x in enumerate(samples)))
                if sys.byteorder == 'big':
                    pcm.byteswap()
                wav.writeframes(pcm.tobytes())


if __name__ == '__main__':
    root = Path(sys.argv[1])
    for key in (48, 60, 72):
        reference = read(root / f'ref{key}.raw')
        candidate = read(root / f'native{key}.raw')
        print(f'Key {key}      Ref dB  New dB  Diff dB Onset ms Brightness dB')
        compare(reference, candidate)
        if key == 60:
            audition(reference, candidate, root / 'SC55-AB.wav')
