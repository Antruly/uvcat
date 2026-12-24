#!/usr/bin/env bash
# Build Linux release artifacts for uvcat:
#   dist/uvcat-<ver>-linux-x86_64.tar.gz
#   dist/uvcat_<ver>_amd64.deb
#   dist/uvcat-<ver>-1.x86_64.rpm
#   dist/sha256sums.txt
# Requires an existing CMake build (build/uvcat) or will configure/build one.
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
VERSION=$(tr -d '[:space:]' < "$ROOT/VERSION")
ARCH=x86_64
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
DIST_DIR="${DIST_DIR:-$ROOT/dist}"
STAGE="$BUILD_DIR/pkgroot/uvcat"
NFPM_VERSION="${NFPM_VERSION:-2.43.3}"
TOOLS_DIR="${NFPM_CACHE:-/tmp/uvcat-packaging-tools}"
NFPM="$TOOLS_DIR/nfpm"

log() { printf '[build_linux] %s\n' "$*"; }
die() { printf '[build_linux] ERROR: %s\n' "$*" >&2; exit 1; }

# --- 1. Build binary if needed ---------------------------------------------
if [ -f "$BUILD_DIR/CMakeCache.txt" ]; then
  CACHE_UVCPP_ROOT=$(sed -n 's/^UVCPP_ROOT:[^=]*=//p' "$BUILD_DIR/CMakeCache.txt" | head -1)
  if [ -n "${CACHE_UVCPP_ROOT:-}" ]; then
    UVCPP_ROOT="$CACHE_UVCPP_ROOT"
  fi
fi
UVCPP_ROOT="${UVCPP_ROOT:-$HOME/.local/opt/libuvcpp/1.16.0}"
if [ ! -x "$BUILD_DIR/uvcat" ] || [ ! -x "$BUILD_DIR/uvcat-verify" ]; then
  log "building uvcat in $BUILD_DIR"
  cmake -S "$ROOT" -B "$BUILD_DIR" -DUVCPP_ROOT="$UVCPP_ROOT"
  cmake --build "$BUILD_DIR" -j"$(nproc)"
fi
[ -x "$BUILD_DIR/uvcat" ] || die "missing $BUILD_DIR/uvcat"
[ -x "$BUILD_DIR/uvcat-verify" ] || die "missing $BUILD_DIR/uvcat-verify"

# --- 2. Stage the portable layout ------------------------------------------
log "staging into $STAGE"
rm -rf "$STAGE"
mkdir -p "$STAGE/bin" "$STAGE/lib" "$STAGE/web"
cp -f "$BUILD_DIR/uvcat" "$STAGE/bin/uvcat"
cp -f "$BUILD_DIR/uvcat-verify" "$STAGE/bin/uvcat-verify"
install -m 0755 "$SCRIPT_DIR/uvcat-run" "$STAGE/bin/uvcat-run"
cp -a "$ROOT/web/." "$STAGE/web/"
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

LIB_SEARCH=""
for d in \
  "$ROOT/third_party/mysql-client/lib" \
  "$HOME/.local/opt/pg-client/lib" \
  "$HOME/.local/opt/odbc-client/lib" \
  "$HOME/.local/opt/mongo-client/lib" \
  "$HOME/.local/opt/sqlite-client/lib" \
  "$UVCPP_ROOT/lib" \
  "$STAGE/lib"; do
  [ -d "$d" ] && LIB_SEARCH="${LIB_SEARCH:+$LIB_SEARCH:}$d"
done
[ -n "$LIB_SEARCH" ] || die "no library search directories found"

is_glibc() {
  case "$1" in
    libc.so.*|libm.so.*|libdl.so.*|libpthread.so.*|librt.so.*|libresolv.so.*|libutil.so.*|libanl.so.*|ld-linux*.so.*|linux-vdso.so.*|linux-gate.so.*) return 0 ;;
    *) return 1 ;;
  esac
}

# Copy every non-glibc DT_NEEDED library (resolved transitively by ldd) into
# lib/ under the soname the loader asks for.
collect_libs() {
  local target="$1" line name path
  local out
  out=$(LD_LIBRARY_PATH="$LIB_SEARCH" ldd "$target") || die "ldd failed for $target"
  while IFS= read -r line; do
    line=${line#"${line%%[![:space:]]*}"}
    [ -z "$line" ] && continue
    case "$line" in
      "linux-vdso"*|"linux-gate"*) continue ;;
    esac
    if [[ "$line" == *"=>"* ]]; then
      name=$(awk '{print $1}' <<<"$line")
      path=$(awk '{print $3}' <<<"$line")
      if [ "$path" = "not found" ] || [ -z "$path" ]; then
        die "unresolved dependency $name for $target (set LIB paths via third_party / ~/.local/opt)"
      fi
      [ "$path" = "$name" ] && continue
    else
      name=$(awk '{print $1}' <<<"$line")
      path="$name"
      [[ "$path" == /* ]] || continue
    fi
    name=$(basename "$name")
    path=${path%% *}
    is_glibc "$name" && continue
    [ -e "$path" ] || continue
    if [ ! -e "$STAGE/lib/$name" ]; then
      cp -L "$path" "$STAGE/lib/$name"
      chmod 0644 "$STAGE/lib/$name"
    fi
  done <<<"$out"
}

log "collecting shared libraries"
collect_libs "$STAGE/bin/uvcat"
collect_libs "$STAGE/bin/uvcat-verify"

# Database client plugin directory (e.g. MySQL caching_sha2_password / ed25519).
for plugin_dir in \
  "$ROOT/third_party/mysql-client/lib/libmariadb3/plugin" \
  "$ROOT/third_party/mysql-client/lib/plugin" \
  "$HOME/.local/opt/mysql-client/lib/libmariadb3/plugin"; do
  if [ -d "$plugin_dir" ]; then
    log "bundling MySQL client plugins from $plugin_dir"
    mkdir -p "$STAGE/lib/mariadb/plugin"
    cp -L "$plugin_dir"/*.so "$STAGE/lib/mariadb/plugin/" 2>/dev/null || true
    for p in "$STAGE/lib/mariadb/plugin"/*.so; do
      [ -e "$p" ] || continue
      collect_libs "$p"
    done
    break
  fi
done

# Self-check: every loader dependency must resolve from lib/ alone.
log "checking self-contained library resolution"
check_out=$(LD_LIBRARY_PATH="$STAGE/lib" ldd "$STAGE/bin/uvcat") || die "ldd failed on staged binary"
if grep -q "not found" <<<"$check_out"; then
  echo "$check_out" >&2
  die "staged binary still has unresolved libraries"
fi
for p in "$STAGE/lib/mariadb/plugin"/*.so; do
  [ -e "$p" ] || continue
  out=$(LD_LIBRARY_PATH="$STAGE/lib" ldd "$p") || die "ldd failed on $p"
  grep -q "not found" <<<"$out" && { echo "$out" >&2; die "plugin $p has unresolved libraries"; }
done

# --- 3. Portable tarball ----------------------------------------------------
mkdir -p "$DIST_DIR"
TARBALL="$DIST_DIR/uvcat-$VERSION-linux-$ARCH.tar.gz"
log "creating $TARBALL"
tar -C "$STAGE" --owner=0 --group=0 --numeric-owner -czf "$TARBALL" .

# --- 4. nfpm deb/rpm --------------------------------------------------------
if [ ! -x "$NFPM" ]; then
  mkdir -p "$TOOLS_DIR"
  log "downloading nfpm $NFPM_VERSION to $TOOLS_DIR"
  URL="https://github.com/goreleaser/nfpm/releases/download/v${NFPM_VERSION}/nfpm_${NFPM_VERSION}_Linux_x86_64.tar.gz"
  if ! curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$TOOLS_DIR/nfpm.tar.gz" "$URL"; then
    URL="https://gh-proxy.com/https://github.com/goreleaser/nfpm/releases/download/v${NFPM_VERSION}/nfpm_${NFPM_VERSION}_Linux_x86_64.tar.gz"
    log "direct download failed, retrying via $URL"
    curl -fL --retry 3 --connect-timeout 20 --max-time 300 -o "$TOOLS_DIR/nfpm.tar.gz" "$URL"
  fi
  tar -C "$TOOLS_DIR" -xzf "$TOOLS_DIR/nfpm.tar.gz" nfpm
  chmod +x "$NFPM"
fi
"$NFPM" --version >/dev/null || die "nfpm is not runnable"

# Generate contents list: stage tree + /usr/bin/uvcat symlink + systemd unit.
gen_contents() {
  local mode
  find "$STAGE" -type f | LC_ALL=C sort | while IFS= read -r f; do
    rel=${f#"$STAGE"/}
    mode=0644
    case "$rel" in
      bin/uvcat|bin/uvcat-verify|bin/uvcat-run) mode=0755 ;;
      lib/*) mode=0644 ;;
    esac
    printf '  - src: %s\n    dst: /opt/uvcat/%s\n    file_info:\n      mode: %s\n' "$f" "$rel" "$mode"
  done
  printf '  - src: /opt/uvcat/bin/uvcat-run\n    dst: /usr/bin/uvcat\n    type: symlink\n'
  printf '  - src: %s\n    dst: /etc/systemd/system/uvcat.service\n    type: config|noreplace\n    file_info:\n      mode: 0644\n' "$SCRIPT_DIR/uvcat.service"
}

gen_config() {
  local target="$1" arch="$2" release="$3" contents
  contents=$(gen_contents)
  awk -v block="$contents" '
    { if ($0 == "contents:") { print; print block } else print }
  ' "$SCRIPT_DIR/nfpm.yaml.in" | \
    sed -e "s|@ARCH@|$arch|g" \
        -e "s|@VERSION@|$VERSION|g" \
        -e "s|@RELEASE@|$release|g" > "$target"
}

# Deb: version 0.3.6 (no revision in metadata); local filename keeps _amd64.
DEBCFG="$BUILD_DIR/pkgroot/nfpm-deb.yaml"
RPMCFG="$BUILD_DIR/pkgroot/nfpm-rpm.yaml"
gen_config "$DEBCFG" amd64 "" 
gen_config "$RPMCFG" x86_64 1
# Drop empty release line for deb (nfpm defaults to no revision).
sed -i '/^release: *$/d' "$DEBCFG"

DEB="$DIST_DIR/uvcat_${VERSION}_amd64.deb"
RPM="$DIST_DIR/uvcat-${VERSION}-1.x86_64.rpm"
log "creating $DEB"
"$NFPM" pkg --config "$DEBCFG" --target "$DEB"
log "creating $RPM"
"$NFPM" pkg --config "$RPMCFG" --target "$RPM"

# --- 5. Checksums -----------------------------------------------------------
(
  cd "$DIST_DIR"
  sha256sum "$(basename "$TARBALL")" "$(basename "$DEB")" "$(basename "$RPM")" > sha256sums.txt
)
log "done:"
ls -lh "$TARBALL" "$DEB" "$RPM" "$DIST_DIR/sha256sums.txt"
