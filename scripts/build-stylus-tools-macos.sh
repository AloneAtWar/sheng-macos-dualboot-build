#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build, ad-hoc sign, verify, smoke-test, and package ShengPenDock.app and
# PenEventProbe.app (arm64 macOS 15+) plus standalone CLI binaries.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT_DIR="${1:-$REPO_ROOT/out-stylus-tools}"
TOOLS_SRC="$REPO_ROOT/assets/stylus-m80p/macos-tools"

rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR/ShengPenDock.app/Contents/MacOS" \
         "$OUT_DIR/PenEventProbe.app/Contents/MacOS" \
         "$OUT_DIR/cli"

echo "=== 1. Compiling ShengPenDock (arm64, -Wall -Wextra -Werror -fobjc-arc) ==="
xcrun --sdk macosx clang -arch arm64 -mmacosx-version-min=15.0 -O2 \
    -Wall -Wextra -Werror -fobjc-arc \
    -framework Foundation -framework AppKit -framework ApplicationServices \
    -framework CoreGraphics -framework IOKit \
    -framework CoreBluetooth -framework UserNotifications \
    "$TOOLS_SRC/sheng-pen-dock.m" \
    -o "$OUT_DIR/ShengPenDock.app/Contents/MacOS/ShengPenDock"

echo "=== 2. Compiling PenEventProbe (arm64, -Wall -Wextra -Werror -fobjc-arc) ==="
xcrun --sdk macosx clang -arch arm64 -mmacosx-version-min=15.0 -O2 \
    -Wall -Wextra -Werror -fobjc-arc \
    -framework Foundation -framework AppKit \
    "$TOOLS_SRC/pen-event-probe.m" \
    -o "$OUT_DIR/PenEventProbe.app/Contents/MacOS/PenEventProbe"

echo "=== 3. Writing Info.plist manifests ==="
cat > "$OUT_DIR/ShengPenDock.app/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>zh_CN</string>
    <key>CFBundleDisplayName</key>
    <string>ShengPenDock</string>
    <key>CFBundleExecutable</key>
    <string>ShengPenDock</string>
    <key>CFBundleIdentifier</key>
    <string>com.unixnu.sheng-pen-dock</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>ShengPenDock</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>2.1.0</string>
    <key>CFBundleVersion</key>
    <string>2.1.0</string>
    <key>LSMinimumSystemVersion</key>
    <string>15.0</string>
    <key>LSUIElement</key>
    <true/>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSBluetoothAlwaysUsageDescription</key>
    <string>ShengPenDock uses Bluetooth Low Energy to pair and monitor the Xiaomi Focus Pen (M80p).</string>
</dict>
</plist>
PLIST

cat > "$OUT_DIR/PenEventProbe.app/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleDisplayName</key>
    <string>PenEventProbe</string>
    <key>CFBundleExecutable</key>
    <string>PenEventProbe</string>
    <key>CFBundleIdentifier</key>
    <string>com.unixnu.pen-event-probe</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>PenEventProbe</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>1.6.0</string>
    <key>CFBundleVersion</key>
    <string>1.6.0</string>
    <key>LSMinimumSystemVersion</key>
    <string>15.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
</dict>
</plist>
PLIST

echo "=== 4. Validating plists & ad-hoc signing .app bundles + CLI copies ==="
plutil -lint "$OUT_DIR/ShengPenDock.app/Contents/Info.plist"
plutil -lint "$OUT_DIR/PenEventProbe.app/Contents/Info.plist"

cp "$OUT_DIR/ShengPenDock.app/Contents/MacOS/ShengPenDock" "$OUT_DIR/cli/sheng-pen-dock"
cp "$OUT_DIR/PenEventProbe.app/Contents/MacOS/PenEventProbe" "$OUT_DIR/cli/pen-event-probe"

codesign --force --deep --sign - "$OUT_DIR/ShengPenDock.app"
codesign --force --deep --sign - "$OUT_DIR/PenEventProbe.app"
codesign --force --sign - "$OUT_DIR/cli/sheng-pen-dock"
codesign --force --sign - "$OUT_DIR/cli/pen-event-probe"

codesign --verify --deep --strict "$OUT_DIR/ShengPenDock.app"
codesign --verify --deep --strict "$OUT_DIR/PenEventProbe.app"
codesign --verify --strict "$OUT_DIR/cli/sheng-pen-dock"
codesign --verify --strict "$OUT_DIR/cli/pen-event-probe"

echo "=== 5. Checking Mach-O architecture (arm64) & CLI smoke tests ==="
lipo -info "$OUT_DIR/ShengPenDock.app/Contents/MacOS/ShengPenDock"
lipo -info "$OUT_DIR/PenEventProbe.app/Contents/MacOS/PenEventProbe"
file "$OUT_DIR/ShengPenDock.app/Contents/MacOS/ShengPenDock" \
     "$OUT_DIR/PenEventProbe.app/Contents/MacOS/PenEventProbe"

"$OUT_DIR/ShengPenDock.app/Contents/MacOS/ShengPenDock" --help
"$OUT_DIR/ShengPenDock.app/Contents/MacOS/ShengPenDock" --status
"$OUT_DIR/PenEventProbe.app/Contents/MacOS/PenEventProbe" --help

echo "=== 6. Packaging tarballs & SHA256SUMS ==="
COPYFILE_DISABLE=1 tar -czf "$OUT_DIR/ShengPenDock.app.tar.gz" -C "$OUT_DIR" ShengPenDock.app
COPYFILE_DISABLE=1 tar -czf "$OUT_DIR/PenEventProbe.app.tar.gz" -C "$OUT_DIR" PenEventProbe.app
COPYFILE_DISABLE=1 tar -czf "$OUT_DIR/stylus-tools-arm64.tar.gz" -C "$OUT_DIR/cli" sheng-pen-dock pen-event-probe

(
    cd "$OUT_DIR"
    shasum -a 256 ShengPenDock.app.tar.gz PenEventProbe.app.tar.gz > SHA256SUMS
    cat SHA256SUMS
)
ls -lh "$OUT_DIR/ShengPenDock.app.tar.gz" "$OUT_DIR/PenEventProbe.app.tar.gz" "$OUT_DIR/stylus-tools-arm64.tar.gz"
