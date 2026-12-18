# Web 前端保真 + 后端真实实现逐模块验收计划（新阶段）

## 基准（唯一参考）

- **原始前端效果版本**：`6d017325b9a1b3bb542e9577a81a8dd2c6873cca`（`feat: 后端新增 GET /api/auth/me 与 GET /api/meta/datatypes ...`）。
  这是开始做前后端合并（下一个提交 `21ba74e`）之前的**最后一个完整前端原型**。
- 随时提取基准页面对照：
  `git show 6d017325b9a1b3bb542e9577a81a8dd2c6873cca:design-system/uvcat/preview.html > /tmp/uvcat-original-preview.html`
- 当前实现：`design-system/uvcat/preview.html`（部署到 `build/web/index.html`）+ 真实 C++ 后端 `src/server.cpp`。

## 硬性规则

1. **严格按基准前端页面功能逐个模块对齐**：布局、区块、表单、页签、按钮、表格列、文案/提示、弹窗、交互流程、空态/错误态、移动端响应式都要保留；不得为了接后台而删减或改写成简化版。
2. **后台必须按前端交互实现**：前端每个按钮/操作都要落到真实后端；后端接口缺失、占位、mock，或当前支持引擎返回 unsupported 时，必须在 C++ 后端补齐并构建/重启/验真。只改前端不算完成。
3. **一轮只做一个模块**：先审计该模块在基准版本里的**全部子页面/子功能**并逐项列出；再截图比对「基准 vs 当前」；发现缺失/不一致就整改；接真实接口并测试；复核截图直到一致；提交并勾选。
4. **截图比对是必做项**：每轮用无头浏览器在 1440×900（必要时加 375px）分别打开基准页和当前页对应模块，保存截图（如 `.cc/fidelity/<模块>-baseline.png`、`<模块>-current.png` 或 `/tmp/...`），用视觉/像素/DOM 对照检查布局、控件、文案、列头、按钮位置；截图与比对结论写入本文件。
5. **验收证据必须通过**：真实 curl/Python 请求返回 + 相关 `scripts/verify_*.py` / `ctest` 通过（`FAIL 0`）+ 截图对照通过 + 交互耗时/无 longtask；任何一项失败不得勾选 `[x]`。
6. **冲突先标记**：如果基准交互与当前后端能力冲突（例如某个功能后端确实无对应实现且本轮无法补齐），在该项标 `[!]` 并在「冲突记录」写明原因、证据与建议，不要静默删减 UI，也不要伪造成功；然后继续下一个模块。
7. **不破坏已完成能力**：不得以“保真”为由回退已经真实接入的后端功能（真实数据替代原 mock 演示数据是允许的）；其余模块改动不得影响本模块以外的功能。
8. **性能与流畅**：每轮附测试/耗时/ longtask 证据；列表限量/分页，重活走后端异步，交互不卡顿。

## 模块清单（按基准页面顺序，一轮一项）

- [!] **backup 备份与还原**（2026-12-18 保真核对：三张卡片「备份与还原 / 原生备份工具路径 / 最近备份」、字段（备份格式/备份范围/备份类型/额外参数）、提示条结构、命令预览标题「将执行的命令预览」、按钮（开始备份/复制命令/保存工具路径/恢复默认路径/还原备份文件（上传）…）、工具徽标「按连接保存 · /api/backup/native」、最近备份 7 列表头与 还原/下载/删除 全部与基准一致；差异：①基准「备份类型→增量」按引擎可选并显示「支持增量」说明，后端无增量实现（见冲突记录 C1），现为禁用 +「增量（暂不支持）」并在提示条如实写明，未伪造成功；②基准无「库 / 模式」字段，为真实后端 schema 必需保留（真实数据新增）。
  截图：`.cc/fidelity/backup-baseline.png`（基准 6d01732）与 `.cc/fidelity/backup-current.png`（当前 8730），逐项 DOM 对照见 `.cc/logs/backup_fidelity_*.log`。
  验收证据：`.cc/probe_backup_ui.py` PASS 27 FAIL 0 —— 打开模块 11ms / longtask 0；真实 UVB 备份 1408ms（1 对象 · 2 行 · 4.5 KB）、真实原生备份 1605ms（多参数 `--single-transaction --routines --triggers` 生效）、无效自定义路径→「未找到」+ 备份如实失败「缺少工具 mysqldump（/no/such/mysqldump 不可执行…）」、有效路径→「已找到」、保存/恢复默认路径、复制命令、列表 dry-run 还原「校验通过」、下载触发、删除 2 条全部经真实接口。`scripts/verify_uvb.py` PASS 40 FAIL 0；`scripts/verify_native_backup.py` PASS 17 FAIL 0；`scripts/verify_restore.py` PASS 41 FAIL 0；`scripts/verify_perf.py` PASS 9 FAIL 0（点查 0.30ms、并发 100 次 17.4ms）；`tests/tools/check_routes_docs.py` OK 52。
  后端补齐：`/api/backup/native` 支持 `dump_tool`/`restore_tool` 自定义工具完整路径；`extra_opts` 按空白切分为 argv（MySQL/PostgreSQL/MongoDB，支持引号包裹）；`/api/backup/tools?check=` 真实校验自定义工具路径可执行性。）
- [ ] **sync-struct 结构对比**：对照基准全部控件/结果区；接真实 `/api/sync/structure`
- [ ] **sync-data 数据同步传输**：对照基准三页签/模板/任务进度/取消续传；接真实 `/api/transfer*` 或 `/api/sync/data`
- [ ] **import 导入向导**：对照基准全部格式/选项/步骤/预览/进度/结果；接真实 `/api/import/*`
- [ ] **export 导出**：对照基准全部格式/筛选/列选择/预览/下载；接真实 `/api/export*`
- [ ] **schedule 任务调度**：对照基准列表/新建/编辑/启停/删除/立即执行/运行历史；接真实 `/api/schedule/*`、`/api/tasks/runs`
- [ ] **monitor 服务器监控**：对照基准全部卡片/图表/进程/变量/状态/锁/慢查询/结束会话/修改变量；接真实 `/api/admin/*`
- [ ] **security 安全与审计**：对照基准全部页签与弹窗（RBAC/审计/回放/清空/审批/隐私/危险拦截/Skills 等）；逐项接真实后端
- [ ] **bi BI 图表**：对照基准图表/仪表板布局、配置表单、预览与刷新；接真实 `/api/bi/*`
- [ ] **dictionary 数据字典**：对照基准筛选、分组、导出、搜索；接真实 `/api/dictionary`
- [ ] **query-builder 查询构建器**：对照基准所有面板/控件/预览/执行；接真实 `/api/query/build` + `/api/query`
- [ ] **masking 数据脱敏**：对照基准三页签与全部表单/预览/确认；接真实 `/api/mask/*`、`/api/privacy`
- [ ] **generate 数据生成**：对照基准表单/字段配置/预览/执行/Profile 管理；接真实 `/api/generate/table`、`/api/profiles*`
- [ ] **profile 数据剖析**：对照基准列选择/统计表/空态；接真实 `/api/profile/table`
- [ ] **snippets 代码片段**：对照基准列表/分组/编辑/插入/复制/移动端；接真实 `/api/snippets*`
- [ ] **models 数据模型**：对照基准模型列表/画布/逆向/正向/保存/删除；接真实 `/api/models*`
- [ ] **user-roles 用户角色**：对照基准用户列表、新建用户、角色与权限勾选矩阵；后台真实 `/api/security/*` 全量补齐
- [ ] **sqlcmd SQL 命令窗口**：对照基准标签/历史/补全/快捷键/结果表格；接真实 `/api/query` + 元数据
- [ ] **rediscli Redis 命令窗口**：对照基准交互与提示符；接真实 Redis 接口
- [ ] **mongosh MongoDB 命令窗口**：对照基准交互；接真实 `/api/mongo/*`
- [ ] **terminal 终端命令窗口**：对照基准布局与行为；若后端无 PTY/shell 接口须真实实现或标记冲突（不得保留模拟输出）
- [ ] **api-keys API Keys**：对照基准完整页面与全部列/弹窗/使用记录；接真实 `/api/api-keys*`
- [ ] **mcp-skills MCP / Skills**：对照基准全部 Tab/列表/安装/上传/下载/启停/MCP 调试；接真实后端
- [ ] **tablespace 表空间**：对照基准全部列表/操作/弹窗；接真实 `/api/meta/tablespaces`、`/api/maintenance`
- [ ] **events 事件**：对照基准列表/新建/编辑/启停/删除/DDL；接真实 `/api/meta/events`、`/api/alter/event`
- [ ] **triggers 触发器**：对照基准列表/查看/新建/删除/DDL；接真实 `/api/alter/trigger`
- [ ] **db-users 数据库用户**：对照基准各引擎分页、用户/权限/主机/角色展示与全部操作；后台真实补齐
- [ ] **redis Redis 工作台**：对照基准布局/键树/类型/值编辑/命令；接真实接口
- [ ] **mongo MongoDB 工作台**：对照基准集合/文档/查询/编辑/索引；接真实接口
- [ ] **sqldump 导出 SQL 文件**：对照基准流程与选项；接真实后端
- [ ] **help-about 帮助与关于**：对照基准全部区块/版本信息/链接；保持完整
- [ ] **核心工作台（非模块页）**：连接弹窗与连接标签、对象树右键菜单、打开表/数据网格编辑/筛选/排序/导出、查询编辑器/历史/收藏/片段、设计表、ER 图、顶部工作台/主题/用户菜单、移动端布局；逐项对照基准截图与交互，缺失的整改
- [ ] **登录/个人账号/全局壳**：登录页、头像菜单、个人账号/我的 Key、权限门控、主题与移动端导航；对照基准并接真实后端
- [ ] **最终复验**：全部项 `[x]`/冲突已列明；全模块截图留档、`verify_perf`/`verify_connections`/`check_routes_docs` 全过；汇报完成并暂停巡检

## 冲突记录

（格式：模块 — 基准要求 — 当前后端能力/原因 — 证据 — 建议）

- **C1 backup 增量备份** — 基准：备份类型「全量 / 增量」可选，MySQL/MariaDB 显示「支持增量 binlog（--flush-logs + 定期归档 binlog）」，PG/Oracle/SQL Server/Mongo 各给增量说明，Redis/SQLite 仅全量 — 当前后端：`/api/backup/uvb/write` 与 `/api/backup/native` 只实现全量快照，源码无任何备份增量实现（`grep -rn 'incremental' src include` 无备份相关代码），无法在本轮补齐 binlog/WAL/RMAN/oplog 归档链路 — 证据：页面「增量（暂不支持）」禁用（`#bkType option[value=inc][disabled]`），提示条按引擎如实写「仅支持全量 / 后端当前未实现增量备份（binlog…）；备份类型仅全量可用」，未伪造成功 — 建议：单独立项实现引擎级增量（MySQL binlog 归档、PG WAL/pg_basebackup、SQL Server DIFF/LOG、Mongo oplog），后端路由支持 `incremental:true` 后再放开选项与文案。

## 每轮截图与证据要求

- 基准与当前各一张截屏；文件名包含模块名与 `baseline/current`；记录关键布局/控件对照结论（一致或差异清单）。
- 至少一条真实 API 调用结果 + 对应 `verify_*.py` / `ctest` 的通过摘要；附模块打开/操作耗时与 longtask 数。
- 截图对照不通过、测试有 FAIL、或页面出现 JS 错误时不得勾选 `[x]`。
