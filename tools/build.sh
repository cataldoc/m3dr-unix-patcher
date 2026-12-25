#!/bin/sh
# Builds the patch DLLs and the downloadable patch file:
#   dist/m3dr-linux-patch.tar.gz          the patch (what m3dr-patcher downloads)
#   dist/m3dr-linux-patch.tar.gz.sha256   its checksum
#   dist/m3dr-patcher                     the patcher itself
#   dist/m3dr-patcher-macos               the Mac patcher (macos/)
#   dist/m3dr-patcher(-macos).sha256      their checksums: each run of a patcher
#                                         compares itself with these to update
# Needs the MinGW-w64 cross compiler (x86_64-w64-mingw32-gcc), python3, and for
# ntdll.dll and mmdevapi.dll (built from the Wine source) also gcc, make,
# bison, flex, patch and curl.
#
#   WINE_SOURCE=FILE  use this wine-11.23.tar.xz instead of downloading it
#   M3DR_CACHE=DIR    where the Wine source and its build are kept (default:
#                     cache/). The Wine build is reused while the source and
#                     the diffs in src/ntdll/ and src/mmdevapi/ stay the same.
set -eu
cd "$(dirname "$0")/.."
CC="${CC:-x86_64-w64-mingw32-gcc}"
STRIP="${STRIP:-x86_64-w64-mingw32-strip}"
VERSION="$(sed -n 's/^PATCHER_VERSION="\(.*\)"/\1/p' m3dr-patcher)"
OUT=build/m3dr-linux-patch
CACHE="${M3DR_CACHE:-cache}"
WINE_DIFFS="src/ntdll/skip-tls-callbacks.diff src/ntdll/aligned-dll-cache.diff src/mmdevapi/follow-default-device.diff"
# Same sources, same bytes: no build timestamp in the DLLs, so "is it up to
# date" checks can compare files.
REPRO="-Wl,--no-insert-timestamp"
# strip writes the current time into a PE header unless this is set.
export SOURCE_DATE_EPOCH=0

manifest() {  # manifest key.subkey
    python3 -c 'import json, sys
v = json.load(open("manifest.json"))
for k in sys.argv[1].split("."): v = v[k]
print(v)' "$1"
}
sha256() { sha256sum "$1" | cut -d' ' -f1; }
fail() { echo "error: $*" >&2; exit 1; }

# Wine's own 64-bit ntdll.dll and mmdevapi.dll (PE halves), built from the
# Wine source the runner was built from, with the changes in src/:
#   ntdll.dll     skips the TLS callbacks of the DLLs named in
#                 WINE_SKIP_TLS_CALLBACKS, and maps big DLLs from page-aligned
#                 copies in the folder WINE_ALIGNED_DLL_CACHE names (all platforms)
#   mmdevapi.dll  follows the default audio device when it changes, e.g. when
#                 headphones are plugged in (macOS only: Wine's macOS driver
#                 doesn't, the Linux ones do)
# Configured for x86_64 only and without the optional libraries: only these
# DLLs are built.
build_wine_dlls() {
    wine_version="$(manifest ntdll.wine_version)"   # wine-11.23, also the source folder's name
    src_url="$(manifest ntdll.source_url)"
    src_sha="$(manifest ntdll.source_sha256)"
    [ "$wine_version" = "$(manifest wine.version)" ] || fail "manifest.json: ntdll.wine_version must equal wine.version"
    tarball="${WINE_SOURCE:-$CACHE/$wine_version.tar.xz}"
    mkdir -p "$CACHE"
    if [ ! -f "$tarball" ]; then
        echo "downloading $src_url"
        curl -fL --retry 2 --connect-timeout 15 -o "$tarball.part" "$src_url" && mv "$tarball.part" "$tarball"
    fi
    [ "$(sha256 "$tarball")" = "$src_sha" ] || fail "$tarball: wrong checksum (expected $src_sha)"

    # src/ next to build/, as in the build tested in game: the relative source
    # path ends up in the DLL.
    wine="$CACHE/wine"
    stamp="$src_sha"
    for d in $WINE_DIFFS; do stamp="$stamp $(sha256 "$d")"; done
    if [ "$(cat "$wine/stamp" 2>/dev/null)" != "$stamp" ]; then
        echo "configuring $wine_version (about a minute)"
        rm -rf "$wine"
        mkdir -p "$wine/src" "$wine/build"
        tar -xJf "$tarball" -C "$wine/src"
        for d in $WINE_DIFFS; do
            patch -p1 -d "$wine/src/$wine_version" <"$d" >/dev/null || fail "$d doesn't apply to $wine_version"
        done
        (cd "$wine/build" && "../src/$wine_version/configure" --enable-archs=x86_64 --disable-tests \
            --without-x --without-freetype --without-wayland --without-vulkan --without-gstreamer \
            --without-pulse --without-alsa --without-gnutls --without-dbus --without-cups --without-sane \
            --without-usb --without-v4l2 --without-krb5 --without-netapi --without-opencl --without-pcap \
            --without-sdl --without-udev --without-capi --without-gphoto --without-pcsclite \
            --without-fontconfig --without-ffmpeg --without-oss --without-coreaudio --without-opengl \
            --without-xshm >configure.log 2>&1) || { tail -30 "$wine/build/configure.log" >&2; fail "configuring Wine failed (log: $wine/build/configure.log)"; }
        echo "$stamp" >"$wine/stamp"
    fi
    echo "building $wine_version's ntdll.dll and mmdevapi.dll"
    make -C "$wine/build" -j"$(nproc)" dlls/ntdll/x86_64-windows/ntdll.dll dlls/mmdevapi/x86_64-windows/mmdevapi.dll \
        >"$wine/build/make-dlls.log" 2>&1 \
        || { tail -30 "$wine/build/make-dlls.log" >&2; fail "building the Wine DLLs failed (log: $wine/build/make-dlls.log)"; }
    "$STRIP" -o "$OUT/dlls/ntdll.dll" "$wine/build/dlls/ntdll/x86_64-windows/ntdll.dll"
    grep -a -F WINE_SKIP_TLS_CALLBACKS "$OUT/dlls/ntdll.dll" >/dev/null || fail "the built ntdll.dll lacks the TLS change"
    grep -a -F WINE_ALIGNED_DLL_CACHE "$OUT/dlls/ntdll.dll" >/dev/null || fail "the built ntdll.dll lacks the aligned-copies change"
    "$STRIP" -o "$OUT/dlls/mmdevapi.dll" "$wine/build/dlls/mmdevapi/x86_64-windows/mmdevapi.dll"
}

rm -rf build dist
mkdir -p "$OUT/dlls" "$OUT/tv" "$OUT/tools" dist

build_wine_dlls

# ncrypt.dll: Wine 11.23's dlls/ncrypt/main.c, unmodified, as a native DLL.
# Only Wine 8.3 needs it (the launcher uses NCryptImportKey with EC curve
# names). Kept for Lutris entries that stay on Wine 8.3, and because
# m3dr-patcher 1.0 refuses a patch without it (so it couldn't update itself).
"$CC" -O2 -Wall -Wno-format -Wno-missing-prototypes -Isrc/ncrypt/shim -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    -shared -static-libgcc -s $REPRO -o "$OUT/dlls/ncrypt.dll" \
    src/ncrypt/main.c src/ncrypt/stubs.c src/ncrypt/ncrypt.def -lbcrypt

# rebornmf.dll: TV video (backend switch, http/HLS, plain videos streamed straight from the
# server with Range requests, picture bridge, seeking, clearing what cut-off TV lookups
# leave), the WASD fixes, the texture limit, Reborn Social (the browser without WebView2, room
# for its window with it, the page drawn by the game on a Mac) and Browse poses downloads
# (WinHTTP past the runtime's socket filter).
"$CC" -O2 -Wall -shared -s $REPRO -o "$OUT/dlls/rebornmf.dll" \
    src/rebornmf/rebornmf.c src/rebornmf/livestream.c src/rebornmf/d3dbridge.c src/rebornmf/wasd.c \
    src/rebornmf/texlimit.c src/rebornmf/tvscratch.c src/rebornmf/social.c src/rebornmf/wv2mirror.c \
    src/rebornmf/winhttp.c src/rebornmf/httpstream.c \
    src/rebornmf/rebornmf.def \
    -lmfplat -lmfuuid -lole32 -loleaut32 -lwinhttp -lws2_32 -luuid -ldxguid -lgdi32

cp tv/reborn_tv_helper.py "$OUT/tv/"
cp tools/m3dr_tool.py "$OUT/tools/"
# Patchers before 1.2.0 update themselves only from the copy in the patch.
cp m3dr-patcher "$OUT/"
# The patch's manifest also carries the checksums of the Wine DLLs built here;
# the patchers check the DLLs against them.
python3 -c 'import json, sys
m = json.load(open("manifest.json"))
m["ntdll"]["sha256"] = sys.argv[1]
m["mmdevapi"]["sha256"] = sys.argv[2]
with open(sys.argv[3], "w") as f:
    json.dump(m, f, indent=2)
    f.write("\n")' "$(sha256 "$OUT/dlls/ntdll.dll")" "$(sha256 "$OUT/dlls/mmdevapi.dll")" "$OUT/manifest.json"
chmod +x "$OUT/m3dr-patcher" "$OUT/tv/reborn_tv_helper.py" "$OUT/tools/m3dr_tool.py"
echo "$VERSION" >"$OUT/VERSION"

tar --sort=name --owner=0 --group=0 --numeric-owner --mtime=@0 -C build -czf dist/m3dr-linux-patch.tar.gz m3dr-linux-patch
(cd dist && sha256sum m3dr-linux-patch.tar.gz >m3dr-linux-patch.tar.gz.sha256)
cp m3dr-patcher macos/m3dr-patcher-macos dist/
chmod +x dist/m3dr-patcher dist/m3dr-patcher-macos
(cd dist && sha256sum m3dr-patcher >m3dr-patcher.sha256 && sha256sum m3dr-patcher-macos >m3dr-patcher-macos.sha256)
echo "built patch $VERSION:"
ls -l "$OUT/dlls" dist
sha256sum "$OUT/dlls/ntdll.dll" "$OUT/dlls/mmdevapi.dll"
