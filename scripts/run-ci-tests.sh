#!/usr/bin/env bash
# CI 子集：只跑不依赖 SQL Server / Oracle / ODBC 驱动的套件。
# 本地全量用 ./scripts/run-all-tests.sh；这里刻意列白名单，
# 新增套件要显式加进来（缺容器的套件在 CI 上会被跳过，跳过不是通过）。
# devdb-mariadb / devdb-mongo 只有本地才有，对应的 verify_mariadb /
# verify_mongo 只在 run-all-tests.sh 里跑，避免把「跳过」当成通过。
# CI 子集：不依赖本机 docker 与超大测试库的套件。
# 本地全量 ./scripts/run-all-tests.sh 覆盖更多（含跨引擎同步 verify_sync /
# verify_sync_cross / verify_struct_full 与 SQL Server / Oracle / Mongo 那几套）。
# 那些套件要用 docker exec 进容器、还依赖本机 268 MB 的 devdb，不适合放进 CI：
# 把 268 MB 塞进仓库或用 CI 起 docker-in-docker 都得不偿失，所以**在 CI 里不跑，
# 也不假装跑过** —— 本机全量仍然是准绳。

set -uo pipefail
cd "$(dirname "$0")/.."

export MARIADB_PLUGIN_DIR="${MARIADB_PLUGIN_DIR:-}"
if [ -n "${UVCAT_LIB_PATH:-}" ]; then
  export LD_LIBRARY_PATH="$UVCAT_LIB_PATH${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi

total_pass=0
total_fail=0
total_skip=0
failed=()
skipped=()

for s in \
  scripts/verify_api.py \
  scripts/verify_metadata.py \
  scripts/verify_edit.py \
  scripts/verify_backup.py \
  scripts/verify_restore.py \
  scripts/verify_uvb.py \
  scripts/verify_pg.py \
  scripts/verify_sqlite.py \
  scripts/verify_redis.py \
  scripts/verify_ssl.py \
  scripts/verify_schedule.py \
  scripts/verify_connections.py \
  scripts/verify_import.py \
  scripts/verify_tx.py \
  scripts/verify_admin.py \
  scripts/verify_history.py \
  scripts/verify_timeouts.py \
  scripts/verify_tablespaces.py \
  scripts/verify_paging.py \
  scripts/verify_extras.py ; do
  [ -f "$s" ] || { echo "跳过（不存在）：$s"; continue; }
  echo
  echo "########## $s ##########"
  out=$(python3 "$s" 2>&1); rc=$?
  echo "$out" | tail -25
  # 只在套件红时把「每条判据 + 具体值」打出来：上面那 25 行常常只剩结论，
  # 判据里的数字（共 N 项 / 前 5 / status=xxx）被切掉了，排查全靠猜。
  if [ "${rc:-0}" -ne 0 ]; then
    echo "--- 判据明细（失败项及其实际值）---"
    echo "$out" | grep -aE '\[FAIL\]|✗' | head -40
  fi
  p=$(echo "$out" | grep -oP 'PASS \K[0-9]+' | tail -1); p=${p:-0}
  f=$(echo "$out" | grep -oP 'FAIL \K[0-9]+' | tail -1); f=${f:-0}
  k=$(echo "$out" | grep -oP 'SKIP \K[0-9]+' | tail -1); k=${k:-0}
  # 套件级 SKIP：脚本打了一行「SKIP <原因>」并退出 0，整条不计 PASS
  if [ "$k" != "0" ]; then
    reason=$(echo "$out" | grep -m1 '^SKIP ' | sed 's/^SKIP //')
    skipped+=("$s（${reason:-未给出原因}）")
    total_skip=$((total_skip + k))
    continue
  fi
  # 崩溃/连接不上必须算失败：退出码非 0，或者一条用例都没跑出来（0/0）
  if [ "$rc" != "0" ] || [ "$p" -eq 0 ]; then
    echo "  [SUITE FAIL] $s：退出码 $rc，PASS $p"
    f=$((f + 1))
    [ "${f:-0}" = "0" ] && f=1
  fi
  total_pass=$((total_pass + p)); total_fail=$((total_fail + f))
  if [ "$f" != "0" ]; then failed+=("$s"); fi
done

echo
echo "=============================================="
echo " CI 汇总: PASS $total_pass  FAIL $total_fail  SKIP $total_skip"
if [ ${#skipped[@]} -gt 0 ]; then
  for item in "${skipped[@]}"; do
    echo " 跳过：$item"
  done
  echo " 注意：SKIP 表示本机缺依赖，不代表通过"
fi
if [ ${#failed[@]} -gt 0 ]; then echo " 失败套件: ${failed[*]}"; exit 1; fi
echo " 全部通过"
echo "=============================================="
