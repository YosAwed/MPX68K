#!/bin/sh
# Host checks for the XEIJROM.DAT parser/validator (macOS, no ROM files needed).
# Set XEIJROM=/path/to/XEIJROM.DAT to also check a real dump.
set -eu
cd "$(dirname "$0")/../.."
dir=$(mktemp -d /tmp/mpx68k-xeijrom.XXXXXX)
trap 'rm -rf "$dir"' EXIT
xcrun swiftc -module-cache-path "$dir/modules" \
    "X68000 Shared/XEIJROMImage.swift" tests/xeijrom/test_xeijrom.swift \
    -o "$dir/test-xeijrom"
"$dir/test-xeijrom"
