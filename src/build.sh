#!/bin/sh
# Builds nai.bin (for UMS9117 phones) and nai_test (a headless PC test).
# Run inside Linux / WSL. Needs: gcc, make, git, and the Android NDK (Windows or Linux build).
#   FPDOOM=path/to/fpdoom NDK=path/to/ndk/toolchains/llvm/prebuilt/<host>/ sh build.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
FPDOOM=${FPDOOM:-$HERE/../_build/fpdoom}
NDK=${NDK:?set NDK to .../toolchains/llvm/prebuilt/<host>}
EXE=""
[ -f "$NDK/bin/clang.exe" ] && EXE=.exe

if [ ! -d "$FPDOOM" ]; then
	git clone https://github.com/ilyakurdyukov/fpdoom "$FPDOOM"
fi
make -C "$FPDOOM/pack_reloc"

# the FPDoom makefiles expect the app next to fptest/
rm -rf "$FPDOOM/naiemu"
mkdir -p "$FPDOOM/naiemu"
cp "$HERE"/*.c "$HERE"/*.h "$HERE/Makefile" "$FPDOOM/naiemu/"

SYSROOT=$NDK/sysroot
[ -n "$EXE" ] && SYSROOT=$(wslpath -m "$SYSROOT" 2>/dev/null || echo "$SYSROOT")
make -C "$FPDOOM/naiemu" T117=1 \
	CC="$NDK/bin/clang$EXE --target=armv7a-linux-androideabi21" \
	NM="$NDK/bin/llvm-nm$EXE" OBJCOPY="$NDK/bin/llvm-objcopy$EXE" \
	LD_EXTRA="-fuse-ld=lld" SYSROOT="$SYSROOT"
cp "$FPDOOM/naiemu/nai.bin" "$HERE/nai.bin"

gcc -O2 -Wall -o "$HERE/nai_test" "$HERE/main_pc.c" "$HERE/nai.c" "$HERE/ui.c" "$HERE/c166.c"
echo "built: $HERE/nai.bin $HERE/nai_test"
