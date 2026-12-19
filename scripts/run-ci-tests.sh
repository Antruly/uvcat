#!/usr/bin/env bash
# CI / 提交前门禁：使用统一临时实例夹具，不依赖手工 8730 服务状态。
#
# 覆盖 MySQL / PostgreSQL / SQLite / Redis 与新增核心功能套件；
# SQL Server / Oracle / ODBC 相关套件显式 SKIP 并计数（不计 PASS）。
# 本地全量请用 ./scripts/run-all-tests.sh。
set -uo pipefail
cd "$(dirname "$0")/.."

if [ -n "${UVCAT_LIB_PATH:-}" ]; then
  export LD_LIBRARY_PATH="$UVCAT_LIB_PATH${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
export MARIADB_PLUGIN_DIR="${MARIADB_PLUGIN_DIR:-}"

exec python3 scripts/lib/suite_runner.py --ci --title "CI 汇总" \
  --skip "scripts/verify_mssql.py=SQL Server / ODBC 驱动不在 CI 运行" \
  --skip "scripts/verify_oracle.py=Oracle / ODBC 客户端不在 CI 运行" \
  --skip "scripts/verify_odbc_cancel.py=需要 SQL Server + Oracle ODBC 环境" \
  --skip "scripts/verify_mssql_meta_users.py=需要 SQL Server / Oracle 容器" \
  --skip "scripts/verify_tablespaces.py=SQL Server / Oracle 表空间不在 CI 运行" \
  \
  scripts/verify_api.py \
  scripts/verify_ping.py \
  scripts/verify_metadata.py \
  scripts/verify_relations.py \
  scripts/verify_edit.py \
  scripts/verify_backup.py \
  scripts/verify_export.py \
  scripts/verify_export_sql_trunc.py \
  scripts/verify_import.py \
  scripts/verify_alter.py \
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
  scripts/verify_snippets.py \
  scripts/verify_smart_search.py \
  scripts/verify_jobs_progress.py \
  scripts/verify_upload_first_restore.py \
  scripts/verify_job_delete.py \
  scripts/verify_storage_cleaner.py \
  scripts/verify_local_login.py \
  scripts/verify_server_settings.py \
  scripts/verify_backup_jobs.py \
  scripts/verify_admin.py \
  scripts/verify_terminal.py \
  scripts/verify_ai_governance.py \
  scripts/verify_history.py \
  scripts/verify_history_search.py \
  scripts/verify_tasks.py \
  scripts/verify_connections.py \
  scripts/verify_connections_io.py \
  scripts/verify_schedule.py \
  scripts/verify_schedule_modes.py \
  scripts/verify_timeouts.py \
  scripts/verify_tx.py \
  scripts/verify_bi.py \
  scripts/verify_model.py \
  scripts/verify_profiles.py \
  scripts/verify_ui_smoke.py \
  scripts/verify_auth_required.py \
  scripts/verify_windows_service.py
