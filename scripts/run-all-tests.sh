#!/usr/bin/env bash
# 全量验收：自动纳入 scripts/verify_*.py 全部套件。
#
# 每个套件由统一夹具（scripts/lib/uvcat_test_env.py）启动随机端口临时 uvcat
# 实例 + 临时 data-dir，旧脚本通过认证注入代理使用 UVCAT_API；不需要手工
# 在 8730 拉起或保留服务，也不会触碰 8730。
#
# 依赖：MySQL / PostgreSQL / Redis / MongoDB / SQL Server / Oracle 容器或连接
# 由各脚本自身按能力探测：不可用时打印 SKIP 并退出 0（不计 PASS）。
# 需要外部重环境（如 MySQL detection 580 万行大库）的套件在
# scripts/lib/suite_runner.py 中显式跳过并计数，不会静默遗漏。
set -uo pipefail
cd "$(dirname "$0")/.."

if [ -n "${UVCAT_LIB_PATH:-}" ]; then
  EXPORT_LIB="$UVCAT_LIB_PATH"
elif [ -d /home/zwy/.local/opt/libuvcpp/1.16.0/lib ]; then
  EXPORT_LIB=/home/zwy/.local/opt/libuvcpp/1.16.0/lib
else
  EXPORT_LIB=/home/zwy/.local/opt/libuvcpp/1.15.1/lib
fi
PG_LIB=/home/zwy/.local/opt/pg-client/lib
SQLITE_LIB=/home/zwy/.local/opt/sqlite-client/lib
ODBC_LIB=/home/zwy/.local/opt/odbc-client/lib
MONGO_LIB=/home/zwy/.local/opt/mongo-client/lib
ORACLE_LIB=/home/zwy/.local/opt/oracle-client/lib
MYSQL_LIB=$PWD/third_party/mysql-client/lib

export LD_LIBRARY_PATH="$EXPORT_LIB:$MYSQL_LIB:$PG_LIB:$SQLITE_LIB:$ODBC_LIB:$MONGO_LIB:$ORACLE_LIB${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export MARIADB_PLUGIN_DIR="${MARIADB_PLUGIN_DIR:-$MYSQL_LIB/libmariadb3/plugin}"
export ODBCSYSINI="${ODBCSYSINI:-/home/zwy/.local/opt/odbc-client/etc-onlydrv}"
export TNS_ADMIN="${TNS_ADMIN:-/home/zwy/.local/opt/oracle-client/etc-net}"

# 可选：UVCAT_TEST_KEEP=1 保留临时 data-dir 与日志
# 可选：UVCAT_TEST_CREDENTIALS=/path/to/credentials.env
# 可选：UVCAT_RUN_DETECTION_TRANSFER=1 强制运行 580 万行 detection 大库传输
exec python3 scripts/lib/suite_runner.py --title "全量汇总" "$@"
