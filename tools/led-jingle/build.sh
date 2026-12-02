#!/bin/sh -e
# Cross-assemble ledjingle.s and pack it into a bootable XDF image.
# Needs GNU binutils for m68k, e.g. on Debian/Ubuntu:
#   apt-get install binutils-m68k-linux-gnu
# Override the tool prefix with PREFIX=... for other toolchains.
# After editing the song in gen_song.py, paste its output into ledjingle.s.
cd "$(dirname "$0")"
PREFIX=${PREFIX:-m68k-linux-gnu-}

"${PREFIX}as" -m68000 -o ledjingle.o ledjingle.s
"${PREFIX}ld" -e 0 -Ttext=0 -o ledjingle.elf ledjingle.o
"${PREFIX}objcopy" -O binary ledjingle.elf ledjingle.bin

size=$(wc -c < ledjingle.bin)
if [ "$size" -gt 1024 ]; then
    echo "error: boot code is $size bytes; the ROM IPL only loads 1024" >&2
    exit 1
fi

# XDF = raw 2HD dump: 77 cylinders x 2 heads x 8 sectors x 1024 bytes
rm -f ledjingle.xdf
dd if=/dev/zero of=ledjingle.xdf bs=1024 count=1232 status=none
dd if=ledjingle.bin of=ledjingle.xdf conv=notrunc status=none
echo "ledjingle.xdf ready ($size bytes of boot code)"
