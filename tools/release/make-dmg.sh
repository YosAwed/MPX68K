#!/bin/sh -e
# Builds a universal Release MPX68K.app and packs it into a drag-to-install
# disk image: the app and an Applications alias over a background that says
# where to drag it. Also writes X68000.app.zip and SHA256SUMS.txt.
#
#   tools/release/make-dmg.sh [output-dir]
#
# Environment overrides:
#   SIGN_IDENTITY   Codesigning identity. Defaults to the first installed
#                   "Developer ID Application" certificate if present;
#                   otherwise falls back to the project's Apple Development
#                   signing (with get-task-allow and no notarization).
#   NOTARY_PROFILE  Keychain profile name created via
#                   `xcrun notarytool store-credentials` to notarize and
#                   staple both the .app (inside the DMG/ZIP) and the .dmg.
#
# Needs Xcode and python3; dmgbuild is installed into a local venv on first use.
cd "$(dirname "$0")"
HERE=$(pwd)
ROOT=$(cd ../.. && pwd)
OUT=${1:-"$ROOT/build/release"}
WORK="$OUT/work"
mkdir -p "$OUT" "$WORK"

VENV="$HERE/.venv"
if [ ! -x "$VENV/bin/dmgbuild" ]; then
    python3 -m venv "$VENV"
    "$VENV/bin/pip" install -q dmgbuild
fi

if [ -z "${SIGN_IDENTITY:-}" ]; then
    SIGN_IDENTITY=$(security find-identity -v -p codesigning 2>/dev/null \
        | sed -n 's/.*"Developer ID Application: \([^"]*\)".*/Developer ID Application: \1/p' \
        | head -1 || true)
fi

BUILD_SIGN_ARGS=""
USE_DEVELOPER_ID=0
case "${SIGN_IDENTITY:-}" in
    "Developer ID Application:"*)
        USE_DEVELOPER_ID=1
        echo "==> Signing with: $SIGN_IDENTITY (Hardened Runtime, no get-task-allow)"
        ;;
    "")
        echo "warning: No Developer ID Application certificate found; falling back to Apple Development signing (get-task-allow will remain enabled and output cannot be notarized)." >&2
        ;;
    *)
        echo "==> Signing with custom identity: $SIGN_IDENTITY"
        ;;
esac

echo "==> Building Release (arm64 + x86_64)"
if [ "$USE_DEVELOPER_ID" -eq 1 ]; then
    xcodebuild -project "$ROOT/X68000.xcodeproj" -scheme "X68000 macOS" \
        -configuration Release -derivedDataPath "$WORK/DerivedData" \
        ARCHS="arm64 x86_64" ONLY_ACTIVE_ARCH=NO \
        CODE_SIGN_STYLE=Manual \
        CODE_SIGN_IDENTITY="$SIGN_IDENTITY" \
        CODE_SIGN_INJECT_BASE_ENTITLEMENTS=NO \
        OTHER_CODE_SIGN_FLAGS="--timestamp --options=runtime" \
        build -quiet
elif [ -n "${SIGN_IDENTITY:-}" ]; then
    xcodebuild -project "$ROOT/X68000.xcodeproj" -scheme "X68000 macOS" \
        -configuration Release -derivedDataPath "$WORK/DerivedData" \
        ARCHS="arm64 x86_64" ONLY_ACTIVE_ARCH=NO \
        CODE_SIGN_STYLE=Manual \
        CODE_SIGN_IDENTITY="$SIGN_IDENTITY" \
        build -quiet
else
    xcodebuild -project "$ROOT/X68000.xcodeproj" -scheme "X68000 macOS" \
        -configuration Release -derivedDataPath "$WORK/DerivedData" \
        ARCHS="arm64 x86_64" ONLY_ACTIVE_ARCH=NO build -quiet
fi
APP="$WORK/DerivedData/Build/Products/Release/MPX68K.app"
[ -d "$APP" ] || { echo "error: $APP not found" >&2; exit 1; }

VERSION=$(/usr/libexec/PlistBuddy -c "Print :CFBundleShortVersionString" "$APP/Contents/Info.plist")
BUILD=$(/usr/libexec/PlistBuddy -c "Print :CFBundleVersion" "$APP/Contents/Info.plist")
echo "==> MPX68K $VERSION (build $BUILD): $(lipo -archs "$APP/Contents/MacOS/MPX68K")"
codesign --verify --deep --strict "$APP"

if [ "$USE_DEVELOPER_ID" -eq 1 ]; then
    if codesign -d --entitlements - --xml "$APP" 2>/dev/null | grep -q "com.apple.security.get-task-allow"; then
        echo "error: Developer ID build unexpectedly contains com.apple.security.get-task-allow" >&2
        exit 1
    fi
fi

# The plain ZIP the earlier releases shipped, for those who prefer it.
ZIP="$OUT/X68000.app.zip"
rm -f "$ZIP"
ditto -c -k --sequesterRsrc --keepParent "$APP" "$ZIP"

if [ -n "${NOTARY_PROFILE:-}" ]; then
    if [ "$USE_DEVELOPER_ID" -ne 1 ]; then
        echo "error: NOTARY_PROFILE requires a Developer ID Application signing identity" >&2
        exit 1
    fi
    echo "==> Notarizing app ($NOTARY_PROFILE)"
    xcrun notarytool submit "$ZIP" --keychain-profile "$NOTARY_PROFILE" --wait
    xcrun stapler staple "$APP"
    rm -f "$ZIP"
    ditto -c -k --sequesterRsrc --keepParent "$APP" "$ZIP"
fi

echo "==> Rendering background"
swift "$HERE/dmg-background.swift" "$WORK/background.png" 1
swift "$HERE/dmg-background.swift" "$WORK/background@2x.png" 2
tiffutil -cathidpicheck "$WORK/background.png" "$WORK/background@2x.png" -out "$WORK/background.tiff"

DMG="$OUT/MPX68K-$VERSION-$BUILD.dmg"
rm -f "$DMG"
echo "==> Creating $DMG"
"$VENV/bin/dmgbuild" -s "$HERE/dmg_settings.py" \
    -D app="$APP" -D background="$WORK/background.tiff" \
    "MPX68K $VERSION" "$DMG"

IDENTITY=$(codesign -dvv "$APP" 2>&1 | sed -n 's/^Authority=//p' | head -1)
if [ -n "$IDENTITY" ]; then
    if [ "$USE_DEVELOPER_ID" -eq 1 ]; then
        codesign --sign "$IDENTITY" --timestamp "$DMG"
    else
        codesign --sign "$IDENTITY" --timestamp=none "$DMG"
    fi
fi

if [ -n "${NOTARY_PROFILE:-}" ]; then
    echo "==> Notarizing DMG ($NOTARY_PROFILE)"
    xcrun notarytool submit "$DMG" --keychain-profile "$NOTARY_PROFILE" --wait
    xcrun stapler staple "$DMG"
fi

( cd "$OUT" && shasum -a 256 "$(basename "$DMG")" "$(basename "$ZIP")" > SHA256SUMS.txt )
echo "==> Done: $DMG"
cat "$OUT/SHA256SUMS.txt"
