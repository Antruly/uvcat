# UX / i18n / 重启缺陷修复结果（#143 #144 #145 #147 #148 #149 #150）

分支：`fix/ux-i18n-bugs`（基于 master `e107223`）

## 修复内容

- **#143 备份任务卡历史 toast 刷屏与英文混杂**：`backup.vue` 首次加载仅记录历史任务状态不弹 toast；只有页面新建的任务（`trackUserJob`）之后变为 done/failed 才提示，同一任务/事件只提示一次；任务类型/状态/进度/操作人/toast 全部走 `t()`，服务端任务消息经 `translateJobMessage` 映射并标记 `data-no-i18n` 防止子串替换污染。`JobPanel.vue` 保留原有 firstLoad 不弹提示逻辑。
- **#144 调度预填刷新**：`schedule.vue` 新增监听 `props.tab.__ctxRev`（`flush: 'post'`，避免宿主按 key 重新挂载时旧实例抢先消费预填），消费最新 prefill 并重置 kind/名称/连接/库/目标目录/调度字段，保留 `__ctxRev` 重新挂载机制。
- **#145 systemd 托管重启被回收**：检测 `INVOCATION_ID` / `JOURNAL_STREAM` / `NOTIFY_SOCKET`；systemd 环境下 `POST /api/server/restart` 先回复 HTTP，主循环优雅停止并关闭监听 socket 与非 stdio fd 后，由主线程以新 `--bind/--port` 参数 `execv` 自替换（保持同一 PID/cgroup，unit 保持 active）；非 systemd 保持原 fork/setsid 语义。
- **#147 JobPanel `[object Object]`**：`resultSummary()` 对 `result.objects`、`items`、`errors`、`conflicts` 等对象/数组做安全摘要与 JSON 兜底，目录还原显示 `table restore_t: ok, data restore_t: ok (+1200 rows)` 形式。
- **#148 JobPanel 英文混杂**：子类型标签、状态、时间、字段、按钮、确认弹窗全部走 `t()`；`translateJobMessage` 对服务端中文消息（任务完成/取消清理/准备语句失败/正在导出表等）做整句或正则映射并保留原始错误详情，不再出现 `任务 completed`、`已Cancel`、`SQLite 准备语句 failed` 等片段替换。
- **#149 上传还原弹窗英文**：目标连接/目标库 / 模式/提交说明三处硬编码改用 `t()` 并在 `i18n.js` 补全词条；相关 toast（上传/提交/还原/删除/读取失败）统一走 `t()`。
- **#150 服务设置按钮未翻译**：`i18n.js` 补全 `服务设置 -> Server Settings`；系统模块 12 个按钮英文均无中文残留。

## 验证

- 新增 `scripts/verify_ux_fixes.py`：真实 systemd-run 临时 unit 改端口重启（默认 KillMode=control-group，同 PID、unit active、新端口可用）+ 非 systemd 直启重启 + headless Chrome CDP 覆盖 #143/#144/#147/#148/#149/#150/#153 toast 去重；临时实例使用临时 data-dir / 随机端口 / SQLite 临时库，未触碰 8730，结束后清理临时进程/目录/unit。
- `cmake --build build -j8`：成功（无编译错误）。
- `npm --prefix frontend run build`：成功。
- `python3 tests/tools/check_routes_docs.py`：`OK 60 个路由族与 README 一致`。
- 结果：`PASS 44  FAIL 0`。

## 原始输出

### scripts/verify_ux_fixes.py

```text
========================================================================
uxfix 回归验收： /home/zwy/dev/uvcat-cc-uxfix/build/uvcat
web root: /home/zwy/dev/uvcat-cc-uxfix/web
========================================================================

[R1] systemd 托管（默认 KillMode=control-group）重启自切换
  [PASS] R1 systemd-run 启动临时实例  Running as unit: uvcat-cc-test-1746097.service; invocation ID: 09aa070f8f134ce49268cae8909b04ab
  [PASS] R1 systemd 实例旧端口健康  http://127.0.0.1:48257
  [PASS] R1 临时 unit 使用默认 KillMode=control-group  control-group
  [PASS] R1 local-login 成功
  [PASS] R1 保存新端口  {'access': {'blacklist': [], 'blacklist_enabled': False, 'whitelist': ['127.0.0.1'], 'whitelist_enabled': False}, 'binary_path': '/home/zwy/dev/uvcat-cc-uxfix/b
  [PASS] R1 调用 restart 返回 restarting 与新端口  {'bind': '127.0.0.1', 'ok': True, 'port': 43655, 'restarting': True, 'url': 'http://127.0.0.1:43655'}
  [PASS] R1 新端口健康  http://127.0.0.1:43655
  [PASS] R1 旧端口已关闭
  [PASS] R1 2 秒后新端口仍可访问且 unit=active  health=200 active=active
  [PASS] R1 同 PID 自 exec（PID 不变）  pid1=1746105 pid2=1746105
  [PASS] R1 重启后新端口业务 API 可用

[R2] 非 systemd 直接启动方式重启回归
  [PASS] R2 直接启动实例健康  http://127.0.0.1:36013
  [PASS] R2 local-login 成功
  [PASS] R2 保存新端口  {'access': {'blacklist': [], 'blacklist_enabled': False, 'whitelist': ['127.0.0.1'], 'whitelist_enabled': False}, 'binary_path': '/home/zwy/dev/uvcat-cc-uxfix/b
  [PASS] R2 调用 restart 返回重启信息
  [PASS] R2 新端口健康  http://127.0.0.1:54613
  [PASS] R2 旧端口已关闭
  [PASS] R2 新进程存活且新端口可访问  {'ok': True, 'service': 'uvcat'}
  [PASS] U0 临时 UI 实例启动并健康  http://127.0.0.1:59833
  [PASS] U0 local-login 成功
  [PASS] U0 建立并打开 SQLite 连接  {'ok': True, 'connection_id': 'c1', 'name': 'uxfix_conn'}
  [PASS] U0 生成历史备份任务（done）  id=bk1797722570660-1-084eb426 state=done err=
  [PASS] U0 生成目录型备份  {'ok': True, 'output_dir': '/tmp/uvcat-uxfix-ui-uyfuvsta/dirdump', 'tables': 1, 'rows': 1200, 'bytes': 4618, 'warnings': []}
  [PASS] U0 生成目录还原任务且 result.objects 为对象数组  id=job1797722570693-2-398acca9 state=done objects=[{"kind": "table", "object": "restore_t", "rows": 0, "status": "ok"}, {"kind": "data", "object": "restore_t", "rows": 1200, "status": "ok"}]
  [PASS] U0 生成导出任务（done）
  [PASS] U0 生成失败导入任务（failed）
  [PASS] U Chrome 调试端口就绪

[U1] #143 备份历史任务不弹 toast / 英文任务卡
  [PASS] U1 打开备份模块
  [PASS] U1 历史备份任务卡已渲染  rows=1
  [PASS] U1 打开备份模块不对历史任务弹任何 toast  []
  [PASS] U1 英文备份任务卡无中文残留且状态/按钮已翻译  Backup jobs | No active jobs | Refresh | UVB | uxfix_conn | main | Completed | Started 07:22:50 · 0.0s | Delete | Completed · 100% · Processed 10.0 KB · Tables 1/1 · Rows 1200/1200 · Job completed | uxfix_conn__main__uvb__1797722570660.uvbak · 10.0 KB | Downlo

[U3] #147/#148 JobPanel 对象摘要与英文面板
  [PASS] U3 目录还原 result.objects 无 [object Object] 且显示可读摘要  Restore history | No active jobs | All states | Running | Paused | Completed | Failed | Stopped | Refresh | Directory backup | uxfix_conn | main | dirdump | Completed | Started 07:22:50 · 32ms | Delete | Details | Completed · 100% · Tables 1/1 · Rows 1200 · re
  [PASS] U3 备份页 JobPanel 英文无中文残留（含子类型/时间/操作人）  Restore history | No active jobs | All states | Running | Paused | Completed | Failed | Stopped | Refresh | Directory backup | uxfix_conn | main | dirdump | Completed | Started 07:22:50 · 32ms | Delete | Details | Completed · 100% · Tables 1/1 · Rows 1200 · re
  [PASS] U3 导出模块 JobPanel 英文无中文残留且子类型已翻译  Export history | No active jobs | All states | Running | Paused | Completed | Failed | Stopped | Refresh | Result export | uxfix_conn | main | main_restore_t_1797722570754.csv | Completed | Started 07:22:50 · 1ms | Download | Delete | Details | Completed · 100
  [PASS] U3 导入模块 JobPanel 英文无中文残留且服务端错误已英文映射  Import history | No active jobs | All states | Running | Paused | Completed | Failed | Stopped | Refresh | SQL import | uxfix_conn | main | inline.sql | Failed | Started 07:22:50 · 21ms | Delete | Details | Failed · 99% · 22 B / 22 B · SQLite prepare statement
  [PASS] U3 SQL 导出模块 JobPanel 英文无中文残留  Export history | No active jobs | All states | Running | Paused | Completed | Failed | Stopped | Refresh | Result export | uxfix_conn | main | main_restore_t_1797722570754.csv | Completed | Started 07:22:50 · 1ms | Download | Delete

[U4] #149 上传还原弹窗英文
  [PASS] U4 上传 .sql 文件出现在已上传文件列表
  [PASS] U4 上传还原弹窗英文无中文且无「目标Connection」类替换  Restore uploaded file | uxfix-upload.sql · 62 B · server-side uploaded file · SQL | Target connection | uxfix_conn · sqlite | Target schema / database | Overwrite existing objects | Validate only (dry-run) | Command preview | POST /api/jobs/start kind=restore 

[U5] #150 英文系统模块栏「服务设置」
  [PASS] U5 server-settings 按钮英文为 Server Settings  {'mod': 'server-settings', 'text': 'Server Settings'}
  [PASS] U5 系统模块 12 个按钮英文均无中文残留  []

[U2] #144 已打开调度标签页时再次预填刷新
  [PASS] U2 第一次预填 schema/连接/库  {"kind": "schema", "conn": "uxfix_conn", "schema": "main", "outDir": "", "active": "新建Jobs"}
  [PASS] U2 调度标签页未关闭时再次预填切换为 dump_sql 并重置字段  {"kind": "dump_sql", "conn": "uxfix_conn", "schema": "main", "outDir": "", "active": "新建Jobs", "newTabOn": true, "tabCount": 1}

[U6] #143 用户新建备份任务仅提示一次
  [PASS] U6 页面新建备份任务完成并出现新任务  new=['bk1797722580449-5-b71d958f'] toasts=["Backup job created: bk1797722580449-5-b71d958f", "Backup finished: uxfix_conn__main__uvb__20261220-072300.uvbak"]
  [PASS] U6 完成事件只提示一次（不刷屏）  fin_count=1 max_simultaneous=1
  截图目录: /tmp/uvcat-uxfix-shots-bl2emou9

========================================================================
PASS 44  FAIL 0
========================================================================
```

### npm --prefix frontend run build

```text

> uvcat-web@0.2.0 build
> vite build

vite v5.4.21 building for production...
transforming...
✓ 210 modules transformed.
rendering chunks...
computing gzip size...
../web/index.html                    13.58 kB │ gzip:   5.66 kB
../web/assets/index-DVo2AfrB.css    303.23 kB │ gzip:  48.93 kB
../web/assets/index-DWzCt4ia.js   2,257.11 kB │ gzip: 713.81 kB

(!) Some chunks are larger than 500 kB after minification. Consider:
- Using dynamic import() to code-split the application
- Use build.rollupOptions.output.manualChunks to improve chunking: https://rollupjs.org/configuration-options/#output-manualchunks
- Adjust chunk size limit for this warning via build.chunkSizeWarningLimit.
✓ built in 3.22s
```

### tests/tools/check_routes_docs.py

```text
OK 60 个路由族与 README 一致
```
