# 备份后台任务验收结果

- 日期：2026-12-20
- worktree：`/home/zwy/dev/uvcat-cc-bkjob`
- 临时实例：`./build/uvcat --port 18731 --web-root web --data-dir /tmp/uvcat-bkjob-test/data`（独立端口 18731，未触碰 8730；运行时显式指定 `LD_LIBRARY_PATH` 指向 libuvcpp 1.15.1 与 bundled mysql-client，`MARIADB_PLUGIN_DIR` 指向 bundled 插件目录）
- 测试连接对象：真实 local-mysql `127.0.0.1:3306`（脚本使用 `tests/fixtures/credentials.env` 凭据，通过 `UVCAT_TEST_CREDENTIALS` 指向主工作区只读凭据文件）
- 环境清理说明：首次运行 `verify_backup.py` 时，共享测试库 `uvcat_test` 中存在重启前遗留的两张大表 `uv_import_stream_ours` / `uv_import_stream`（各约 500 万行、合计约 700 MiB），导致旧脚本 60s 超时；删除这两张遗留测试表后重跑通过。

## 构建：cmake --build build -j

```text
$ cmake --build build -j
[ 89%] Built target uvcat_core
[ 91%] Built target uvcat-verify
[ 93%] Built target uvcat
[ 95%] Built target uvcat-unit-test
[ 97%] Built target uvcat-format-test
[100%] Built target uvcat-history-test
EXIT=0
```

## 构建：npm --prefix frontend run build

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
../web/assets/index-DBDks-RS.css    270.41 kB │ gzip:  43.65 kB
../web/assets/index-B49YPP9t.js   2,148.05 kB │ gzip: 677.01 kB

(!) Some chunks are larger than 500 kB after minification. Consider:
- Using dynamic import() to code-split the application
- Use build.rollupOptions.output.manualChunks to improve chunking: https://rollupjs.org/configuration-options/#output-manualchunks
- Adjust chunk size limit for this warning via build.chunkSizeWarningLimit.
✓ built in 3.33s
EXIT=0
```

## 路由文档检查：python3 tests/tools/check_routes_docs.py

```text
$ python3 tests/tools/check_routes_docs.py
OK 54 个路由族与 README 一致
EXIT=0
```

## 验收：UVCAT_API=http://127.0.0.1:18731 python3 scripts/verify_backup_jobs.py

```text
======================================================================
uvcat 备份后台任务验收（持久化 / 进度 / 暂停继续停止 / ZIP）
======================================================================
  [PASS] J0 连接 local-mysql

[J0] 准备临时库与大表
  [PASS] J0 创建临时库
  [PASS] J0 写入 bk_t1 100000 行  affected=100000
  [PASS] J0 写入 bk_t2 100000 行  affected=100000
  [PASS] J0 写入 bk_t3 100000 行  affected=100000

[J1] UVB 备份任务：立即返回 job_id、刷新可见、进度递增、暂停/继续
  [PASS] J1 启动立即返回  job_id=bk1797703050954-1 took=0.001s err=
  [PASS] J1 立即返回 running 状态  running
  [PASS] J1 立即返回带 progress 结构  {'current_table': '', 'message': '任务已创建，等待工作线程', 'percent': 0, 'phase': 'preparing', 'processed_bytes': 0, 'rows_done': 0, 'rows_total': 0, 'tables_done': 0, 't
  [PASS] J1 新连接 GET jobs 看到任务  state=running
  [PASS] J1 running 记录字段完整  conn=c1 schema=uvcat_bkjob_test
  [PASS] J1 进度包含总表数/总行数  tables_total=3 rows_total=300000
  [PASS] J1 进度递增（percent/processed_bytes/rows_done）  samples=[(1, 24576, 0, 4000), (3, 55296, 0, 9000), (5, 92160, 0, 15000)]
  [PASS] J1 GET /api/backup/job?id 返回详情  state=running
  [PASS] J2 暂停返回 paused  state=paused err=
  [PASS] J2 暂停期间状态保持 paused  paused -> paused
  [PASS] J2 暂停期间进度停住  (5, 92160, 0, 15000) -> (5, 92160, 0, 15000)
  [PASS] J2 新连接 GET jobs 看到 paused
  [PASS] J2 继续返回 running  state=running
  [PASS] J2 UVB 最终 done  state=done err=
  [PASS] J2 UVB 完成 percent=100
  [PASS] J2 UVB 产物文件存在  path=/tmp/uvcat-bkjob-test/data/backups/c1__uvcat_bkjob_test__uvb__1797703050954.uvbak
  [PASS] J2 UVB 产物可读且包含三张表  ok=True names=['bk_t1', 'bk_t2', 'bk_t3']
  [PASS] J2 已结束任务 pause 返回 already_finished  done
  [PASS] J2 未知 job 返回 404  status=404
  [PASS] J2 未知 job stop 返回 404  status=404

[J3] 原生 mysqldump：暂停/继续/停止、进程组、半成品清理
  [PASS] J3 启动原生备份 job  job_id=bk1797703054027-2 path=c1__uvcat_bkjob_test__native__1797703054027.sql err=
  [PASS] J3 原生工具开始输出（实时字节数）  state=running bytes=1281
  [PASS] J3 原生任务暂停返回 paused  state=paused
  [PASS] J3 原生暂停进度停住  (-1, 1281, 0, 0) -> (-1, 1281, 0, 0)
  [PASS] J3 暂停真正停止 mysqldump 进程（STAT=T）  ['  35662 T    /home/zwy/.local/opt/db-tools/bin/mysqldump --host=127.0.0.1 --port=3306 --user=root --single-transaction --routines --triggers --events --defaul
  [PASS] J3 原生继续返回 running  state=running
  [PASS] J3 继续后原生进度继续增长  prev=1281
  [PASS] J3 停止请求成功受理  state=cancelled cancel=True
  [PASS] J3 停止后状态 cancelled  state=cancelled err=已取消
  [PASS] J3 取消后清理半成品输出文件  exists=False
  [PASS] J3 无孤儿 mysqldump 进程  []

[J4] SQL 导出任务 + 压缩 ZIP（sha256 / 可解压 / 重名安全）
  [PASS] J4 启动 SQL 导出任务  job_id=bk1797703055423-3 err=
  [PASS] J4 SQL 导出完成  state=done err= tables=3
  [PASS] J4 SQL 产物存在  path=/tmp/uvcat-bkjob-test/data/backups/c1__uvcat_bkjob_test__sql__1797703055423.sql
  [PASS] J4 压缩任务立即返回 job_id  job_id=bk1797703058226-4 err=
  [PASS] J4 压缩中状态 running/compressing + 百分比  state=running progress={'current_table': '', 'message': '正在压缩 c1__uvcat_bkjob_test__sql__1797703055423.sql', 'percent': 0, 'phase': 'compressing', 'processed_bytes': 0, 'rows_done': 0, 'rows_total': 0, 'tables_done': 0, 'tables_total': 0, 'total_bytes': 46356272}
  [PASS] J4 压缩任务 done  state=done err=
  [PASS] J4 zip 文件存在  path=/tmp/uvcat-bkjob-test/data/backups/c1__uvcat_bkjob_test__sql__1797703055423.sql.zip
  [PASS] J4 zip 可解压且内容 sha256 一致  names=['c1__uvcat_bkjob_test__sql__1797703055423.sql'] bad=None sha_ok=True bytes=46356272
  [PASS] J4 zip 出现在最近备份列表  rel=c1__uvcat_bkjob_test__sql__1797703055423.sql.zip
  [PASS] J4 重名压缩生成新文件且不覆盖  zip1=c1__uvcat_bkjob_test__sql__1797703055423.sql.zip zip2=c1__uvcat_bkjob_test__sql__1797703055423.sql.1.zip
  [PASS] J4 重名两份 zip 内容仍正确且一致

[J5] 压缩暂停/继续/停止、半成品清理、路径安全
  [PASS] J5 拒绝压缩 /etc/passwd  status=400 code=forbidden_path
  [PASS] J5 拒绝压缩数据目录敏感文件  status=400
  [PASS] J5 启动合成大文件压缩
  [PASS] J5 压缩暂停生效  state=paused saw_run=True
  [PASS] J5 压缩暂停期间进度停住  (0, 393216, 0, 0) -> (0, 393216, 0, 0)
  [PASS] J5 压缩继续
  [PASS] J5 压缩停止后 cancelled  state=cancelled err=已取消
  [PASS] J5 压缩取消后清理半成品 zip  path=/tmp/uvcat-bkjob-test/data/backups/bkjob_synth_pause_test.bin.zip exists=False

[J6] <data_dir>/backup_jobs/*.json 与 API 一致
  [PASS] J6 backup_jobs 目录存在且不超过 50 条  files=6
  [PASS] J6 bk1797703050954-1 落盘 JSON 与 API 一致  disk=done/100 api=done/100
  [PASS] J6 bk1797703054027-2 落盘 JSON 与 API 一致  disk=cancelled/-1 api=cancelled/-1
  [PASS] J6 bk1797703055423-3 落盘 JSON 与 API 一致  disk=done/100 api=done/100
  [PASS] J6 至少校验 2 个任务落盘  checked=3
  [PASS] J6 新连接 GET jobs 仍包含历史任务  contains_uvb=True contains_sql=True

==================================================================
PASS 61  FAIL 0
==================================================================
```

## 验收：UVCAT_API=http://127.0.0.1:18731 python3 scripts/verify_backup.py

```text
==================================================================
uvcat 备份 API 验收
==================================================================
  [PASS] 连接  c5

[F] 准备本套件的表
  [PASS] 准备 清理旧表 uv_backup_orders
  [PASS] 准备 清理旧表 uv_backup_users
  [PASS] 准备 清理旧表 uv_backup_tmp
  [PASS] 准备 建表 uv_backup_users
  [PASS] 准备 建表 uv_backup_orders
  [PASS] 准备 建表 uv_backup_tmp
  [PASS] 准备 写入测试数据 users
  [PASS] 准备 写入测试数据 orders

[F] 备份
  [PASS] F1 备份 schema  tables=27 rows=5060
  [PASS] F1 字节数有效  25569 字节
  [PASS] F1 无警告  []
  [PASS] F1 manifest.json
  [PASS] F1 结构文件
  [PASS] F1 数据文件
  [PASS] F1 manifest 格式
  [INFO] 备份产物里有 24 张非本套件的表，已跳过：alt_probe, alter_probe, alter_shape_mysql, alter_users_mysql, big_u, dbg_dup, dbg_p, dl_probe, imp_dbg, mx, orders, probe_fail, probe_nn, probe_nn2, prof_demo, sem_probe, t73dry, t_sql_exp, tmp_t, users, uv_stream_edge, uv_stream_edge2, uv_stream_edge3, uv_tmpl_test_users
  [PASS] F1 表清单（白名单）  ['uv_backup_orders', 'uv_backup_tmp', 'uv_backup_users']
  [PASS] F1 数据行数  3 行数据
  [PASS] F1 表头正确
  [PASS] F1 中文完整  1	张三	zhang@example.com	45	1500.50	第一个用户	
  [PASS] F1 NULL 标记  2	李四	\N	30	220.00	\N	\N	1	2026-12-19 18:
  [PASS] F2 结构完整

[F] SQL 导出
  [PASS] F3 SQL 导出  tables=27 rows=5060
  [INFO] SQL 导出里有 24 张非本套件的表，已跳过：alt_probe, alter_probe, alter_shape_mysql, alter_users_mysql, big_u, dbg_dup, dbg_p, dl_probe, imp_dbg, mx, orders, probe_fail, probe_nn, probe_nn2, prof_demo, sem_probe, t73dry, t_sql_exp, tmp_t, users, uv_stream_edge, uv_stream_edge2, uv_stream_edge3, uv_tmpl_test_users
  [PASS] F3 含 CREATE TABLE（本套件三张表）  ['uv_backup_orders', 'uv_backup_tmp', 'uv_backup_users']
  [PASS] F3 含 INSERT
  [PASS] F3 中文正确

[F] uvb 兼容读取
  [PASS] F4 uvb 明确标记读取失败  不存在的文件不会假装成功

[F] 命令行校验 uvcat-verify
  [PASS] F5 生成待校验 uvb  objects=37
  [PASS] F5 退出码 0  rc=0 stderr=
  [PASS] F5 JSON ok  {'ok': True, 'format': 'uvb', 'objects': 37, 'bytes': 101376, 'entries': [{'name': 'meta.json', 'sha1': 'E513235C15997EB573EC4D06B1ADA32BCC73E76B', 'ok': True, 
  [PASS] F5 格式 uvb  uvb
  [PASS] F5 objects 与服务端一致  cli=37 server=37
  [PASS] F5 bytes 与文件大小一致  cli=101376 file=101376
  [PASS] F5 条目全部 ok  61 条目
  [PASS] F5 默认模式不报 compat  None
  [INFO] uvb 产物里有 24 张非本套件的表，已跳过：alt_probe, alter_probe, alter_shape_mysql, alter_users_mysql, big_u, dbg_dup, dbg_p, dl_probe, imp_dbg, mx, orders, probe_fail, probe_nn, probe_nn2, prof_demo, sem_probe, t73dry, t_sql_exp, tmp_t, users, uv_stream_edge, uv_stream_edge2, uv_stream_edge3, uv_tmpl_test_users
  [PASS] F5 uvb 含本套件三张表  ['uv_backup_orders', 'uv_backup_tmp', 'uv_backup_users']
  [PASS] F5 uvb 读回 users 数据  3 行
  [PASS] F5 uvb 读回中文
  [PASS] F5 --deep 退出码 0  rc=0 stderr=
  [PASS] F5 --deep 覆盖到数据分片  23 段
  [PASS] F5 --deep 数据分片全 ok
  [PASS] F5 文件打不开退出码 2  rc=2
  [PASS] F5 缺参数退出码 2  rc=2
  [PASS] F5 未知选项退出码 2  rc=2
  [PASS] F5 改坏末尾退出码 1  rc=1
  [PASS] F5 改坏末尾 JSON ok=false  {'ok': False, 'failures': 1, 'format': 'uvb', 'objects': 37, 'bytes': 101376, 'entries': [{'name': '', 'sha1': '', 'ok': False, 'kind': 'trailer', 'error': '归档结
  [PASS] F5 指出损坏条目  ['归档结束块之后在第 101375 字节处出现非零数据：文件末尾已损坏']
  [PASS] F5 改坏数据退出码 1  rc=1
  [PASS] F5 指出具体对象与分段  [{'name': '0361e16e-e54e-4554-ab83-ff1dbe8f1b70.data.00000.sql.gz', 'sha1': '5A4BC5661BDA092038776EDC0AD34FB8B203A648', 'ok': False, 'object': 'uv_backup_orders', 'kind': 'data', 'segment': '0361e16e-e54e-4554-ab83-ff1dbe8f1b70.data.00000.s
  [PASS] F5 错误串含对象序号  [{'name': '0361e16e-e54e-4554-ab83-ff1dbe8f1b70.data.00000.sql.gz', 'sha1': '5A4BC5661BDA092038776EDC0AD34FB8B203A648', 'ok': False, 'object': 'uv_backup_orders', 'kind': 'data', 'segment': '0361e16e-e54e-4554-ab83-ff1dbe8f1b70.data.00000.s
  [PASS] F6 兼容 .nb3 退出码 0  rc=0 stderr=
  [PASS] F6 format=uvb  uvb
  [PASS] F6 compat=nb3  nb3
  [PASS] F6 对象数  4
  [PASS] F6 .nb3 深度校验退出码 0  rc=0

[F] 脏表不干扰（uv_dirty_probe）
  [PASS] D1 脏表已建
  [PASS] D2 脏表有数据
  [PASS] D3 脏表存在时仍然全绿  rc=0 PASS 55 FAIL 0
  [PASS] D4 脏表已清理

==================================================================
PASS 59  FAIL 0
==================================================================
```
