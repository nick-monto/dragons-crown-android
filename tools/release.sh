#!/bin/bash
# Build a signed release APK from source. No game data is needed at build time;
# the user supplies EBOOT.ELF and the ISO in the app on device.
#
# Required env:
#   DCP3_KEYSTORE  path to the release keystore (never committed)
#   DCP3_KS_PASS   keystore/key password
# Optional env:
#   DCP3_KEY_ALIAS default: dragoncrown
#   DCP3_APK       output APK path (default: dist/dragons-crown-ps3-release.apk)
#   RELEASE_TAG    expected tag (e.g. v0.1.0); checked against versionName
set -euo pipefail
cd "$(dirname "$0")/.."

: "${DCP3_KEYSTORE:?release: DCP3_KEYSTORE is required}"
: "${DCP3_KS_PASS:?release: DCP3_KS_PASS is required}"
[ -r "$DCP3_KEYSTORE" ] || { echo "release: keystore not readable: $DCP3_KEYSTORE" >&2; exit 1; }

if [ -n "$(git status --porcelain)" ]; then
    echo "release: tracked or untracked files are dirty; commit or clean them first" >&2
    git status --short >&2
    exit 1
fi

VERSION=$(sed -n 's/.*android:versionName="\([^"]*\)".*/\1/p' android/app/AndroidManifest.xml | head -n 1)
CMAKE_VERSION=$(sed -n '/^project(/,/)/p' port/CMakeLists.txt \
    | sed -n 's/.*VERSION[[:space:]]\+\([0-9][0-9.]*\).*/\1/p' | head -n 1)
[ -n "$VERSION" ] || { echo "release: cannot read versionName" >&2; exit 1; }
[ "$VERSION" = "$CMAKE_VERSION" ] || {
    echo "release: version mismatch: manifest=$VERSION port/CMakeLists.txt=$CMAKE_VERSION" >&2
    exit 1
}
if [ -n "${RELEASE_TAG:-}" ] && [ "$RELEASE_TAG" != "v$VERSION" ]; then
    echo "release: tag $RELEASE_TAG does not match v$VERSION" >&2
    exit 1
fi
echo "release: version $VERSION"

for tool in cmake ninja git zip unzip sha256sum; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "release: missing required tool: $tool" >&2
        exit 1
    }
done
APK=${DCP3_APK:-$PWD/dist/dragons-crown-ps3-release.apk}
export DCP3_APK="$APK"

cleanup() {
    rc=$?
    if [ "$rc" -ne 0 ]; then rm -f "$APK" "$APK.sha256"; fi
}
trap cleanup EXIT
rm -f "$APK" "$APK.sha256"

echo "== Build and sign release APK"
./tools/build_android.sh --release

[ -s "$APK" ] || { echo "release: missing built APK: $APK" >&2; exit 1; }
( cd "$(dirname "$APK")" && sha256sum "$(basename "$APK")" > "$(basename "$APK").sha256" )
echo "release: $APK"
cat "$APK.sha256"
