# 测试指南

uvcat 的验收脚本都在 `scripts/verify_*.py`，统一由测试夹具启动随机端口临时
实例，**不再手工占用 8730**。本地提交前和 CI 都使用同一套夹具与凭据约定。

## 快速开始

```bash
# 1) 构建（含前端静态产物 web/ 已入库；改前端时先 npm --prefix frontend run build）
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8

# 2) 准备测试凭据（二选一）
#    - 环境变量：UVCAT_MYSQL_PASSWORD / UVCAT_PG_PASSWORD / UVDB_MYSQL_ROOT_PASS ...
#    - 凭据文件：tests/fixtures/credentials.env（不入库），或
#      UVCAT_TEST_CREDENTIALS=/path/to/credentials.env 指定只读夹具

# 3) CI 门禁子集（MySQL / PG / SQLite / Redis + 新核心功能 + 前端 E2E）
./scripts/run-ci-tests.sh

# 4) 全量（自动纳入全部 scripts/verify_*.py）
./scripts/run-all-tests.sh

# 5) 路由文档一致性回归
python3 tests/tools/check_routes_docs.py
```

输出末尾统一给出实际套件数、`PASS n FAIL m SKIP k` 与失败/跳过清单。套件级
`SKIP`（缺依赖/显式豁免）不计 PASS；退出码 0 但没有任何判据（PASS 0）会被
列为异常套件并判失败。

## 统一测试夹具

`scripts/lib/uvcat_test_env.py` 是唯一的临时环境入口：

- 在**随机端口**启动一个临时 `uvcat`，使用 `/tmp/uvcat-test-data-*` 临时
  data-dir；
- 调 `/api/auth/local-login` 获取 local/admin 令牌；
- 启动本机认证注入反向代理：逐字节转发请求/响应（含业务错误状态码、响应头、
  chunked 传输），仅在客户端没有自带认证头时补 `Authorization: Bearer <token>`；
- 旧脚本通过 `UVCAT_API=<代理地址>` 直接复用，无需改脚本本体；
- 退出时终止临时实例/代理并清理临时目录；临时实例被脚本重启后，代理会
  重新 local-login 并重放一次带注入令牌的请求，不会吞掉后端错误。

命令行用法：

```bash
# 代理模式运行单条命令（UVCAT_API 指向认证注入代理）
python3 scripts/lib/uvcat_test_env.py exec -- python3 scripts/verify_api.py

# 直连模式：UVCAT_API 指向临时实例本身（适合自带令牌或验证未登录 401 的脚本）
python3 scripts/lib/uvcat_test_env.py exec --direct -- python3 scripts/verify_local_login.py

# 共享会话模式（需要跨进程时）
python3 scripts/lib/uvcat_test_env.py up --state /tmp/uvcat-env.json --hold &
python3 scripts/lib/uvcat_test_env.py down --state /tmp/uvcat-env.json
```

脚本内的运行方式分三类（定义见 `scripts/lib/suite_runner.py`）：

| 类别 | 说明 | 示例 |
| --- | --- | --- |
| proxy | 旧脚本走认证注入代理，`UVCAT_API` 指向代理 | `verify_api.py`、`verify_backup_jobs.py` |
| direct | 夹具起临时实例但不加代理，`UVCAT_API` 指向实例本身 | `verify_local_login.py`、`verify_admin.py`、`verify_jobs_progress.py` |
| self | 脚本自己启动临时实例，夹具清掉 `UVCAT_API`/`UVCAT_DATA_DIR` | `verify_smart_search.py`、`verify_upload_first_restore.py`、`verify_job_delete.py`、`verify_storage_cleaner.py`、`verify_server_settings.py` |

旧脚本中会 `pkill`/重启 uvcat 的套件已改为读取夹具的托管变量
（`UVCAT_TEST_DIRECT_API` / `UVCAT_TEST_DATA_DIR` / `UVCAT_TEST_PORT` /
`UVCAT_TEST_PID_FILE`），只重启当前临时实例，绝不触碰 8730 或其它 uvcat
进程；独立运行时仍保留原有回退行为。

### 环境变量

| 变量 | 作用 |
| --- | --- |
| `UVCAT_TEST_CREDENTIALS` | 指定凭据文件（默认 `tests/fixtures/credentials.env`；已有环境变量优先） |
| `UVCAT_TEST_KEEP` | 设为 `1` 时保留临时 data-dir 与服务日志（`<data-dir>/uvcat-test.log`） |
| `UVCAT_LIB_PATH` | CI 或自定义 libuvcpp 安装前缀的 lib 目录 |
| `UVCAT_BIN` / `UVCAT_WEB_ROOT` | 指定 uvcat 可执行文件 / 前端静态目录 |
| `UVCAT_RUN_DETECTION_TRANSFER` | 设为 `1` 才运行需 580 万行 `detection` 大库的 `verify_detection_transfer.py` |

## 单独跑一个脚本

```bash
# 普通旧脚本（需要认证）：由夹具注入 token
python3 scripts/lib/uvcat_test_env.py exec -- python3 scripts/verify_metadata.py

# 自带 local-login / 断言 401 的脚本：直连模式
python3 scripts/lib/uvcat_test_env.py exec --direct -- python3 scripts/verify_local_login.py

# 自启动临时实例的脚本：直接运行即可
python3 scripts/verify_smart_search.py

# 仅跑全量 runner 里的某个模式
python3 scripts/lib/suite_runner.py --only 'verify_(api|history)\.py'
```

## CI 套件与跳过约定

`scripts/run-ci-tests.sh` 不依赖手工 8730 状态，覆盖 MySQL / PostgreSQL /
SQLite / Redis 与新增核心功能（smart_search、jobs_progress、
upload_first_restore、job_delete、storage_cleaner、local_login、
server_settings、backup_jobs、ui_smoke 等）。

- SQL Server / Oracle / ODBC 相关套件在 CI 中**显式 SKIP 并计数**，不会伪造
  PASS；
- `verify_odbc_cancel.py` 在 SQL Server/Oracle 不可达时按套件级 SKIP 退出 0；
- `verify_creds.py` 是公共凭据读取模块而非验收用例，runner 显式 SKIP；
- `verify_detection_transfer.py` 需要本机 MySQL `detection`（约 580 万行），
  默认显式 SKIP，设置 `UVCAT_RUN_DETECTION_TRANSFER=1` 可强制运行；
- `verify_ui_smoke.py` 需要本机 `google-chrome` / `chromium` 与 Python
  `websockets`：存在则执行真实浏览器 E2E，缺失时打印 `SKIP` 并退出 0（不计
  PASS）。CI 的 ubuntu-24.04 runner 自带 Google Chrome，并安装了
  `python3-websockets`。

## 前端 E2E 冒烟

```bash
python3 scripts/verify_ui_smoke.py
```

脚本自动启动临时实例 + 临时 data-dir，使用 headless Chrome/CDP 验证登录页 /
local-login、核心模块（对象树、查询、备份、导入、导出、任务记录、资源清理、
服务设置）、全局搜索下拉、中英文与深浅色切换、无 JS 异常 / console error、
375px 无横向溢出。

## 排查失败

- `UVCAT_TEST_KEEP=1 ./scripts/run-all-tests.sh` 保留每个套件的临时 data-dir
  与 `<data-dir>/uvcat-test.log`（结尾会打印保留目录）。
- 单套件失败时 runner 会自动打印输出末尾 8 行；也可以按上方「单独跑一个脚本」
  用夹具复现并查看完整输出。
- 测试凭据缺失时 `verify_creds.py` 会明确提示缺少的环境变量或凭据文件路径。
