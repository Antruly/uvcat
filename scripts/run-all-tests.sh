#!/usr/bin/env bash
# 跑全部验收脚本，汇总结果
# 需要 uvcat-mssql 容器在跑（127.0.0.1:1433，sa / Uvcat!2026），
# 还需要 uvcat-oracle19c 容器在跑（127.0.0.1:1521，system / OraclePwd123，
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
  (cd build && setsid ./uvcat --data-dir "$DATA_DIR_FOR_TEST" > /tmp/uvcat-test.log 2>&1 < /dev/null &)
  sleep 3
fi

total_pass=0
total_fail=0
total_skip=0
failed_suites=()
skipped_suites=()

for s in scripts/verify_api.py scripts/verify_metadata.py scripts/verify_search.py scripts/verify_edit.py scripts/verify_paging.py scripts/verify_backup.py scripts/verify_restore.py scripts/verify_nb3.py scripts/verify_nb3_multi.py scripts/verify_pg.py scripts/verify_sqlite.py scripts/verify_redis.py scripts/verify_mongo.py scripts/verify_mariadb.py scripts/verify_mssql.py scripts/verify_oracle.py scripts/verify_sync.py scripts/verify_sync_cross.py scripts/verify_transfer_matrix.py scripts/verify_struct_full.py scripts/verify_native_backup.py scripts/verify_extras.py scripts/verify_ssl.py scripts/verify_schedule.py scripts/verify_connections.py scripts/verify_import.py scripts/verify_tx.py scripts/verify_admin.py scripts/verify_history.py scripts/verify_timeouts.py scripts/verify_tablespaces.py; do
  echo
  echo "########## $s ##########"
  out=$(python3 "$s" 2>&1)
  echo "$out" | tail -6
  p=$(echo "$out" | grep -oP 'PASS \K[0-9]+' | tail -1)
  f=$(echo "$out" | grep -oP 'FAIL \K[0-9]+' | tail -1)
  k=$(echo "$out" | grep -oP 'SKIP \K[0-9]+' | tail -1)
  p=${p:-0}; f=${f:-0}; k=${k:-0}
  total_pass=$((total_pass + p))
  total_fail=$((total_fail + f))
  total_skip=$((total_skip + k))
  [ "$f" != "0" ] && failed_suites+=("$s")
  # 套件级 SKIP：脚本在行首打了「SKIP <原因>」并退出 0（用例级跳过是缩进的
  # [SKIP]，不算套件跳过）
  if echo "$out" | grep -q '^SKIP '; then
    reason=$(echo "$out" | grep -m1 '^SKIP ' | sed 's/^SKIP //')
    skipped_suites+=("$s（$reason）")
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
if [ ${#failed_suites[@]} -gt 0 ]; then
  echo " 失败套件: ${failed_suites[*]}"
  exit 1
fi
echo " 全部通过"
echo "=============================================="
