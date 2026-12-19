#!/bin/bash
# Builds the Linux release on a Linux system (here: WSL Ubuntu 24.04): dist/msr-native-<version>-<arch>.AppImage, where
# <arch> is this system's (x86_64 or aarch64; build the aarch64 one on an AArch64 Linux system).
#   tools/package/appimage.sh [build folder] [SDL3 source folder] [zstd source folder]
# Needs: cmake, ninja, g++, the Vulkan headers and loader (libvulkan-dev), glslc or glslangValidator, libpng and zlib
# headers, and SDL3: the system's (libsdl3-dev), or built statically from a source folder (the second argument: its
# release tarball, unpacked); zstd the same way (libzstd-dev, or the third argument: the
# emulator-based build's externals/zstd). LINUXDEPLOY: the linuxdeploy AppImage (it collects libpng and
# the others the program links; the system keeps glibc, the Vulkan loader, X11, Wayland and the sound servers).
# MSR_NETDEPS: online co-op's libraries (tools/build_netdeps.sh; default ~/msr2ds-netdeps, built there when missing).
# MSR_SHADERC: the vertex shader compiler (tools/build_shaderc.sh; default ~/msr2ds-shaderc, built there when missing).
# MSR_JOBS: parallel compiles (default 8). The AppImage holds the program, recomp/ (the recompiler: the launcher
# builds the native code from the player's dump with it) and the licenses. No game code or data.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
build="${1:-$HOME/msr-native-build}"
mkdir -p "$build" && build="$(cd "$build" && pwd)"   # (absolute: linuxdeploy runs from inside it)
sdl="${2:-}"
zstd="${3:-}"
jobs="${MSR_JOBS:-8}"
arch="$(uname -m)"
case "$arch" in x86_64|aarch64) ;; *) echo "no AppImage for $arch (x86_64 or aarch64)" >&2; exit 1 ;; esac
linuxdeploy="${LINUXDEPLOY:-$HOME/samus-build/build/appimage-tools/linuxdeploy-$arch.AppImage}"
version="$(sed -n 's/^set(MSR_NATIVE_VERSION "\([^"]*\)").*/\1/p' "$root/native/CMakeLists.txt" | tr -d '\r')"
[ -n "$version" ] || { echo "no MSR_NATIVE_VERSION in native/CMakeLists.txt" >&2; exit 1; }
[ -x "$linuxdeploy" ] || { echo "no linuxdeploy at $linuxdeploy (set LINUXDEPLOY)" >&2; exit 1; }

netdeps="${MSR_NETDEPS:-$HOME/msr2ds-netdeps}"
bash "$root/tools/build_netdeps.sh" "$netdeps"
shaderc="${MSR_SHADERC:-$HOME/msr2ds-shaderc}"
MSR_JOBS="$jobs" bash "$root/tools/build_shaderc.sh" "$shaderc"
cmake -S "$root/native" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release ${sdl:+-DMSR_SDL3_SOURCE="$sdl"} \
      ${zstd:+-DMSR_ZSTD_SOURCE="$zstd"} -DMSR_NETDEPS="$netdeps"
ninja -C "$build" -j "$jobs" msr-native

appdir="$build/AppDir"
rm -rf "$appdir"
mkdir -p "$appdir/usr/bin" "$appdir/usr/share/msr-native" "$appdir/usr/share/applications" \
         "$appdir/usr/share/icons/hicolor/512x512/apps" "$appdir/usr/share/doc/msr-native" "$appdir/usr/lib"
cp "$build/msr-native" "$appdir/usr/bin/msr-native"
strip -s "$appdir/usr/bin/msr-native"
# loaded by name at run time (runtime/pica_vsgen.c), so linuxdeploy does not see it; without it the game's vertex shaders run
# on the GPU's interpreter, far slower (#131)
cp "$shaderc/lib/libshaderc_shared.so.1" "$appdir/usr/lib/"
cp "$shaderc/LICENSE-shaderc.txt" "$appdir/usr/share/doc/msr-native/LICENSE-shaderc.txt"
# the recompiler, where the launcher looks for it: usr/share/msr-native/recomp/tools/msr/recomp/build_module.py
grep -v '^#' "$root/tools/msr/recomp/bundle_files.txt" | tr -d '\r' | while read -r file; do
  [ -n "$file" ] || continue
  mkdir -p "$appdir/usr/share/msr-native/recomp/$(dirname "$file")"
  cp "$root/$file" "$appdir/usr/share/msr-native/recomp/$file"
done
cp "$root/tools/package/README.txt" "$appdir/usr/share/doc/msr-native/README.txt"
cp "$root/native/LICENSE" "$appdir/usr/share/doc/msr-native/LICENSE-GPL-3.0.txt"
cp "$root/license.txt" "$appdir/usr/share/doc/msr-native/LICENSE-GPL-2.0.txt"
cp "$root/externals/msr-imgui/LICENSE.txt" "$appdir/usr/share/doc/msr-native/LICENSE-Dear-ImGui.txt"
for f in "$netdeps"/licenses/*; do cp "$f" "$appdir/usr/share/doc/msr-native/LICENSE-online-$(basename "$f")"; done   # online co-op's libraries
cp "$root/native/runtime/shaders/fsr/LICENSE-AMD-FidelityFX.txt" "$appdir/usr/share/doc/msr-native/"
cp "$root/native/runtime/drm_lease/LICENSE-MHGU-Recomp.txt" "$appdir/usr/share/doc/msr-native/"   # the leased second display, MIT
if [ -n "$zstd" ]; then cp "$zstd/LICENSE" "$appdir/usr/share/doc/msr-native/LICENSE-zstd.txt"   # zstd, BSD
elif [ -f /usr/share/doc/libzstd1/copyright ]; then cp /usr/share/doc/libzstd1/copyright "$appdir/usr/share/doc/msr-native/LICENSE-zstd.txt"; fi
cp "$root/tools/package/msr-native.png" "$appdir/usr/share/icons/hicolor/512x512/apps/msr-native.png"
cat > "$appdir/usr/share/applications/msr-native.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Metroid: Samus Returns
Comment=msr-native $version: the game's code built from your own dump, without an emulator
Exec=msr-native
Icon=msr-native
Categories=Game;
Terminal=false
EOF

mkdir -p "$root/dist"
export APPIMAGE_EXTRACT_AND_RUN=1 OUTPUT="$root/dist/msr-native-$version-$arch.AppImage"
rm -f "$OUTPUT"
(cd "$build" && "$linuxdeploy" --appdir "$appdir" --executable "$appdir/usr/bin/msr-native" \
  --desktop-file "$appdir/usr/share/applications/msr-native.desktop" \
  --icon-file "$appdir/usr/share/icons/hicolor/512x512/apps/msr-native.png" \
  --exclude-library "libvulkan.so*" --output appimage)   # the system's Vulkan loader finds its own drivers
# the compiler must be in it: a package without it works, only slowly, and nobody notices
[ -f "$appdir/usr/lib/libshaderc_shared.so.1" ] || { echo "the AppImage lacks libshaderc" >&2; exit 1; }
ls -la "$OUTPUT"
