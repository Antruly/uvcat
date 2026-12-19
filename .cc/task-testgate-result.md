# testgate 收尾结果

日期：2026-12-20
分支：`fix/test-gate-auth`（worktree：`/home/zwy/dev/uvcat-cc-testgate`）

## 改动文件清单

### 新增
- `scripts/lib/__init__.py`
- `scripts/lib/uvcat_test_env.py` — 统一临时实例 / 认证注入代理 / 凭据加载夹具
- `scripts/lib/suite_runner.py` — 统一套件运行器与汇总器
- `scripts/verify_ui_smoke.py` — 真实 headless Chrome/CDP 前端 E2E 冒烟（26 项）
- `docs/TESTING.md` — 测试指南

### 修改（44 个已跟踪文件）
- 流程 / 文档：`.github/workflows/ci.yml`、`README.md`、`CONTRIBUTING.md`
- 入口脚本：`scripts/run-all-tests.sh`、`scripts/run-ci-tests.sh`
- 验收脚本（39 个）：`verify_bi.py`、`verify_charset.py`、`verify_complete.py`、
  `verify_connections.py`、`verify_connections_io.py`、`verify_export.py`、
  `verify_export_sql_preview.py`、`verify_favorites.py`、`verify_history.py`、
  `verify_history_search.py`、`verify_import.py`、`verify_mariadb.py`、
  `verify_mask_template.py`、`verify_model.py`、`verify_mongo.py`、
  `verify_mongo_agg.py`、`verify_mongo_crud.py`、`verify_mongo_extra.py`、
  `verify_objects.py`、`verify_odbc_cancel.py`、`verify_paging.py`、
  `verify_ping.py`、`verify_profiles.py`、`verify_realistic_env.py`、
  `verify_reconnect.py`、`verify_redis.py`、`verify_redis_keys.py`、
  `verify_redis_pubsub.py`、`verify_redis_writes.py`、`verify_relations.py`、
  `verify_schedule.py`、`verify_schedule_modes.py`、`verify_snippets.py`、
  `verify_tasks.py`、`verify_terminal.py`、`verify_timeouts.py`、
  `verify_transfer_matrix.py`、`verify_tx.py`
- 引擎修复：`src/db/row_editor.cpp`（SQLite 的 `UPDATE` / `DELETE` 不支持
  `... LIMIT`，`limit_ok` 仅对 mysql/mariadb 生效，避免 SQLite 行编辑产生语法错误）

## 统一夹具设计

`scripts/lib/uvcat_test_env.py`：
1. 每个套件在随机端口启动独立临时 `uvcat` 实例，使用 `/tmp/uvcat-test-data-*`
   临时 data-dir，不触碰 8730，也不依赖手工常驻服务。
2. 调 `/api/auth/local-login` 获取 local/admin 令牌。
3. 可启动本机认证注入反向代理：逐字节转发请求/响应（保留业务错误码、响应头、
   chunked 传输），仅在客户端未自带 `Authorization` 时注入 `Bearer <token>`；
   旧脚本只需读 `UVCAT_API` 即可获得认证，无需改脚本本体。
4. 临时实例被脚本重启后，代理会重新 local-login 并重放一次带注入令牌的请求，
   不吞掉后端错误。
5. 支持三种模式（由 `suite_runner.py` 分配）：
   - `proxy`：默认旧脚本，`UVCAT_API` 指向认证注入代理；
   - `direct`：`verify_admin.py`、`verify_ai_governance.py`、
     `verify_jobs_progress.py`、`verify_local_login.py`、`verify_terminal.py`、
     `verify_mask_template.py`、`verify_realistic_env.py`，`UVCAT_API` 直连实例，
     适合自带令牌或验证未登录 401；
   - `self`：`verify_smart_search.py`、`verify_upload_first_restore.py`、
     `verify_job_delete.py`、`verify_storage_cleaner.py`、
     `verify_server_settings.py`，脚本自启临时实例，夹具清掉 `UVCAT_API` 等变量。
6. 退出时终止临时实例/代理并清理临时目录（`UVCAT_TEST_KEEP=1` 可保留日志）。
7. 凭据统一由 `UVCAT_TEST_CREDENTIALS` / 环境变量 / 默认
   `tests/fixtures/credentials.env` 加载，已有环境变量优先。

## 覆盖数量核对

- 当前 worktree 共 **117** 个 `scripts/verify_*.py`。
- 其中 `verify_creds.py` 是公共凭据读取模块（无可执行验收用例），runner
  显式 `ALWAYS_SKIP`；因此验收脚本为 **116** 个。
- `scripts/run-all-tests.sh` 委托 `suite_runner.py` 自动 glob
  `scripts/verify_*.py`，无需手工清单，自动覆盖全部 **117** 个文件：
  - 1 个始终 SKIP（`verify_creds.py`）；
  - 1 个条件 SKIP（`verify_detection_transfer.py`，需 580 万行 `detection`
    大库，设置 `UVCAT_RUN_DETECTION_TRANSFER=1` 可强制运行）；
  - 5 个 self 模式、7 个 direct 模式、其余（104 个）proxy 模式。
  - 因此不需要补 `run-all-tests.sh` 清单行。
- `scripts/run-ci-tests.sh` 共纳入 **52** 个套件：47 个显式执行的脚本 +
  5 个 `--skip` 显式豁免（`verify_mssql.py`、`verify_oracle.py`、
  `verify_odbc_cancel.py`、`verify_mssql_meta_users.py`、`verify_tablespaces.py`）。
- 说明：任务描述里提到的 `verify_windows_service.py`、`verify_ux_fixes.py`、
  `verify_auth_required.py` 在本 worktree 中不存在；本分支相对基线唯一新增的
  verify 脚本是 `verify_ui_smoke.py`。若它们在主工作区 `master` 上，合并时
  会被 `run-all-tests.sh` 的 glob 自动纳入；如需纳入 CI 白名单，需在合并后
  补充到 `run-ci-tests.sh`。

## 本机实测原始汇总

CI 门禁命令：

```bash
UVCAT_TEST_CREDENTIALS=/home/zwy/dev/uvcat/tests/fixtures/credentials.env \
  bash scripts/run-ci-tests.sh > /tmp/run-ci-testgate2.log
```

日志末尾（`CI_RC=0`）：

```
##############################################
 CI 汇总: 套件 52（执行 47，跳过 6）
 汇总: PASS 2538  FAIL 0  SKIP 23
 跳过：.../scripts/verify_redis.py（Redis 服务未启动）
 跳过：.../scripts/verify_mssql.py（SQL Server / ODBC 驱动不在 CI 运行）
 跳过：.../scripts/verify_oracle.py（Oracle / ODBC 客户端不在 CI 运行）
 跳过：.../scripts/verify_odbc_cancel.py（需要 SQL Server + Oracle ODBC 环境）
 跳过：.../scripts/verify_mssql_meta_users.py（需要 SQL Server / Oracle 容器）
 跳过：.../scripts/verify_tablespaces.py（SQL Server / Oracle 表空间不在 CI 运行）
 注意：SKIP 表示缺依赖/显式豁免，不代表通过
 全部通过
CI_RC=0
```

其中 `scripts/verify_ui_smoke.py`：

```
PASS 26  FAIL 0  SKIP 0
```

快速回归（收尾时重新执行）：

- `python3 tests/tools/check_routes_docs.py` → `OK 60 个路由族与 README 一致`
  （退出码 0）
- `bash -n scripts/run-all-tests.sh scripts/run-ci-tests.sh` → 退出码 0
- `python3 -m py_compile scripts/lib/uvcat_test_env.py scripts/lib/suite_runner.py scripts/verify_ui_smoke.py` → 退出码 0

## 未实测项

- **GitHub Actions runner 实际运行**：本地只验证了脚本与工作流语法/逻辑，
  `.github/workflows/ci.yml` 尚未在远端 runner 上跑过，需 PR 后验证（包括
  runner 自带 Chrome 与 `python3-websockets` 下的 `verify_ui_smoke.py`）。
- **SQL Server / Oracle / ODBC 相关套件**：本机无可用的 SQL Server / Oracle
  服务与 ODBC 环境，CI 中显式 SKIP；这些套件仅验证了跳过路径与退出码 0，
  未做真实数据库断言。
- **MariaDB 相关套件**：`verify_mariadb.py` 依赖 MariaDB 服务/插件；本地若
  未启动对应服务则按其自身能力探测跳过，未做完整实测。
- **Redis 真实读写套件**：本地未启动 Redis 服务，`verify_redis.py` 套件级
  SKIP；`verify_redis_keys.py` / `pubsub` / `writes` 等未在本地实测完整路径。
- **`verify_detection_transfer.py`**：默认显式 SKIP（需要本机 MySQL detection
  约 580 万行大库）。
- **MongoDB 套件**：依赖本机 MongoDB 服务，若未启动则按脚本自身能力探测跳过。
- **完整 `run-all-tests.sh` 全量**：本轮只跑完了 CI 门禁子集（52 套件），
  未重跑完整 117 套件全量；`run-all-tests.sh` 的清单覆盖已通过静态 glob 核对。

## 已知遗留

- `suite_runner.py` 的汇总行中“执行 47，跳过 6”与“套件 52”存在计数口径
  差异：套件级 SKIP 在 `executed` 计数之后才识别，因此被跳过的 redis 同时
  计入 executed 和 skipped。结论不受影响（47 个触发 + 5 个显式跳过 = 52），
  后续可统一计数口径。
- `verify_mssql.py` / `verify_oracle.py` / `verify_odbc_cancel.py` /
  `verify_mssql_meta_users.py` / `verify_tablespaces.py` 仍未接入真实
  SQL Server / Oracle 运行环境，需在具备对应容器的环境补跑。
- 主工作区 `master` 已前进，本分支未 rebase/push/建 PR，等待主线合并处理。
