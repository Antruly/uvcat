#!/usr/bin/env bash
# Build libuvcpp v1.16.0 for Windows x64 with the same MinGW-w64 (msvcrt)
# toolchain that build_windows.sh uses for uvcat.exe.
#
# Why this exists: the prebuilt libuvcpp-*-mingw-x64.zip on the release page is
# built against UCRT (imports api-ms-win-crt-*), while the Debian/Ubuntu
# MinGW-w64 cross compiler used by build_windows.sh targets msvcrt. Mixing the
# two C/C++ runtimes across libuvcpp.dll and uvcat.exe makes the standard
# Windows build crash with 0xC0000005 right after printing the banner. Build
# libuvcpp from source with the matching toolchain so both PE files import
# msvcrt.dll.
#
# Output prefix: $UVCPP_WIN_ROOT (default /tmp/libuvcpp-win-install)
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
UVCPP_VERSION="${UVCPP_VERSION:-1.16.0}"
LIBUV_VERSION="${LIBUV_VERSION:-v1.51.0}"
WORK_DIR="${WIN_UVCPP_WORK:-/tmp/uvcat-win-uvcpp}"
DEPS_DIR="$WORK_DIR/deps"
UVCPP_SRC="${LIBUVCPP_SRC:-$WORK_DIR/libuvcpp-$UVCPP_VERSION}"
BUILD_DIR="${WIN_UVCPP_BUILD:-$WORK_DIR/build}"
PREFIX="${UVCPP_WIN_ROOT:-/tmp/libuvcpp-win-install}"
MINGW64_ROOT="${MINGW64_ROOT:-/tmp/mingw64-root}"
SEVENZIP="${SEVENZIP:-$(command -v 7z || command -v 7za || true)}"
if [ -z "$SEVENZIP" ] && [ -x /tmp/7zroot/bin/7z ]; then SEVENZIP=/tmp/7zroot/bin/7z; fi
if [ -z "$SEVENZIP" ] && [ -x /tmp/p7zip/root/usr/lib/7zip/7z ]; then SEVENZIP=/tmp/p7zip/root/usr/lib/7zip/7z; fi

log() { printf '[build_libuvcpp_win] %s\n' "$*"; }
die() { printf '[build_libuvcpp_win] ERROR: %s\n' "$*" >&2; exit 1; }

GXX="$MINGW64_ROOT/usr/bin/x86_64-w64-mingw32-g++-posix"
[ -x "$GXX" ] || die "MinGW-w64 cross toolchain not found under $MINGW64_ROOT (run build_windows.sh first)"
Z_LIB="$MINGW64_ROOT/usr/x86_64-w64-mingw32/lib/libz.a"
Z_INCLUDE="$MINGW64_ROOT/usr/x86_64-w64-mingw32/include"
[ -f "$Z_LIB" ] || die "missing Windows libz.a at $Z_LIB"
[ -n "$SEVENZIP" ] || die "7z not found; set SEVENZIP=/path/to/7z"

# --- Source (pinned tag) ----------------------------------------------------
if [ ! -f "$UVCPP_SRC/CMakeLists.txt" ]; then
  log "cloning libuvcpp v$UVCPP_VERSION into $UVCPP_SRC"
  mkdir -p "$WORK_DIR"
  rm -rf "$UVCPP_SRC"
  if ! git clone --depth 1 --branch "v$UVCPP_VERSION" https://github.com/Antruly/libuvcpp.git "$UVCPP_SRC"; then
    rm -rf "$UVCPP_SRC"
    git clone --depth 1 --branch "v$UVCPP_VERSION" \
      "https://gh-proxy.com/https://github.com/Antruly/libuvcpp.git" "$UVCPP_SRC"
  fi
fi
[ -f "$UVCPP_SRC/CMakeLists.txt" ] || die "libuvcpp source missing at $UVCPP_SRC"

# --- Dependencies -----------------------------------------------------------
mkdir -p "$DEPS_DIR"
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
    mkdir -p "$dst"
    curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$DEPS_DIR/$pkg" \
      "https://mirrors.tuna.tsinghua.edu.cn/msys2/mingw/mingw64/$pkg" || \
      curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$DEPS_DIR/$pkg" \
      "https://repo.msys2.org/mingw/mingw64/$pkg"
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

# libuv must be new enough for the modern MinGW-w64 headers (libuv 1.40
# duplicates _TCP_INITIAL_RTO_PARAMETERS with current mstcpip.h).
LIBUV_DIR="$DEPS_DIR/libuv-${LIBUV_VERSION#v}"
if [ ! -f "$LIBUV_DIR/CMakeLists.txt" ]; then
  log "downloading libuv $LIBUV_VERSION"
  TGZ="$DEPS_DIR/libuv-${LIBUV_VERSION}.tar.gz"
  URL="https://github.com/libuv/libuv/archive/refs/tags/${LIBUV_VERSION}.tar.gz"
  curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$TGZ" "$URL" || \
    curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$TGZ" "https://gh-proxy.com/$URL"
  tar -xzf "$TGZ" -C "$DEPS_DIR"
fi
[ -f "$LIBUV_DIR/CMakeLists.txt" ] || die "libuv source missing at $LIBUV_DIR"

# llhttp and nlohmann/json are fetched by libuvcpp's CMake. Download pinned
# source tarballs so the build does not depend on direct GitHub git access.
LLHTTP_SRC="${LLHTTP_SRC:-$DEPS_DIR/llhttp-release-v9.2.0}"
if [ ! -f "$LLHTTP_SRC/CMakeLists.txt" ]; then
  log "downloading llhttp release/v9.2.0"
  TGZ="$DEPS_DIR/llhttp-release-v9.2.0.tar.gz"
  URL="https://github.com/nodejs/llhttp/archive/refs/tags/release/v9.2.0.tar.gz"
  curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$TGZ" "$URL" || \
    curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$TGZ" "https://gh-proxy.com/$URL"
  rm -rf "$LLHTTP_SRC"
  mkdir -p "$DEPS_DIR/.extract-llhttp"
  tar -xzf "$TGZ" -C "$DEPS_DIR/.extract-llhttp"
  mv "$DEPS_DIR/.extract-llhttp"/llhttp-* "$LLHTTP_SRC"
  rmdir "$DEPS_DIR/.extract-llhttp" 2>/dev/null || true
fi
NLOHMANN_JSON_SRC="${NLOHMANN_JSON_SRC:-$DEPS_DIR/nlohmann-json-3.11.3}"
if [ ! -f "$NLOHMANN_JSON_SRC/CMakeLists.txt" ]; then
  log "downloading nlohmann/json v3.11.3"
  TGZ="$DEPS_DIR/nlohmann-json-3.11.3.tar.gz"
  URL="https://github.com/nlohmann/json/archive/refs/tags/v3.11.3.tar.gz"
  curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$TGZ" "$URL" || \
    curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$TGZ" "https://gh-proxy.com/$URL"
  rm -rf "$NLOHMANN_JSON_SRC"
  mkdir -p "$DEPS_DIR/.extract-json"
  tar -xzf "$TGZ" -C "$DEPS_DIR/.extract-json"
  mv "$DEPS_DIR/.extract-json"/json-* "$NLOHMANN_JSON_SRC"
  rmdir "$DEPS_DIR/.extract-json" 2>/dev/null || true
fi
[ -f "$LLHTTP_SRC/CMakeLists.txt" ] || die "llhttp source missing at $LLHTTP_SRC"
[ -f "$NLOHMANN_JSON_SRC/CMakeLists.txt" ] || die "nlohmann/json source missing at $NLOHMANN_JSON_SRC"
FETCH_ARGS=(
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON
  "-DFETCHCONTENT_SOURCE_DIR_LIBUV=$LIBUV_DIR"
  "-DFETCHCONTENT_SOURCE_DIR_LLHTTP=$LLHTTP_SRC"
  "-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=$NLOHMANN_JSON_SRC"
)

# --- Configure / build / install -------------------------------------------
rm -rf "$BUILD_DIR"
# Optional offline seed for libuvcpp's pinned SQLite amalgamation zip.
if [ -n "${SQLITE_AMALGAMATION_ZIP:-}" ] && [ -f "$SQLITE_AMALGAMATION_ZIP" ]; then
  mkdir -p "$BUILD_DIR/_deps/uvcpp-sqlite"
  cp -f "$SQLITE_AMALGAMATION_ZIP" "$BUILD_DIR/_deps/uvcpp-sqlite/"
fi
env -u UVCPP_ROOT -u LD_LIBRARY_PATH -u WINEPATH \
  PKG_CONFIG_LIBDIR="" PKG_CONFIG_PATH="" \
  cmake -S "$UVCPP_SRC" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DCMAKE_TOOLCHAIN_FILE="$SCRIPT_DIR/toolchain-mingw64.cmake" \
    -DMINGW64_ROOT="$MINGW64_ROOT" \
    -DUVCPP_FEATURES=full \
    -DUVCPP_REQUIRE_FEATURES='net;ssl;web-server;web-client;web-ws;web-static;http-compress;webapp;db' \
    -DUVCPP_BUILD_TESTS=OFF \
    -DUVCPP_STATIC_RUNTIME=ON \
    -DBUILD_SHARED_LIBS=OFF \
    -DUVCPP_BUILD_SHARED=ON \
    -DUVCPP_BUILD_STATIC=OFF \
    -DUVCPP_BUILD_LIBUV_FROM_SOURCE=ON \
    -DLIBUV_VERSION="$LIBUV_VERSION" \
    "${FETCH_ARGS[@]}" \
    -DZLIB_LIBRARY="$Z_LIB" \
    -DZLIB_INCLUDE_DIR="$Z_INCLUDE" \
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
env -u WINEPATH cmake --install "$BUILD_DIR" --prefix "$PREFIX" >/dev/null

# uvcpp.pc generated from the source tree has "Requires: zlib" and an invalid
# "-I/libuv"; match the prebuilt package's pc file so build_windows.sh's
# pkg-config lookup (PKG_CONFIG_LIBDIR="$UVCPP_WIN_ROOT/lib/pkgconfig") works.
cat > "$PREFIX/lib/pkgconfig/uvcpp.pc" <<'EOF'
prefix=${pcfiledir}/../..
exec_prefix=${prefix}
libdir=${prefix}/lib
includedir=${prefix}/include

Name: uvcpp
Description: Modern C++ wrapper for libuv (built)
Version: 1.16.0
Cflags: -I${includedir}
Libs: -L${libdir} -luvcpp
EOF
sed -i "s/^Version: .*/Version: $UVCPP_VERSION/" "$PREFIX/lib/pkgconfig/uvcpp.pc"

# --- Self checks ------------------------------------------------------------
DLL="$PREFIX/bin/libuvcpp.dll"
[ -f "$DLL" ] || die "missing $DLL"
[ -f "$PREFIX/lib/libuvcpp.dll.a" ] || die "missing libuvcpp.dll.a"
# Avoid grep -q / head in pipelines: with `set -o pipefail`, early exit sends
# SIGPIPE to objdump and turns a real match into a pipeline failure.
if objdump -p "$DLL" | awk 'tolower($3) ~ /^api-ms-win-crt/ {found=1} END {exit !found}'; then
  die "libuvcpp.dll imports UCRT; it must match uvcat.exe's msvcrt runtime"
fi
if ! objdump -p "$DLL" | awk 'tolower($3) == "msvcrt.dll" {found=1} END {exit !found}'; then
  die "libuvcpp.dll does not import msvcrt.dll"
fi
if objdump -p "$DLL" | grep -i 'zlib1.*\.dll' >/dev/null; then
  die "libuvcpp.dll imports zlib1*.dll; static zlib was not used"
fi
[ -f "$PREFIX/include/db/uvcpp_db.h" ] || die "missing include/db headers"
if ! objdump -p "$DLL" | awk '/uvcpp_db/ {found=1} END {exit !found}'; then
  die "libuvcpp.dll has no database module exports"
fi
log "done: $PREFIX (libuvcpp $UVCPP_VERSION, msvcrt, DB enabled)"
