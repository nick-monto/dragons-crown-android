#!/bin/bash
# Fetch the ps3recomp toolkit fork (soyjxck/ps3recomp) at the pinned commit and
# apply this port's HLE changes (cellSpursJq/cellFiber/cellSync2/cellResc fixes,
# job interpreter fallback, RESC flip, missing font/save stubs).
set -euo pipefail
cd "$(dirname "$0")/.."
T=build/ps3recomp
PATCH=$PWD/patches/ps3recomp-0afae3b-dc.patch
COMMIT=0afae3bc6f2b9ad9594a6f180be32b1fba62bf97
if [ ! -d "$T/.git" ]; then
    mkdir -p build/ps3
    git clone https://github.com/soyjxck/ps3recomp.git "$T"
fi
if ! git -C "$T" cat-file -e "$COMMIT^{commit}" 2>/dev/null; then
    git -C "$T" fetch origin "$COMMIT"
fi
if git -C "$T" apply --reverse --check "$PATCH" >/dev/null 2>&1; then
    echo "setup_toolkit: patch already applied"
    exit 0
fi
git -C "$T" checkout --detach "$COMMIT"
git -C "$T" reset --hard "$COMMIT"
git -C "$T" apply "$PATCH"
echo "setup_toolkit: $T ready at $COMMIT + Dragon's Crown patch"
