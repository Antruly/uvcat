# 总文件资源清理中心（/api/storage/* + 资源清理模块）— 验收结果

## 一、实现摘要

### 后端 API

新增统一前缀 `/api/storage/*`，全部要求独立可配置权限 `system:storage`（未登录 401，无权限 403；不是 `security:manage` 代偿；API Key 默认无该权限被拒绝，显式授予后按权限体系放行）：

- `GET /api/storage/summary`
  - 返回 `data_dir` 绝对路径（realpath）；磁盘字段 `disk_total` / `disk_used` / `disk_free` / `disk_available` 及 `disk:{total_bytes,used_bytes,free_bytes,avail_bytes}`。
  - 返回 `total_files` / `total_bytes`（及别名 `files` / `bytes`）、`locked_files` / `locked_bytes`、`categories`（`backup` / `upload` / `export` / `job` / `log` / `cache` / `data` 各自 `files/bytes`）、`truncated`（扫描上限 50,000 文件）、`max_scan_files`、`errors`、`generated_at_ms`。
- `GET /api/storage/files`
  - 参数：`q`（相对路径/文件名，不区分大小写）、`category`（含复数别名归一化，如 `exports`→`export`）、`min_size`、`max_size`、`older_than_days`、`sort=path|size_desc|size_asc|mtime_desc|mtime_asc`、`limit`（默认 200，最大 2000）、`offset`。
  - 递归扫描 `data_dir` 全部普通文件与符号链接（含隐藏文件、备份、上传、导出、任务记录、日志、缓存、配置/数据）；不跟随任何符号链接目录；符号链接条目带 `is_symlink:true`、`type:"symlink"`。
  - 每项返回：`path`（相对 POSIX）、`name`、`size`、`mtime`、`mtime_ms`、`category`、`locked`、`lock_reason`、`protected:false`、`is_symlink`、`type`。
  - 响应带 `total`（过滤后总数）、`filtered_bytes`、`total_files`/`total_bytes`、`categories`、`truncated`、`errors`，分页计数准确。
- `POST /api/storage/delete`
  - body `{paths:[相对路径...]}`（也支持单个 `path`，可选 `dry_run`）。
  - 路径校验：拒绝空路径、绝对路径、`..`/`.`/空路径段、反斜杠、控制字符、目录、父目录 realpath 越出 `data_dir`、外部符号链接（`outside_data_dir`）；内部符号链接只 `unlink` 链接本身，不删目标；不删除 `data_dir` 本身。
  - 软锁：运行中/暂停的统一任务（`jobs/*.json`：`input_path` / `output_path` / `_uploaded_file` 等及任务记录自身）、旧备份/压缩任务（`backup_jobs/*.json`：`input_path` / `zip_path` 等及记录自身）、传输任务（`transfer_jobs/*.json`）、上传元数据 `in_use:true` 及其文件、被运行中还原任务引用的上传文件元数据，均返回 `locked` 失败项并说明原因；全部锁定返回 HTTP 409。
  - 响应 `{ok,dry_run,count,freed_bytes,deleted:[{path,size,...}],failed:[{path,code,error}],failed_count}`；部分成功返回 HTTP 207 且 `ok:false`；失败逐项真实。
  - 删除后同步：`/api/backup/list`、`/api/uploads`、`/api/jobs`、`/api/backup/jobs`、`/api/logs`、`/api/audit`、`/api/history`、`/api/tasks/runs`（清理对应内存索引/列表）；`logs.jsonl`、`audit.jsonl`、`history.jsonl`、`task_runs.jsonl` 可删除，后续写入自动重建；删除 `audit.jsonl` 本身时不写回审计。
- `POST /api/storage/cleanup`
  - body `{category?, older_than_days?|keep_days?, paths?, q?, min_size?, max_size?, dry_run?}`；按类别/保留天数（`mtime < now - days*86400`）/关键词/大小/显式路径清理；`dry_run:true` 只返回将删列表与字节（锁定项进 `failed`），不落盘。
  - 实际清理写审计 `storage_delete` / `storage_cleanup`。

### 权限体系（独立可配置）

- 后端 `SecurityStore::valid_permission` 新增 `system:storage`；`default_permissions("admin")` 包含该权限；`local` 内置管理员使用 admin 默认权限；其他内置角色（real/masked）与自定义角色默认不含；`auth_has_perm` 不把 `security:manage` 推导为 `system:storage`。
- 旧版 `security.json`（`version < 2`）加载时自动为内置 admin 角色补齐 `system:storage`（兼容旧默认权限并补齐 `terminal.execute`），随后写回 `version=2` 与迁移后的角色权限，避免旧文件缺字段导致管理员无法进入；后续在界面撤销不会再被自动加回。
- `/api/security/roles` 的 `all_permissions` 返回包含 `system:storage`。
- 用户更新接口支持 `custom_permissions:false` 以恢复“跟随角色权限”。
- 前端 `perm.js`：`ALL` 增加 `system.storage`；`expandBackendPerms` 将粗粒度 `system:storage` 展开为 `system.storage`（`coarse` 正则包含 `system:`）；`LABELS`、`MOD_PERM['storage-cleaner']` 映射；`ModulesPanel.vue` 对无权限主体隐藏 `storage-cleaner` 入口，`openModuleTab` 同样拦截。
- 用户角色界面：角色权限分组新增“资源清理（数据目录文件管理 / 清理）”（`system:storage`，中英文词条）；用户列表新增「权限」按钮与弹窗，可按用户自定义勾选/保存/清空权限以及「恢复跟随角色」，支持按用户授予/撤销 `system:storage`。

### 前端系统模块

- `store.js`：`MODS` 增加 `storage-cleaner`（名称“资源清理”，图标 `i-storage`），`SYS_MODS` 加入注册；`frontend/index.html` 新增 `i-storage` sprite。
- `frontend/src/components/modules/shared/storage-cleaner.vue`：
  - 顶部统计卡：数据目录路径、磁盘容量/已用/可用与进度条、文件总数/总占用、分类汇总（可点击筛选）。
  - 工具栏：搜索、类别筛选、排序（路径/大小/时间）、保留天数筛选（≥7/30/90 天）、最小/最大大小、刷新；全选/反选当前页/清空选择、已选数量与字节。
  - 文件表格：复选框、文件名/相对路径、类别徽章、大小、修改时间、状态（locked 显示原因并禁用勾选/删除）、单行删除；分页（50/页）与空状态。
  - 删除交互：单行删除、批量「删除所选」、「清理当前类别」、「清理 N 天前文件」；均先调用 dry-run 预览并弹出确认框（数量、释放字节、不可恢复警告、失败项）；确认后执行并展示结果条（成功数/释放字节/失败原因），toast 反馈，刷新列表与汇总，双击/请求中防重。
  - 样式使用主题 CSS 变量；中英文文案通过 `i18n.js` / `t()` 补齐。
- `i18n.js`、`userRolesHelpers.js` 增加资源清理及权限标签中英文条目。

### 文档

- `README.md`：功能表新增资源清理中心；API 清单新增 `/api/storage/*`；补充「资源清理中心」详细接口说明（权限、字段、路径安全、软锁、清理、同步）；安全章节补充完整 RBAC 权限列表及 `system:storage` 默认归属。

## 二、改动文件

后端/权限/存储：

- `src/server.cpp`：`/api/storage/{summary,files,delete,cleanup}`、路径校验、分类、扫描、软锁、删除同步、审计；中间件 `system:storage` 权限；`all_permissions` 增加；用户 `custom_permissions:false` 支持。
- `src/db/security_store.cpp`、`include/uvcat/db/security_store.h`：`system:storage` 权限键/admin 默认权限/旧 `security.json` version 1→2 迁移。
- `include/uvcat/db/audit_store.h`、`src/db/audit_store.cpp`：`forget_file()`（删除审计文件后清空内存、后续写入重建）。
- `include/uvcat/db/log_store.h`、`src/db/log_store.cpp`：`forget_file()`。
- `include/uvcat/db/query_history.h`、`src/db/query_history.cpp`：`forget_file()`。
- `include/uvcat/db/task_history.h`、`src/db/task_history.cpp`：`forget_file()`。

前端：

- `frontend/index.html`（`i-storage` sprite）
- `frontend/src/store.js`（模块注册）
- `frontend/src/perm.js`（细粒度权限 `system.storage` 与模块权限映射）
- `frontend/src/components/ModulesPanel.vue`（无权限隐藏入口）
- `frontend/src/components/modules/shared/storage-cleaner.vue`（新增页面）
- `frontend/src/components/modules/shared/user-roles/userRolesHelpers.js`（权限标签/分组）
- `frontend/src/components/modules/shared/user-roles.vue`（用户自定义权限弹窗）
- `frontend/src/i18n.js`（中英文词条）
- `web/`（重新构建的静态资源：`web/index.html`、`web/assets/index-DsyiyZMy.js`、`web/assets/index-C17fnkFY.css`）

文档/测试：

- `README.md`
- `scripts/verify_storage_cleaner.py`（新增验收脚本，临时实例 + 临时 data-dir + 随机端口 + 浏览器 CDP）

## 三、验证结果汇总

| 检查项 | 结果 |
| --- | --- |
| `python3 scripts/verify_storage_cleaner.py`（随机端口临时实例 + `/tmp` 临时 data-dir，不触碰 8730） | PASS 116 / FAIL 0 / SKIP 0 |
| `python3 scripts/verify_jobs_progress.py`（随机端口临时实例 + 临时 data-dir） | PASS 72 / FAIL 0 |
| `python3 tests/tools/check_routes_docs.py` | OK 60 个路由族与 README 一致 |
| `npm --prefix frontend run build` | 成功（210 modules transformed） |
| `./build/uvcat --help` | 帮助选项无无关变更 |
| `git diff --check` | 无空白错误 |
| `scripts/verify_backup.py` | 在临时实例上执行时第一步即因脚本未携带认证令牌失败（`需要认证令牌（Authorization: Bearer <token>）`），属于该既有脚本与登录始终生效的既有行为，与本次新增路由/权限无关，未触碰 8730 |

### 验收脚本覆盖点（均真实执行）

- 权限：无 token 401；普通用户 / 仅 `security:manage` 403；`security:manage` 不自动获得 `system:storage`；用户自定义权限与角色权限授予/撤销（`/api/auth/me` 实时体现、接口 200↔403）；admin/local 默认可用；API Key 默认 403、显式授予 `system:storage` 后 200；旧 `security.json` version 1 自动补齐并写回 version 2。
- 扫描分类：隐藏文件、嵌套目录、符号链接条目、外部符号链接目录不跟随；7 类分类；大小/mtime/总数/总字节与磁盘一致；`q`/类别/大小/保留天数/5 种排序/分页；软锁项（running/paused 统一任务、旧备份/压缩任务、`_uploaded_file`、上传 `in_use`、任务记录自身）标记正确。
- 删除清理：dry-run、单删、批删部分失败 HTTP 207、全锁 409、目录/绝对路径/`..`/控制字符/外部符号链接/越界目录拒绝、内部符号链接只删链接、按类别清理、`older_than_days` / `keep_days` + `q` + 别名类别；`/api/backup/list`、`/api/uploads`、`/api/jobs`、`/api/backup/jobs`、`/api/logs`、`/api/audit` 同步；删除日志/审计后继续响应并重建；重启临时实例后列表与磁盘一致。
- 浏览器 headless Chrome/CDP：无权限入口隐藏、授予后可见并打开、统计卡/表格渲染、类别筛选、搜索、locked 条目禁用、批量勾选删除确认框与刷新、单文件删除、按保留天数清理、英文/浅色与中文/深色截图（`/tmp/uvcat-storage-cleaner-shots/storage-en-light.png`、`storage-zh-dark.png`）、刷新页面数据仍在。

## 四、原始输出片段

### scripts/verify_storage_cleaner.py

```text
  [PASS] S0 临时实例启动并 local-login  http://127.0.0.1:51755
  [PASS] S1 未登录 GET /api/storage/summary -> 401  status=401
  [PASS] S1 local 管理员 /api/auth/me 含 system:storage  ['data:real', ..., 'system:storage']
  [PASS] S1 security:manage 单独不获得清理权限 -> 403  status=403
  [PASS] S1 用户级授予 system:storage 后 /api/auth/me 体现  ['data:real', 'system:storage']
  [PASS] S1 角色授予 system:storage 后 -> 200  status=200
  [PASS] S1 角色撤销 system:storage 后 -> 403  status=403
  [PASS] S1 API Key 无 system:storage -> 403  status=403
  [PASS] S1 API Key 显式授予 system:storage 按权限放行 -> 200  status=200
  [PASS] S2 全部已知文件（含隐藏/嵌套/符号链接）均被列出  missing=[]
  [PASS] S2 分类正确（backup/upload/export/job/log/cache/data）  []
  [PASS] S2 扫描结果与磁盘实际文件数/字节一致（含符号链接）  api=40 disk_files=40 disk_bytes=16132
  [PASS] S2 running/paused 任务及 in_use 上传文件正确标记 locked  not_locked=[]
  [PASS] S3 路径穿越/绝对路径/目录/控制字符/越界符号链接均被拒绝  status=400 codes={'../outside': 'invalid_path', '/etc/passwd': 'absolute_path', 'a/../backups/sample.uvb': 'invalid_path', 'link_out': 'outside_data_dir', 'link_dir/outside_dir_file.txt': 'outside_data_dir', 'backups': 'is_directory', 'padding\x01name': 'invalid_path'}
  [PASS] S3 删除 logs.jsonl 后 /api/logs 同步清空  total=0
  [PASS] S3 删除 audit.jsonl 后 /api/audit 同步清空  {'count': 0, 'entries': [], 'has_more': False, 'ok': True, ...}
  [PASS] S3 删除审计后后续操作仍审计并重建 audit.jsonl  audit_exists=True
  [PASS] S4 重启后列表总数/字节与磁盘一致  api_files=33 disk=33 api_b=16951
  [PASS] S5 无 system:storage 用户前端入口隐藏（模块按钮不存在）  count=0
  [PASS] S5 授予 system:storage 用户可见资源清理入口
  [PASS] S5 点击分类卡筛选 backup  ['backup-local-mysql/my.sql', 'backups/native.sql', ...]
  [PASS] S5 批量删除弹出确认框（含数量/字节/不可恢复警告）  ...
  [PASS] S5 按保留天数清理删除旧文件且保留新文件
  [PASS] S5 英文/浅色渲染与截图  bytes=159985
  [PASS] S5 中文/深色渲染与截图  bytes=184058
  [PASS] S5 刷新页面后列表仍存在（服务端真实数据）
  [PASS] S6 迁移写回 version=2 且 admin 角色含 system:storage  version=2 perms=['terminal.execute', 'system:storage']

========================================================================
PASS 116  FAIL 0  SKIP 0
========================================================================
```

### scripts/verify_jobs_progress.py（临时实例，随机端口 + 临时 data-dir）

```text
  [PASS] J10 重启后已完成记录仍在且结果一致  state=done rows=1
  [PASS] J10 重启后导出文件仍可下载  bytes=23
  [PASS] J10 重启前未完成任务被标记失败/中断（不假成功）  state=failed error=服务重启，任务已中断
  [PASS] J10 重启后列表仍包含中断记录  count=1

========================================================================
PASS 72  FAIL 0
========================================================================
```

### 路由文档与构建

```text
$ python3 tests/tools/check_routes_docs.py
OK 60 个路由族与 README 一致

$ npm --prefix frontend run build
✓ 210 modules transformed.
../web/index.html                    13.58 kB │ gzip:   5.67 kB
../web/assets/index-C17fnkFY.css    303.03 kB │ gzip:  48.90 kB
../web/assets/index-DsyiyZMy.js   2,236.50 kB │ gzip: 707.39 kB
✓ built in 3.96s

$ ./build/uvcat --help
uvcat — web database viewer
Usage: uvcat [options]
  --port <n> ... --data-dir <dir> ... --help
```

### scripts/verify_backup.py（既有脚本，临时实例）

```text
==================================================================
uvcat 备份 API 验收
==================================================================
  [FAIL] 连接  None 需要认证令牌（Authorization: Bearer <token>）

PASS 0  FAIL 1
```

## 五、限制与说明

- 接口只删除文件/符号链接，不删除目录；删除目录内全部文件后空目录仍保留，目录路径返回 `is_directory` 失败项。
- 单次扫描上限 50,000 个文件（`truncated:true`），权限/读取失败的目录跳过并记入 `errors`，接口不抛 500。
- 指向 `data_dir` 之外的符号链接在删除时返回 `outside_data_dir` 失败项，不跟随、不删除目标；指向内部的符号链接只删除链接本身。
- 运行中/暂停任务占用文件做软锁（HTTP 409），需等待任务结束或停止任务后再删除；已完成任务记录可删除。
- 删除 `logs.jsonl` / `audit.jsonl` / `history.jsonl` / `task_runs.jsonl` 会同步清空对应内存列表并在后续写入时重建；其他配置类 JSON（如 `security.json`、`connections.json`、`schedules.json`）删除后磁盘文件消失，但服务内存中的已加载配置需重启或后续保存才会重新读取/重建，界面清理时会提示不可恢复。
- API Key 遵循权限体系：默认无 `system:storage` 返回 403；显式创建/授予 `system:storage` 的 API Key 可按该权限访问接口。
- 既有 `scripts/verify_backup.py` 未携带登录令牌，在当前“登录始终生效”的服务上第一步即失败，与本次新增的 `/api/storage/*` 路由与 `system:storage` 权限无关；验收过程未触碰 8730 端口服务。
