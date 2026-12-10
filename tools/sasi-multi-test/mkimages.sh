#!/bin/sh -e
# Makes blank 10 MB SASI images whose record 0 starts with "SASI-HDn".
# Usage: ./mkimages.sh <out dir> <n>...   e.g. ./mkimages.sh /tmp/sasi 0 1 2 5 15
out=$1; shift
mkdir -p "$out"
for n in "$@"; do
    f="$out/sasi-hd$n.hdf"
    dd if=/dev/zero of="$f" bs=1024 count=10197 status=none
    printf 'SASI-HD%d' "$n" | dd of="$f" conv=notrunc status=none
    echo "$f"
done
