#!/usr/bin/env bash
# Build Windows x64 release artifacts for uvcat on a Linux host:
#   dist/uvcat-<ver>-windows-x64.zip        (portable)
#   dist/uvcat-<ver>-windows-x64-setup.exe  (Inno Setup installer)
#
# Toolchain: MinGW-w64 cross compiler (POSIX threads, msvcrt), libuvcpp 1.16.0
# rebuilt for this toolchain by build_libuvcpp_win.sh (the published
# libuvcpp-*-mingw-x64.zip is UCRT-built and must not be mixed with msvcrt
# uvcat.exe), Inno Setup 6.7.4 (compiled under Wine).
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
VERSION=$(tr -d '[:space:]' < "$ROOT/VERSION")
DIST_DIR="${DIST_DIR:-$ROOT/dist}"
WIN_BUILD="${WIN_BUILD:-$ROOT/build-win}"
MINGW64_ROOT="${MINGW64_ROOT:-/tmp/mingw64-root}"
WIN_DEPS_CACHE="${WIN_DEPS_CACHE:-/tmp/uvcat-win-deps}"
STAGE="$WIN_BUILD/pkgroot/uvcat"
UVCPP_VERSION="${UVCPP_VERSION:-1.16.0}"
INNO_VERSION="${INNO_VERSION:-6.7.4}"
INNO_DIR="${INNO_DIR:-/tmp/innosetup}"
INNO_INSTALLER_CACHE="$WIN_DEPS_CACHE/innosetup-${INNO_VERSION}.exe"
ISCC="${ISCC:-$INNO_DIR/ISCC.exe}"

log() { printf '[build_windows] %s\n' "$*"; }
die() { printf '[build_windows] ERROR: %s\n' "$*" >&2; exit 1; }

to_win_path() {
  printf 'Z:%s' "$1" | sed 's|/|\\|g'
}

# --- 1. Toolchain -----------------------------------------------------------
if [ ! -x "$MINGW64_ROOT/usr/bin/x86_64-w64-mingw32-g++-posix" ]; then
  log "MinGW-w64 cross toolchain not found at $MINGW64_ROOT; downloading Debian/Ubuntu packages"
  command -v apt-get >/dev/null || die "need apt-get to fetch MinGW packages (or pre-populate MINGW64_ROOT)"
  DEBS="$WIN_DEPS_CACHE/mingw-debs"
  mkdir -p "$DEBS" "$MINGW64_ROOT"
  (
    cd "$DEBS"
    apt-get download \
      binutils-mingw-w64-x86-64 \
      g++-mingw-w64-x86-64-posix \
      gcc-mingw-w64-base \
      gcc-mingw-w64-x86-64-posix \
      gcc-mingw-w64-x86-64-posix-runtime \
      mingw-w64-common \
      mingw-w64-x86-64-dev \
      libz-mingw-w64-dev
  ) || die "apt-get download failed"
  for f in "$DEBS"/*.deb; do dpkg-deb -x "$f" "$MINGW64_ROOT"; done
fi
[ -x "$MINGW64_ROOT/usr/bin/x86_64-w64-mingw32-g++-posix" ] || die "MinGW-w64 toolchain incomplete"
Z_INCLUDE="$MINGW64_ROOT/usr/x86_64-w64-mingw32/include"
Z_LIB="$MINGW64_ROOT/usr/x86_64-w64-mingw32/lib/libz.a"
[ -f "$Z_LIB" ] || die "missing Windows libz.a"

# --- 2. libuvcpp for this toolchain (msvcrt) -------------------------------
# Do not download the prebuilt libuvcpp-*-mingw-x64.zip: it is UCRT-built and
# mixing it with the msvcrt uvcat.exe crashes with 0xC0000005 during startup.
UVCPP_WIN_ROOT="${UVCPP_WIN_ROOT:-$WIN_DEPS_CACHE/libuvcpp/libuvcpp-${UVCPP_VERSION}-mingw64-msvcrt}"
if [ ! -f "$UVCPP_WIN_ROOT/lib/libuvcpp.dll.a" ]; then
  log "building libuvcpp ${UVCPP_VERSION} with the same msvcrt toolchain"
  MINGW64_ROOT="$MINGW64_ROOT" UVCPP_WIN_ROOT="$UVCPP_WIN_ROOT" UVCPP_VERSION="$UVCPP_VERSION" \
    bash "$SCRIPT_DIR/build_libuvcpp_win.sh"
fi
[ -f "$UVCPP_WIN_ROOT/lib/libuvcpp.dll.a" ] || die "libuvcpp Windows package incomplete"

# --- 3. Cross-compile -------------------------------------------------------
log "configuring Windows build in $WIN_BUILD"
mkdir -p "$WIN_BUILD"
env -u UVCPP_ROOT -u LD_LIBRARY_PATH \
  PKG_CONFIG_LIBDIR="$UVCPP_WIN_ROOT/lib/pkgconfig" \
  PKG_CONFIG_PATH="" \
  cmake -S "$ROOT" -B "$WIN_BUILD" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$SCRIPT_DIR/toolchain-mingw64.cmake" \
    -DMINGW64_ROOT="$MINGW64_ROOT" \
    -DUVCPP_ROOT="$UVCPP_WIN_ROOT" \
    -DZLIB_INCLUDE_DIR="$Z_INCLUDE" \
    -DZLIB_LIBRARY="$Z_LIB"
env -u UVCPP_ROOT -u LD_LIBRARY_PATH cmake --build "$WIN_BUILD" -j"$(nproc)"
[ -f "$WIN_BUILD/uvcat.exe" ] || die "uvcat.exe was not produced"

# --- 4. Stage portable tree -------------------------------------------------
log "staging into $STAGE"
rm -rf "$STAGE"
mkdir -p "$STAGE/bin"
cp -f "$WIN_BUILD/uvcat.exe" "$STAGE/uvcat.exe"
[ -f "$WIN_BUILD/uvcat-verify.exe" ] && cp -f "$WIN_BUILD/uvcat-verify.exe" "$STAGE/uvcat-verify.exe"
cp -f "$SCRIPT_DIR/uvcat-run.bat" "$STAGE/uvcat-run.bat"
cp -f "$SCRIPT_DIR/WINDOWS-NOTES.txt" "$STAGE/WINDOWS-NOTES.txt"
cp -a "$ROOT/web" "$STAGE/web"
# 效果参考页不进入发布包
rm -f "$STAGE/web/reference.html"
# 防止打包陈旧前端：构建产物必须含当前版本与关键 UI 功能
WEB_JS=$(ls "$STAGE"/web/assets/index-*.js 2>/dev/null | head -1 || true)
[ -n "$WEB_JS" ] || die "缺少前端构建产物 web/assets/index-*.js（请先执行 npm --prefix frontend run build）"
grep -q "v$VERSION" "$WEB_JS" || die "前端构建产物版本不是 v$VERSION，疑似 web/ 未更新（请先执行 npm --prefix frontend run build）"
for marker in '流式查询' '会话初始化 SQL'; do
  grep -q "$marker" "$WEB_JS" || die "前端构建产物缺少「$marker」，疑似 web/ 未更新（请先执行 npm --prefix frontend run build）"
done
cp -f "$ROOT/README.md" "$ROOT/CHANGELOG.md" "$ROOT/LICENSE" "$STAGE/"
cp -f "$UVCPP_WIN_ROOT/bin/libuvcpp.dll" "$STAGE/libuvcpp.dll"
WINPTHREAD="$MINGW64_ROOT/usr/x86_64-w64-mingw32/lib/libwinpthread-1.dll"
[ -f "$WINPTHREAD" ] || WINPTHREAD=$(find "$MINGW64_ROOT" -name libwinpthread-1.dll | head -1)
[ -f "$WINPTHREAD" ] || die "missing libwinpthread-1.dll in toolchain"
cp -f "$WINPTHREAD" "$STAGE/libwinpthread-1.dll"
# MySQL (MariaDB Connector/C) 与 PostgreSQL libpq 客户端库：安装包/便携包直接随附
cp -f "$SCRIPT_DIR/third_party/mariadb/libmariadb.dll" "$STAGE/libmariadb.dll"
for f in libpq.dll libssl-4-x64.dll libcrypto-4-x64.dll libintl-8.dll libiconv-2.dll; do
  cp -f "$SCRIPT_DIR/third_party/postgresql/$f" "$STAGE/$f"
done

rmdir "$STAGE/bin" 2>/dev/null || true

# Verify the recursive import closure of every bundled PE (exe + DLLs).
is_system_dll() {
  case "${1,,}" in
    kernel32.dll|user32.dll|gdi32.dll|winspool.drv|shell32.dll|ole32.dll|\
    oleaut32.dll|uuid.dll|comdlg32.dll|advapi32.dll|ws2_32.dll|msvcrt.dll|\
    ucrtbase.dll|api-ms-win-*.dll|ntdll.dll|bcrypt.dll|iphlpapi.dll|\
    crypt32.dll|dbghelp.dll|userenv.dll|rpcrt4.dll|setupapi.dll|psapi.dll|\
    oleacc.dll|winmm.dll|version.dll|shlwapi.dll|secur32.dll|wldap32.dll) return 0 ;;
    *) return 1 ;;
  esac
}
declare -A seen=()
queue=("$STAGE"/*.exe "$STAGE"/*.dll)
while [ "${#queue[@]}" -gt 0 ]; do
  f="${queue[0]}"; queue=("${queue[@]:1}")
  [ -f "$f" ] || continue
  base=$(basename "$f")
  [ -n "${seen[${base,,}]:-}" ] && continue
  seen[${base,,}]=1
  while IFS= read -r dll; do
    [ -n "$dll" ] || continue
    is_system_dll "$dll" && continue
    found=""
    for cand in "$STAGE"/*; do
      [ -f "$cand" ] || continue
      if [ "$(basename "$cand" | tr '[:upper:]' '[:lower:]')" = "${dll,,}" ]; then
        found="$cand"; break
      fi
    done
    [ -n "$found" ] || die "unbundled DLL dependency '$dll' imported by $base"
    if [ -z "${seen[${dll,,}]:-}" ]; then
      queue+=("$found")
    fi
  done < <(objdump -p "$f" | awk '/DLL Name:/ {print $3}')
done

# CRT consistency: uvcat.exe and libuvcpp.dll must use the same C runtime
# (both msvcrt or both UCRT). Mixed runtimes crash with access violation when
# C++ objects cross the DLL boundary.
crt_family() {
  objdump -p "$1" | awk '
    tolower($1) == "dll" && tolower($2) == "name:" {
      d = tolower($3)
      if (!fam && d ~ /^msvcrt/) fam = "msvcrt"
      if (!fam && d ~ /^(ucrtbase|api-ms-win-crt)/) fam = "ucrt"
    }
    END { if (fam) print fam }
  '
}
UVCAT_CRT=$(crt_family "$STAGE/uvcat.exe" || true)
UVCPP_CRT=$(crt_family "$STAGE/libuvcpp.dll" || true)
if [ -n "$UVCAT_CRT" ] && [ -n "$UVCPP_CRT" ] && [ "$UVCAT_CRT" != "$UVCPP_CRT" ]; then
  die "CRT mismatch: uvcat.exe imports $UVCAT_CRT but libuvcpp.dll imports $UVCPP_CRT"
fi
log "CRT check: uvcat.exe=$UVCAT_CRT libuvcpp.dll=$UVCPP_CRT"

# --- 5. Portable zip --------------------------------------------------------
mkdir -p "$DIST_DIR"
ZIP="$DIST_DIR/uvcat-${VERSION}-windows-x64.zip"
log "creating $ZIP"
rm -f "$ZIP"
(cd "$STAGE" && zip -q -r -9 "$ZIP" .)

# --- 6. Inno Setup installer ------------------------------------------------
if [ ! -f "$ISCC" ]; then
  mkdir -p "$INNO_DIR"
  if [ ! -f "$INNO_INSTALLER_CACHE" ]; then
    mkdir -p "$WIN_DEPS_CACHE"
    log "downloading Inno Setup $INNO_VERSION"
    URL="https://gh-proxy.com/https://github.com/jrsoftware/issrc/releases/download/is-${INNO_VERSION//./_}/innosetup-${INNO_VERSION}.exe"
    if ! curl -fL --retry 3 --connect-timeout 20 --max-time 600 -o "$INNO_INSTALLER_CACHE" "$URL"; then
      URL="https://github.com/jrsoftware/issrc/releases/download/is-${INNO_VERSION//./_}/innosetup-${INNO_VERSION}.exe"
      log "retrying $URL"
      curl -fL --retry 3 --connect-timeout 20 --max-time 600 -o "$INNO_INSTALLER_CACHE" "$URL"
    fi
  fi
  export WINEPREFIX="${WINEPREFIX:-$HOME/.wine-uvcat}" WINEDEBUG="${WINEDEBUG:--all}"
  WIN_INNO_DIR=$(to_win_path "$INNO_DIR")
  log "installing Inno Setup into $INNO_DIR via wine"
  wine "$INNO_INSTALLER_CACHE" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART "/DIR=$WIN_INNO_DIR"
fi
[ -f "$ISCC" ] || die "ISCC.exe not found at $ISCC"

SETUP="$DIST_DIR/uvcat-${VERSION}-windows-x64-setup.exe"
log "compiling installer $SETUP"
export WINEPREFIX="${WINEPREFIX:-$HOME/.wine-uvcat}" WINEDEBUG="${WINEDEBUG:--all}"
wine "$ISCC" \
  "/DAppVersion=$VERSION" \
  "/DStageDir=$(to_win_path "$STAGE")" \
  "/DOutputDir=$(to_win_path "$DIST_DIR")" \
  "$(to_win_path "$SCRIPT_DIR/uvcat.iss")"
[ -s "$SETUP" ] || die "installer was not produced"

(
  cd "$DIST_DIR"
  files=$(ls uvcat-"$VERSION"-windows-x64*.zip uvcat-"$VERSION"-windows-x64*.exe 2>/dev/null | LC_ALL=C sort)
  sha256sum $files > sha256sums-windows.txt
)
log "done:"
ls -lh "$ZIP" "$SETUP" "$DIST_DIR/sha256sums-windows.txt"
