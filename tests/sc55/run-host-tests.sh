#!/bin/sh
# macOS-only ROM validation checks. No Roland ROMs needed; pass folders of SC-55,
# SC-155 or SC-55mkII dumps to load those and check the audio lifecycle too.
set -eu
cd "$(dirname "$0")/../.."
sc55_test_dir=$(mktemp -d /tmp/mpx68k-sc55-host.XXXXXX)
trap 'rm -rf "$sc55_test_dir"' EXIT
arch=$(uname -m)
for source in "X68000 Shared/SC55Native/"*.cpp; do
    name=$(basename "$source" .cpp)
    xcrun clang++ -std=c++14 -O2 -mmacosx-version-min=12.0 -c "$source" -o "$sc55_test_dir/$name.o"
done
xcrun swiftc -target "${arch}-apple-macosx12.0" -module-cache-path "$sc55_test_dir/modules" \
    -import-objc-header "X68000 Shared/SC55/SC55Bridge.h" \
    "X68000 Shared/SC55/SC55Synthesizer.swift" tests/sc55/test_host.swift \
    "$sc55_test_dir/"*.o -lc++ -o "$sc55_test_dir/test-host"
"$sc55_test_dir/test-host"
[ $# -eq 0 ] || "$sc55_test_dir/test-host" "$@"
