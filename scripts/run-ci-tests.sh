#!/usr/bin/env bash
# CI 子集：只跑不依赖 SQL Server / Oracle / ODBC 驱动的套件。
# 本地全量用 ./scripts/run-all-tests.sh；这里刻意列白名单，
# 新增套件要显式加进来（缺容器的套件在 CI 上会被跳过，跳过不是通过）。
# devdb-mariadb / devdb-mongo 只有本地才有，对应的 verify_mariadb /
# verify_mongo 只在 run-all-tests.sh 里跑，避免把「跳过」当成通过。
set -uo pipefail
cd "$(dirname "$0")/.."

# 验收脚本通过 sitecustomize.py 自动为 uvcat API 请求附加本地登录令牌
# （CI 由 workflow 写入 UVCAT_TEST_TOKEN；本地未设置时按需调用 local-login）。
export PYTHONPATH="$PWD/scripts${PYTHONPATH:+:$PYTHONPATH}"

export MARIADB_PLUGIN_DIR="${MARIADB_PLUGIN_DIR:-}"
if [ -n "${UVCAT_LIB_PATH:-}" ]; then
  export LD_LIBRARY_PATH="$UVCAT_LIB_PATH${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi

total_pass=0
total_fail=0
total_skip=0
failed=()
skipped=()
abnormal=()

# 纯字符串单测（多语句切分等）：不连库，先跑。
if [ -x ./build/uvcat-unit-test ]; then
  echo "########## build/uvcat-unit-test ##########"
  uout=$(./build/uvcat-unit-test 2>&1); urc=$?
  echo "$uout" | tail -2
  up=$(echo "$uout" | grep -oP 'PASS \K[0-9]+' | tail -1); up=${up:-0}
  uf=$(echo "$uout" | grep -oP 'FAIL \K[0-9]+' | tail -1); uf=${uf:-0}
  total_pass=$((total_pass + up))
  total_fail=$((total_fail + uf))
  [ "$urc" != "0" ] && failed+=("build/uvcat-unit-test")
fi

for s in \
  scripts/verify_api.py \
  scripts/verify_ping.py \
  scripts/verify_metadata.py \
  scripts/verify_relations.py \
  scripts/verify_edit.py \
  scripts/verify_backup.py \
  scripts/verify_export.py \
  scripts/verify_pg.py \
  scripts/verify_slow.py \
  scripts/verify_query_types.py \
  scripts/verify_multi.py \
  scripts/verify_sqlite.py \
  scripts/verify_redis.py \
  scripts/verify_sync.py \
  scripts/verify_sync_cross.py \
  scripts/verify_struct_full.py \
  scripts/verify_extras.py \
  scripts/verify_charset.py \
  scripts/verify_favorites.py \
  scripts/verify_upload_first_restore.py \
  scripts/verify_alter.py ; do
  [ -f "$s" ] || { echo "跳过（不存在）：$s"; continue; }
  echo
  echo "########## $s ##########"
  out=$(python3 "$s" 2>&1); rc=$?
  echo "$out" | tail -6
  p=$(echo "$out" | grep -oP 'PASS \K[0-9]+' | tail -1); p=${p:-0}
  f=$(echo "$out" | grep -oP 'FAIL \K[0-9]+' | tail -1); f=${f:-0}
  k=$(echo "$out" | grep -oP 'SKIP \K[0-9]+' | tail -1); k=${k:-0}
  # 套件级 SKIP：脚本打了一行「SKIP <原因>」并退出 0，整条不计 PASS。
  # 必须同时 PASS 0：用例级 [SKIP] 也会让 SKIP 计数 > 0，此时套件其实跑过
  # 判据，不能整条按跳过放过。
  if [ "$k" != "0" ] && [ "$p" -eq 0 ]; then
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
  # 静默计 0：PASS 0 且退出码 0（上面那条在这种情况下只补了 1 个 FAIL，
  # 这里再显式点名，避免「看起来跑过、其实没跑」被总结放过）。
  if [ "$p" -eq 0 ] && [ "$rc" -eq 0 ]; then
    abnormal+=("$s（退出码 0 但 PASS 0，一条判据都没跑）")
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
if [ ${#abnormal[@]} -gt 0 ]; then
  echo " 异常套件（PASS 0 却退出 0，不能算通过）:"
  for item in "${abnormal[@]}"; do
    echo "   ✗ $item"
  done
fi
if [ ${#failed[@]} -gt 0 ]; then echo " 失败套件: ${failed[*]}"; exit 1; fi
if [ ${#abnormal[@]} -gt 0 ]; then exit 1; fi
echo " 全部通过"
echo "=============================================="
