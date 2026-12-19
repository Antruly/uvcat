# 任务调度多时间模式 + 备份页跳转预填验收结果

- 日期：2026-12-20
- worktree：`/home/zwy/dev/uvcat-cc-bksched`
- 临时实例：`./build/uvcat --port 18732 --web-root web --data-dir /tmp/uvcat-verify-sched`（独立端口 18732，未触碰 8730；构建/测试时显式使用 libuvcpp 1.15.1 与 bundled mysql-client 动态库）
- 测试凭据：`UVCAT_TEST_CREDENTIALS=/home/zwy/dev/uvcat/tests/fixtures/credentials.env`
- 说明：`scripts/verify_schedule.py` 已改为按 `UVCAT_API` 端口定位并只停止该端口的实例，`UVCAT_SCHED_DATA_DIR` 可指定独立数据目录，避免误停 8730；新增 `scripts/verify_schedule_modes.py` 与 `scripts/probe_backup_schedule_prefill.py`。

## 1. 后端构建：cmake --build build -j

```text
$ LD_LIBRARY_PATH=$PWD/third_party/mysql-client/lib:$HOME/.local/opt/libuvcpp/1.15.1/lib cmake --build build -j
[ 87%] Built target uvcat_core
[ 89%] Built target uvcat-verify
[ 91%] Built target uvcat-unit-test
[ 93%] Built target uvcat
[ 95%] Built target uvcat-history-test
[ 97%] Built target uvcat-format-test
[100%] Built target uvcat-schedule-test
EXIT=0
```

## 2. 前端构建：npm --prefix frontend run build

```text
$ npm --prefix frontend run build

> uvcat-web@0.1.0 build
> vite build

vite v5.4.21 building for production...
transforming...
✓ 203 modules transformed.
rendering chunks...
computing gzip size...
../web/index.html                    13.43 kB │ gzip:   5.63 kB
../web/assets/index-DXEXTR8o.css    270.41 kB │ gzip:  43.65 kB
../web/assets/index-7ESqY66U.js   2,158.60 kB │ gzip: 680.64 kB

(!) Some chunks are larger than 500 kB after minification. Consider:
- Using dynamic import() to code-split the application
- Use build.rollupOptions.output.manualChunks to improve chunking: https://rollupjs.org/configuration-options/#output-manualchunks
- Adjust chunk size limit for this warning via build.chunkSizeWarningLimit.
✓ built in 2.68s
EXIT=0
```

## 3. 纯时间计算单测：./build/uvcat-schedule-test --verbose

```text
$ ./build/uvcat-schedule-test --verbose
uvcat 调度时间模型单测
  [PASS] unit second
  [PASS] unit s
  [PASS] unit minute
  [PASS] unit hours
  [PASS] unit day
  [PASS] unit invalid
  [PASS] unit minute multiplier
  [PASS] unit day multiplier
  [PASS] time HH:MM:SS
  [PASS] time normalized short
  [PASS] time rejects 24h
  [PASS] time rejects minute 60
  [PASS] date valid
  [PASS] date leap valid
  [PASS] date non-leap invalid
  [PASS] date month invalid
  [PASS] validate 2s interval ok
  [PASS] 2s interval_sec=2
  [PASS] next due 2s
  [PASS] next due after trigger 2s
  [PASS] validate 5min x3 ok
  [PASS] 5min interval_sec=300
  [PASS] not completed at 2/3
  [PASS] completed at 3/3
  [PASS] completed -> next 0
  [PASS] invalid unit rejected
  [PASS] zero value rejected
  [PASS] negative max_runs rejected
  [PASS] validate weekly ok
  [PASS] weekly sorted/dedup weekdays
  [PASS] weekly normalized time
  [PASS] weekly next Monday 03:30
  [PASS] weekly after trigger -> Wednesday 03:30
  [PASS] weekly cross week -> next Monday
  [PASS] weekly cross year -> 2027-01-04
  [PASS] weekly empty weekdays rejected
  [PASS] weekly weekday 8 rejected
  [PASS] weekly bad time rejected
  [PASS] validate future date ok
  [PASS] date defaults max_runs=1
  [PASS] date next equals target
  [PASS] date after trigger -> 0
  [PASS] date completed after run
  [PASS] past date rejected
  [PASS] invalid calendar date rejected
  [PASS] date max_runs>1 rejected
  [PASS] local parts roundtrip
  [PASS] Asia/Shanghai offset +8h
  [PASS] iso8601 epoch 0
PASS 49  FAIL 0
EXIT=0
```

## 4. 路由文档检查：python3 tests/tools/check_routes_docs.py

```text
$ python3 tests/tools/check_routes_docs.py
OK 54 个路由族与 README 一致
EXIT=0
```

## 5. 原有调度验收：python3 scripts/verify_schedule.py

```text
$ UVCAT_API=http://127.0.0.1:18732 UVCAT_SCHED_DATA_DIR=/tmp/uvcat-verify-sched python3 scripts/verify_schedule.py
==================================================================
uvcat 定时备份调度验收
==================================================================

[1] 新增定时任务
  [PASS] 1.1 add 返回 ok  {"ok":true,"id":"s1"}
  [PASS] 1.2 返回服务端 id  id=s1

[2] 列表与口令脱敏
  [PASS] 2.1 list 含新任务  {"ok":true,"count":1,"tasks":[{"id":"s1","name":"sched-test","kind":"schema","connection":{"kind":"mysql","host":"127.0.0.1","port":3306,"user":"dev","database":"devdb"},"has_password":true,"schema":"devdb","out_dir":"/tmp/uvcat-sched-test","interval_sec":60,"mode":"interval","interval_value":60,"in
  [PASS] 2.2 响应无 password 字段
  [PASS] 2.3 响应无口令明文
  [PASS] 2.4 has_password=true
  [PASS] 2.5 interval_sec=60
  [PASS] 2.6 kind=schema
  [PASS] 2.6b 列表文本未泄漏口令

[3] 定时触发（首次 ≤75 秒）
  [PASS] 3.1 out_dir 下出现备份文件  ['data/cc_ie_imp_tmp_1019.tsv.gz', 'data/cc_ie_rev_tmp_1019.tsv.gz', 'data/cc_sqldump_rev_tmp.tsv.gz', 'data/dup1.tsv.gz', 'data/eblob.tsv.gz']
  [PASS] 3.2 last_status=ok
  [PASS] 3.3 last_run 已填写  2026-12-19T18:23:31Z

[4] 第二个自动周期（间隔 60 秒）
  [PASS] 4.1 60 秒后再次自动执行  2026-12-19T18:23:31Z -> 2026-12-19T18:24:31Z
  [PASS] 4.2 备份文件时间戳更新  manifest.json,data/uvcpp_insert_stream_t.tsv.gz,data/uvcpp_db_types.tsv.gz,data/uvcpp_db_pool_probe.tsv.gz
  [PASS] 4.3 本次仍为 ok

[5] run_now 立即执行
  [PASS] 5.1 run_now 接受请求  {"ok":true,"id":"s1","started":true}
  [PASS] 5.2 run_now 完成后 last_status=ok
  [PASS] 5.3 文件时间戳再次更新  data/lob_probe.tsv.gz,data/eblob.tsv.gz,data/dup1.tsv.gz,data/cc_sqldump_rev_tmp.tsv.gz
  [PASS] 5.4 列表无口令明文

[6] 启停开关
  [PASS] 6.1 disable ok  {"ok":true,"id":"s1","enabled":false}
  [PASS] 6.2 list 里 enabled=false
  [PASS] 6.3 enable ok  {"ok":true,"id":"s1","enabled":true}
  [PASS] 6.4 list 里 enabled=true

[7] 删除后不再执行
  [PASS] 7.1 remove ok  {"ok":true,"removed":"s1"}
  [PASS] 7.2 列表里已无该任务
  [PASS] 7.3 删除后 70 秒无新备份
  [PASS] 7.4 schedules.json 不再含该 id
  [PASS] 7.5 schedules.json 权限 0600  0o600

[8] 重启后任务仍在（持久化）
  [PASS] 8.1 新增持久化测试任务  {"ok":true,"id":"s2"}
  [PASS] 8.2 服务已停止
  [PASS] 8.3 服务重新启动
  [PASS] 8.4 重启后任务仍在 list 里  id=s2
  [PASS] 8.5 重启后仍是 disabled
  [PASS] 8.6 重启后响应仍无口令明文

==================================================================
PASS 34  FAIL 0
==================================================================
EXIT=0
```

## 6. 多时间模式 API 验收：python3 scripts/verify_schedule_modes.py

```text
$ UVCAT_API=http://127.0.0.1:18732 UVCAT_SCHED_DATA_DIR=/tmp/uvcat-verify-sched python3 scripts/verify_schedule_modes.py
==================================================================
uvcat 定时任务多时间模式验收
==================================================================

[1] 旧 interval_sec 兼容与结构化字段回显
  [PASS] 1.1 旧请求 interval_sec=60 可添加  {"ok":true,"id":"s27"}
  [PASS] 1.2 回显 mode/interval_value/unit/max_runs  {"id": "s27", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 1, "user": "x", "database": "d"}, "has_password": true, "schema": "d", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 60, "mode": "interval", "interval_value": 60, "interva
  [PASS] 1.3 旧请求 interval_sec<60 仍被拒绝  {"ok":false,"error":"interval_sec 不能小于 60"}

[2] 间隔模式：校验与秒级触发
  [PASS] 2.1 拒绝 非法单位  {"ok":false,"error":"间隔单位必须是 second / minute / hour / day"}
  [PASS] 2.1 拒绝 数值<=0  {"ok":false,"error":"间隔数值必须大于 0"}
  [PASS] 2.1 拒绝 次数<0  {"ok":false,"error":"执行次数不能小于 0"}
  [PASS] 2.1 拒绝 未知 mode  {"ok":false,"error":"mode 必须是 interval / weekly / date"}
  [PASS] 2.2 2 秒间隔任务添加成功  {"ok":true,"id":"s28"}
  [PASS] 2.3 新结构化间隔正常回显  {"id": "s28", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev", "database": "devdb"}, "has_password": true, "schema": "devdb", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 2
  [PASS] 2.4 2 秒间隔触发 2 次后完成  {"id": "s28", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev", "database": "devdb"}, "has_password": true, "schema": "devdb", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 2, "mode": "interval", "interval_value": 
  [PASS] 2.5 completed=true / enabled=false / remaining=0 / next_run=null  {"id": "s28", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev", "database": "devdb"}, "has_password": true, "schema": "devdb", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 2, "mode": "interval", "interval_value": 
  [PASS] 2.6 定时备份执行成功并生成文件（输出目录规则）  ok files=['cc_ie_imp_tmp_1019.sql', 'cc_ie_imp_tmp_1019.tsv.gz', 'cc_ie_rev_tmp_1019.sql', 'cc_ie_rev_tmp_1019.tsv.gz', 'cc_sqldump_rev_tmp.sql']

[3] 每周固定时间
  [PASS] 3.1 拒绝 星期为空  {"ok":false,"error":"每周模式至少选择一个星期"}
  [PASS] 3.1 拒绝 星期越界  {"ok":false,"error":"星期必须是 1..7（1=周一，7=周日）"}
  [PASS] 3.1 拒绝 非法时间  {"ok":false,"error":"时间格式必须为 HH:MM:SS（时 0-23，分/秒 0-59）"}
  [PASS] 3.2 每周任务添加成功  {"ok":true,"id":"s29"}
  [PASS] 3.3 星期排序去重/时间归一化  {"id": "s29", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 1, "user": "x", "database": "d"}, "has_password": true, "schema": "d", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 0, "mode": "we
  [PASS] 3.4 next_run 本地时区匹配星期与时分秒  2026-12-21 03:30:00+08:00
  [PASS] 3.5 近期每周任务添加成功  {"ok":true,"id":"s30"}
  [PASS] 3.6 每周到点触发并完成（失败也消耗次数）  {"id": "s30", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 1, "user": "x", "database": "d"}, "has_password": true, "schema": "d", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 0, "mode": "weekly", "interval_value": 0, "interval_un

[4] 指定日历日期时间
  [PASS] 4.1 拒绝 非法日期  {"ok":false,"error":"日期格式必须为 YYYY-MM-DD 且日期合法"}
  [PASS] 4.1 拒绝 过去日期  {"ok":false,"error":"指定日期时间不能早于当前时间（本地时区）"}
  [PASS] 4.1 拒绝 max_runs>1  {"ok":false,"error":"指定日期时间模式最多执行一次"}
  [PASS] 4.1 拒绝 非法时间  {"ok":false,"error":"时间格式必须为 HH:MM:SS（时 0-23，分/秒 0-59）"}
  [PASS] 4.2 未来日期任务添加成功  {"ok":true,"id":"s31"}
  [PASS] 4.3 date 默认 max_runs=1 且 next_run 正确  {"id": "s31", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 1, "user": "x", "database": "d"}, "has_password": true, "schema": "d", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 0, "mode": "date", "interval_value
  [PASS] 4.4 next_run 本地日期时间一致  2026-12-22 08:00:00+08:00
  [PASS] 4.5 近期日期任务添加成功  {"ok":true,"id":"s32"}
  [PASS] 4.6 指定日期到点触发后标记完成并停用  {"id": "s32", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 1, "user": "x", "database": "d"}, "has_password": true, "schema": "d", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 0, "mode": "date", "interval_value": 0, "interval_unit

[5] manual run_now 不消耗计划次数
  [PASS] 5.1 run_now 接受  {"ok":true,"id":"s33","started":true}
  [PASS] 5.2 run_now 后 runs_done 仍为 0 且未完成  {"id": "s33", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 1, "user": "x", "database": "d"}, "has_password": true, "schema": "d", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 100, "mode": "

[6] 持久化与重启后继续调度
  [PASS] 6.1 重启前已定时触发一次  {"id": "s34", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 1, "user": "x", "database": "d"}, "has_password": true, "schema": "d", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_
  [PASS] 6.2 schedules.json 含结构化字段与 next_due
  [PASS] 6.3 重启 uvcat
  [PASS] 6.4 重启后任务仍在且字段/runs_done 保留  {"id": "s34", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 1, "user": "x", "database": "d"}, "has_password": true, "schema": "d", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 3, "mode": "interval", "interval_v
  [PASS] 6.5 重启后继续调度并完成剩余一次  {"id": "s34", "name": "schedmode-test", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 1, "user": "x", "database": "d"}, "has_password": true, "schema": "d", "out_dir": "/tmp/uvcat-schedmodes-out", "interval_sec": 3, "mode": "interval", "interval_v

==================================================================
PASS 36  FAIL 0
==================================================================
EXIT=0
```

## 7. 浏览器验收：python3 scripts/probe_backup_schedule_prefill.py

覆盖：备份页入口权限门控（admin 可用 / real 用户禁用且点击无效）、MySQL UVB→schema 与 PostgreSQL native→native 预填（连接/库/模式/格式）、流式 SQL→dump_sql、保存后任务进入列表且字段一致、每周/指定日期表单与校验、列表摘要/下次执行/执行次数、关闭后从菜单重新打开无旧预填污染、后端直接请求无权限返回 403。

```text
$ UVCAT_API=http://127.0.0.1:18732 python3 scripts/probe_backup_schedule_prefill.py
  [PASS] setup 保存 MySQL 连接  {"ok":true,"name":"local-ui-mysql","has_password":true}
  [PASS] setup 保存 PostgreSQL 连接  {"ok":true,"name":"local-ui-pg","has_password":true}
  [PASS] setup 创建 admin 用户  {"created":true,"ok":true,"token":"***","user":{"created_at_ms":1797704337591,"custom_permissions":
  [PASS] setup 创建 real 用户  {"created":true,"ok":true,"token":"***","user":{"created_at_ms":1797704337591,"custom_permissions":
  [PASS] setup 启用认证  {"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,
  [PASS] A1 admin 登录并加载主界面
  [PASS] A2 admin 可打开备份模块
  [PASS] A3 admin 定时备份入口可用  {"conns": ["local-ui-mysql", "local-ui-pg"], "disabled": false, "title": "在任务调度中按当前格式/连接/库创建定时备份"}
  [PASS] A4 点击后打开任务调度模块
  [PASS] A5 MySQL UVB 预填 kind=schema / 连接 / 库  {"kind": "schema", "conn": "local-ui-mysql", "schema": "devdb", "format": null, "mode": "interval", "unit": "second", "interval": "60", "name": "", "activeTab": "新建任务"}
  [PASS] A6 MySQL 任务保存后出现在列表
  [PASS] A7 MySQL 任务字段与备份页一致  {"id": "s15", "name": "ui-prefill-mysql", "kind": "schema", "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev", "database": "devdb"}, "has_password": true, "schema": "devdb", "out_dir": "/tmp/uvcat-browser-test/backup-devdb", "interval_sec": 3600, "mode": "interval", "interval_value": 1, "interval_unit": "hour", "max_runs": 0, "runs_done": 0, "weekdays": [], "time": "
  [PASS] A8 列表显示调度摘要与下次执行/次数  id	名称	类型	连接	schema	调度	下次执行	执行次数	启用	上次运行	上次结果	操作
s15	ui-prefill-mysql	schema 整库备份	local-ui-mysql · mysql	devdb	每 1 小时，循环	2026-12-20 03:18:59	0 / 无限	启用	—	—	停用立即执行删除
  [PASS] A9 返回备份模块
  [PASS] A10 MySQL 原生格式预填 kind=native  {"kind": "native", "conn": "local-ui-mysql", "schema": "devdb", "format": "sql_dump", "mode": "interval", "unit": "second", "interval": "60", "name": "", "activeTab": "新建任务"}
  [PASS] A11 流式 SQL 入口预填 kind=dump_sql  {"kind": "dump_sql", "conn": "local-ui-mysql", "schema": "devdb", "format": null, "mode": "interval", "unit": "second", "interval": "60", "name": "", "activeTab": "新建任务"}
  [PASS] A12 PostgreSQL native 预填连接/库/格式  {"kind": "native", "conn": "local-ui-pg", "schema": "uvcat_pg", "format": "pg_custom", "mode": "interval", "unit": "second", "interval": "60", "name": "", "activeTab": "新建任务"}
  [PASS] A13 PostgreSQL 任务保存后出现在列表
  [PASS] A14 PostgreSQL 任务字段与备份页一致  {"id": "s16", "name": "ui-prefill-pg", "kind": "native", "connection": {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev", "database": "uvcat_pg"}, "has_password": true, "schema": "uvcat_pg", "out_dir": "/tmp/uvcat-browser-test/backup-uvcat_pg", "interval_sec": 172800, "mode": "interval", "interval_value": 2, "interval_unit": "day", "max_runs": 0, "runs_done": 0, "weekdays": [],
  [PASS] A15 列表显示 PostgreSQL 调度摘要  id	名称	类型	连接	schema	调度	下次执行	执行次数	启用	上次运行	上次结果	操作
s15	ui-prefill-mysql	schema 整库备份	local-ui-mysql · mysql	devdb	每 1 小时，循环	2026-12-20 03:18:59	0 / 无限	启用	—	—	停用立即执行删除
s16	ui-prefill-pg	native 原生工具备份	local-ui-pg · postgres	uvcat_pg	每 2 天，循环	2026-12-22 02:19:33	0 / 无限	启用	—	—	停用立即执行删除
  [PASS] A18 每周任务 UI 保存成功
  [PASS] A19 列表显示每周调度摘要  id	名称	类型	连接	schema	调度	下次执行	执行次数	启用	上次运行	上次结果	操作
s15	ui-prefill-mysql	schema 整库备份	local-ui-mysql · mysql	devdb	每 1 小时，循环	2026-12-20 03:18:59	0 / 无限	启用	—	—	停用立即执行删除
s16	ui-prefill-pg	native 原生工具备份	local-ui-pg · postgres	uvcat_pg	每 2 天，循环	2026-12-22 02:19:33	0 / 无限	启用	—	—	停用立即执行删除
s17	ui-prefill-weekly	native 原生工具备份	local-ui-pg · postgres	uvcat_pg	每周一/三 03:30:00，2 次	2026-12-21 03:30:00	0 / 2（剩 2）	启用	
  [PASS] A20 指定日期过去时间前端校验报错  指定日期时间不能早于当前时间（本地时区）
  [PASS] A21 指定日期任务 UI 保存成功
  [PASS] A22 列表显示指定日期调度摘要  id	名称	类型	连接	schema	调度	下次执行	执行次数	启用	上次运行	上次结果	操作
s15	ui-prefill-mysql	schema 整库备份	local-ui-mysql · mysql	devdb	每 1 小时，循环	2026-12-20 03:18:59	0 / 无限	启用	—	—	停用立即执行删除
s16	ui-prefill-pg	native 原生工具备份	local-ui-pg · postgres	uvcat_pg	每 2 天，循环	2026-12-22 02:19:33	0 / 无限	启用	—	—	停用立即执行删除
s17	ui-prefill-weekly	native 原生工具备份	local-ui-pg · postgres	uvcat_pg	每周一/三 03:30:00，2 次	2026-12-21 03:30:00	0 / 2（剩 2）	启用	
  [PASS] A16 从系统菜单重新打开调度模块
  [PASS] A17 重新打开未被旧预填污染  {"kind": "schema", "conn": "local-ui-mysql", "schema": "devdb", "format": null, "mode": "interval", "unit": "second", "interval": "60", "name": "", "activeTab": "新建任务"}
  [PASS] B1 real 用户登录
  [PASS] B2 real 用户可打开备份模块
  [PASS] B3 无 schedule 权限入口禁用并提示  {"disabled": true, "sqlDisabled": true, "title": "无权限：需要 任务调度（schedule）", "before": 0, "after": 0}
  [PASS] B4 点击禁用入口不会打开调度模块
  [PASS] B5 无权限直接请求 /api/schedule/add 被后端拒绝  (403, {'ok': False, 'code': 'forbidden', 'error': '需要 security:manage 权限'})

SUMMARY pass=32 fail=0
EXIT=0
```

## 变更摘要

- `src/schedule_time.{h,cpp}`：纯时间计算/校验（间隔单位、每周固定时间、指定日期、本地时区、next_due）。
- `src/schedule.{h,cpp}`：`ScheduleTask` 新增 `mode/interval_value/interval_unit/max_runs/runs_done/weekdays/time/date/next_due`；`tick/set_enabled/run_now/add` 适配次数上限、手动执行不消耗次数、完成后停用；旧 `interval_sec` 任务保持兼容。
- `src/server.cpp`：`/api/schedule/add` 结构化字段解析与校验；`/api/schedule/list` 返回 `mode/interval_value/interval_unit/weekdays/time/date/max_runs/runs_done/remaining_runs/completed/next_run`；修复裸 JSON 提取把字符串值误当键的问题。
- `frontend/.../schedule.vue` + `scheduleHelpers.js`：调度方式表单（间隔/每周/指定日期）、客户端校验、列表摘要/下次执行/次数/完成状态。
- `frontend/.../backup.vue`：`定时备份…` 与 `定时导出 SQL…` 入口（`schedule` 权限门控）、预填上下文；`store.js` 增加一次性预填消费。
- `README.md` / `docs/API-ALIGNMENT.md`：补充调度字段与路由说明。
- `tests/unit/schedule_time_test.cpp`：49 项时间模型单测；新增多时间模式与浏览器探针脚本。
