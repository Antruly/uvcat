#!/usr/bin/env bash
# Build Windows x64 Windows 7 SP1 release artifacts for uvcat on a Linux host:
#   dist/uvcat-<ver>-windows-x64-win7.zip        (portable)
#   dist/uvcat-<ver>-windows-x64-win7-setup.exe  (Inno Setup installer)
#
# Toolchain: MinGW-w64 GCC 8.1 (Windows-native exe under Wine), Windows 7 floor
# (_WIN32_WINNT=0x0601), libuvcpp 1.16.0 Win7 build with DB module enabled,
# Inno Setup 6.2.2 (Win7-compatible installer engine).
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
VERSION=$(tr -d '[:space:]' < "$ROOT/VERSION")
DIST_DIR="${DIST_DIR:-$ROOT/dist}"
WIN7_BUILD="${WIN7_BUILD:-$ROOT/build-win7}"
STAGE="$WIN7_BUILD/pkgroot/uvcat"
WIN7_TOOL_ROOT="${WIN7_TOOL_ROOT:-/tmp/win7tool/mingw64}"
WIN7_BIN_DIR="${WIN7_BIN_DIR:-/tmp/win7bin}"
WIN_DEPS_CACHE="${WIN_DEPS_CACHE:-/tmp/uvcat-win-deps}"
UVCPP_WIN7_ROOT="${UVCPP_WIN7_ROOT:-/tmp/libuvcpp-win7-install}"
INNO_VERSION="${INNO_VERSION:-6.2.2}"
INNO_DIR="${INNO_DIR:-/tmp/innosetup-${INNO_VERSION}}"
INNO_INSTALLER_CACHE="$WIN_DEPS_CACHE/innosetup-${INNO_VERSION}.exe"
ISCC="${ISCC:-$INNO_DIR/ISCC.exe}"
Z_PC_DIR="$WIN7_BUILD/pkgconfig"

log() { printf '[build_windows_win7] %s\n' "$*"; }
die() { printf '[build_windows_win7] ERROR: %s\n' "$*" >&2; exit 1; }

to_win_path() {
  printf 'Z:%s' "$1" | sed 's|/|\\|g'
}

# --- 1. Toolchain wrappers --------------------------------------------------
[ -x "$WIN7_TOOL_ROOT/bin/gcc.exe" ] || die "GCC 8.1 toolchain not found at $WIN7_TOOL_ROOT"
mkdir -p "$WIN7_BIN_DIR"
cp -f "$SCRIPT_DIR/wine-mingw-wrapper.py" "$WIN7_BIN_DIR/x86_64-w64-mingw32-gcc"
chmod +x "$WIN7_BIN_DIR/x86_64-w64-mingw32-gcc"
for n in g++ c++ ar ranlib windres nm strip objdump dlltool ld as gcc-8.1.0; do
  ln -sf x86_64-w64-mingw32-gcc "$WIN7_BIN_DIR/x86_64-w64-mingw32-$n"
done
export WIN7_TOOL_ROOT WIN7_WRAPPER_DIR="$WIN7_BIN_DIR"

# --- 2. libuvcpp 1.16.0 Win7 package with DB module -------------------------
if [ ! -f "$UVCPP_WIN7_ROOT/lib/libuvcpp.dll.a" ] || \
   [ ! -f "$UVCPP_WIN7_ROOT/include/db/uvcpp_db.h" ] || \
   ! nm "$UVCPP_WIN7_ROOT/lib/libuvcpp.dll.a" 2>/dev/null | grep 'uvcpp_db' >/dev/null; then
  log "Win7 libuvcpp package incomplete at $UVCPP_WIN7_ROOT; rebuilding from v1.16.0 source"
  UVCPP_WIN7_ROOT="$UVCPP_WIN7_ROOT" WIN7_TOOL_ROOT="$WIN7_TOOL_ROOT" \
    WIN7_BIN_DIR="$WIN7_BIN_DIR" "$SCRIPT_DIR/build_libuvcpp_win7.sh"
fi
[ -f "$UVCPP_WIN7_ROOT/bin/libuvcpp.dll" ] || die "missing libuvcpp.dll"
[ -f "$UVCPP_WIN7_ROOT/bin/libuv.dll" ] || die "missing libuv.dll"
if objdump -p "$UVCPP_WIN7_ROOT/bin/libuvcpp.dll" | grep -Ei 'zlib1.*\.dll' >/dev/null; then
  die "libuvcpp.dll imports zlib1*.dll; rebuild libuvcpp with static zlib"
fi
objdump -p "$UVCPP_WIN7_ROOT/bin/libuvcpp.dll" | grep 'uvcpp_db' >/dev/null || die "libuvcpp.dll lacks DB exports"
if objdump -p "$UVCPP_WIN7_ROOT/bin/libuvcpp.dll" | grep -Ei 'GetSystemTimePreciseAsFileTime|SetThreadDescription|GetDpiForWindow|CreateFile2' >/dev/null; then
  die "libuvcpp.dll imports Win8+/Win10-only API"
fi

mkdir -p "$Z_PC_DIR"
cat > "$Z_PC_DIR/zlib.pc" <<EOF
prefix=$WIN7_TOOL_ROOT
libdir=\${prefix}/x86_64-w64-mingw32/lib
includedir=\${prefix}/x86_64-w64-mingw32/include
Name: zlib
Description: zlib
Version: 1.2.11
Libs: -L\${libdir} -lz
Cflags: -I\${includedir}
EOF
Z_LIB="$WIN7_TOOL_ROOT/x86_64-w64-mingw32/lib/libz.a"
Z_INCLUDE="$WIN7_TOOL_ROOT/x86_64-w64-mingw32/include"
[ -f "$Z_LIB" ] && [ -f "$Z_INCLUDE/zlib.h" ] || die "missing Windows zlib in toolchain"

# --- 3. Cross-compile uvcat -------------------------------------------------
log "configuring Win7 build in $WIN7_BUILD"
mkdir -p "$WIN7_BUILD"
env -u UVCPP_ROOT -u LD_LIBRARY_PATH -u WINEPATH \
  PKG_CONFIG_LIBDIR="$UVCPP_WIN7_ROOT/lib/pkgconfig:$Z_PC_DIR" \
  PKG_CONFIG_PATH="" \
  cmake -S "$ROOT" -B "$WIN7_BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$SCRIPT_DIR/toolchain-mingw64-win7.cmake" \
    -DUVCPP_ROOT="$UVCPP_WIN7_ROOT" \
    -DZLIB_INCLUDE_DIR="$Z_INCLUDE" \
    -DZLIB_LIBRARY="$Z_LIB"
env -u UVCPP_ROOT -u LD_LIBRARY_PATH -u WINEPATH \
  cmake --build "$WIN7_BUILD" -j"$(nproc)" --target uvcat uvcat-verify
[ -f "$WIN7_BUILD/uvcat.exe" ] || die "uvcat.exe was not produced"
[ -f "$WIN7_BUILD/uvcat-verify.exe" ] || die "uvcat-verify.exe was not produced"

# --- 4. Stage portable tree with complete runtime DLL closure ---------------
log "staging into $STAGE"
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp -f "$WIN7_BUILD/uvcat.exe" "$STAGE/uvcat.exe"
cp -f "$WIN7_BUILD/uvcat-verify.exe" "$STAGE/uvcat-verify.exe"
cp -f "$SCRIPT_DIR/uvcat-run.bat" "$STAGE/uvcat-run.bat"
cp -f "$SCRIPT_DIR/WINDOWS-NOTES-win7.txt" "$STAGE/WINDOWS-NOTES.txt"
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
cp -f "$UVCPP_WIN7_ROOT/bin/libuvcpp.dll" "$STAGE/libuvcpp.dll"
cp -f "$UVCPP_WIN7_ROOT/bin/libuv.dll" "$STAGE/libuv.dll"
WINPTHREAD="$WIN7_TOOL_ROOT/x86_64-w64-mingw32/lib/libwinpthread-1.dll"
[ -f "$WINPTHREAD" ] || WINPTHREAD=$(find "$WIN7_TOOL_ROOT" -name libwinpthread-1.dll | head -1)
[ -f "$WINPTHREAD" ] || die "missing libwinpthread-1.dll in toolchain"
cp -f "$WINPTHREAD" "$STAGE/libwinpthread-1.dll"
# MySQL (MariaDB Connector/C) 与 PostgreSQL libpq 客户端库：安装包/便携包直接随附
cp -f "$SCRIPT_DIR/third_party/mariadb/libmariadb.dll" "$STAGE/libmariadb.dll"
for f in libpq.dll libssl-4-x64.dll libcrypto-4-x64.dll libintl-8.dll libiconv-2.dll; do
  cp -f "$SCRIPT_DIR/third_party/postgresql/$f" "$STAGE/$f"
done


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

log "checking recursive PE import closure and Win7 API imports"
declare -A seen=()
queue=("$STAGE"/*.exe "$STAGE"/*.dll)
while [ "${#queue[@]}" -gt 0 ]; do
  f="${queue[0]}"; queue=("${queue[@]:1}")
  [ -f "$f" ] || continue
  base=$(basename "$f")
  [ -n "${seen[${base,,}]:-}" ] && continue
  seen[${base,,}]=1
  if objdump -p "$f" | grep -Ei 'GetSystemTimePreciseAsFileTime|SetThreadDescription|GetDpiForWindow|CreateFile2' >/dev/null; then
    die "$base imports a Win8+/Win10-only API"
  fi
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
    if [ -z "$found" ]; then
      die "unbundled DLL dependency '$dll' imported by $base"
    fi
    if [ -z "${seen[${dll,,}]:-}" ]; then
      queue+=("$found")
    fi
  done < <(objdump -p "$f" | awk '/DLL Name:/ {print $3}')
done

# --- 5. Portable zip --------------------------------------------------------
mkdir -p "$DIST_DIR"
ZIP="$DIST_DIR/uvcat-${VERSION}-windows-x64-win7.zip"
log "creating $ZIP"
rm -f "$ZIP"
(cd "$STAGE" && zip -q -r -9 "$ZIP" .)

# --- 6. Inno Setup installer (Win7-compatible 6.2.2) ------------------------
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

SETUP="$DIST_DIR/uvcat-${VERSION}-windows-x64-win7-setup.exe"
log "compiling installer $SETUP"
export WINEPREFIX="${WINEPREFIX:-$HOME/.wine-uvcat}" WINEDEBUG="${WINEDEBUG:--all}"
wine "$ISCC" \
  "/DAppVersion=$VERSION" \
  "/DStageDir=$(to_win_path "$STAGE")" \
  "/DOutputDir=$(to_win_path "$DIST_DIR")" \
  "/DOutputBaseName=uvcat-${VERSION}-windows-x64-win7-setup" \
  "/DArchAllowed=x64" \
  "$(to_win_path "$SCRIPT_DIR/uvcat.iss")"
[ -s "$SETUP" ] || die "installer was not produced"
if objdump -p "$SETUP" | grep -Ei 'GetSystemTimePreciseAsFileTime|SetThreadDescription|GetDpiForWindow|CreateFile2' >/dev/null; then
  die "Win7 installer imports a Win8+/Win10-only API"
fi

# --- 7. Checksums (all Windows artifacts) -----------------------------------
(
  cd "$DIST_DIR"
  files=$(ls uvcat-"$VERSION"-windows-x64*.zip uvcat-"$VERSION"-windows-x64*.exe 2>/dev/null | LC_ALL=C sort)
  sha256sum $files > sha256sums-windows.txt
)
log "done:"
ls -lh "$ZIP" "$SETUP" "$DIST_DIR/sha256sums-windows.txt"
