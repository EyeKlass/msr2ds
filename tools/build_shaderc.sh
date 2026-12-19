#!/bin/bash
# Builds libshaderc_shared.so.1 for the Linux AppImage (tools/package/appimage.sh runs it), from pinned sources: shaderc's
# release and the glslang, SPIRV-Tools and SPIRV-Headers versions its DEPS file names.
#   tools/build_shaderc.sh <prefix>      (-> <prefix>/lib/libshaderc_shared.so.1, <prefix>/LICENSE-shaderc.txt)
# native/runtime/pica_vsgen.c loads it at run time to compile the game's vertex shaders. Without it they run on the GPU's
# interpreter (shaders/pica_vs.vert), which a weak GPU runs at a few frames a second (#131, as phones did in #37). Few
# Linux systems have it installed, so the AppImage brings it.
# Needs: cmake, ninja, g++, git, python3, curl. MSR_JOBS: parallel compiles (default 8).
set -euo pipefail
version=2026.3
sha256=ee493ccf1b3038b4ef2fe024664c5eb2dc4bcc1f6b05b33e3909de0e19c81024
prefix="${1:?where to (a folder)}"
mkdir -p "$prefix/lib" && prefix="$(cd "$prefix" && pwd)"
out="$prefix/lib/libshaderc_shared.so.1"
[ -f "$out" ] && [ "$(cat "$prefix/version" 2>/dev/null)" = "$version" ] && { echo "shaderc: $out ($version)"; exit 0; }
work="$prefix/work"
rm -rf "$work" && mkdir -p "$work/src"
tarball="$prefix/shaderc-$version.tar.gz"
[ -f "$tarball" ] || curl -fsSL -o "$tarball" "https://github.com/google/shaderc/archive/refs/tags/v$version.tar.gz"
echo "$sha256  $tarball" | sha256sum -c - >/dev/null || { echo "shaderc: $tarball is not the expected file" >&2; exit 1; }
tar -xzf "$tarball" -C "$work/src" --strip-components 1
(cd "$work/src" && python3 utils/git-sync-deps >/dev/null)
# (the C++ runtime inside: a system's older one does not matter; no path of the builder's folders in it)
cmake -S "$work/src" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHADERC_SKIP_TESTS=ON -DSHADERC_SKIP_EXAMPLES=ON \
      -DSHADERC_SKIP_COPYRIGHT_CHECK=ON -DCMAKE_C_FLAGS="-ffile-prefix-map=$work=." -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$work=." \
      -DCMAKE_SHARED_LINKER_FLAGS="-static-libstdc++ -static-libgcc" >/dev/null
ninja -C "$work/build" -j "${MSR_JOBS:-8}" shaderc_shared
cp -L "$work/build/libshaderc/libshaderc_shared.so.1" "$out"
strip -s "$out"
cp "$work/src/LICENSE" "$prefix/LICENSE-shaderc.txt"
echo "$version" > "$prefix/version"
rm -rf "$work"
ls -la "$out"
