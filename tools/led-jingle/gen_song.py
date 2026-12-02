# Generates the note tables for ledjingle.s: Jingle Bells chorus
# (J. L. Pierpont, 1857 -- public domain), in C major.
# Each event: OPM key code byte, length in eighth notes. 0 ends a track.
N = dict(C2=36,D2=38,E2=40,F2=41,G2=43,A2=45,B2=47,C3=48,D3=50,E3=52,
         C5=72,D5=74,E5=76,F5=77,G5=79)
A = [('E5',2),('E5',2),('E5',4), ('E5',2),('E5',2),('E5',4),
     ('E5',2),('G5',2),('C5',3),('D5',1), ('E5',8)]
mel = (A + [('F5',2),('F5',2),('F5',3),('F5',1), ('F5',2),('E5',2),('E5',2),('E5',1),('E5',1),
            ('E5',2),('D5',2),('D5',2),('E5',2), ('D5',4),('G5',4)]
         + A + [('F5',2),('F5',2),('F5',3),('F5',1), ('F5',2),('E5',2),('E5',2),('E5',1),('E5',1),
            ('G5',2),('G5',2),('F5',2),('D5',2), ('C5',8)])
CG = [('C3',4),('G2',4)]
bas = (CG*4 + [('F2',4),('C3',4)] + CG + [('D3',4),('A2',4)] + [('G2',4),('D3',4)]
       + CG*4 + [('F2',4),('C3',4)] + CG + [('G2',4),('B2',4)] + [('C3',8)])
assert sum(d for _,d in mel) == sum(d for _,d in bas) == 128, (sum(d for _,d in mel), sum(d for _,d in bas))

CODES = [0,1,2,4,5,6,8,9,10,12,13,14]   # C# D D# E F F# G G# A A# B C
def kc(name):
    m = N[name] - 2      # the X68000 OPM runs at 4MHz: ~192 cents sharp of the 3.58MHz table
    k = m - 61           # C#4 starts OPM octave 4
    return ((4 + k // 12) << 4) | CODES[k % 12]

def table(label, track):
    out = [f'{label}:']
    for i in range(0, len(track), 8):
        out.append('        .byte   ' + ', '.join(f'0x{kc(n):02x},{d}' for n, d in track[i:i+8]))
    out.append('        .byte   0')
    return '\n'.join(out)

print(table('melody', mel))
print(table('bass', bas))
