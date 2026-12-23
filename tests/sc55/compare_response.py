"""Additional dry and isolated-return measurements for make compare."""
from array import array
from math import cos, sin, pi, log10, sqrt
from pathlib import Path
import sys
import wave
from compare_audio import PATCHES, RATE, metrics, read

# Hann-windowed 16 ms frames at 64 kHz. Exclude images above the
# 32 kHz source's Nyquist frequency from the brightness comparison.
N = 1024
ROOTS = [complex(cos(2*pi*i/N), sin(2*pi*i/N)) for i in range(N)]
REVERSE = [int(f'{i:010b}'[::-1], 2) for i in range(N)]


def energy(data):
    return sum(x*x for x in data)


def db(power):
    return 10*log10(max(1e-16, power))


def bands(samples, start):
    spectrum = [samples[start+i] * (1-ROOTS[i].real) for i in REVERSE]
    half = 1
    while half < N:
        step = N // (half*2)
        for k in range(0, N, half*2):
            for j in range(half):
                x = spectrum[k+j]
                y = spectrum[k+j+half] * ROOTS[j*step]
                spectrum[k+j] = x+y
                spectrum[k+j+half] = x-y
        half *= 2
    def power(lo, hi):
        return sum(abs(v)**2 for v in spectrum[lo:hi])
    return power(1, 64), power(64, 192)


def dry_metrics(data):
    _, onset, _ = metrics(data)
    # Dry fixture is centre panned. Use the left channel from measured onset.
    mono = data[6400::2]
    start = round(onset*64)
    windows = [bands(mono, start + N*i) for i in range(36)]
    low, high = (sum(values) for values in zip(*windows))
    # Time to fall 20 dB from the last 100 ms before key-up, in 10 ms bins.
    block = RATE//100
    powers = [energy(mono[i:i+block]) for i in range(0, len(mono), block)]
    baseline = sum(powers[50:60])/10
    release = next((10*i for i, p in enumerate(powers[60:]) if p <= baseline*0.01), 350)
    return onset, db(high/low), release


def dry_report(ref, test):
    rows = []
    for name, a, b in zip(PATCHES, ref, test):
        x, y = dry_metrics(a), dry_metrics(b)
        rows.append([abs(i-j) for i, j in zip(x, y)])
        print(f'{name:10} onset {x[0]:5.2f}/{y[0]:5.2f} ms  4-12k {x[1]:6.2f}/{y[1]:6.2f} dB  release {x[2]:3}/{y[2]:3} ms')
    print('Mean absolute onset, band and release errors:',
          *(f'{sum(col)/len(col):.2f}' for col in zip(*rows)))


def wet_metrics(dry, wet):
    delta = [w-d for w, d in zip(wet, dry)]
    left, right = delta[::2], delta[1::2]
    corr = sum(x*y for x, y in zip(left, right)) / sqrt(energy(left)*energy(right))
    def arrival(data):
        threshold = max(map(abs, data)) * 0.01
        return next(i//2 for i, x in enumerate(data) if abs(x) >= threshold)
    return ((arrival(delta) - arrival(dry))/64, db(energy(delta)/energy(dry)), corr)


def effects(root, engine):
    takes = {}
    for mode in ('dry', 'hall', 'chorus'):
        data = array('f', (root / f'{engine}-{mode}.raw').read_bytes())
        if len(data) != RATE*8:
            raise ValueError('Expected two stereo takes of two seconds each')
        takes[mode] = data[:RATE*4], data[RATE*4:]
        if mode != 'dry':
            for name, dry, wet in zip(('Piano', 'Strings'), takes['dry'], takes[mode]):
                delay, gain, corr = wet_metrics(dry, wet)
                print(f'{engine} {name} {mode}: delay {delay:.2f} ms, wet/dry {gain:.2f} dB, L/R correlation {corr:.2f}')
    return takes


if __name__ == '__main__':
    root = Path(sys.argv[1])
    for key in (48, 60, 72):
        print('Key', key, 'reference/native')
        dry_report(read(root / f'ref{key}.raw'), read(root / f'native{key}.raw'))
    ref, test = effects(root, 'ref'), effects(root, 'native')
    pairs = [take for mode in ('dry', 'hall', 'chorus') for pair in zip(ref[mode], test[mode]) for take in pair]
    scale = 0.9 * 32767 / max(max(map(abs, take)) for take in pairs)
    with (root / 'SC55-Effects-AB.wav').open('xb') as out, wave.open(out, 'wb') as wav:
        wav.setparams((2, 2, RATE, 0, 'NONE', 'NONE'))
        for take in pairs:
            pcm = array('h', (round(x*scale) for x in take))
            if sys.byteorder == 'big':
                pcm.byteswap()
            wav.writeframes(pcm.tobytes())
