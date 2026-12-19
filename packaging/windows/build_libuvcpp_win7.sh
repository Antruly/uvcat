#!/usr/bin/env bash
# Build libuvcpp v1.16.0 for Windows 7 x64 (MinGW-w64 GCC 8.1) with the
# database module enabled. The official v1.16.0 win7 asset is built with
# UVCPP_ENABLE_DB=OFF (no include/db headers and no uvcpp_db exports), so
# uvcat cannot link against it. This script rebuilds the same source tag with
# DB + web modules, Win7 floor (UVCPP_WIN7=0x0601), static zlib/libuv and
# runtime-loaded DB client libraries.
#
# Output prefix: $UVCPP_WIN7_ROOT (default /tmp/libuvcpp-win7-install)
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
UVCPP_VERSION="${UVCPP_VERSION:-1.16.0}"
WORK_DIR="${WIN7_UVCPP_WORK:-/tmp/uvcat-win7-uvcpp}"
DEPS_DIR="$WORK_DIR/deps"
UVCPP_SRC="${LIBUVCPP_SRC:-$WORK_DIR/libuvcpp-$UVCPP_VERSION}"
BUILD_DIR="${WIN7_UVCPP_BUILD:-$WORK_DIR/build}"
PREFIX="${UVCPP_WIN7_ROOT:-/tmp/libuvcpp-win7-install}"
WIN7_TOOL_ROOT="${WIN7_TOOL_ROOT:-/tmp/win7tool/mingw64}"
WIN7_BIN_DIR="${WIN7_BIN_DIR:-/tmp/win7bin}"
SEVENZIP="${SEVENZIP:-$(command -v 7z || command -v 7za || true)}"
if [ -z "$SEVENZIP" ] && [ -x /tmp/p7zip/root/usr/lib/7zip/7z ]; then SEVENZIP=/tmp/p7zip/root/usr/lib/7zip/7z; fi

log() { printf '[build_libuvcpp_win7] %s\n' "$*"; }
die() { printf '[build_libuvcpp_win7] ERROR: %s\n' "$*" >&2; exit 1; }

[ -x "$WIN7_TOOL_ROOT/bin/gcc.exe" ] || die "GCC 8.1 toolchain not found at $WIN7_TOOL_ROOT (extract mingw64-gcc8.1.0-toolchain.7z there)"
[ -n "$SEVENZIP" ] || die "7z not found; set SEVENZIP=/path/to/7z"

# --- Wine wrappers ----------------------------------------------------------
mkdir -p "$WIN7_BIN_DIR"
cp -f "$SCRIPT_DIR/wine-mingw-wrapper.py" "$WIN7_BIN_DIR/x86_64-w64-mingw32-gcc"
chmod +x "$WIN7_BIN_DIR/x86_64-w64-mingw32-gcc"
for n in g++ c++ ar ranlib windres nm strip objdump dlltool ld as gcc-8.1.0; do
  ln -sf x86_64-w64-mingw32-gcc "$WIN7_BIN_DIR/x86_64-w64-mingw32-$n"
done
export WIN7_TOOL_ROOT WIN7_WRAPPER_DIR="$WIN7_BIN_DIR"

# --- Source (pinned tag) ----------------------------------------------------
if [ ! -f "$UVCPP_SRC/CMakeLists.txt" ]; then
  log "cloning libuvcpp v$UVCPP_VERSION into $UVCPP_SRC"
  mkdir -p "$WORK_DIR"
  git clone --depth 1 --branch "v$UVCPP_VERSION" \
    https://github.com/Antruly/libuvcpp.git "$UVCPP_SRC"
fi

# --- Dependencies -----------------------------------------------------------
mkdir -p "$DEPS_DIR/msys-headers"
OPENSSL_ARCHIVE="$DEPS_DIR/openssl-1.1.1w-mingw64.7z"
if [ ! -f "$OPENSSL_ARCHIVE" ]; then
  log "downloading OpenSSL 1.1.1w mingw64"
  URL="https://github.com/Antruly/libuvcpp/releases/download/v1.8.3/openssl-1.1.1w-mingw64.7z"
  curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$OPENSSL_ARCHIVE" "$URL" || \
    curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$OPENSSL_ARCHIVE" "https://gh-proxy.com/$URL"
fi
OPENSSL_PREFIX="$DEPS_DIR/openssl-prefix/openssl-x64"
if [ ! -f "$OPENSSL_PREFIX/lib/libssl.a" ]; then
  mkdir -p "$DEPS_DIR/openssl-prefix"
  "$SEVENZIP" x -y "-o$DEPS_DIR/openssl-prefix" "$OPENSSL_ARCHIVE" >/dev/null
fi
[ -f "$OPENSSL_PREFIX/lib/libssl.a" ] || die "OpenSSL extraction failed"

fetch_msys_header_pkg() {
  local pkg="$1" dst="$DEPS_DIR/msys-headers"
  if [ ! -f "$dst/.ok-$pkg" ]; then
    log "downloading $pkg (headers only)"
    curl -fL --retry 3 --connect-timeout 20 --max-time 300 \
      -o "$DEPS_DIR/$pkg" "https://repo.msys2.org/mingw/mingw64/$pkg"
    tar --zstd -xf "$DEPS_DIR/$pkg" -C "$dst"
    touch "$dst/.ok-$pkg"
  fi
}
fetch_msys_header_pkg "mingw-w64-x86_64-libmariadbclient-3.4.11-1-any.pkg.tar.zst"
fetch_msys_header_pkg "mingw-w64-x86_64-mongo-c-driver-2.5.10-1-any.pkg.tar.zst"
fetch_msys_header_pkg "mingw-w64-x86_64-postgresql-18.7-2-any.pkg.tar.zst"
fetch_msys_header_pkg "mingw-w64-x86_64-unixodbc-2.3.14-1-any.pkg.tar.zst"
MSYS_INC="$DEPS_DIR/msys-headers/mingw64/include"
for h in mysql/mysql.h libpq-fe.h mongoc/mongoc.h bson/bson.h unixodbc/sql.h; do
  [ -f "$MSYS_INC/$h" ] || die "missing header $MSYS_INC/$h"
done

# --- Configure / build / install -------------------------------------------
rm -rf "$BUILD_DIR"
env -u UVCPP_ROOT -u LD_LIBRARY_PATH -u WINEPATH \
  PKG_CONFIG_LIBDIR="" PKG_CONFIG_PATH="" \
  WIN7_WRAPPER_DIR="$WIN7_BIN_DIR" \
  cmake -S "$UVCPP_SRC" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DCMAKE_TOOLCHAIN_FILE="$SCRIPT_DIR/toolchain-mingw64-win7.cmake" \
    -DUVCPP_FEATURES=full \
    -DUVCPP_REQUIRE_FEATURES='net;ssl;web-server;web-client;web-ws;web-static;http-compress;webapp;db' \
    -DUVCPP_WINVER=0x0601 \
    -DUVCPP_BUILD_TESTS=OFF \
    -DUVCPP_STATIC_RUNTIME=ON \
    -DBUILD_SHARED_LIBS=OFF \
    -DUVCPP_BUILD_SHARED=ON \
    -DUVCPP_BUILD_STATIC=OFF \
    -DUVCPP_BUILD_LIBUV_FROM_SOURCE=ON \
    -DLIBUV_VERSION=v1.40.0 \
    -DZLIB_LIBRARY="$WIN7_TOOL_ROOT/x86_64-w64-mingw32/lib/libz.a" \
    -DZLIB_INCLUDE_DIR="$WIN7_TOOL_ROOT/x86_64-w64-mingw32/include" \
    -DOPENSSL_ROOT_DIR="$OPENSSL_PREFIX" \
    -DOPENSSL_INCLUDE_DIR="$OPENSSL_PREFIX/include" \
    -DOPENSSL_SSL_LIBRARY="$OPENSSL_PREFIX/lib/libssl.a" \
    -DOPENSSL_CRYPTO_LIBRARY="$OPENSSL_PREFIX/lib/libcrypto.a" \
    -DOPENSSL_USE_STATIC_LIBS=ON \
    -DUVCPP_ENABLE_DB=ON \
    -DUVCPP_DB_SQLITE_FROM_SOURCE=ON \
    -DUVCPP_ENABLE_DB_MYSQL=ON \
    -DUVCPP_ENABLE_DB_PGSQL=ON \
    -DUVCPP_ENABLE_DB_ODBC=ON \
    -DUVCPP_DB_RUNTIME_LOAD=ON \
    -DUVCPP_DB_MYSQL_INCLUDE_DIR="$MSYS_INC/mysql" \
    -DUVCPP_DB_PGSQL_INCLUDE_DIR="$MSYS_INC" \
    -DUVCPP_DB_ODBC_INCLUDE_DIR="$MSYS_INC/unixodbc" \
    -DUVCPP_ENABLE_DB_MONGODB=ON \
    -DUVCPP_DB_MONGODB_INCLUDE_DIR="$MSYS_INC"
env -u UVCPP_ROOT -u LD_LIBRARY_PATH -u WINEPATH \
  cmake --build "$BUILD_DIR" -j"$(nproc)"
rm -rf "$PREFIX"
env -u WINEPATH cmake --install "$BUILD_DIR" --prefix "$PREFIX"

# --- Self checks ------------------------------------------------------------
DLL="$PREFIX/bin/libuvcpp.dll"
[ -f "$DLL" ] || die "missing $DLL"
if objdump -p "$DLL" | grep -i 'zlib1.*\.dll' >/dev/null; then
  die "libuvcpp.dll still imports zlib1*.dll; static zlib was not used"
fi
if objdump -p "$DLL" | grep -Ei 'GetSystemTimePreciseAsFileTime|SetThreadDescription|GetDpiForWindow|CreateFile2' >/dev/null; then
  die "libuvcpp.dll imports a Win8+/Win10-only API"
fi
[ -f "$PREFIX/include/db/uvcpp_db.h" ] || die "missing include/db headers"
objdump -p "$DLL" | grep 'uvcpp_db' >/dev/null || die "libuvcpp.dll has no database module exports"
nm "$PREFIX/lib/libuvcpp.dll.a" | grep 'uvcpp_db' >/dev/null || die "libuvcpp.dll.a has no database symbols"
log "done: $PREFIX (libuvcpp $UVCPP_VERSION, GCC 8.1, Win7 floor 0x0601, DB enabled)"
