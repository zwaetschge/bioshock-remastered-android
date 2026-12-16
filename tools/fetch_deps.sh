#!/bin/sh
# Third-party sources at the exact revisions this port was built and tested with.
# Note: DD-Turnip-Emu Vulkan drivers are NEVER bundled inside APKs — users download
# the latest verified release on-demand inside the launcher from Droid-Deck/Drivers.
set -e
cd "$(dirname "$0")/.."
mkdir -p third_party
clone_tag() {   # dir url tag
  [ -d "third_party/$1/.git" ] && return 0
  echo "fetch $1 $3"
  git -c advice.detachedHead=false clone -q --depth 1 --branch "$3" "$2" "third_party/$1"
}
clone_tag dxvk-native      https://github.com/Joshua-Ashton/dxvk-native.git native-1.9.2b   # c8dc91fa, zlib
if [ ! -d third_party/nfsu2-recompiled/.git ]; then
  echo "fetch nfsu2-recompiled (Vulkan Android/Xlib headers)"
  git clone -q --depth 1 https://github.com/codepdbh/nfsu2-recompiled.git third_party/nfsu2-recompiled
fi
if [ ! -d third_party/libadrenotools/.git ]; then
  echo "fetch libadrenotools (BSD-2-Clause)"
  git clone -q --depth 1 --recursive https://github.com/bylaws/libadrenotools.git third_party/libadrenotools
fi
if [ ! -d third_party/pcrecomp/.git ]; then
  echo "fetch pcrecomp 35548b8 + $(ls tools/patches/pcrecomp/*.patch | wc -l) patches"
  git clone -q https://github.com/sp00nznet/pcrecomp third_party/pcrecomp
  git -C third_party/pcrecomp -c advice.detachedHead=false checkout -q 35548b8d0fd8aa853da67edcf7cd6134f6b9cdc7
  git -C third_party/pcrecomp -c user.name=build -c user.email=build@localhost am -q "$PWD"/tools/patches/pcrecomp/*.patch
  test "$(git -C third_party/pcrecomp rev-parse HEAD^{tree})" = "$(cat tools/patches/pcrecomp/TREE)" \
    || { echo "pcrecomp: patched tree differs from the tested one"; exit 1; }
fi
if [ ! -d third_party/lsfg-vk-android/.git ]; then
  echo "fetch lsfg-vk-android 437208aa (MIT, optional frame generation engine; no shader of Lossless Scaling in it)"
  git clone -q https://github.com/GameNative/lsfg-vk-android.git third_party/lsfg-vk-android
  git -C third_party/lsfg-vk-android -c advice.detachedHead=false checkout -q 437208aad4296629bc5ebd98570f932c612a69fa
  git -C third_party/lsfg-vk-android submodule update -q --init --recursive --depth 1
fi
echo "third-party sources ready"
