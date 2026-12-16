#!/bin/sh
# Build the 100% clean-room BioShock Remastered Lazy JIT Android APK (ZERO copyrighted game files required).
# Produces:
#   out/BioShockRemastered-Android-<version>-lazy.apk
#   out/SHA256SUMS.txt
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd); cd "$ROOT"
PY=${PY:-python3}
SDK=${ANDROID_SDK:-/sdk}
NDK=${ANDROID_NDK:-$SDK/ndk/27.3.13750724}
CMAKE=${CMAKE:-$SDK/cmake/3.31.6/bin/cmake}
NINJA=${NINJA:-$SDK/cmake/3.31.6/bin/ninja}
JOBS=${JOBS:-$(nproc)}
step() { echo; echo "=== $(date +%H:%M:%S) $*"; }

mkdir -p work out
step "1/5 clean-tree audit & third-party sources (DXVK D3D11 + libadrenotools + pcrecomp)"
$PY tools/audit_clean_tree.py
sh tools/fetch_deps.sh

step "2/5 DXVK (Direct3D 11 + DXGI -> Vulkan) for Android"
git config --global --add safe.directory "*" >/dev/null 2>&1 || true
if [ ! -f work/dxvk-source/PINNED_REVISION ] || [ ! -d work/dxvk-source/generated ]; then
  $PY gfx/dxvk/prepare.py third_party/dxvk-native work/dxvk-source
  $PY gfx/dxvk/shaders.py work/dxvk-source
fi

step "3/5 Rust clean-room x86-32 -> ARM64 Cranelift Lazy JIT (libacjit.a)"
export CARGO_HOME="${CARGO_HOME:-$ROOT/work/cargo}"
export CARGO_TARGET_DIR="$ROOT/work/jit-target"
export CC_aarch64_linux_android="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang"
export AR_aarch64_linux_android="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-ar"
export CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER="$CC_aarch64_linux_android"
(cd "$ROOT/jit" && cargo build --release --target aarch64-linux-android --lib)
JIT_LIB="$CARGO_TARGET_DIR/aarch64-linux-android/release/libacjit.a"

step "4/5 compiling clean-room libbioshockremastered.so (AC_LAZY_JIT=ON, zero lifted symbols)"
BD="$ROOT/work/build-android-lazy"
$CMAKE -S "$ROOT/android/native" -B "$BD" -G Ninja \
  -DCMAKE_MAKE_PROGRAM="$NINJA" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-29 \
  -DANDROID_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release \
  -DAC_LAZY_JIT=ON \
  -DAC_JIT_LIB="$JIT_LIB" \
  -DAC_AOT_BUNDLE="" \
  -DDXVK_SOURCE="$ROOT/work/dxvk-source"
$NINJA -C "$BD" -j "$JOBS" bioshockremastered
rm -rf "$ROOT/android/app/src/main/jniLibs/arm64-v8a"
mkdir -p "$ROOT/android/app/src/main/jniLibs/arm64-v8a"
LLVM_BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
"$LLVM_BIN/llvm-strip" --strip-unneeded \
  -o "$ROOT/android/app/src/main/jniLibs/arm64-v8a/libbioshockremastered.so" \
  "$BD/libbioshockremastered.so"
if [ -d "$BD/adrenotools" ]; then
  $NINJA -C "$BD" -j "$JOBS" main_hook file_redirect_hook gsl_alloc_hook hook_impl
  for h in libmain_hook.so libfile_redirect_hook.so libgsl_alloc_hook.so libhook_impl.so; do
    SRC=$(find "$BD/adrenotools" -name "$h" | head -n1)
    [ -n "$SRC" ] && "$LLVM_BIN/llvm-strip" --strip-unneeded \
      -o "$ROOT/android/app/src/main/jniLibs/arm64-v8a/$h" "$SRC"
  done
fi
# Optional frame generation engine (lsfg-vk, MIT), loaded by framegen.cpp only when the user provides Lossless.dll
FG="$ROOT/work/build-framegen"
$CMAKE -S "$ROOT/third_party/lsfg-vk-android" -B "$FG" -G Ninja \
  -DCMAKE_MAKE_PROGRAM="$NINJA" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-29 \
  -DANDROID_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release \
  -DLSFGVK_ANDROID_WINE=ON \
  -DVOLK_STATIC_DEFINES=VK_USE_PLATFORM_ANDROID_KHR \
  -DCMAKE_CXX_FLAGS="-DVK_USE_PLATFORM_ANDROID_KHR" \
  -DCMAKE_C_FLAGS="-DVK_USE_PLATFORM_ANDROID_KHR" \
  -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384"
$NINJA -C "$FG" -j "$JOBS" lsfg-vk
"$LLVM_BIN/llvm-strip" --strip-unneeded \
  -o "$ROOT/android/app/src/main/jniLibs/arm64-v8a/libbsrframegen.so" "$FG/liblsfg-vk.so"
for s in layer_vkGetInstanceProcAddr layer_vkGetDeviceProcAddr; do
  "$LLVM_BIN/llvm-nm" -D --defined-only "$ROOT/android/app/src/main/jniLibs/arm64-v8a/libbsrframegen.so" | grep -q " $s$" \
    || { echo "FAIL: $s missing from libbsrframegen.so"; exit 1; }
done
# Clean-room & packaging gates: 0 lifted symbols, 16-KiB PT_LOAD, no Turnip bundled
LIFTED=$("$LLVM_BIN/llvm-nm" -D "$ROOT/android/app/src/main/jniLibs/arm64-v8a/libbioshockremastered.so" 2>/dev/null | grep -cE " sub_[0-9A-Fa-f]+$| func_[0-9A-Fa-f]+$" || true)
echo "Gate check: lifted symbols in Lazy APK = $LIFTED"
[ "$LIFTED" = "0" ] || { echo "FAIL: lifted symbols detected in Lazy APK"; exit 1; }
for so in "$ROOT/android/app/src/main/jniLibs/arm64-v8a/"*.so; do
  "$LLVM_BIN/llvm-readelf" -l "$so" | awk '/LOAD/{if ($NF != "0x4000" && $NF != "0x10000") {print "BAD PT_LOAD align in " FILENAME ": " $0; exit 1}}'
done
ls -lh "$ROOT/android/app/src/main/jniLibs/arm64-v8a/"

step "5/5 APK + v2/v3 signing (16-KiB aligned, v4 off) + SHA-256"
echo "sdk.dir=$SDK" > android/local.properties
export GRADLE_USER_HOME="${GRADLE_USER_HOME:-$ROOT/work/gradle}" ANDROID_USER_HOME="${ANDROID_USER_HOME:-$ROOT/work/android-user}"
rm -rf android/app/build/outputs/apk android/app/build/intermediates/apk android/app/build/intermediates/incremental/packageDebug
(cd android && sh ./gradlew --no-daemon -q assembleDebug)
VER=$(sed -n 's/.*versionName = "\(.*\)".*/\1/p' android/app/build.gradle.kts)
APK="out/BioShockRemastered-Android-$VER-lazy.apk"
cp android/app/build/outputs/apk/debug/app-debug.apk "$APK"
KS="$ROOT/work/release.keystore"
if [ ! -f "$KS" ]; then
  keytool -genkeypair -v -keystore "$KS" -storepass bioshock -keypass bioshock \
    -alias bioshock -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=BioShock Remastered Android Port, OU=Community, O=OpenSource, L=Rapture, C=CH" >/dev/null 2>&1
fi
"$SDK/build-tools/35.0.0/zipalign" -f -P 16 4 "$APK" "${APK}.aligned"
mv "${APK}.aligned" "$APK"
"$SDK/build-tools/35.0.0/apksigner" sign \
  --ks "$KS" \
  --ks-pass pass:bioshock \
  --ks-key-alias bioshock \
  --key-pass pass:bioshock \
  --min-sdk-version 24 \
  --v1-signing-enabled false \
  --v2-signing-enabled true \
  --v3-signing-enabled true \
  --v4-signing-enabled false \
  "$APK"
rm -f "${APK}.idsig"
"$SDK/build-tools/35.0.0/zipalign" -c -P 16 4 "$APK"
"$SDK/build-tools/35.0.0/apksigner" verify --min-sdk-version 24 --verbose "$APK" | grep -E "Verified using"
(cd out && sha256sum *.apk > SHA256SUMS.txt)
ls -lh "$APK" out/SHA256SUMS.txt
cat out/SHA256SUMS.txt
