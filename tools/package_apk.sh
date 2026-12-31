#!/bin/bash
# Package the Android arm64 build without Gradle:
#   javac (SDL3 Java + activity/touchpad) -> d8 -> aapt2 -> native libs ->
#   zipalign (16 KB pages) -> apksigner.
#
#   tools/package_apk.sh [--release] [--install]
# Env: ANDROID_HOME (default ~/Android/Sdk), JAVA_HOME (auto-detected JDK 17+),
#   DCP3_ANDROID_BUILD, DCP3_APK. Never embeds EBOOT.ELF, ISO, or deck assets.
set -euo pipefail
cd "$(dirname "$0")/.."

release=0
args=()
for a in "$@"; do
    case "$a" in
        --release) release=1 ;;
        *) args+=("$a") ;;
    esac
done
set -- "${args[@]}"
SDK=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}
ABUILD=${DCP3_ANDROID_BUILD:-$PWD/build/android}
APP=$PWD/android/app
DEPS=$PWD/deps/android-arm64
find_jdk() {
    if [ -n "${JAVA_HOME:-}" ] && [ -x "$JAVA_HOME/bin/javac" ]; then echo "$JAVA_HOME"; return; fi
    for d in "$HOME"/opt/jdk-* "$HOME"/jdk*/jdk-* "$HOME"/jdk-* /usr/lib/jvm/java-21-openjdk-amd64; do
        [ -x "$d/bin/javac" ] && { echo "$d"; return; }
    done
    command -v javac >/dev/null && dirname "$(dirname "$(command -v javac)")" || true
}
JHOME=$(find_jdk)
[ -n "$JHOME" ] && [ -x "$JHOME/bin/javac" ] || { echo "package: no JDK with javac (set JAVA_HOME)" >&2; exit 1; }
BT=$(ls -d "$SDK"/build-tools/* 2>/dev/null | sort -V | tail -1)
JAR=$(ls -d "$SDK"/platforms/android-* 2>/dev/null | sort -V | tail -1)/android.jar
NDK=${ANDROID_NDK_HOME:-$(ls -d "$SDK"/ndk/* 2>/dev/null | sort -V | tail -1)}
LLVM=$(ls -d "$NDK"/toolchains/llvm/prebuilt/* 2>/dev/null | head -1)

[ -n "$BT" ] && [ -f "$JAR" ] || { echo "package: SDK build-tools/platform missing under $SDK" >&2; exit 1; }
[ -f "$ABUILD/port/libmain.so" ] || { echo "package: no $ABUILD/port/libmain.so (build first)" >&2; exit 1; }
[ -f "$DEPS/lib/libSDL3.so" ] || { echo "package: no $DEPS/lib/libSDL3.so (tools/build_android_deps.sh)" >&2; exit 1; }
[ -d "$DEPS/java/org/libsdl/app" ] || { echo "package: no SDL3 Java sources under $DEPS/java" >&2; exit 1; }

out=$ABUILD/apk
rm -rf "$out"; mkdir -p "$out/classes" "$out/dex" "$out/stage/lib/arm64-v8a"

echo "package: java"
"$JHOME/bin/javac" -nowarn --release 11 -encoding UTF-8 -cp "$JAR" -d "$out/classes" \
    "$DEPS"/java/org/libsdl/app/*.java "$APP"/java/io/github/dragonscrownps3/*.java
mapfile -d '' -t classes < <(find "$out/classes" -type f -name '*.class' -print0)
"$BT/d8" --release --min-api 31 --lib "$JAR" --output "$out/dex" "${classes[@]}"

echo "package: resources"
mkdir -p "$out/stage/assets"
"$BT/aapt2" compile --dir "$APP/res" -o "$out/res.zip"
dbg=--debug-mode
[ "$release" = 1 ] && dbg=
"$BT/aapt2" link -o "$out/base.apk" -I "$JAR" --manifest "$APP/AndroidManifest.xml" \
    --min-sdk-version 31 --target-sdk-version 36 $dbg -A "$out/stage/assets" "$out/res.zip"
if unzip -Z1 "$out/base.apk" | grep -Eiq '(^|/)(EBOOT\.(ELF|BIN)|DRACRO\.CPK|assets/deck(/|$))|\.iso$'; then
    echo "package: refusing game data in APK (EBOOT, ISO, DRACRO.CPK, or assets/deck present)" >&2
    exit 1
fi
if [ "$release" = 1 ] && "$BT/aapt2" dump badging "$out/base.apk" | grep -q 'application-debuggable'; then
    echo "package: refusing debuggable release APK" >&2
    exit 1
fi

echo "package: native libraries"
"$LLVM/bin/llvm-strip" --strip-unneeded -o "$out/stage/lib/arm64-v8a/libmain.so" "$ABUILD/port/libmain.so"
"$LLVM/bin/llvm-strip" --strip-unneeded -o "$out/stage/lib/arm64-v8a/libSDL3.so" "$DEPS/lib/libSDL3.so"
cp "$LLVM/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$out/stage/lib/arm64-v8a/"
# libadrenotools' hook libraries must sit in the app's native library folder,
# where libadrenotools creates its linker namespace for a custom driver.
hook_dir="$ABUILD/libadrenotools/src/hook"
for hook in libmain_hook.so libhook_impl.so libfile_redirect_hook.so libgsl_alloc_hook.so; do
    [ -f "$hook_dir/$hook" ] || { echo "package: missing $hook_dir/$hook (build libadrenotools)" >&2; exit 1; }
    "$LLVM/bin/llvm-strip" --strip-unneeded -o "$out/stage/lib/arm64-v8a/$hook" "$hook_dir/$hook"
done

cp "$out/base.apk" "$out/unaligned.apk"
cp "$out/dex/classes.dex" "$out/stage/classes.dex"
( cd "$out/stage" && zip -q "$out/unaligned.apk" classes.dex && zip -q -0 -r "$out/unaligned.apk" lib )
"$BT/zipalign" -P 16 -f 4 "$out/unaligned.apk" "$out/aligned.apk"

apk=${DCP3_APK:-$PWD/dist/dragons-crown-ps3-debug.apk}
if [ "$release" = 1 ]; then
    ks=${DCP3_KEYSTORE:?package: --release needs DCP3_KEYSTORE}
    alias=${DCP3_KEY_ALIAS:-dragoncrown}
    [ -n "${DCP3_KS_PASS:-}" ] || { echo "package: --release needs DCP3_KS_PASS" >&2; exit 1; }
    apk=${DCP3_APK:-$PWD/dist/dragons-crown-ps3-release.apk}
    mkdir -p "$(dirname "$apk")"
    "$BT/apksigner" sign --ks "$ks" --ks-key-alias "$alias" \
        --ks-pass "env:DCP3_KS_PASS" --key-pass "env:DCP3_KS_PASS" --out "$apk" "$out/aligned.apk"
else
    ks=${DCP3_KEYSTORE:-$HOME/.android/debug.keystore}
    if [ ! -f "$ks" ]; then
        mkdir -p "$(dirname "$ks")"
        "$JHOME/bin/keytool" -genkeypair -keystore "$ks" -storepass android -keypass android \
            -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 \
            -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
    fi
    mkdir -p "$(dirname "$apk")"
    "$BT/apksigner" sign --ks "$ks" --ks-pass pass:android --key-pass pass:android --out "$apk" "$out/aligned.apk"
fi
"$BT/apksigner" verify "$apk"
"$BT/zipalign" -c -P 16 4 "$apk"
echo "package: $apk ($(du -h "$apk" | cut -f1))"

if [ "${1:-}" = "--install" ]; then
    adb install -r -g "$apk"
fi
