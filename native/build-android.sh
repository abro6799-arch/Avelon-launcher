#!/usr/bin/env bash
# Builds libmcport.so + libopenal.so for the requested ABIs and copies them to
# source/resources/lib/<abi>/ (where the APK's native libraries live).
#
# Usage: ANDROID_NDK_HOME=/path/to/ndk ./build-android.sh [abi ...]
#        default ABI list: armeabi-v7a
# Extra cmake args can be passed via CMAKE_EXTRA, e.g.
#        CMAKE_EXTRA="-DOPENAL_PREBUILT_DIR=/path" ./build-android.sh armeabi-v7a
set -euo pipefail

: "${ANDROID_NDK_HOME:?set ANDROID_NDK_HOME to your Android NDK (r25 or newer)}"
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT_ROOT="$HERE/../source/resources/lib"
ABIS=("$@")
[ ${#ABIS[@]} -eq 0 ] && ABIS=(armeabi-v7a)

for abi in "${ABIS[@]}"; do
  bdir="$HERE/build/$abi"
  cmake -S "$HERE" -B "$bdir" -G "${CMAKE_GENERATOR:-Ninja}" \
    -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-24 \
    -DANDROID_STL=c++_static -DANDROID_ARM_NEON=ON \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 ${CMAKE_EXTRA:-}
  cmake --build "$bdir" --config Release -j

  mkdir -p "$OUT_ROOT/$abi"
  cp "$bdir/libmcport.so" "$OUT_ROOT/$abi/"
  oal="$(find "$bdir" -name 'libopenal.so' | head -n1 || true)"
  [ -n "$oal" ] && cp "$oal" "$OUT_ROOT/$abi/"
  echo "== $abi =="
  ls -l "$OUT_ROOT/$abi"
done
