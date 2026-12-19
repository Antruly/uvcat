#!/usr/bin/env bash
# 跑全部验收脚本，汇总结果
# 需要 uvcat-mssql 容器在跑（127.0.0.1:1433，sa / <test-password>），
# 还需要 uvcat-oracle19c 容器在跑（127.0.0.1:1521，system / <test-password>，
# 服务名 ORCLPDB）。容器不在时对应套件打 SKIP（不计 PASS），汇总里单列。
set -uo pipefail
cd "$(dirname "$0")/.."

EXPORT_LIB=/home/zwy/.local/opt/libuvcpp/1.15.1/lib
PG_LIB=/home/zwy/.local/opt/pg-client/lib
SQLITE_LIB=/home/zwy/.local/opt/sqlite-client/lib
ODBC_LIB=/home/zwy/.local/opt/odbc-client/lib
MONGO_LIB=/home/zwy/.local/opt/mongo-client/lib
ORACLE_LIB=/home/zwy/.local/opt/oracle-client/lib
MYSQL_LIB=$PWD/third_party/mysql-client/lib

export LD_LIBRARY_PATH="$EXPORT_LIB:$MYSQL_LIB:$PG_LIB:$SQLITE_LIB:$ODBC_LIB:$MONGO_LIB:$ORACLE_LIB"
export MARIADB_PLUGIN_DIR="$MYSQL_LIB/libmariadb3/plugin"
# unixODBC 的驱动注册表（FreeTDS → libtdsodbc.so）。
# 用 etc-onlydrv：这里只有 odbcinst.ini，没有带 DSN 的 odbc.ini。指向后者时
# Oracle 驱动会去解析 [OracleFree] 的 ServerName=FREEPDB1，报 ORA-12154。
export ODBCSYSINI=/home/zwy/.local/opt/odbc-client/etc-onlydrv
# Oracle 客户端网络参数：只有 DISABLE_OOB=ON。19c 监听器经 Docker 端口映射
# 转发时，TCP urgent（OOB）会被 docker-proxy 丢弃，连接卡在登录阶段，
# 报 ORA-12637，服务端侧是 TNS-12535 + ORA-609。
export TNS_ADMIN=/home/zwy/.local/opt/oracle-client/etc-net

# 确保服务在跑；已在跑但环境里没有 TNS_ADMIN、或数据目录不是 build/data 时
# 重启一次：前者否则 Oracle 连接用不上 DISABLE_OOB 的 sqlnet.ora，后者会让
# 持久化用例（连接/历史/计划）写到默认数据目录（~/.local/share/uvcat）。
DATA_DIR_FOR_TEST="$PWD/build/data"
need_start=0
if pgrep -x uvcat >/dev/null; then
  pid=$(pgrep -x uvcat | head -1)
  env_ok=1
  if ! tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null | grep -qx "TNS_ADMIN=$TNS_ADMIN"; then
    echo "已有 uvcat 进程缺少 TNS_ADMIN，重启以载入 Oracle 客户端参数"
    env_ok=0
  fi
  if ! tr '\0' '\n' < "/proc/$pid/cmdline" 2>/dev/null | grep -qxF -- "$DATA_DIR_FOR_TEST"; then
    echo "已有 uvcat 进程的数据目录不是 $DATA_DIR_FOR_TEST，重启"
    env_ok=0
  fi
  if ! tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null | grep -qxF -- "LD_LIBRARY_PATH=$LD_LIBRARY_PATH"; then
    echo "已有 uvcat 进程的 LD_LIBRARY_PATH 与门禁不一致，重启"
    env_ok=0
  fi
  if [ "$env_ok" = 0 ]; then
    pkill -x uvcat 2>/dev/null || true
    sleep 1
    need_start=1
  fi
else
  need_start=1
fi
if [ "$need_start" = "1" ]; then
  # 显式给数据目录：默认值是 ~/.local/share/uvcat，验收脚本断言的是 build/data，
  # 且不应把测试用的连接/历史/计划写进用户主目录。
  #
  # 起之前必须确认旧进程**已经完全退出**：`pkill -x uvcat` 只发信号，进程
  # 可能还在跑停机流程（它在退出时要写 schedules.json / task_runs.jsonl）。
  # 两个进程同时操作同一个数据目录会撞车（实测出现过启动段错误、以及随后
  # verify_connections 报「无法启动 uvcat」）。
  if pgrep -x uvcat >/dev/null; then
    pkill -x uvcat 2>/dev/null || true
    for _ in $(seq 1 50); do
      pgrep -x uvcat >/dev/null || break
      sleep 0.1
    done
    pgrep -x uvcat >/dev/null && pkill -9 -x uvcat 2>/dev/null || true
    sleep 0.2
  fi
  (cd build && setsid ./uvcat --data-dir "$DATA_DIR_FOR_TEST" > /tmp/uvcat-test.log 2>&1 < /dev/null &)
  # 等到端口真的能应答，而不是固定 sleep 3（慢机器上 3 秒不够，快机器上白等）
  for _ in $(seq 1 100); do
    if curl -s --max-time 1 http://127.0.0.1:8730/api/health >/dev/null 2>&1; then
      break
    fi
    sleep 0.1
  done
fi

total_pass=0
total_fail=0
total_skip=0
failed_suites=()
skipped_suites=()
abnormal_suites=()

# 纯字符串单测（多语句切分等）：不连库，先跑。
if [ -x ./build/uvcat-unit-test ]; then
  echo
  echo "########## build/uvcat-unit-test ##########"
  uout=$(./build/uvcat-unit-test 2>&1); urc=$?
  echo "$uout" | tail -2
  up=$(echo "$uout" | grep -oP 'PASS \K[0-9]+' | tail -1); up=${up:-0}
  uf=$(echo "$uout" | grep -oP 'FAIL \K[0-9]+' | tail -1); uf=${uf:-0}
  total_pass=$((total_pass + up))
  total_fail=$((total_fail + uf))
  [ "$urc" != "0" ] && failed_suites+=("build/uvcat-unit-test")
fi

# SQL 美化单测（字符串/注释原样、子句换行、方言、语义保持）：不连库。
if [ -x ./build/uvcat-format-test ]; then
  echo
  echo "########## build/uvcat-format-test ##########"
  fout=$(./build/uvcat-format-test 2>&1); frc=$?
  echo "$fout" | tail -2
  fp=$(echo "$fout" | grep -oP 'PASS \K[0-9]+' | tail -1); fp=${fp:-0}
  ff=$(echo "$fout" | grep -oP 'FAIL \K[0-9]+' | tail -1); ff=${ff:-0}
  total_pass=$((total_pass + fp))
  total_fail=$((total_fail + ff))
  [ "$frc" != "0" ] && failed_suites+=("build/uvcat-format-test")
fi

# 查询历史单测（表名解析 / 落盘倒读 / 过滤 / 游标翻页）：同样不连库。
if [ -x ./build/uvcat-history-test ]; then
  echo
  echo "########## build/uvcat-history-test ##########"
  hout=$(./build/uvcat-history-test 2>&1); hrc=$?
  echo "$hout" | tail -2
  hp=$(echo "$hout" | grep -oP 'PASS \K[0-9]+' | tail -1); hp=${hp:-0}
  hf=$(echo "$hout" | grep -oP 'FAIL \K[0-9]+' | tail -1); hf=${hf:-0}
  total_pass=$((total_pass + hp))
  total_fail=$((total_fail + hf))
  [ "$hrc" != "0" ] && failed_suites+=("build/uvcat-history-test")
fi

for s in scripts/verify_api.py scripts/verify_ping.py scripts/verify_reconnect.py scripts/verify_metadata.py scripts/verify_search.py scripts/verify_relations.py scripts/verify_edit.py scripts/verify_batch_edit.py scripts/verify_paging.py scripts/verify_backup.py scripts/verify_restore.py scripts/verify_uvb.py scripts/verify_uvb_multi.py scripts/verify_pg.py scripts/verify_sqlite.py scripts/verify_redis.py scripts/verify_redis_pubsub.py scripts/verify_redis_keys.py scripts/verify_redis_writes.py scripts/verify_mongo.py scripts/verify_mongo_agg.py scripts/verify_mongo_crud.py scripts/verify_mongo_extra.py scripts/verify_mariadb.py scripts/verify_mssql.py scripts/verify_oracle.py scripts/verify_sync.py scripts/verify_sync_cross.py scripts/verify_transfer_matrix.py scripts/verify_struct_full.py scripts/verify_native_backup.py scripts/verify_extras.py scripts/verify_ssl.py scripts/verify_charset.py scripts/verify_schedule.py scripts/verify_schedule_modes.py scripts/verify_schedule_ext.py scripts/verify_tasks.py scripts/verify_connections.py scripts/verify_connections_io.py scripts/verify_favorites.py scripts/verify_snippets.py scripts/verify_profiles.py scripts/verify_ssh.py scripts/verify_proxy.py scripts/verify_create.py scripts/verify_database_ops.py scripts/verify_import.py scripts/verify_import_json.py scripts/verify_export.py scripts/verify_xml_txt.py scripts/verify_dbf.py scripts/verify_binary_cell.py scripts/verify_export_sql_trunc.py scripts/verify_tx.py scripts/verify_admin.py scripts/verify_history.py scripts/verify_history_search.py scripts/verify_timeouts.py scripts/verify_tablespaces.py scripts/verify_slow.py scripts/verify_processes.py scripts/verify_server_vars.py scripts/verify_monitor.py scripts/verify_maintenance.py scripts/verify_routine.py scripts/verify_sync_where.py scripts/verify_sync_column_map.py scripts/verify_sync_perf.py scripts/verify_smart_sync.py scripts/verify_perf.py scripts/verify_realistic_env.py scripts/verify_transfer_template.py scripts/verify_transfer_cross_matrix.py scripts/verify_transfer_job.py scripts/verify_transfer_template_store.py scripts/verify_transfer_conflict.py scripts/verify_sync_stream.py scripts/verify_odbc_cancel.py scripts/verify_bi.py scripts/verify_model.py scripts/verify_format_sql.py scripts/verify_profile.py scripts/verify_query_builder.py scripts/verify_dictionary.py scripts/verify_dictionary_formats.py scripts/verify_masking.py scripts/verify_mask_transfer.py scripts/verify_mask_database.py scripts/verify_mask_template.py scripts/verify_ai_governance.py scripts/verify_generator.py scripts/verify_query_types.py scripts/verify_alter.py scripts/verify_constraints.py scripts/verify_comments.py scripts/verify_object_edit.py scripts/verify_complete.py scripts/verify_multi.py scripts/verify_import_stream.py scripts/verify_export_stream.py scripts/verify_terminal.py scripts/verify_upload_first_restore.py; do
  echo
  echo "########## $s ##########"
  out=$(python3 "$s" 2>&1); rc=$?
  echo "$out" | tail -6
  p=$(echo "$out" | grep -oP 'PASS \K[0-9]+' | tail -1)
  f=$(echo "$out" | grep -oP 'FAIL \K[0-9]+' | tail -1)
  k=$(echo "$out" | grep -oP 'SKIP \K[0-9]+' | tail -1)
  p=${p:-0}; f=${f:-0}; k=${k:-0}
  # 套件级 SKIP：脚本在行首打了「SKIP <原因>」并退出 0（用例级跳过是缩进的
  # [SKIP]，不算套件跳过）
  suite_skip=0
  if echo "$out" | grep -q '^SKIP '; then
    suite_skip=1
    reason=$(echo "$out" | grep -m1 '^SKIP ' | sed 's/^SKIP //')
    skipped_suites+=("$s（$reason）")
  fi
  total_pass=$((total_pass + p))
  total_fail=$((total_fail + f))
  total_skip=$((total_skip + k))
  [ "$f" != "0" ] && failed_suites+=("$s")
  # 静默计 0：一条判据都没跑却退出 0（例如脚本在第一条 check 前就异常返回），
  # 汇总行会显示「PASS 0 FAIL 0」，看起来像跑过。套件级 SKIP 是显式豁免。
  if [ "$p" -eq 0 ] && [ "$rc" -eq 0 ] && [ "$suite_skip" -eq 0 ]; then
    abnormal_suites+=("$s（退出码 0 但 PASS 0，一条判据都没跑）")
  fi
done

echo
echo "=============================================="
echo " 汇总: PASS $total_pass  FAIL $total_fail  SKIP $total_skip"
if [ ${#skipped_suites[@]} -gt 0 ]; then
  for item in "${skipped_suites[@]}"; do
    echo " 跳过：$item"
  done
  echo " 注意：SKIP 表示本机缺依赖，不代表通过"
fi
if [ ${#abnormal_suites[@]} -gt 0 ]; then
  echo " 异常套件（PASS 0 却退出 0，不能算通过）:"
  for item in "${abnormal_suites[@]}"; do
    echo "   ✗ $item"
  done
fi
if [ ${#failed_suites[@]} -gt 0 ]; then
  echo " 失败套件: ${failed_suites[*]}"
  exit 1
fi
if [ ${#abnormal_suites[@]} -gt 0 ]; then
  exit 1
fi
echo " 全部通过"
echo "=============================================="
