# 任务结果：对象树右键打开模块默认选中当前库/模式与连接

## 改动概览（仅前端）

- `frontend/src/store.js`
  - 新增 `treeContextOf()` / `setTreeCurContext()`：统一按节点计算 `S.treeCurDb = { connId, name, database, dbName }`（含连接 / 数据库 / 表视图 / 分组，SQLite 保持 `main`，SQL Server 保持 database + schema）。
  - `selectTreeNode()` 复用该上下文逻辑。
  - `openModuleTab(key, opts)` 支持右键节点上下文（`conn`/`node`/`dbName`/`schema`），按节点选择 owner connection（不再固定 `activeConn()`），并递增模块 tab 的 `__ctxRev` 让已挂载模块重新按新上下文初始化。
- `frontend/src/components/ObjectTree.vue`
  - `showMenu()` 右键任意节点立即更新 `S.treeCurDb`，不依赖之前左键选中。
  - 右键菜单所有 `openModuleTab(...)` 改为传入当前节点上下文；打开 sqlcmd/mongosh/mongo/redis 时同步传递目标库；连接左键打开 redis/mongo 也设置上下文。
- `frontend/src/components/EngineFeatureHost.vue`
  - 内部模块组件 key 包含 `tab.__ctxRev`，右键重新打开同一模块时按新上下文重新加载默认值。
- `frontend/src/components/modules/shared/backup/backupHelpers.js` + `backup.vue`
  - `defaultSchema(c, treeCurDb, names)` 实现统一优先级：同连接 `S.treeCurDb.name`（在列表中）→ `conn.dbname`（在列表中）→ 列表第一项；SQLite 保持 `main`。
  - 备份库/模式初始值、库列表回退、连接切换、还原弹窗 `openRestore()`、上传 SQL 还原 `onFilePicked()`/`onUploadConnChange()` 均跟随当前上下文。
  - 增加用户手动输入标记 `schemaDirty`，异步库列表返回不覆盖手动输入。
- `frontend/src/components/modules/shared/export.vue`、`import.vue`
  - 库列表返回后默认库改为 `S.treeCurDb`（同连接且在列表）→ `conn.dbname`（在列表）→ 列表首项，SQLite 支持 `main`。
  - 增加 `schemaTouched` 保护，手动改过的下拉不被后续异步列表刷新改回。
- 其他模块统一审计修正：
  - `dictionary.vue`：保留手动选择，默认优先级按树上下文/连接默认/首项。
  - `profile.vue`：补上 `S.treeCurDb` 优先级。
  - `generate.vue` / `models.vue` / `sync-struct.vue`：状态持久化增加 `__ctxRev` 版本，右键重新打开时应用新上下文。
  - `mongosh.vue` / `redis.vue` / `rediscli.vue`：读取当前树上下文目标库（并保留 sqlcmd/mongo 既有 pending 机制）。
  - `sqldump.vue` / `query-builder.vue` / `masking.vue` / `sync-data.vue` / `generate.vue` / `models.vue` / `sync-struct.vue` 已确认使用统一的 `defaultSchema(..., S.treeCurDb)` 优先级。

## 构建验证

命令：

```bash
npm --prefix frontend run build
```

退出码：`0`（产物写入 `web/`，`reference.html` 未修改）。

原始输出：

```text
> uvcat-web@0.1.0 build
> vite build

vite v5.4.21 building for production...
transforming...
✓ 203 modules transformed.
rendering chunks...
computing gzip size...
../web/index.html                    13.43 kB │ gzip:   5.63 kB
../web/assets/index-BEvM_Wbi.css    269.58 kB │ gzip:  43.49 kB
../web/assets/index-CDh1keDK.js   2,139.47 kB │ gzip: 674.27 kB

(!) Some chunks are larger than 500 kB after minification. Consider:
- Using dynamic import() to code-split the application
- Use build.rollupOptions.output.manualChunks to improve chunking: https://rollupjs.org/configuration-options/#output-manualchunks
- Adjust chunk size limit for this warning via build.chunkSizeWarningLimit.
✓ built in 3.46s
```

产出文件：

- JS：`web/assets/index-CDh1keDK.js`
- CSS：`web/assets/index-BEvM_Wbi.css`
- HTML：`web/index.html`

## 无头浏览器真实验证

使用独立临时后端实例（端口 18731，数据目录 `/tmp/uvcat-dbctx-data`，web root 为本 worktree 的 `web/`），未修改/重启/停止 8730 服务，未修改主工作区 `/home/zwy/dev/uvcat`。

连接与库/模式：

- `local-mysql`（默认库 `devdb`）使用非默认真实库 `uvcat_test` 与 `bidui`，表 `alt_probe` / `test_1`。
- `local-postgres`（默认库 `uvcat_pg`）使用非默认真实 schema `webint_sd`（列表：`public` / `webint_fresh_dst` / `webint_sd` / `webint_xfer`）。
- 临时备份列表中放置与当前库不同的备份项 `local-mysql__bidui__uvb__20261220-010000.uvbak`，用于验证还原弹窗跟随当前库（`uvcat_test`）。

探针命令：

```bash
python3 .cc/probe_module_db_ctx.py
```

退出码：`0`，结果：`SUMMARY pass=32 fail=0`。

原始输出：

```text
[PASS] 页面加载并展示对象树  http://127.0.0.1:18731
  [PASS] 展开 local-mysql 并出现库节点
  [PASS] MySQL 右键 uvcat_test -> 备份此库 默认连接=local-mysql  {"exists": true, "schema": "uvcat_test", "conn": "local-mysql", "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}
  [PASS] MySQL 右键 uvcat_test -> 备份此库 默认库=uvcat_test  {"menu": {"title": "local-mysql · uvcat_test", "clicked": {"ok": true, "label": "备份此库…"}}, "form": {"exists": true, "schema": "uvcat_test", "conn": "local-mysql", "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] MySQL 右键 bidui -> 备份此库 默认连接=local-mysql  {"exists": true, "schema": "bidui", "conn": "local-mysql", "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}
  [PASS] MySQL 右键 bidui -> 备份此库 默认库=bidui  {"menu": {"title": "local-mysql · bidui", "clicked": {"ok": true, "label": "备份此库…"}}, "form": {"exists": true, "schema": "bidui", "conn": "local-mysql", "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] MySQL 右键 uvcat_test -> 导入向导 默认连接=local-mysql  {"menu": {"title": "local-mysql · uvcat_test", "clicked": {"ok": true, "label": "导入向导…"}}, "form": {"exists": true, "schema": "uvcat_test", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] MySQL 右键 uvcat_test -> 导入向导 默认目标库=uvcat_test  {"menu": {"title": "local-mysql · uvcat_test", "clicked": {"ok": true, "label": "导入向导…"}}, "form": {"exists": true, "schema": "uvcat_test", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] MySQL 右键 bidui -> 导入向导 默认连接=local-mysql  {"menu": {"title": "local-mysql · bidui", "clicked": {"ok": true, "label": "导入向导…"}}, "form": {"exists": true, "schema": "bidui", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] MySQL 右键 bidui -> 导入向导 默认目标库=bidui  {"menu": {"title": "local-mysql · bidui", "clicked": {"ok": true, "label": "导入向导…"}}, "form": {"exists": true, "schema": "bidui", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] 表节点已展开（uvcat_test.alt_probe / bidui.test_1）
  [PASS] 右键表 alt_probe（uvcat_test）-> 导出 默认连接=local-mysql  {"menu": {"title": "local-mysql · uvcat_test.alt_probe", "clicked": {"ok": true, "label": "导出 CSV…"}}, "form": {"exists": true, "schema": "uvcat_test", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] 右键表 alt_probe（uvcat_test）-> 导出 默认库=uvcat_test（不被左键 bidui 干扰）  {"menu": {"title": "local-mysql · uvcat_test.alt_probe", "clicked": {"ok": true, "label": "导出 CSV…"}}, "form": {"exists": true, "schema": "uvcat_test", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] 右键表 test_1（bidui）-> 导出 默认库=bidui  {"menu": {"title": "local-mysql · bidui.test_1", "clicked": {"ok": true, "label": "导出 CSV…"}}, "form": {"exists": true, "schema": "bidui", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] MySQL 右键 uvcat_test -> 数据字典 默认连接=local-mysql  {"menu": {"title": "local-mysql · uvcat_test", "clicked": {"ok": true, "label": "数据字典…"}}, "form": {"exists": true, "schema": "uvcat_test", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] MySQL 右键 uvcat_test -> 数据字典 默认库=uvcat_test  {"menu": {"title": "local-mysql · uvcat_test", "clicked": {"ok": true, "label": "数据字典…"}}, "form": {"exists": true, "schema": "uvcat_test", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] MySQL 右键 bidui -> 数据字典 默认连接=local-mysql  {"menu": {"title": "local-mysql · bidui", "clicked": {"ok": true, "label": "数据字典…"}}, "form": {"exists": true, "schema": "bidui", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] MySQL 右键 bidui -> 数据字典 默认库=bidui  {"menu": {"title": "local-mysql · bidui", "clicked": {"ok": true, "label": "数据字典…"}}, "form": {"exists": true, "schema": "bidui", "conn": "local-mysql", "disabled": false, "count": 45, "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}}
  [PASS] 还原测试前备份上下文=uvcat_test  {"exists": true, "schema": "uvcat_test", "conn": "local-mysql", "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}
  [PASS] 最近备份列表出现测试备份项
  [PASS] 还原弹窗默认目标库跟随当前库=uvcat_test（而非备份项名里的 bidui）  {"exists": true, "schema": "uvcat_test", "conn": "local-mysql"}
  [PASS] 还原弹窗默认目标连接=local-mysql  {"exists": true, "schema": "uvcat_test", "conn": "local-mysql"}
  [PASS] 上传 SQL 还原弹窗打开  {"opened": true, "exists": true, "schema": "uvcat_test", "conn": "local-mysql"}
  [PASS] 上传 SQL 还原默认目标库跟随当前库=uvcat_test  {"opened": true, "exists": true, "schema": "uvcat_test", "conn": "local-mysql"}
  [PASS] 上传 SQL 还原默认目标连接=local-mysql  {"opened": true, "exists": true, "schema": "uvcat_test", "conn": "local-mysql"}
  [PASS] 展开 local-postgres 并出现 schema 节点 webint_sd
  [PASS] 跨连接：PostgreSQL 右键 webint_sd -> 备份此库 默认连接=local-postgres  {"menu": {"title": "local-postgres · webint_sd", "clicked": {"ok": true, "label": "备份此库…"}}, "form": {"exists": true, "schema": "webint_sd", "conn": "local-postgres", "options": ["public", "webint_fresh_dst", "webint_sd", "webint_xfer"]}}
  [PASS] PostgreSQL 右键 webint_sd -> 备份此库 默认 schema=webint_sd  {"menu": {"title": "local-postgres · webint_sd", "clicked": {"ok": true, "label": "备份此库…"}}, "form": {"exists": true, "schema": "webint_sd", "conn": "local-postgres", "options": ["public", "webint_fresh_dst", "webint_sd", "webint_xfer"]}}
  [PASS] 备份模块内手动切换连接到 local-mysql 生效且默认库回到 devdb  {"exists": true, "schema": "devdb", "conn": "local-mysql", "options": ["bidui", "detection", "detection_masked", "devdb", "dpk", "dst_mariadb_mysql", "dst_mysql_mysql", "dst_postgres_mysql", "dst_sqlite_mysql", "information_schema", "mysql", "nb3_complex", "nb3_encodings", "nb3_routines", "nrestore", "obj_test", "perf_dst", "perf_src", "performance_schema", "rep_m", "restore_test", "sf_dst", "sf_src", "src_mysql", "sync_dst", "sync_src", "sys", "test_new_db", "uv_adm_dst", "uv_adm_src", "uvcat_restore_test", "uvcat_test", "uvcpp_test", "uvdbview_restore_test", "uvdbview_test", "webint_fresh_sd", "webint_sd_src", "webint_sync_dst", "webint_sync_src", "xdst_mariadb_mysql", "xdst_mysql_mysql", "xdst_postgres_mysql", "xdst_sqlite_mysql", "xs_src", "xsrc_mysql"]}
  [PASS] PostgreSQL 右键 webint_sd -> 导入向导 默认连接=local-postgres  {"menu": {"title": "local-postgres · webint_sd", "clicked": {"ok": true, "label": "导入向导…"}}, "form": {"exists": true, "schema": "webint_sd", "conn": "local-postgres", "disabled": false, "count": 4, "options": ["public", "webint_fresh_dst", "webint_sd", "webint_xfer"]}}
  [PASS] PostgreSQL 右键 webint_sd -> 导入向导 默认 schema=webint_sd  {"menu": {"title": "local-postgres · webint_sd", "clicked": {"ok": true, "label": "导入向导…"}}, "form": {"exists": true, "schema": "webint_sd", "conn": "local-postgres", "disabled": false, "count": 4, "options": ["public", "webint_fresh_dst", "webint_sd", "webint_xfer"]}}
  [PASS] PostgreSQL 右键 webint_sd -> 数据字典 默认 schema=webint_sd  {"menu": {"title": "local-postgres · webint_sd", "clicked": {"ok": true, "label": "数据字典…"}}, "form": {"exists": true, "schema": "webint_sd", "conn": "local-postgres", "disabled": false, "count": 4, "options": ["public", "webint_fresh_dst", "webint_sd", "webint_xfer"]}}

SUMMARY pass=32 fail=0
```
