#!/usr/bin/env bash
# Makes an AppImage of an installed Linux package (cmake --install: bin/, lib/, share/), as CI's
# linux-x86_64 and linux-arm64-vr packages do:
#
#   tools/release/appimage.sh <installed package folder> <out.AppImage>
#
# The AppImage runs bin/<game> from inside it (the package's lib/, the OpenXR loader of a VR build,
# found by the game's run path). appimagetool and the AppImage runtime are fetched at pinned
# releases and checked against their SHA-256; they are kept in APPIMAGE_CACHE (default: a folder
# beside the output). Makes an AppImage for the machine it runs on (x86_64 or aarch64 Linux); no
# FUSE needed.
set -euo pipefail

[ $# -eq 2 ] || { sed -n '2,12p' "$0"; exit 2; }
PKG="$(cd "$1" && pwd)"
OUT="$2"
case "$(uname -m)" in
  x86_64|amd64)
    ARCH=x86_64
    TOOL_SHA=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
    RUNTIME_SHA=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d ;;
  aarch64|arm64)
    ARCH=aarch64
    TOOL_SHA=f0837e7448a0c1e4e650a93bb3e85802546e60654ef287576f46c71c126a9158
    RUNTIME_SHA=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444 ;;
  *) echo "appimage.sh: only x86_64 and aarch64 are set up" >&2; exit 1 ;;
esac
TOOL_URL=https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-$ARCH.AppImage
RUNTIME_URL=https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-$ARCH

CACHE="${APPIMAGE_CACHE:-$(dirname "$OUT")/.appimage-tools}"
mkdir -p "$CACHE"
fetch() { # url sha256 file
  if [ ! -f "$3" ] || ! echo "$2  $3" | sha256sum -c --quiet - 2>/dev/null; then
    curl -fsSL -o "$3.part" "$1"
    echo "$2  $3.part" | sha256sum -c --quiet -
    mv "$3.part" "$3"
  fi
}
fetch "$TOOL_URL" "$TOOL_SHA" "$CACHE/appimagetool-$ARCH.AppImage"
fetch "$RUNTIME_URL" "$RUNTIME_SHA" "$CACHE/runtime-$ARCH"
chmod +x "$CACHE/appimagetool-$ARCH.AppImage"

# The game: the one program in bin/ with a .desktop file of its name.
GAME=""
for d in "$PKG"/share/applications/*.desktop; do
  n="$(basename "$d" .desktop)"
  [ -x "$PKG/bin/$n" ] && GAME="$n"
done
[ -n "$GAME" ] || { echo "appimage.sh: no bin/<game> with share/applications/<game>.desktop in $PKG" >&2; exit 1; }

APPDIR="$(mktemp -d)/$GAME.AppDir"
trap 'rm -rf "$(dirname "$APPDIR")"' EXIT
mkdir -p "$APPDIR/usr"
cp -a "$PKG/bin" "$PKG/share" "$APPDIR/usr/"
[ -d "$PKG/lib" ] && cp -a "$PKG/lib" "$APPDIR/usr/"
cp "$PKG/share/applications/$GAME.desktop" "$APPDIR/$GAME.desktop"
cp "$PKG"/share/icons/hicolor/*/apps/"$GAME.png" "$APPDIR/$GAME.png"
printf '#!/bin/sh\nHERE="$(dirname "$(readlink -f "$0")")"\nexec "$HERE/usr/bin/%s" "$@"\n' "$GAME" > "$APPDIR/AppRun"
chmod +x "$APPDIR/AppRun"

rm -f "$OUT"
APPIMAGE_EXTRACT_AND_RUN=1 ARCH=$ARCH "$CACHE/appimagetool-$ARCH.AppImage" --no-appstream \
  --runtime-file "$CACHE/runtime-$ARCH" "$APPDIR" "$OUT"
echo "$OUT"
