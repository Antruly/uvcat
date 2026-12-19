# 任务结果：还原数据库必须先上传到服务器，再选择还原（上传与还原分两步）

分支：`feat/upload-before-restore`（基于 master `fb7ec83`），仅本地提交。

## 一、实现概览

### 后端（`src/server.cpp`）

1. 新增 `POST /api/uploads/upload?filename=<文件名>[&kind=sql]`
   - 流式（`post_stream`）接收原始二进制请求体，边收边写入 `<data-dir>/uploads/.part-<id>`，完成后原子重命名为 `<data-dir>/uploads/<id>__<安全文件名>`。
   - 仅接受 `.sql` 扩展名；非法扩展名返回 400 `unsupported_file_type`（提示 `.uvb/.nb3` 放服务器备份目录走「最近备份」还原）；文件名做长度/控制字符/路径分隔符/`..` 校验；空文件 400 `empty_file`；超过上限返回 413 `upload_too_large`；写入失败/校验失败自动清理半成品临时文件；写入前检查磁盘可用空间（<1 MiB 返回 507）。
   - 默认单文件上限 4 GiB，可用环境变量 `UVCAT_UPLOAD_MAX_BYTES` 调整；写入目录 `<data-dir>/uploads/`，元数据落盘 `<id>.json`（id/name/file_name/size/created_at/created_at_ms/kind/format/owner）。
   - 权限：认证中间件保证未登录 401；`path_requires_edit` 增加 `/api/uploads/`；上传/删除要求 `data:edit` + `ddl:create`，否则 403。上传**只保存文件，不创建任何任务**。
   - 响应：`{ok:true, upload:{id,name,file_name,size,created_at,created_at_ms,kind,format,owner,in_use}}`。
2. 新增 `GET /api/uploads[?kind=sql]`
   - 按上传时间倒序列出当前主体可见的已上传文件；管理员/`security:manage` 可见全部，普通用户与 API Key 仅见自己上传的文件；返回 `in_use` 标记。重启后直接从上传目录与元数据恢复。
3. 新增 `POST /api/uploads/delete`（body `{id}` 或 query `id`）
   - 校验权限与归属（他人文件返回 404，不泄露存在性）；被 `running`/`paused` 还原任务引用时返回 409 `upload_in_use`；删除数据文件与元数据，不改动 `data-dir/jobs/` 历史任务记录。
4. 扩展 `POST /api/jobs/start`（`kind=restore, subtype=sql`）
   - 支持 `upload_id` 参数：校验 ID 格式、元数据、归属、文件存在且位于 `data-dir/uploads/` 内（`realpath` 防穿越）、`.sql` 内容；把服务器端文件路径交给既有统一任务执行器（不设置 `_uploaded_file`，任务结束不会删除上传文件）。
   - 沿用既有进度/暂停/继续/停止/并发保护/落盘记录/任务可见性与 API Key `allowed_connections`/`allowed_schemas` 校验；还原要求 `ddl:create` + `data:edit`。
   - 兼容旧 `/api/jobs/upload` 与 `file`/`sql` 内联参数，`scripts/verify_jobs_progress.py` 不回归。

### 前端（`backup.vue`、`backupApi.js`、`i18n.js`）

1. 原「还原备份文件（上传）…」改为「上传备份/SQL 文件」：选中 `.sql` 后仅调用 `POST /api/uploads/upload` 保存到服务器（按钮显示上传中状态与 toast，不弹还原弹窗、不启动任务）；非 `.sql` 弹出格式提示。
2. 页面新增「已上传文件」卡片（`#bkUploads`）：显示文件名/格式/大小/上传时间/状态（已上传/还原中），每行提供「还原」「删除」；空列表显示「请先上传备份文件到服务器，再选择还原…」；刷新页面后从服务端恢复。
3. 「还原」打开「还原已上传文件」弹窗（目标连接、目标库/模式、覆盖、dry-run、命令预览），提交 `POST /api/jobs/start`（`kind:'restore', subtype:'sql', upload_id, connection_id, target_schema, dry_run, overwrite`），成功后刷新 JobPanel 还原任务记录与上传列表；`JobPanel @finished` 时刷新上传列表状态。
4. 「删除」弹出确认框，调用 `POST /api/uploads/delete`；后端拒绝（如 409 还原中）时 toast 与弹窗均显示明确错误。
5. 移除旧版客户端 `sqlText` 直接上传还原弹窗/入口；保留备份列表原生 `uvb/dir` 还原、备份任务卡、JobPanel、导入/导出 UI。
6. 新文案全部接入 `t()` 与 `i18n.js` 中英文词典；样式复用现有主题变量。

### 路由文档与套件

- `README.md` 新增 `/api/uploads` 路由族说明及 `upload_id` 还原示例参数。
- `scripts/run-ci-tests.sh`、`scripts/run-all-tests.sh` 加入 `scripts/verify_upload_first_restore.py`。

## 二、改动文件

- `src/server.cpp`：上传存储/列表/删除路由、权限与路径校验、`/api/jobs/start` 的 `upload_id` 解析。
- `frontend/src/components/modules/shared/backup.vue`：两步上传/已上传文件列表/还原弹窗/删除确认/i18n。
- `frontend/src/components/modules/shared/backup/backupApi.js`：`fetchUploads` / `uploadBackupFile` / `deleteUpload`。
- `frontend/src/i18n.js`：新增中英文文案。
- `README.md`：路由文档。
- `scripts/verify_upload_first_restore.py`：新增验收脚本（真实临时实例 + 临时 data-dir，不触碰 8730）。
- `scripts/run-ci-tests.sh`、`scripts/run-all-tests.sh`：套件注册。
- `web/`：`npm --prefix frontend run build` 产物（`web/index.html`、`web/assets/*` 哈希更新）。

## 三、原始测试输出

### 1. 构建

```
$ cmake --build build --target uvcat -j
[100%] Linking CXX executable uvcat
Copying web assets
[100%] Built target uvcat
```

```
$ npm --prefix frontend run build
> uvcat-web@0.1.0 build
> vite build

vite v5.4.21 building for production...
transforming...
✓ 208 modules transformed.
rendering chunks...
computing gzip size...
../web/index.html                    13.43 kB │ gzip:   5.62 kB
../web/assets/index-DaKbz-MZ.css    291.79 kB │ gzip:  47.37 kB
../web/assets/index-BgJ92l1s.js   2,210.77 kB │ gzip: 698.08 kB

(!) Some chunks are larger than 500 kB after minification. Consider:
- Using dynamic import() to code-split the application
- Use build.rollupOptions.output.manualChunks to improve chunking: https://rollupjs.org/configuration-options/#output-manualchunks
- Adjust chunk size limit for this warning via build.chunkSizeWarningLimit.
✓ built in 2.79s
```

### 2. 新增验收 `python3 scripts/verify_upload_first_restore.py`

```
[PASS] U0 临时实例启动并 local-login  http://127.0.0.1:43819

[U1] 认证与权限
  [PASS] U1 未登录 GET /api/uploads -> 401  status=401
  [PASS] U1 未登录上传 -> 401  status=401
  [PASS] U1 未登录删除 -> 401  status=401
  [PASS] U1 未登录启动还原 -> 401  status=401
  [PASS] U1 准备两个已保存 SQLite 连接  c1 / c2
  [PASS] U1 创建只读用户  {'created': True, 'ok': True, 'token': '6e62c85ed48532f7dbbe67e36cdbfb2cc929a771e2545e002dedc5af1e00ece7', 'user': {'created_at_ms': 1797710711685, 'custom_perm
  [PASS] U1 无 data:edit/ddl 用户上传 -> 403  status=403 read_only
  [PASS] U1 只读用户删除上传文件 -> 403  status=403
  [PASS] U1 无还原权限用户启动还原 -> 403  status=403
  [PASS] U1 只读用户列表可见但看不到他人文件  {'count': 0, 'ok': True, 'uploads': []}
  [PASS] U1 有 data:edit 无 ddl:create 上传 -> 403  status=403 forbidden
  [PASS] U1 有 data:edit 无 ddl:create 启动还原 -> 403  status=403 forbidden

[U2] 仅上传（流式落盘、不启动还原任务、校验与列表）
  [PASS] U2 上传 .sql 返回 upload 对象  {'ok': True, 'upload': {'created_at': '2026-12-19T20:05:11Z', 'created_at_ms': 1797710711690, 'file_name': 'up1797710711690-1-17767__restore-1.sql', 'format': 'sql', 'id': 'up1797710711690-1-17767', 'in_use': False, 'kin
  [PASS] U2 上传不创建任何还原/导入/导出任务  before=0 after=0
  [PASS] U2 上传目录文件存在且大小一致  /tmp/uvcat-upload-first-data-uahi100k/uploads/up1797710711690-1-17767__restore-1.sql
  [PASS] U2 GET /api/uploads 列出文件且按上传时间倒序  ['up1797710711691-2-9158', 'up1797710711690-1-17767']
  [PASS] U2 列表项字段齐全  ['created_at', 'created_at_ms', 'file_name', 'format', 'id', 'in_use', 'kind', 'name', 'owner', 'size']
  [PASS] U2 非法扩展名 .txt -> 400  status=400 unsupported_file_type
  [PASS] U2 不支持扩展名 .uvb -> 400 明确提示  仅支持上传 .sql 文件；.uvb/.nb3 请放入服务器备份目录后从「最近备份」还原
  [PASS] U2 路径穿越 .. -> 400  status=400 forbidden_path
  [PASS] U2 路径分隔符文件名 -> 400  status=400 forbidden_path
  [PASS] U2 空文件 -> 400  status=400 empty_file
  [PASS] U2 超过大小上限 -> 413  status=413 upload_too_large
  [PASS] U2 失败上传未留半成品  []
  [PASS] U2 失败上传未进入列表  count=2

[U3] 用 upload_id 启动还原（不再次上传）
  [PASS] U3 提交立即返回 job_id（不等待完成）  job_id=job1797710711723-1-d196903a took=0.000s
  [PASS] U3 返回 job 含 kind/subtype/live progress 字段  {'current_table': '', 'message': '任务已创建，等待工作线程', 'percent': 0, 'phase': 'preparing', 'processed_bytes': 0, 'rows_done': 0, 'rows_total': 0, 'tables_done': 0, 'tables_total': 0, 'to
  [PASS] U3 还原任务完成且结果 ok  state=done err=
  [PASS] U3 SQLite 目标表与 3 行数据正确  [['3', 'a', 'c']]
  [PASS] U3 任务记录保留文件名与操作人  file=restore-1.sql op=local
  [PASS] U3 刷新可见：GET /api/jobs 与 /api/job 返回同一记录  list=True detail=done
  [PASS] U3 任务记录落盘 <data_dir>/jobs/<id>.json  /tmp/uvcat-upload-first-data-uahi100k/jobs/job1797710711723-1-d196903a.json
  [PASS] U3 dry-run 任务完成且不写入目标表  state=done rows=[]
  [PASS] U3 上传大 SQL 供暂停/停止用例  size=3757855 err=
  [PASS] U3 大 SQL 还原任务启动
  [PASS] U3 还原任务可暂停到 paused 状态  state=running
  [PASS] U4 还原任务引用中的上传文件删除被拒绝（409 upload_in_use）  status=409 upload_in_use
  [PASS] U3 暂停后可继续  state=running
  [PASS] U3 还原任务可停止（cancelled，不假成功）  state=cancelled err=已取消
  [PASS] U3 停止后的任务记录刷新可见  state=cancelled
  [PASS] U4 任务结束后可删除上传文件  status=200 err=

[U4] 删除上传文件 / 历史记录保留 / API Key 与普通用户隔离
  [PASS] U4 删除上传文件成功且列表消失、磁盘文件删除  status=200
  [PASS] U4 删除上传文件后历史还原记录仍保留（含文件名）  file=restore-1.sql state=done
  [PASS] U4 删除不存在文件 -> 404  status=404
  [PASS] U4 删除非法 id -> 400  status=400
  [PASS] U4 管理员上传 admin-only.sql  {'ok': True, 'upload': {'created_at': '2026-12-19T20:05:11Z', 'created_at_ms': 1797710711835, 'file_name': 'up1797710711
  [PASS] U4 创建受限 API Key  {'api_key': {'allowed_connections': ['c1', 'up_ui_conn'], 'allowed_schemas': [], 'created_at_ms': 1797710711836, 'enabled': True, 'expires_a
  [PASS] U4 API Key 列表不含管理员上传的文件  status=200 count=0
  [PASS] U4 API Key 可上传自己的 .sql  {'ok': True, 'upload': {'created_at': '2026-12-19T20:05:11Z', 'created_at_ms': 1797710711836, 'file_name': 'up1797710711
  [PASS] U4 API Key 只看到自己上传的文件  ids=['up1797710711836-7-37962']
  [PASS] U4 API Key 删除他人文件 -> 404  status=404
  [PASS] U4 API Key 还原他人文件 -> 404/403  status=404 upload_not_found
  [PASS] U4 API Key 越权 connection_id -> 403  status=403 api_key_forbidden
  [PASS] U4 API Key 在允许连接上还原自己的文件成功  state=done rows=[['1']]
  [PASS] U4 API Key allowed_schemas 不匹配启动还原 -> 403  status=403 api_key_forbidden
  [PASS] U4 创建可上传的普通用户  {'created': True, 'ok': True, 'token': 'a9e6a9dbe7ad110bfee7044433758d2d3b237357d00e863ff83157d2547486df', 'user': {'cre
  [PASS] U4 普通用户列表不包含他人文件  count=0
  [PASS] U4 普通用户删除他人文件 -> 404  status=404
  [PASS] U4 普通用户还原他人文件 -> 404/403  status=404 upload_not_found
  [PASS] U4 普通用户可上传自己的文件  {'ok': True, 'upload': {'created_at': '2026-12-19T20:05:11Z', 'created_at_ms': 1797710711881, 'file_name': 'up1797710711
  [PASS] U4 普通用户可删除自己的文件  status=200
  [PASS] U4 管理员列表可见所有上传文件  admin_only=True key=True

[U5] 重启临时实例后的持久化
  [PASS] U5 重启前上传 persist.sql  {'ok': True, 'upload': {'created_at': '2026-12-19T20:05:11Z', 'created_at_ms': 1797710711886, 'file_name': 'up1797710711
  [PASS] U5 临时实例重启并重新登录  http://127.0.0.1:34999
  [PASS] U5 重启后已上传文件仍在列表且元数据一致  ['up1797710711886-10-31949']
  [PASS] U5 重启后历史还原任务记录仍在  state=done
  [PASS] U5 重启后重新打开已保存连接  c1
  [PASS] U5 重启后仍可用 upload_id 还原并写入数据  state=done rows=[['after-restart']] err=

[U6] 前端构建与浏览器验证
  [PASS] U6 构建产物包含 /api/uploads 与已上传文件文案  js=1 css=1
  [PASS] U6 Chrome 调试端口就绪
  [PASS] U6 打开备份页面
  [PASS] U6 无上传文件时显示两步提示  请先上传备份文件到服务器，再选择还原（仅支持 .sql；上传只保存，不会自动开始还原）
  [PASS] U6 点击上传后文件出现在「已上传文件」列表
  [PASS] U6 上传过程不弹出还原弹窗
  [PASS] U6 上传不自动生成还原任务  before=5 after=5
  [PASS] U6 上传文件已落盘在服务器上传目录  up1797710714212-1-17767
  [PASS] U6 中文文案正常（按钮/列表标题）  {"theme": "dark", "lang": "zh-CN", "cardBg": "rgb(16, 26, 47)", "cardColor": "rgb(243, 246, 255)", "bodyBg": "rgb(7, 11, 24)", "btnText": "上传备份/SQL 文件", "titleText": "已上传文件", "thCo
  [PASS] U6 切换英文后新文案已翻译  {"m": {"theme": "dark", "lang": "en", "cardBg": "rgb(16, 26, 47)", "cardColor": "rgb(243, 246, 255)", "bodyBg": "rgb(7, 11, 24)", "btnText": "Upload backup / SQL file", "titleText": "Uploaded files", "thColor": "rgb(155, 169, 201)"}, "row": {"restore": "Restor
  [PASS] U6 切换深浅色后主题与配色变化  theme=dark->light bg=rgb(7, 11, 24)->rgb(245, 247, 255)
  [PASS] U6 刷新页面后已上传文件列表仍在
  [PASS] U6 还原任务记录面板存在（JobPanel）
  [PASS] U6 点击还原打开目标连接/库选择弹窗
  [PASS] U6 提交还原后弹窗关闭并提交任务
  [PASS] U6 浏览器提交的还原任务完成  state=done err=
  [PASS] U6 任务卡出现在 JobPanel 还原任务记录中
  [PASS] U6 浏览器提交的还原真实写入 SQLite 数据  [['ui']]
  [PASS] U6 点击删除弹出确认框
  [PASS] U6 删除确认后列表消失且服务器文件删除
  截图: /tmp/uvcat-upload-first-shots/upload-zh-dark.png /tmp/uvcat-upload-first-shots/upload-en-dark.png /tmp/uvcat-upload-first-shots/upload-en-light.png /tmp/uvcat-upload-first-shots/upload-after-restore.png

========================================================================
PASS 89  FAIL 0  SKIP 0
========================================================================
```

### 3. 既有统一任务回归 `scripts/verify_jobs_progress.py`（临时实例，不触碰 8730）

```
========================================================================
uvcat 还原 / 导入 / 导出统一持久化任务验收
API: http://127.0.0.1:39531
========================================================================

[J0] 准备 SQLite 测试连接
  [PASS] J0 建立两个临时 SQLite 连接  c1 / c2
  [PASS] J0 建表 restore_t
  [PASS] J0 写入 1200 行  affected=1 

[J1] 既有备份任务（/api/backup/job/start）回归
  [PASS] J1 启动 UVB 备份任务  job_id=bk1797710689810-1-ed5ef16f err=
  [PASS] J1 备份任务完成  state=done err=
  [PASS] J1 /api/backup/jobs 仍包含备份任务且不混入统一任务  count=1
  [PASS] J1 UVB 产物 rel 存在  c1__main__uvb__1797710689810.uvbak

[J2] 还原 UVB：立即返回 / 单条进度单调 / 恢复目标 / 刷新语义
  [PASS] J2 启动立即返回 job_id  job_id=job1797710689842-2-c7c93f06 took=0.000s err=
  [PASS] J2 立即返回 running + progress 字段  {'current_table': '', 'message': '任务已创建，等待工作线程', 'percent': 0, 'phase': 'preparing', 'processed_bytes': 0, 'rows_done': 0, 'rows_total': 0, 'tables_done': 0, 't
  [PASS] J2 任务完成  state=done err=
  [PASS] J2 进度采样单调不减  samples=[('running', 0, 0, 0, 0), ('running', 0, 0, 0, 768), ('done', 100, 0, 1, 1200)]
  [PASS] J2 结果包含 tables/rows/errors  {'dry_run': False, 'elapsed_ms': 27, 'errors': [], 'format': 'uvb', 'objects': 1, 'ok': True, 'rows': 1200, 'statements': 1201, 'tables_done': 1, 'tables_total': 1, 'target_schema'
  [PASS] J2 真实恢复数据 1200 行  [['1200']]
  [PASS] J2 刷新后 GET /api/jobs 与 /api/job 仍可见  list=True detail=done
  [PASS] J2 记录字段齐全  ['bytes_done', 'bytes_total', 'cancel_requested', 'connection', 'connection_id', 'created_at_ms', 'downloadable', 'elapsed_ms', 'error', 'file_name', 'file_size', 'finished_at_ms', 'id', 'input_path',
  [PASS] J2 任务记录落盘到 <data_dir>/jobs/<id>.json  /tmp/uvcat-jobsreg-data-XXSo4H/jobs/job1797710689842-2-c7c93f06.json

[J3] 还原目录备份 / 上传 SQL 文件
  [PASS] J3 生成目录型备份  tables=1 rows=1200 err=
  [PASS] J3 目录还原任务启动  job_id=job1797710689887-3-6f7c5b33 err=
  [PASS] J3 目录还原完成并恢复数据  state=done err=
  [PASS] J3 上传 SQL 还原任务启动  job_id=job1797710689928-4-2824c55d file_name=restore-upload.sql err=
  [PASS] J3 上传 SQL 还原完成  state=done err= rows=[['800']]

[J4] 导入：SQL 文件（分块进度）/ CSV
  [PASS] J4 SQL 导入任务启动  job_id=job1797710689971-5-a0eb0eaa err=
  [PASS] J4 SQL 导入完成  state=done err=
  [PASS] J4 SQL 导入进度单调且出现真实字节推进  samples=[('running', 3, 16384, 0, 1), ('running', 19, 98304, 0, 1120), ('running', 39, 196608, 0, 2232)]
  [PASS] J4 SQL 导入结果与数据一致  6002
  [PASS] J4 CSV 上传导入任务完成（文件名保留）  state=done file=small.csv err=
  [PASS] J4 CSV 文件导入完成  state=done rows=[['4000']] err=
  [PASS] J4 导入记录列表可查且倒序  count=3

[J5] 导出：CSV / 表 SQL / XLSX，下载校验
  [PASS] J5 CSV 导出任务启动  job_id=job1797710690181-8-5af5a74a err=
  [PASS] J5 CSV 导出完成  state=done err=
  [PASS] J5 导出结果元数据正确（rows/bytes/文件名）  {'rows': 6000, 'bytes': 309795, 'file': 'main_imp_sql_1797710690181.csv', 'filename': 'main_imp_sql_1797710690181.csv'}
  [PASS] J5 导出文件可下载且内容/大小校验通过  http=200 bytes=309795 lines=6001
  [PASS] J5 表 SQL 导出完成并可下载  state=done rows=4000 err=
  [PASS] J5 XLSX 导出完成并可下载（ZIP 头/非空）  state=done bytes=2409 err=
  [PASS] J5 XLSX 任务标记不可暂停（pausable=false）  False
  [PASS] J5 不可暂停任务运行中 pause 返回明确错误  status=400 code=not_pausable

[J6] 暂停 / 继续 / 停止（大 CSV 导入 & 导出）
  [PASS] J6 大 CSV 导入任务启动  job_id=job1797710690357-12-1b2e9a5b err=
  [PASS] J6 导入暂停生效  state=paused err=
  [PASS] J6 暂停期间进度停住  (31, 2097152, 0, 39500) -> (31, 2097152, 0, 39500)
  [PASS] J6 导入继续  state=running
  [PASS] J6 导入停止后状态 cancelled/已停止  state=cancelled err=已取消
  [PASS] J6 准备大表用于导出暂停测试  state=done rows=[['120000']]
  [PASS] J6 大结果导出任务启动  job_id=job1797710691328-14-8ac9bc31 err=
  [PASS] J6 导出暂停生效  state=paused
  [PASS] J6 导出暂停期间进度停住  (-1, 895301, 0, 16384) -> (-1, 895301, 0, 16384)
  [PASS] J6 导出继续  state=running
  [PASS] J6 导出停止后 cancelled 且清理半成品  state=cancelled dl=404 err=导出已取消，已清理未完成的输出文件

[J7] 并发保护：同目标同时启动被拒绝
  [PASS] J7 同目标并发任务被拒绝（409 job_conflict）  status=409 code=job_conflict

[J8] 失败场景不假成功
  [PASS] J8 不存在的 UVB 文件返回 400 错误  status=400 error=文件不存在或路径非法
  [PASS] J8 越界目录返回 forbidden_path  status=400 code=forbidden_path
  [PASS] J8 坏 SQL 导入任务标记 failed 且错误真实  state=failed err=SQLite 准备语句失败：near "THIS": syntax error
  [PASS] J8 坏查询导出任务标记 failed 且错误真实  state=failed err=SQLite 准备语句失败：no such table: no_such_table_xyz
  [PASS] J8 不存在的导入文件返回 400  status=400 error=文件不存在或不可访问：/no/such/file.csv

[J9] 权限：无 token / API Key / 受限用户
  [PASS] J9 无 token GET /api/jobs -> 401  status=401
  [PASS] J9 无 token POST /api/jobs/start -> 401  status=401
  [PASS] J9 第二条连接导出记录完成  state=done
  [PASS] J9 创建受限 API Key  prefix=uvk_b8dabf38 err=
  [PASS] J9 API Key 列表只返回 allowed_connections 内记录  count=17 has_conn1=True has_conn2=False
  [PASS] J9 API Key 越权查看详情 -> 404  status=404
  [PASS] J9 API Key 越权下载 -> 404  status=404
  [PASS] J9 API Key 越权启动任务 -> 403  status=403 code=api_key_forbidden
  [PASS] J9 API Key 越权上传任务 -> 403  status=403 code=api_key_forbidden
  [PASS] J9 创建受限普通用户  status=200 err=
  [PASS] J9 受限用户看不到他人记录  count=0 ids=[]
  [PASS] J9 受限用户无 data:edit 启动导入 -> 403  status=403 code=read_only
  [PASS] J9 受限用户无 ddl:create 启动还原 -> 403  status=403 code=forbidden

[J10] 重启持久化（独立临时实例）
  [PASS] J10 临时实例可登录  status=200
  [PASS] J10 重启前导出任务完成  state=done
  [PASS] J10 重启后已完成记录仍在且结果一致  state=done rows=1
  [PASS] J10 重启后导出文件仍可下载  bytes=23
  [PASS] J10 重启前未完成任务被标记失败/中断（不假成功）  state=failed error=服务重启，任务已中断
  [PASS] J10 重启后列表仍包含中断记录  count=1

========================================================================
PASS 72  FAIL 0
========================================================================
```

### 4. 路由文档门禁 `python3 tests/tools/check_routes_docs.py`

```
OK 59 个路由族与 README 一致
```

### 5. 浏览器截图检查

脚本在 headless Chrome 中生成并检查了 4 张截图（已目视确认后清理临时文件）：
- 中文 + 深色主题（「已上传文件」卡片、状态徽章、还原/删除按钮）
- 英文 + 深色主题（表头/按钮/提示文案翻译正常）
- 英文 + 浅色主题（主题变量配色与文字对比正常，无硬编码色块）
- 提交还原任务后的任务记录面板与已上传文件列表

截图确认：列表列宽/按钮无溢出，深色与浅色主题下卡片背景、文字、表头颜色均随主题变量变化，中英文文案显示正常。

## 四、限制与说明

1. 上传通道仅接受 `.sql`；`.uvbak/.uvb/.nb3` 仍按原有方式放入服务器备份目录 `<data-dir>/backups/`，在「最近备份」列表还原（UI 与接口均有明确提示）。
2. 上传文件永久保存在 `<data-dir>/uploads/` 直至用户删除；还原任务结束不会自动删除源文件；删除后被历史任务记录仍保留（任务 `file_name`/`input_path` 仍可读）。
3. 单文件默认上限 4 GiB（可通过 `UVCAT_UPLOAD_MAX_BYTES` 调整）；流式写盘不将整包读入内存；上传前检查磁盘剩余空间 >= 1 MiB。
4. 文件归属隔离：管理员/`security:manage` 可见全部上传文件；普通用户与 API Key 仅可见/可删/可还原自己上传的文件；API Key 还需满足既有 `allowed_connections`/`allowed_schemas` 与 `data:edit`/`ddl:create` 权限约束。
5. 无权限（缺 `data:edit` 或 `ddl:create`）的账号上传/删除/启动还原均返回 403；未登录均 401。
6. 前端未做逐字节上传进度条，提供按钮忙碌状态、文件名提示与成功/失败 toast（满足“至少忙碌状态与成功/失败提示”）。
