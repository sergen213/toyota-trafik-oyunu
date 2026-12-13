#!/usr/bin/env bash
# Build release artifacts into dist/:
#   ToyotaTrafik-<ver>-x86_64.AppImage     (linuxdeploy; built on this host, so it needs a glibc at least as new)
#   ToyotaTrafik-<ver>-windows-x64.zip     (MinGW-w64 cross build against an MSYS2 ucrt64 prefix, DLLs bundled)
# Usage: scripts/package_release.sh [version]   env: TTO_W64_ROOT=<msys2 ucrt64 prefix> (default work/w64u/ucrt64)
# No game files are read or packaged.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD
linux_only=false
if [[ ${1:-} == --linux-only ]]; then linux_only=true; shift; fi
VER=${1:-$(sed -nE 's/^project\([a-z_]+ VERSION ([0-9.]+).*/\1/ip' CMakeLists.txt)}
W64=${TTO_W64_ROOT:-$ROOT/work/w64u/ucrt64}
DIST=$ROOT/dist
LINUXDEPLOY=${LINUXDEPLOY:-linuxdeploy.appimage}  # the AppImage build bundles patchelf and the appimage plugin
export NO_STRIP=1  # its bundled strip cannot read .relr.dyn of current Arch libraries
mkdir -p "$DIST"
LICENSES=(third_party/FidelityFX-SDK/LICENSE.txt)

# --- Linux AppImage ---
cmake -S . -B build-appimage-jolt -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
  -DTTO_BUILD_TESTS=OFF -DTTO_WITH_ODE=OFF
cmake --build build-appimage-jolt --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}"
rm -rf build-appimage-jolt/AppDir
DESTDIR=$ROOT/build-appimage-jolt/AppDir cmake --install build-appimage-jolt
install -Dm644 README.md docs/{LEGAL,TESTING,PARITY}.md "${LICENSES[@]}" -t build-appimage-jolt/AppDir/usr/share/doc/toyota-trafik/
cd build-appimage-jolt
# Qt platform/theme plugins for the launcher, in Arch's own layout (usr/lib/qt6/plugins) so linuxdeploy bundles their
# dependencies; host GL/Wayland/X client libraries stay excluded like the game's.
QTP=/usr/lib/qt6/plugins
for f in platforms/libqwayland.so platforms/libqxcb.so platforms/libqoffscreen.so \
         wayland-shell-integration/libxdg-shell.so wayland-decoration-client/libbradient.so \
         wayland-graphics-integration-client/libqt-plugin-wayland-egl.so xcbglintegrations/libqxcb-glx-integration.so \
         xcbglintegrations/libqxcb-egl-integration.so imageformats/libqsvg.so iconengines/libqsvgicon.so \
         platforminputcontexts/libcomposeplatforminputcontextplugin.so platformthemes/libqxdgdesktopportal.so \
         tls/libqopensslbackend.so; do
  install -Dm755 "$QTP/$f" "AppDir/usr/lib/qt6/plugins/$f"
done
"$LINUXDEPLOY" --appdir AppDir --exclude-library "libvulkan.so*" -e AppDir/usr/bin/toyota-trafik -e AppDir/usr/bin/toyota-trafik-launcher \
  $(find AppDir/usr/lib/qt6/plugins -name '*.so' -printf '--library %p ') \
  -d "$ROOT/data/toyota-trafik.desktop" -i "$ROOT/data/toyota-trafik.svg"
# The game can require a newer C++ ABI than an otherwise compatible desktop.
install -m755 /usr/lib/{libstdc++.so.6,libgcc_s.so.1,libharfbuzz.so.0,libfribidi.so.0} AppDir/usr/lib/
# Licence texts of every Arch package that contributed a bundled library.
for so in AppDir/usr/lib/*.so* AppDir/usr/lib/qt6/plugins/*/*.so; do
  if [[ -f ${so#AppDir} ]]; then pacman -Qo --quiet "${so#AppDir}"; fi
done | sort -u | xargs -r pacman -Q >AppDir/usr/share/doc/toyota-trafik/bundled-packages.txt
while read -r p version; do
  if [[ -d /usr/share/licenses/$p ]]; then cp -r "/usr/share/licenses/$p" AppDir/usr/share/doc/toyota-trafik/licenses-"$p"; fi
done <AppDir/usr/share/doc/toyota-trafik/bundled-packages.txt
install -Dm644 /usr/share/licenses/spdx/{GPL-2.0,GPL-3.0,LGPL-2.1,LGPL-3.0}-only.txt \
  -t AppDir/usr/share/doc/toyota-trafik/licenses/
# linuxdeploy's bundled patchelf corrupts current Arch libraries (crash in ld.so): restore the untouched copies and
# resolve bundled libraries through LD_LIBRARY_PATH instead of rewritten RPATHs.
# Plugin copies linuxdeploy also placed in usr/lib (no /usr/lib original) are dropped; they load from qt6/plugins.
for so in AppDir/usr/lib/*.so*; do
  if [[ -f /usr/lib/$(basename "$so") ]]; then cp -f "/usr/lib/$(basename "$so")" "$so"; else rm -f "$so"; fi
done
# libproxy's private backend is not in the system library search directory.
install -m755 /usr/lib/libproxy/libpxbackend-1.0.so AppDir/usr/lib/
(cd AppDir/usr/lib/qt6/plugins && for f in */*.so; do cp -f "$QTP/$f" "$f"; done)
rm -f AppDir/AppRun
# No arguments: the launcher. Arguments (scripts, --game ...) or TTO_APPIMAGE_ENTRY=toyota-trafik: the game itself.
cat >AppDir/AppRun <<'EOF'
#!/bin/sh
HERE=$(dirname "$(readlink -f "$0")")
export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QT_PLUGIN_PATH="$HERE/usr/lib/qt6/plugins"
entry=${TTO_APPIMAGE_ENTRY:-}
[ -z "$entry" ] && { [ $# -gt 0 ] && entry=toyota-trafik || entry=toyota-trafik-launcher; }
case $entry in toyota-trafik|toyota-trafik-launcher) ;; *) echo "AppRun: invalid TTO_APPIMAGE_ENTRY" >&2; exit 2 ;; esac
exec "$HERE/usr/bin/$entry" "$@"
EOF
chmod +x AppDir/AppRun
if find AppDir -type f | grep -iE '\.(3ds|smd|vdd|avi|mp3|wav|bmp|jpg|tga)$|TrafikOyunu\.exe|SoruBank|UserData'; then
  echo "proprietary file in AppDir" >&2; exit 1
fi
image="ToyotaTrafik-$VER-x86_64.AppImage"
ARCH=x86_64 VERSION=$VER appimagetool -n AppDir "$DIST/$image"
if $linux_only; then
  cd "$DIST"
  sha256sum "$image" > "$image.sha256"
  exit 0
fi
cd "$ROOT"

# --- Windows zip ---
export TTO_W64_ROOT=$W64  # read by cmake/mingw-w64.cmake, also inside try_compile
cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake \
  -DCMAKE_BUILD_TYPE=Release -DTTO_BUILD_TESTS=OFF -DTTO_WITH_ODE=OFF -DSTB_INCLUDE_DIR=/usr/include/stb
ninja -C build-win
STAGE=build-win/ToyotaTrafik-$VER-windows-x64
rm -rf "$STAGE" && mkdir -p "$STAGE/data"
x86_64-w64-mingw32-strip -o "$STAGE/toyota-trafik.exe" build-win/toyota-trafik.exe
cp data/maps.json "$STAGE/data/"
cp README.md docs/LEGAL.md "${LICENSES[@]}" data/toyota-trafik.ico "$STAGE/"
cp build-appimage-jolt/AppDir/usr/share/doc/toyota-trafik/third_party/Jolt-LICENSE.txt "$STAGE/"
# Fontconfig needs its config next to the DLLs (fonts come from %WINDIR%\Fonts).
mkdir -p "$STAGE/etc" && cp -r "$W64/etc/fonts" "$STAGE/etc/"
# DLL closure: every import found in the MSYS2 prefix is bundled; anything else must be a Windows/driver DLL.
system_dll() { [[ ${1,,} =~ ^(api-ms-win-|ext-ms-win-) || ${1,,} =~ ^(kernel32|user32|gdi32|advapi32|shell32|ole32|oleaut32|opengl32|vulkan-1|winmm|imm32|setupapi|version|cfgmgr32|hid|ws2_32|bcrypt|ncrypt|crypt32|secur32|dnsapi|iphlpapi|dwmapi|shlwapi|comdlg32|comctl32|uxtheme|dxgi|d3d11|d3d12|dwrite|mfplat|mf|mfreadwrite|mfuuid|propsys|psapi|rpcrt4|userenv|winhttp|wldap32|normaliz|msvcrt|ucrtbase|ntdll|powrprof|usp10|mscms|avicap32|msacm32|evr|d3d9|dsound|xinput1_4|wintrust|winspool\.drv|ole32|shcore|wtsapi32|authz|netapi32|mpr|pdh|dbghelp|gdiplus|windowscodecs|d2d1|dcomp|wsock32|msimg32|winhttp|mswsock|odbc32|glu32|comdlg32|dbgeng|esent|ksuser|mfcore|avrt|ole32|shell32|oleacc|wininet|urlmon|cryptnet|dhcpcsvc|rtworkq|xinput9_1_0|xinput1_3|bcryptprimitives|crypt32|secur32|xmllite)\.dll$ ]]; }
pending=("$STAGE/toyota-trafik.exe"); declare -A seen
while ((${#pending[@]})); do
  pe=${pending[-1]}; unset 'pending[-1]'
  for dll in $(x86_64-w64-mingw32-objdump -p "$pe" | sed -n 's/.*DLL Name: //p'); do
    key=${dll,,}; [[ -n ${seen[$key]:-} ]] && continue; seen[$key]=1
    system_dll "$dll" && continue  # provided by Windows or the GPU driver (vulkan-1, opengl32): never bundled
    if [[ -f $W64/bin/$dll ]]; then cp "$W64/bin/$dll" "$STAGE/"; pending+=("$STAGE/$dll")
    else echo "unresolved DLL: $dll (from $pe)" >&2; exit 1; fi
  done
done
# Licences and exact versions of the bundled MSYS2 packages (sources: https://github.com/msys2/MINGW-packages).
mkdir -p "$STAGE/licenses"
for dll in "$STAGE"/*.dll; do
  grep -l "^ucrt64/bin/$(basename "$dll")\$" "$W64"/../var/lib/pacman/local/*/files | xargs -r -n1 dirname | xargs -r -n1 basename || true
done | sort -u >"$STAGE/licenses/bundled-msys2-packages.txt"
while read -r p; do
  n=${p%-*-*}; n=${n#mingw-w64-ucrt-x86_64-}
  find "$W64/share/licenses" -mindepth 1 -maxdepth 1 -iname "$n" -exec cp -r {} "$STAGE/licenses/" \;
done <"$STAGE/licenses/bundled-msys2-packages.txt"
rm -f "$DIST"/ToyotaTrafik-*-windows-x64.zip "$DIST"/ToyotaTrafik-*-windows-x64-Setup.exe
(cd build-win && zip -qr9 "$DIST/ToyotaTrafik-$VER-windows-x64.zip" "$(basename "$STAGE")")

# --- Windows installer (NSIS from the MSYS2 prefix, run under Wine) ---
UNINST=build-win/uninstall.nsh
winpath() { echo "Z:$(realpath "$1" | tr / '\\')"; }
{
  (cd "$STAGE" && find . -type f | sort) | sed 's|^\./||; s|/|\\|g; s|.*|Delete "$INSTDIR\\&"|'
  (cd "$STAGE" && find . -mindepth 1 -type d | sort -r) | sed 's|^\./||; s|/|\\|g; s|.*|RMDir "$INSTDIR\\&"|'
} >"$UNINST"
SETUP=$DIST/ToyotaTrafik-$VER-windows-x64-Setup.exe
WINEPREFIX=${WINEPREFIX:-$ROOT/work/nsis-prefix} WINEDEBUG=-all wine "$W64/bin/makensis.exe" -V2 -INPUTCHARSET UTF8 \
  "-DVERSION=$VER" "-DSTAGE=$(winpath "$STAGE")" "-DUNINSTALL_LIST=$(winpath "$UNINST")" \
  "-DOUTFILE=$(winpath "$DIST")\\$(basename "$SETUP")" "$(winpath packaging/windows/toyota-trafik.nsi)"
[[ -s $SETUP ]] || { echo "installer not built" >&2; exit 1; }

# --- check: no proprietary game files, checksums ---
for a in "$DIST"/ToyotaTrafik-$VER-*; do
  case $a in *.sha256) continue ;; esac
  (cd "$DIST" && sha256sum "$(basename "$a")" >"$(basename "$a").sha256")
done
if unzip -Z1 "$DIST/ToyotaTrafik-$VER-windows-x64.zip" | grep -iE '\.(3ds|smd|vdd|avi|mp3|wav|bmp|jpg|tga)$|TrafikOyunu\.exe|SoruBank|UserData'; then
  echo "proprietary file in zip" >&2; exit 1
fi
ls -la "$DIST"
