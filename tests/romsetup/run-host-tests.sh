#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
dir=$(mktemp -d "${TMPDIR:-/tmp}/mpx68k-rom.XXXXXX")
trap 'rm -rf "$dir"' EXIT
# Compile the actual app sources in an isolated XCTest target without Xcode project changes.
cat > "$dir/Package.swift" <<'SWIFT'
// swift-tools-version: 5.9
import PackageDescription
let package = Package(name: "ROMSetup", platforms: [.macOS(.v12)],
                      targets: [.testTarget(name: "ROMSetupTests", path: "Tests")])
SWIFT
mkdir "$dir/Tests"
cp "X68000 Shared/LZHArchive.swift" "X68000 Shared/ROMStorage.swift" \
    "X68000 Shared/SharpIPLROMDownload.swift" tests/romsetup/*Tests.swift "$dir/Tests/"
swift test --package-path "$dir"
