# 更新日志

## 0.3.9 (2026-12-24)

### 修复 / 改进

- 对象树右键菜单：「备份此库…」改为「备份/还原 此库…」并新增「从备份还原…」入口；点击后直接弹出文件选择，上传完成后自动进入还原确认弹窗（可改目标连接/目标库），勾选风险确认后一键提交还原任务。
- 版本号统一为 0.3.9（包含 0.3.8 的 Windows 上传文件列表/下载/还原路径修复）。

## 0.3.8 (2026-12-24)

### 修复

- **Windows 上传备份文件**：修复已上传文件列表为空，以及下载、还原、删除时报「上传文件路径非法」的问题；统一处理路径分隔符与大小写规范化后再校验上传文件是否位于上传目录内。

### 构建与发布

- 版本号统一为 0.3.8。

## 0.3.7 (2026-12-24)

### 新增

- **MySQL 过期密码修改引导**：连接 / 测试连接、对象树展开、加载库表或执行查询时，若 MySQL/MariaDB 返回 `Your password has expired...`（`ER_MUST_CHANGE_PASSWORD` / 1862 / 1820），自动弹出「修改过期密码」对话框；输入新密码并二次确认后提交，后端新增 `POST /api/connections/change_expired_password`，以 `CLIENT_CAN_HANDLE_EXPIRED_PASSWORDS` 连接后执行 `ALTER USER USER() IDENTIFIED BY ...`（失败回退 `SET PASSWORD`），成功后更新已保存连接口令并自动重试连接。

### 修复

- **Windows MinGW 构建**：工具链启用 `-Wa,-mbig-obj`，修复大对象编译 `too many sections` 错误。

### 构建与发布

- 版本号统一为 0.3.7。

## 0.3.6 (2026-12-24)

### 修复

- **上传备份文件可见与查看**：`GET /api/uploads` 会自动为缺少 `<id>.json` 元数据的旧上传文件（`<id>__<文件名>`）补建元数据并列出，可正常还原/删除；新增 `GET /api/uploads/download?id=<id>` 下载/查看接口（鉴权与可见性同列表，支持中文文件名）；备份与还原页「已上传文件」列表新增「查看/下载」按钮；备份列表与存储清理将 `.nb3` 正确识别为 `uvb` 格式。
- **英文界面渲染崩溃**：修复 `i18n.js` 中 `PATTERNS` 混入字符串条目导致 `TypeError: can't assign to property "lastIndex" on "行数统计失败"` 并中断整页渲染的问题，同时对非正则条目增加防御。
- **新建连接弹窗误关闭**：点击弹窗外部遮罩不再自动关闭「新建连接」弹窗，仍保留 Esc、右上角关闭按钮与「取消」关闭。

### 构建与发布

- 版本号统一为 0.3.6；Linux、Windows x64、Windows 7 SP1 x64 安装包与校验文件同步更新。

## 0.3.5 (2026-12-23)

### 修复

- **Windows 安装器覆盖安装流程**：检测到已有 uvcat 服务正在运行时，安装前提示是否停止服务并继续安装更新（选「是」停止服务、安装完成后自动重新启动服务；选「否」取消安装）；便携/控制台进程正在运行时同样提示是否结束进程后继续安装；已有服务注册的覆盖安装不再依赖安装选项复选框，升级后自动恢复服务。
- **打包前端一致性校验**：Windows / Windows 7 / Linux 打包脚本在暂存阶段校验 `web/` 构建产物包含当前版本号及「流式查询」「会话初始化 SQL」等关键 UI 文案，避免把陈旧前端打入安装包；本次重新构建并更新全部前端静态资源。

### 构建与发布

- 版本号统一为 0.3.5；Linux、Windows x64、Windows 7 SP1 x64 安装包与校验文件同步更新。

## 0.3.4 (2026-12-23)

### 新增

- **流式查询（查询页勾选开关）**：查询页工具栏新增「流式查询」复选框，默认不勾选；不勾选时完全沿用原 `/api/query` 路径，默认 `--max-rows` 上限、截断提示、分页、导出、停止和历史等行为保持不变。勾选后调用 `/api/query/stream`（chunked NDJSON），后端逐行回调下发且不套 `--max-rows` 上限；前端边接收边追加结果，虚拟滚动只渲染可见行，可随时停止并保留已取回的部分结果；历史记录标记 `source=stream`。请求里的数据库选择（schema）在流式路由生效；非结果语句或不支持流式查询的后端自动回退普通查询后分块下发。
- **连接级会话初始化 SQL（可多选）**：新建 / 编辑连接的「高级选项」新增「会话初始化 SQL」配置，可添加多条语句并用复选框多选启用（如 `SET sql_mode='STRICT_TRANS_TABLES,NO_ZERO_DATE'`）；每条新建后端会话（含自动重连）成功后按顺序逐条执行，任一语句失败会阻止连接并提示第几条失败；配置随连接保存到 `connections.json`，支持导入 / 导出及「测试连接」校验；修改初始化 SQL 后保存会断开旧会话并按新配置重连。
- **查询结果页签（结果1 / 结果2 / 信息 / 剖析 / 状态）**：一次执行返回多个结果集时按结果集生成「结果1」「结果2」…页签，默认显示「结果1」；没有结果集（DML / DDL、错误、已停止）时默认显示「信息」。查询页工具栏新增「页签」可勾选开关（信息 / 剖析 / 状态，可多选），控制执行查询时是否收集并显示对应页签；支持手动切换查看：「信息」展示执行信息与 SQL；「剖析」按语句 / 结果集展示状态、返回行数、影响行数、用时、截断备注与合计；「状态」展示执行状态、连接、数据库、语句数、结果集数、返回 / 影响行数、用时、最后执行时间、执行模式、截断与错误；网格 / 表单视图、虚拟滚动、流式查询与停止保留部分结果保持兼容。

### 修复

- **流式查询大数据量卡死与停止不生效**：修复流式响应触发背压后未重新注册 `on_drain` 导致发送线程永久等待的问题（宽表大数据量会卡在约 1.1 万行不再继续）；`/api/cancel` 现在会立即唤醒并中止对应流式查询，停止后保留已接收部分结果并及时释放会话连接。

### 改进

- **SQL 命令窗口连接 / 数据库选择栏样式优化**：暗色主题下提高下拉框文字、标签、边框与下拉箭头的对比度；改为带「连接」「数据库」标签的分段式选择控件，统一控件高度与标签宽度，增加悬停 / 焦点高亮，未选择数据库时使用明确的占位样式，并精简连接栏信息层级。

### 构建与发布

- 版本号统一为 0.3.4；Linux、Windows x64、Windows 7 SP1 x64 三平台安装包与校验文件同步更新。

## 0.3.3 (2026-12-23)

### 修复

- **编辑连接测试连接使用已保存密码**：编辑已保存口令的连接时，密码框显示为加密掩码（••••••••）；未重新输入密码时点击「测试连接」会由后端取用已保存口令验证；保存时未修改密码不会用掩码覆盖原口令，仍保留已保存口令。
- **数据库服务重启 / 网络断开后自动重连并恢复所选数据库**：MySQL 驱动层发现连接失效（`连接没打开` / `MySQL server has gone away` / `Lost connection` 等）时自动重连，重连后恢复字符集、当前 `USE` 的数据库并刷新服务器会话 id；前端执行 SQL、加载表数据、展开对象树时遇到断线会自动重连并按当前所选数据库执行 `USE` 后重试；uvcat 会话已不存在时按保存的连接重新打开；所选数据库在重连后保持不变并生效。
- **上传备份文件拒绝历史 `.uvb` 后缀**：仅接收 `.sql` / `.uvbak` / `.nb3`（旧 `.uvb` 文件读取仍兼容）。
- **查询结果虚拟滚动覆盖全部返回行**：移除前端「仅渲染前 500 行」上限，滚动条总高度按全部结果行计算，按滚动位置动态渲染视口附近的行（拖到中间显示中间行、拖到底显示最后一行），上万行无缝滚动不卡顿；后端返回上限仍由 `--max-rows`（默认 10000 行）控制，超出时仍显示「已截断」。

### CI

- 验收脚本自动获取本地登录令牌并在服务重启后刷新（`scripts/sitecustomize.py` + `run-ci-tests.sh`），诊断连接携带认证头；CI `build + tests` 通过。

## 0.3.2 (2026-12-23)

### 修复

- **修复 Windows / MariaDB Connector/C 3.4 下「禁用 SSL」仍走 TLS、无 SSL 的 MySQL 连不上**：Windows 发布包的 MariaDB 客户端库默认强制校验证书，认证握手时会把 `sslmode=disable` 重新置回使用 SSL，导致不支持 SSL 的服务器报 `SSL is required, but the server does not support it`。连接前设置 `MARIADB_TLS_DISABLE_PEER_VERIFICATION=1`，使禁用 SSL 真正走明文连接；默认自动模式对无 SSL 服务器直连成功，显式 `verify-ca` / `verify-identity` 仍由 libuvcpp 的校验选项覆盖并正常校验证书。

## 0.3.1 (2026-12-23)

### 修复与改进

- **MySQL 默认 SSL 自适应**：未显式选择强制 SSL 时优先直连，只有服务器明确要求加密（如 require_secure_transport）时才自动回退到强制 SSL 且不校验证书；不再在服务器不支持 SSL 时强制 SSL 导致连接失败。
- **连接参数修改后生效**：编辑已保存连接并修改 SSL 模式/证书/主机/账号/库/字符集后，保存时会断开旧后端会话并清除缓存连接 ID，后续按新配置重新建连，避免继续沿用旧 SSL 连接。
- **Windows 终端命令窗口支持**：新增 Win32 终端执行实现，Windows 版可使用本机 PowerShell 执行命令（缺失时回退 cmd.exe），捕获 stdout/stderr 与退出码，超时通过 Job Object 终止进程树；`cd` / `pwd` 支持本机目录解析与 `~` 展开；移除 Windows 终端 unsupported 桩。
- **备份还原上传入口**：备份还原页顶部按钮改名为「上传备份文件」，「已上传文件」卡片标题栏和空状态新增上传按钮，支持 `.sql / .uvbak / .nb3`。
- **备份任务删除选项**：已完成任务删除默认仅删除任务记录、保留备份文件；失败任务默认勾选同时删除产物文件；弹窗增加复选框和动态说明。
- 连接表单默认 SSL 选项文案改为「自动（优先直连，服务器要求时启用 SSL）」，并在证书不受信任时提示选择 `require` 或 `disable`。

### 构建与发布

- 版本号统一为 0.3.1；Linux、Windows x64、Windows 7 SP1 x64 三平台产物与校验文件同步更新。

## 0.3.0 (2026-12-22)

### 新增功能

- **数据同步与数据传输拆分**：模块菜单、对象树右键分别提供「数据同步」与「数据传输」。数据同步先按表比对差异，展示新增/更新/删除统计、差异样本与生成的同步脚本，确认后再执行；数据传输固定为直接覆盖目标表（清空并写入源表数据）。
- **对象树搜索范围与状态**：对象树搜索和全局搜索只搜索已打开连接及已加载数据库中的对象，不再定位到未打开连接或未打开库；搜索状态下仍可收起/展开分组。
- **表预览显示表注释**：对象预览面板在标题下方、字段列表上方显示表注释。
- **存储过程/函数运行**：对象树右键新增「运行…」弹窗，双击进入的存储过程/函数编辑页新增运行卡片；支持按位置绑定参数、选择 PROCEDURE/FUNCTION/自动判断，显示执行 SQL、耗时、影响行数及返回结果表格。
- **备份还原上传扩展**：备份还原页支持上传 `.sql`、`.uvbak`、`.nb3`；上传后的还原任务按格式自动选择 `subtype=sql` 或 `subtype=uvb`，UVBAK/NB3 可直接从上传文件还原。
- **连接 SSL/TLS 配置**：新建/编辑 MySQL、MariaDB 连接新增 SSL 模式（默认/disable/prefer/require/verify-ca/verify-identity）及 CA、客户端证书、私钥路径；测试连接与保存透传 SSL 字段，证书不受信任错误给出 `require` 忽略校验或 `disable` 的提示。
- **默认登录行为**：默认登录只加载第一个连接的数据库列表，不自动展开或打开任何数据库；新查询默认数据库为空。
- **表格编辑提交保持位置**：修改表数据并提交后保持当前分页和滚动位置，不再回到第一页或表格顶部。

### 权限与安全

- 新增可配置权限 `routine:execute`（运行存储过程/函数）：用户角色页可勾选，内置 `admin`/`real` 默认拥有，`masked` 角色禁止；后端 `/api/routine/execute` 校验该权限。
- 备份格式对外统一使用 `UVBAK` / `.uvbak` 名称，界面与任务文案不再使用 UVB 叫法（旧 `.uvb` 文件后端保留兼容读取）。

### 修复

- MySQL `CALL` 存储过程改为按查询结果处理，保留存储过程 `SELECT` 返回结果集，并修正负数影响行数显示为异常大数的问题。
- 数据同步差异明细、数据同步执行结果、传输覆盖流程在真实后端完成联调。
- 包含 0.2.1 的 Windows 标准包 CRT 修复：`libuvcpp.dll` 与 `uvcat.exe` 使用相同 msvcrt 工具链，避免启动崩溃 `0xC0000005`。

### 构建与发布

- 版本号统一为 0.3.0；Linux、Windows x64、Windows 7 SP1 x64 三平台产物与校验文件同步更新。

## 0.2.1 (2026-12-21)

### 新增与体验改进

- **查询与 SQL 命令窗口上下文**：连接和数据库均可在窗口内直接切换；新建查询默认数据库为空，从对象树指定库右键新建查询自动填写该库；查询窗口切换连接后标签自动迁移到目标连接的标签列表；SQL 命令窗口默认只绑定连接，从指定库右键打开直接连接该库；查询与表标签记住所属库并在执行前同步会话库，重启恢复补齐连接默认库与 `USE` 并等待生效。
- **SQL 编辑区高度可调**：新建查询的 SQL 编辑区与结果区之间增加可拖拽分隔条，支持上下拉伸查看 SQL 与结果表，高度本机记忆，双击分隔条恢复默认。
- **对象树连接命名**：连接节点显示连接名称与引擎小标；新建连接默认自动命名 `主机_端口`（冲突自动加后缀），复制连接保留可辨识名称。
- **输入框全选**：全局 `Ctrl+A` 在输入框、文本域和可编辑区域内只全选当前控件内容，不再选中整页。
- **宽表与大结果性能**：表格与查询结果网格启用行虚拟滚动、异步行数统计、可见行 Blob 预取、单元格描述缓存与 `v-memo` 行复用；拖动列宽和停靠区按帧合并并延后列宽自适应，重跑查询保留表格单元格复用；SQL 结果表初始列宽被挤压问题修复。
- **服务重启恢复**：健康检查返回实例标识，服务重启后关闭旧连接与对象树连接并弹窗选择重新连接恢复或全部关闭。
- **界面布局**：左侧对象面板、顶部面板、右侧视图停靠区和连接标签栏支持收起/展开并记忆状态；全局搜索支持按类别筛选；表格查询默认每页 1000 行并支持首页/上一页/下一页/末页翻页；修复当前库上下文同步。
- **Windows 服务与打包**：安装包支持可选注册为开机自启 Windows 服务；服务模式以 `server_settings.json` 的监听地址/端口为准，设置页重启前自动保存并校验端口，服务内通过隐藏辅助脚本等待旧进程退出后重建；Windows 原子替换改用 `MoveFileEx(REPLACE_EXISTING)` 并兼容回退；安装包随附 MySQL / PostgreSQL 客户端库，其余驱动缺失时给出配置指引。

### 构建与发布

- 版本号统一为 0.2.1；Linux、Windows x64、Windows 7 SP1 x64 三平台产物与校验文件同步更新。
- Windows 标准包（非 Win7 变体）改用与 `uvcat.exe` 相同 msvcrt 工具链重建的 `libuvcpp`，修复混用 UCRT/msvcrt 运行时导致的启动崩溃（`0xC0000005`）；打包脚本增加 CRT 一致性校验，防止再次混用。

## 0.2.0 (2026-12-20)

### 新增功能

- **智能搜索**：对象树过滤支持表/视图/注释匹配；全局搜索实时联想，支持对象树已加载对象（连接/库/表/视图/例程及注释）、查询历史、代码片段、备份文件，按类别分组显示、最多 10 条、按匹配质量+类别/时间排序；服务端先做权限过滤（用户归属/API Key allowed_connections & allowed_schemas），只读角色不返回历史/片段/备份。
- **还原 / 导入 / 导出 持久化后台任务**：全部走服务端持久化任务（`data_dir/jobs/*.json`），实时进度条、暂停/继续/停止、同目标并发保护、服务重启记录保留（未完成任务标记中断不假成功）；前端共用 JobPanel 任务卡与记录列表，刷新浏览器不丢；支持还原 uvb/dir/sql，导入 sql/csv/json/xml/txt/dbf，导出 CSV/JSON/SQL/XML/TXT/TSV/DBF/XLSX、表 SQL 与 sql_dump。
- **还原先上传再选择**：备份页移除本地文件直接还原；新增上传接口把 `.sql` 流式保存到服务器 `data_dir/uploads/`（仅上传不触发任务），「已上传文件」列表支持跨刷新/重启保留、按用户隔离、删除（运行中/暂停任务占用返回 409）、选择文件后再提交还原任务；`.uvb/.nb3` 仍从服务器备份目录还原。
- **任务记录与关联文件删除**：`POST /api/job/delete`、`POST /api/backup/job/delete` 支持删除终态任务记录，同时清理导出的结果文件/旧压缩任务 zip 产物；运行中/暂停任务 409；还原上传源文件/服务器备份/导入源文件不随任务误删；服务器备份删除增加 `backup_in_use` 与路径越界保护。
- **总文件资源清理中心**：系统模块「资源清理」，递归查看 `data_dir` 全部文件（备份、上传、导出、任务记录、日志/审计、缓存、配置/历史/技能等），按类别/关键词/大小/修改时间/保留天数筛选排序，磁盘与分类占用统计；支持单文件、批量、按类别、按保留天数清理与 dry-run，路径严格限制在 `data_dir` 内，运行中任务占用文件软锁 409；新增独立可配置权限 `system:storage`（默认仅 admin/local；角色与用户自定义权限界面可授予/撤销，无权限入口隐藏且接口 403；`security:manage` 不自动获得）。
- 图标：favicon.ico / icon-512 改为圆角外透明背景。

### 构建与发布

- 版本号统一为 0.2.0；Linux 包链接 libuvcpp 1.16.0（自带依赖库与 MySQL 插件）。
- Windows x64 普通包（MinGW-w64，libuvcpp 1.16.0）与 Windows 7 SP1 x64 包（GCC 8.1 + libuvcpp 1.16.0 源码重建 DB 模块，`_WIN32_WINNT=0x0601`，完整 DLL 闭包 `libuvcpp.dll`/`libuv.dll`/`libwinpthread-1.dll`，安装器 Inno Setup 6.2.2，MinVersion=6.1sp1）。

## 0.1.0 (2026-12-20)

首个开源版本，能力对齐 同类桌面工具的日常操作（详见 `README.md` 的特性表）。本版包含：

- 登录页与本地 `local` 超级管理员直接登录（仅回环可用、可关闭）；`local` 为内置账号不可删除；
  关闭直接登录/删除或降权最后一个有管理权限的启用用户时做防锁死校验。
- 对象树右键打开的备份、还原、导入、导出、数据字典、SQL 转储等模块默认跟随当前连接与库/模式。
- 备份、SQL 导出与 ZIP 压缩改为服务端持久化任务：实时进度条、暂停/继续/停止、刷新浏览器不丢任务；
  原生备份与导出的 SQL 支持点击压缩 ZIP 并显示压缩进度。
- 任务调度支持间隔（秒/分/时/天，循环/指定次数/一次）、每周固定星期与时间（含次数）、
  指定日历日期时间（一次性）三种模式；备份页可按权限跳转任务调度并预填类型、连接与库。
- 服务设置页面可配置监听 IP/端口（默认 `127.0.0.1:8730`）、重启服务并自动跳转新地址，
  以及实时生效的访问白名单/黑名单（支持 IPv4/IPv6 与 CIDR）。
- 重新设计的登录页：分栏品牌展示 + 主题统一的登录表单，支持深浅色与中英文。

- 8 类后端：MySQL / MariaDB、PostgreSQL、SQLite、Redis、MongoDB、SQL Server（ODBC）、Oracle（ODBC / OCI）
- 查询与分页、取消、执行计划；参数化查询
- 多语句查询：`/api/query` 回 `results[]`（每条语句一个结果集），兼容字段 `columns`/`rows`
  等于第一个结果集；`atomic:true` 把整批包进一个事务（失败回滚）。按方言切分
  （单双引号 / 反引号 / 方括号 / 行注释 / 块注释 / PG 美元引用 / Oracle PL/SQL 块）。
  验收：`scripts/verify_multi.py`（MySQL / PostgreSQL / SQLite / Oracle）+ 切分单测
- 元数据全套；行编辑（改/删/插，主键保护）
- 备份还原（自有格式 / 官方工具 / `.uvb` 读写，与 `.nb3` 同构并可兼容读取）；导入导出（CSV / SQL / JSON）
- 导入按块流式读写：`chunk_bytes`（默认 1 MiB）分块读、`batch_rows`（默认 1000）多行 INSERT
  经 `execute_batch` 只 prepare 一次；`file` 参数让服务端按块读盘，`async:true` + 
  `GET /api/import/status` 看进度、`POST /api/import/cancel` 在块/批边界取消；`strict:true`
  回滚整次导入。实测 500 万行 / 307 MB CSV：耗时 153 s（约 32 600 行/秒），服务进程
  峰值 RSS 37 MB。验收：`scripts/verify_import_stream.py`（19 项） + `scripts/verify_import.py`（64 项）
- 结构同步、数据同步、跨库传输
- 改表（ALTER 设计器）：`POST /api/alter/table`（执行）与 `/api/alter/table/preview`
  （只回 SQL 数组）；加列 / 删列 / 改类型 / 改 nullable·default / 加删索引，按 MySQL /
  PostgreSQL / SQL Server / Oracle / SQLite 分方言生成。不支持的动作回 `code:"UNSUPPORTED"`
  且错误串含后端名；SQLite 的改类型等走 `rebuild:true` 的临时表重建（失败整体回滚）。
  验收：`scripts/verify_alter.py`（153 项，五后端 + Redis/Mongo UNSUPPORTED）
- 会话级事务、连接配置保存、收藏夹（`/api/favorites`，只存参数不存口令）、查询历史、对象搜索、定时备份调度
- 连接配置导入导出：`GET/POST /api/connections/export` 默认**不含口令**（只给 `has_password`），
  `include_passwords=true` 才带，写盘一律 0600；`POST /api/connections/import` 支持
  `mode=merge|skip|replace`、`data`（对象/字符串）或 `path` 两种入口，**整批原子**
  （缺 name / 未知 kind 都整体 400，本地配置不动）。验收：`scripts/verify_connections_io.py`（55 项）
- 查询历史检索与回放：`GET /api/history` 支持 `q` / `database` / `table` / `min_ms` /
  `ok` / `limit`（默认 50，上限 500）/ `before_id` 游标翻页；记录带 `id`（jsonl 行偏移）、
  `connection_kind`、`database`、`error_code`、`tables[]`，SQL 超 2 KB 截断。
  `POST /api/history/replay {id}` 用当前连接真正重跑，连接已不存在回 `code:"connection_gone"`。
  历史读取只从 `history.jsonl` 尾部倒读，不把整个文件读进内存。验收：
  `scripts/verify_history_search.py`（含 300 MB 探针，峰值 RSS < 200 MB）
- 任务运行历史：`GET /api/tasks/runs`（`task_id` / `status` / `source` 过滤，`before_id` 游标翻页）、
  `POST /api/tasks/runs/clear`；每次定时或手动运行记 `ts` / `duration_ms` / `status` /
  `source` / `output` / `error`，落盘 `<data-dir>/task_runs.jsonl`（0600，超 8 MiB 自动压实），
  `--task-history-size` 默认 500（0 = 不记录）。验收：`scripts/verify_tasks.py`（46 项）
- 服务器进程列表与结束会话（对标 Server Monitor → Process List）：
  `GET /api/admin/processes`（id / user / host / database / command / state / sql /
  time_sec / started_at / is_self，`limit` 默认 200 上限 2000）、
  `POST /api/admin/kill_process`。MySQL/MariaDB 走 `information_schema.PROCESSLIST`（`KILL`）、
  PostgreSQL 走 `pg_stat_activity`（`pg_terminate_backend`）、SQL Server 走 `dm_exec_sessions`、
  Oracle 走 `v$session`（`ALTER SYSTEM KILL SESSION ... IMMEDIATE`）；SQLite/Redis/Mongo 如实
  `unsupported`。结束自己那条连接一律拒绝（`code:"self"`），会话 id 只接受纯数字。
  验收：`scripts/verify_processes.py`（61 项，四个 SQL 后端 + 三个 unsupported）
- 服务器变量与状态（对标 Server Monitor → Variables / Status）：
  `GET /api/admin/variables`、`GET /api/admin/status`（默认返回全部，`q` 过滤，
  显式 `limit` 才截断上限 2000）、`POST /api/admin/set_variable`。MySQL `SHOW GLOBAL
  VARIABLES/STATUS`、PG `pg_settings` + `pg_stat_database`、SQL Server `sys.configurations`
  + `dm_os_performance_counters`、Oracle `v$parameter` + `v$sysstat`；SQLite/Redis/Mongo
  `unsupported`。改变量：`SET GLOBAL` / `ALTER SYSTEM`（`internal` 拒绝、`postmaster`
  提示需重启）/ `sp_configure` / Oracle 仅 `ALTER SESSION`。变量名与值都做白名单校验。
  验收：`scripts/verify_server_vars.py`（55 项）
- SQL 美化：`POST /api/format/sql`（`src/db/sql_format.cpp`）。与 `sql_split.cpp` 同一套
  词法，字符串 / 注释 / 引号标识符 / 美元引用整体保留不改；关键词大写、子句换行、
  逗号续行缩进、括号缩进、`AND`/`OR` 换行；方言感知（MySQL `#`、PG 美元引用、
  SQL Server 方括号）；未闭合引号回 400 + `unparsable`。验收：`uvcat-format-test`
  （单测 29 项）+ `scripts/verify_format_sql.py`（HTTP 33 项）
- 数据剖析（对标 Data Profiling）：`POST /api/profile/table`（`src/db/profiler.cpp`）。
  逐列返回 `non_null` / `nulls` / `empty`（文本列）/ `distinct` / `unique`（只出现
  一次的非空值）/ `min` / `max` / `top`（高频值 Top-N）；`columns` 列子集、`where`
  过滤、`sample_limit` 采样（LIMIT/TOP/ROWNUM 方言化）、`top_n`（默认 200 上限 1000）。
  五 SQL 后端实测（MySQL/MariaDB、PG、SQLite、SQL Server、Oracle）；Redis/Mongo
  `unsupported`；某列不支持 MIN/MAX 时仅该列退化并附 `error`。验收：
  `scripts/verify_profile.py`（52 项）
- 数据字典导出（对标 Export Data Dictionary）：`POST /api/dictionary`
  （`src/db/dictionary.cpp`）。Markdown（默认）/ 自包含 HTML；表（列/索引/外键、
  注释/默认值/行数估算）、视图（列 + 定义）、存储过程/函数、触发器；`tables`
  子集（未知名字回 `not_found`）、`include_*` 开关、`output_file`（0600 写盘）。
  五 SQL 后端；Redis/Mongo `unsupported`。验收：`scripts/verify_dictionary.py`（79 项）
- 数据脱敏（对标 Data Masking → Mask Data in Existing Tables）：`POST /api/mask/table`
  （`src/db/masking.cpp`）。按主键/唯一索引定位行，逐列参数化 UPDATE：substitution
  （string 保首尾字符/掩码字符/固定长度、number 范围+小数位+unique、datetime
  范围、enum 集合）、variance（±percent%）、hashing（md5/sha1/sha256 + salt +
  截断）、nulling（NULL/空串）、shuffling（列内非空值重排）、lookup（精确/子串/
  正则，大小写开关）。`dry_run` 只回样本与计数；`where` / `max_rows` /
  `use_transaction`（失败整体回滚）/ `continue_on_error`（记录逐行错误继续）。
  五 SQL 后端实测；Redis/Mongo `unsupported`。验收：`scripts/verify_masking.py`（97 项）
- SQL 代码片段库（对标 Code Snippet 面板）：`GET /api/snippets`（`q` / `kind` /
  `label` / `builtin` 过滤、`id` 取单条）、`POST /api/snippets`（新建；带 `id`
  局部更新）、`POST /api/snippets/delete`（`src/db/snippet_store.cpp`）。39 条
  内置只读模板（通用 / MySQL / MariaDB / PostgreSQL / SQLite / SQL Server /
  Oracle / Redis / MongoDB）；自定义片段落盘 `<data-dir>/snippets.json`（0600、
  原子写、坏 JSON 备份 `.bad-<ts>`），字段 `name/kind/label/remarks/code/
  placeholders[]`，占位符必须出现在 code 中。验收：`scripts/verify_snippets.py`（66 项）
- 数据生成（对标 Data Generation）：`POST /api/generate/table`（`src/db/generator.cpp`）。
  生成器 sequence / number / decimal / string / uuid / name / full_name / first_name /
  last_name / email / phone / city / country / company / date / time / datetime /
  boolean / enum / ip / mac / credit_card（Luhn）/ constant；省略 `columns` 时按列类型
  与列名自动推断（主键整数 → sequence）。通用选项 `null_percent` / `unique` /
  `case_convert`；`rows`（1..100000）、`truncate`、`dry_run`、`seed`（可复现）、
  `batch_size`、`use_transaction`（含 truncate 回滚）、`continue_on_error`。
  写入经 `execute_batch`；五 SQL 后端实测，Redis/Mongo `unsupported`。验收：
  `scripts/verify_generator.py`（93 项）
- SSH 隧道验收：`scripts/verify_ssh.py`（36 项）覆盖经本机 sshd 的 MySQL / PostgreSQL
  隧道连接、并发隧道端口分配、断开后 ssh 进程退出与端口关闭、合法 / 非法 extra_args
  白名单（拒绝 `-V` / `ProxyCommand`）、坏 key / 坏用户 / 坏端口 `ssh_failed`、ssh
  进程被杀后 `disconnected` / `ssh_tunnel_down` 降级与重连、无残留进程。显式 `ssh_key`
  时给 ssh 加 `IdentitiesOnly=yes`，避免传错 key 被默认身份静默顶替
- 脱敏传输（对标 Data Masking → Transfer masked data to another database）：
  `POST /api/mask/transfer`（`src/db/masking.cpp`）。源表全列读出，对 `columns`
  指定的列复用现有脱敏变换，经 `execute_batch` 批量写目标表；支持同库 / 跨库 /
  跨后端（MySQL→SQLite 实测）、`where`、`truncate`、`dry_run`（只回样本）、
  `seed`、`batch_size`、`max_rows`、`use_transaction`（目标事务回滚）、
  `continue_on_error`（冲突行跳过记 errors）；源表不要求主键。验收：
  `scripts/verify_mask_transfer.py`（54 项）
- MongoDB 聚合管道（对标 Aggregation Pipeline 工具）：`POST /api/mongo/aggregate`
  （`server.cpp` 的 `register_admin_routes()`）。接收 `collection` + `pipeline` JSON
  数组（可选 `allow_disk_use`、`max_documents` 默认 10000 上限 100000），执行
  aggregate 命令，按文档逐行返回（`rows:[[docJson],...]`，与 `/api/query` 形状一致）；
  空管道返回全部文档、$out 后可查目标集合、非法阶段回 `ok:false` + 原始错误；非
  MongoDB 连接回 400 `unsupported`。验收：`scripts/verify_mongo_agg.py`（26 项）
- Redis Pub/Sub（对标 Pub/Sub 面板）：`POST /api/redis/publish`（PUBLISH，回
  `receivers`）、`POST /api/redis/subscribe`（临时连接在 `timeout_ms` 窗口内收集
  最多 `max_messages` 条消息，支持 `channels[]` 或 `patterns[]`，消息带
  `from_pattern`）、`GET /api/redis/channels`（PUBSUB CHANNELS 通配过滤）。
  走 SSH 隧道的 Redis 会话会用隧道本地端口建订阅连接；非 Redis 连接 400
  `unsupported`。验收：`scripts/verify_redis_pubsub.py`（35 项）
- 查询构建器（对标 Query Builder）：`POST /api/query/build`（`src/db/query_builder.cpp`）。
  结构化 tables/columns（别名、COUNT/SUM/AVG/MIN/MAX + DISTINCT）/joins（INNER/LEFT/
  RIGHT/FULL/CROSS + ON）/where/having（含 compare_to 列比较、IN/LIKE/BETWEEN/IS NULL）/
  group_by/order_by/distinct/limit/offset → 五方言 SELECT；标识符与字面量按后端
  quote；SQL Server TOP 与 OFFSET/FETCH、Oracle ROWNUM 包装与 OFFSET/FETCH；
  `execute:true` 直接执行并返回结果。验收：`scripts/verify_query_builder.py`（45 项）
- JSON 导入：`POST /api/import/json`（`src/db/import.cpp` 的 `import_json` /
  `import_json_file`）。支持对象数组、NDJSON/连续对象流，`data` 可传数组/对象或
  JSON 文本，`file` 按 `chunk_bytes` 分块流式读；可选 `columns`（缺省按首条记录
  键序，显式 columns 忽略多余键），缺键/NULL 导入 NULL，布尔→"1"/"0"，对象/数组
  →紧凑 JSON 文本；`dry_run` / `strict` 事务回滚 / `max_rows` 硬上限 /
  `batch_rows` / `async` + `import_id` + `/api/import/status`。MySQL/PostgreSQL/
  SQLite 实测；Redis/Mongo unsupported。验收：`scripts/verify_import_json.py`（56 项）
- 服务器监控增强：`GET /api/admin/locks`（MySQL performance_schema.data_locks /
  无权限退化为 INNODB_TRX、PG pg_locks+pg_blocking_pids、SQL Server dm_tran_locks、
  Oracle v$lock）；`GET /api/admin/monitor` 采集运行指标（MySQL SHOW GLOBAL STATUS
  + qps、PG pg_stat_activity/database、SQL Server uptime/请求、Oracle v$sysstat）
  并持久化到内存 `MonitorHistory`；`GET /api/admin/monitor/history` 分页取样。
  验收：`scripts/verify_monitor.py`（25 项）
- BI 图表 / 仪表板：`BiStore`（bi.json 0600）+ `/api/bi/charts`、`/api/bi/dashboards`
  CRUD；`POST /api/bi/query` 支持 sql 或结构化 group_by/metrics/where/order_by
  经 Query Builder 执行并返回表格。验收：`scripts/verify_bi.py`（23 项）
- Model 数据模型工作区：`ModelStore`（models.json 0600）+ `/api/models` CRUD；
  `POST /api/models/reverse` 从数据库元数据生成模型；`POST /api/models/forward`
  按方言生成 CREATE TABLE/INDEX/外键 SQL 并可 apply。验收：
  `scripts/verify_model.py`（21 项）
- 表 / 列注释修改：`/api/alter/table` 与 preview 的 plan 新增 `table_comment`
  与 `column_comments:[{name, comment}]`；MySQL `ALTER TABLE ... COMMENT` /
  `MODIFY COLUMN ... COMMENT`（保留原类型/约束/默认值），PG `COMMENT ON ... IS`（空串
  转 `IS NULL`），Oracle `COMMENT ON ...`，SQL Server `sp_add/update/dropextendedproperty`
  （先查 sys.extended_properties）；SQLite 明确 UNSUPPORTED。验收：
  `scripts/verify_comments.py`（23 项）
- 脱敏 / 数据生成 Profile 持久化：`ProfileStore`（`profiles.json` 0600）与
  `GET/POST /api/profiles`、`POST /api/profiles/delete`；`/api/mask/table` 与
  `/api/generate/table` 支持 `profile` 引用（spec 与请求字段合并，请求覆盖，
  未知 profile 404）。验收：`scripts/verify_profiles.py`（23 项）
- 定时任务类型扩展：`/api/schedule/add` 新增 `query` / `export` / `import` /
  `sync_data` / `sync_structure` / `transfer`（兼容原有备份三种 kind），
  `ScheduleTask` 持久化 sql/table/file/target/target_schema/include_deletes/
  include_drops/has_header 并在 list 回显；任务执行支持 SQL 查询摘要、结果
  导出到 out_dir（0600）、文件导入、DataSyncService/StructSyncService 跨连接
  同步与 transfer。验收：`scripts/verify_schedule_ext.py`（23 项）
- 例程调用与调试能力探测：`POST /api/routine/execute`（参数绑定调用存储过程/
  函数，MySQL/PG/SQL Server/Oracle 方言，按元数据校验例程）与
  `GET /api/debug/capabilities`（Oracle DBMS_DEBUG / PG pldbgapi 探测）。
  验收：`scripts/verify_routine.py`（23 项）
- 数据同步/传输 WHERE 过滤：`DataSyncOptions.where` 同时作用于源/目标查询；
  `/api/sync/data`、`/api/transfer` 接受 `where` 并拒绝分号。验收：
  `scripts/verify_sync_where.py`（10 项）
- 数据库 / Schema 级对象删除：`/api/object/op kind=database op=drop`
  （MySQL DROP DATABASE、PG DROP SCHEMA [CASCADE]、SQL Server DROP DATABASE；
  SQLite/Oracle 不支持，rename 明确拒绝）；验收 `scripts/verify_database_ops.py`（14 项）。
- 同步/比较性能优化（对标 Navicat 比对/同步竞速）：
  * `DataSyncService` 使用 `unordered_map/unordered_set` 索引目标行，预生成每表
    参数化 INSERT/UPDATE/DELETE SQL；`DataSyncReport.batches` +
    `apply_batches()` 走 `execute_batch`（同 SQL 只 prepare 一次），INSERT 自动
    聚合为多行 INSERT（按后端占位符上限与 5000 行上限分组）；
  * `/api/sync/data`、`/api/transfer`、调度任务优先走批量路径；修复 column_map
    下 UPDATE/DELETE WHERE 键列使用目标列名；
  * SQLite 同后端结构同步补齐显式索引 DDL，二次 diff 不再重复报告缺失索引；
  * 修正测试对僵尸 uvcat 进程的误判（verify_connections）与测试数据路径相对化；
  * 新增 `scripts/verify_sync_perf.py` 真实性能/准确性基准（SQLite 20k 行比较
    0.19s、全量同步 0.22s、幂等 0.11s、增量 0.13s、30 表结构同步 4ms；MySQL
    10k 行同步 0.83s；全部带 COUNT/SUM/抽样校验和断言）；结果记录在
    `docs/PERFORMANCE.md`。
- DBF（dBase III）导入导出：`dbf_encode`/`dbf_decode`（`include/uvcat/db/dbf.h` +
  `src/db/dbf.cpp`，C/N/D/L 字段、定长记录、0x1A EOF）；`/api/export format=dbf`；
  `POST /api/import/dbf` → `ImportService::import_dbf`（data_base64/file、
  dry_run/strict/max_rows，列名大小写不敏感映射）。验收：
  `scripts/verify_dbf.py`（13 项）
- Redis 写入扩展：`/api/redis/key/write` 新增 `incr` / `decr` / `xadd`
  （`fields` 对象 + 可选 `id`，返回条目 id）/ `xdel`。验收：
  `scripts/verify_redis_writes.py`（12 项）
- 数据字典 JSON / CSV：`/api/dictionary` 新增 format=json（结构化 tables/
  columns/indexes/foreign_keys/views/routines/triggers）与 csv（扁平对象行，
  RFC 4180 转义），兼容 md 别名。验收：`scripts/verify_dictionary_formats.py`（15 项）
- MongoDB count / distinct：`POST /api/mongo/count` 与 `/api/mongo/distinct`
  （filter 可选，返回 values/count）。验收：`scripts/verify_mongo_extra.py`（11 项）
- 数据同步/传输列映射：`DataSyncOptions.column_map` 支持源列→目标列不同名同步
  （目标 SELECT/INSERT/UPDATE 使用映射列名；目标列缺失跳过并告警）；
  `/api/sync/data` 与 `/api/transfer` 接受 `column_map` 对象。验收：
  `scripts/verify_sync_column_map.py`（8 项）
- 批量行编辑：新增 `POST /api/edit/batch` → `run_batch_edit`
  （`include/uvcat/db/batch_edit.h` + `src/db/batch_edit.cpp`）：一批内混合
  update_cell / insert_row / delete_row，支持 preview（只回 SQL/params）、
  事务整批执行与失败回滚、use_transaction=false 逐条执行；
  `RowEditor::update_cell/delete_row` 新增 preview 参数。验收：
  `scripts/verify_batch_edit.py`（12 项）
- 表维护：新增 `POST /api/maintenance` → `run_maintenance`
  （`include/uvcat/db/maintenance.h` + `src/db/maintenance.cpp`），按方言执行
  ANALYZE / CHECK / OPTIMIZE / REPAIR / VACUUM / REINDEX，元数据校验表名，
  返回 SQL 与结果集；Redis/Mongo 回 unsupported。验收：
  `scripts/verify_maintenance.py`（29 项）
- 服务器监控扩展：Redis `INFO` 指标（uptime/connections/memory/ops/hit_ratio）
  与 MongoDB `serverStatus` 指标（uptime/connections/opcounters/memory/network）
  纳入 `/api/admin/monitor` 与历史采样；`scripts/verify_monitor.py` 28 项
- HTTP CONNECT / SOCKS5 代理隧道：`ConnectionSpec` 新增 `proxy_type/host/port/
  user/password`，`/api/connect` 接受 `proxy` 对象；`ProxyTunnel`
  （`include/uvcat/db/proxy_tunnel.h` + `src/db/proxy_tunnel.cpp`）在本地随机端口
  监听，预握手验证代理可达与认证正确，HTTP CONNECT（Basic）与 SOCKS5
  （无认证/用户名口令）逐连接握手并转发；可叠加在 SSH 隧道后；失败返回
  `proxy_failed` / `proxy_invalid`。验收：`scripts/verify_proxy.py`（18 项）
- 断线重连：新增 `POST /api/reconnect`（`SessionRegistry::reconnect` 通用重建
  任意后端会话，SSH 隧道失效时重建；失败保留旧会话）；`ConnectionSpec` 新增
  `auto_reconnect`（`/api/connect` 响应与 `/api/connections` 持久化/导出/导入），
  `/api/query` 在开启时查询前 ping 失败自动重连并重试；MySQL 保留原有
  `drain_pending()` 自动重连。验收：`scripts/verify_reconnect.py`（19 项）
- XML / TXT 导入导出：`POST /api/export` 新增 `format=txt`（默认 tab 分隔）、
  `tsv` 与 `format=xml`（`ResultExporter::to_xml`），支持 `delimiter` 自定义单字符
  分隔符；新增 `POST /api/import/txt`（delimiter 默认 tab，复用 CSV 流式解析器，
  支持 header/null_as_empty/dry_run/strict/max_rows/file）与
  `POST /api/import/xml`（`MiniXmlParser` + `run_xml_import`，支持
  `<value column="..">`/元素名/属性行、null="true"、实体与 CDATA、columns、file、
  dry_run/strict/max_rows，跳过坏行并报错）。验收：`scripts/verify_xml_txt.py`（38 项）
- MongoDB 文档 CRUD / 集合与索引管理：新增 `POST /api/mongo/{find,insert,
  update,delete}`、`GET /api/mongo/collections`、`POST /api/mongo/collection`、
  `GET /api/mongo/indexes`、`POST /api/mongo/index` → `src/db/mongo_data.cpp`。
  Mongo 会话新增内部 `raw` 动词（原样返回完整命令应答），模块把 canonical
  Extended JSON 转为普通 JSON；find 支持 filter/projection/sort/skip/limit
  与 truncated，update 支持 upsert/multi，集合创建/删除先显式判存在性。
  验收：`scripts/verify_mongo_crud.py`（45 项）
- Redis 结构化 Key 浏览/编辑：新增 `GET /api/redis/keys`、`GET /api/redis/key`、
  `POST /api/redis/key/write` → `redis_scan_keys` / `redis_get_key` /
  `redis_write_key`（`include/uvcat/db/redis_keys.h` + `src/db/redis_keys.cpp`）。
  支持 SCAN 分页与 type 过滤、TYPE/TTL、string/hash/list/set/zset/stream 读取，
  以及 set/append/hset/hdel/lpush/rpush/lpop/rpop/lset/sadd/srem/zadd/zrem/
  expire/persist/rename/del 写入；非 Redis 连接回 400 unsupported。
  验收：`scripts/verify_redis_keys.py`（50 项）
- SQL 自动补全：新增 `POST /api/complete` → `complete_sql()`
  （`include/uvcat/db/sql_complete.h` + `src/db/sql_complete.cpp`）。
  支持 FROM/JOIN 表与视图、WHERE/ON/SELECT 列表、`alias.`/`table.` 点号、
  `schema.`、CALL 例程、SQL 关键字与常用函数；大小写不敏感前缀、
  cursor 定位、limit 截断；元数据驱动，MySQL/PG/SQLite 实测，Redis
  UNSUPPORTED。验收：`scripts/verify_complete.py`（38 项）
- 对象定义编辑：新增 `POST /api/alter/view`、`/api/alter/routine`、
  `/api/alter/trigger`、`/api/alter/event`（均支持 `preview`）。视图改 SELECT；
  例程改定义（MySQL `DROP + CREATE`、PG/Oracle `CREATE OR REPLACE`、
  SQL Server `CREATE OR ALTER`）；触发器改定义或局部字段（MySQL/SQLite 事务内
  DROP+CREATE）；事件 support enable/disable 与 schedule/body/comment 修改。
  对象存在性按元数据校验并解析实际名字；SQLite 例程/事件、Redis/Mongo 等回
  UNSUPPORTED。验收：`scripts/verify_object_edit.py`（46 项）
- 外键 / 约束设计器：`/api/alter/table` 与 `/api/alter/table/preview` 的 plan 新增
  `add_foreign_keys` / `drop_foreign_keys` / `add_constraints`（`primary_key` /
  `unique` / `check`）/ `drop_constraints`。支持 ON UPDATE/DELETE 动作、
  唯一约束重复值预检、已有主键检查、列/外键名大小写不敏感解析；MySQL 生成
  `DROP FOREIGN KEY`/`DROP PRIMARY KEY`/`DROP INDEX`/`DROP CHECK`，
  PG/SQL Server/Oracle 用 `DROP CONSTRAINT`；SQLite 明确 UNSUPPORTED。
  验收：`scripts/verify_constraints.py`（60 项，MySQL/PG/SQL Server/Oracle 实测）
- 二进制单元格（BLOB）下载/写入：`POST /api/cell/blob`（按 SQL + row + column 取
  单元格原始字节，json=base64 / raw=application/octet-stream / hex；NULL 与
  max_bytes 超限处理）与 `POST /api/edit/blob`（base64 写入或 is_null 置空，按
  定位键参数化 WHERE，preview 只回 SQL；MySQL/SQLite `X'..'`、PG `decode`、
  SQL Server `CONVERT(VARBINARY(MAX),..,2)`、Oracle `HEXTORAW`）。五 SQL 后端
  实测；Redis/Mongo unsupported。验收：`scripts/verify_binary_cell.py`（61 项）
- 对象创建验收补齐（E01）：`scripts/verify_create.py`（30 项）覆盖 `/api/create/database`
  / `routine` / `tablespace` 的预览方言（MySQL/PG/SQL Server/Oracle）与 MySQL root 真实
  创建（建库删库、PROCEDURE/FUNCTION、TABLESPACE 建删 + information_schema/INNODB_TABLESPACES
  校验），以及未知 kind / 未知连接 / 非 MySQL 后端明确拒绝
- 连通性探测 `GET /api/ping`；连接字符集可选（`/api/connect` 的 `charset`，非法值回 400 + 允许集合）
- 慢查询 Top-N：`GET /api/admin/slow_queries`（MySQL / MariaDB 走
  `performance_schema.events_statements_summary_by_digest`，PostgreSQL 走
  `pg_stat_statements`，扩展未装时回 `unsupported` 并给出开启方法；
  SQLite / ODBC / Redis / MongoDB 显式 `unsupported`）
