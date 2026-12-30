#!/bin/bash
# Copy a decrypted EBOOT.ELF into a debug build's internal storage (no root
# needed: adb run-as). Release builds should use the in-app EBOOT picker.
set -euo pipefail
cd "$(dirname "$0")/.."
PKG=${DCP3_PACKAGE:-io.github.dragonscrownps3}
SRC=${DCP3_EBOOT:-${DCP3_GAME_DIR:-$PWD/game/ps3/PS3_GAME}/USRDIR/EBOOT.ELF}
[ -f "$SRC" ] || { echo "push_data: no $SRC" >&2; exit 1; }
adb push "$SRC" /data/local/tmp/dcps3_EBOOT.ELF
adb shell "run-as $PKG sh -c 'cat /data/local/tmp/dcps3_EBOOT.ELF > files/EBOOT.ELF'"
adb shell "rm -f /data/local/tmp/dcps3_EBOOT.ELF"
echo "push_data: copied EBOOT.ELF into $PKG internal files/EBOOT.ELF"
