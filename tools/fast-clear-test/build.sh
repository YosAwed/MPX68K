#!/bin/sh
# Use GNU binutils for Motorola 68000. Example: PREFIX=m68k-elf- ./build.sh
set -eu
cd "$(dirname "$0")"
prefix=${PREFIX:-m68k-linux-gnu-}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mpx68k-fc.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT TERM

"${prefix}as" -m68000 --fatal-warnings -o "$tmp/boot.o" fastclear.s
"${prefix}ld" -Ttext=0 -e entry -o "$tmp/boot.elf" "$tmp/boot.o"
"${prefix}objcopy" -O binary "$tmp/boot.elf" "$tmp/boot.bin"
size=$(wc -c < "$tmp/boot.bin")
if [ "$size" -lt 16 ] || [ "$size" -gt 1024 ]; then
    echo "Invalid IPL sector size ($size bytes)" >&2
    exit 1
fi
# 77 cylinders x 2 heads x 8 sectors of 1 KiB. The IPL loads sector 1.
dd if=/dev/zero of="$tmp/FASTCLR.XDF" bs=1024 count=1232 2>/dev/null
dd if="$tmp/boot.bin" of="$tmp/FASTCLR.XDF" conv=notrunc 2>/dev/null
test "$(wc -c < "$tmp/FASTCLR.XDF")" -eq 1261568
mv -f "$tmp/FASTCLR.XDF" FASTCLR.XDF
echo "FASTCLR.XDF (1261568 bytes, $size bytes in use)"
