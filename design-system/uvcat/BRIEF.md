# uvcat 前端 · 需求摘要（给设计/实现用）

来源：`docs/FEATURES.md`、`src/server.cpp` 路由表（`/api/*` 约 190 条）、`web/index.html`（现仅 214 行，占位）。

## 产品是什么

本地部署的多库 Web 管理台（C++ + libuvcpp，MIT），对标商业桌面客户端，浏览器即用。
**不是** 只读查询器：连接/对象浏览、SQL 编辑器、数据编辑、表设计（ALTER）、结构/数据对比、
传输、备份还原、导入导出、ER/模型、调度、监控、BI、安全审计、Redis/Mongo 都有后端接口。

## 技术约束（决定前端形态）

- 后端单进程提供静态资源 + JSON API（同源 `/api/*`），**不引构建工具**：原生 ES modules + CSS。
- 深浅色两套 token，`prefers-color-scheme` + 手动切换。
- 无外部 CDN 依赖（离线可用），字体走系统栈兜底。

## 页面/面板清单（按现有 API 归组）

| 区域 | 用到的接口 |
|---|---|
| 连接管理（新建/编辑/导入导出/测试） | `/api/connect` `/api/connections*` `/api/disconnect` `/api/backends` `/api/favorites` |
| 对象树（库/表/视图/例程/触发器/事件/序列/用户/权限/表空间） | `/api/meta/*` |
| SQL 编辑器 + 结果 | `/api/query`（多结果集 `results[]`）`/api/query/page` `/api/format/sql` `/api/explain`（`format:"tree"`）`/api/history*` `/api/snippets` |
| 数据浏览/编辑 | `/api/query/page` `/api/edit/*` `/api/edit/batch` `/api/cell/blob` |
| 表设计 / ALTER | `/api/alter/table`(+/preview) `/api/alter/{view,routine,event,trigger}` `/api/create/:kind` |
| 导入导出 | `/api/import/*` `/api/export` `/api/export/xlsx` `/api/dictionary` |
| 同步/传输/对比 | `/api/sync/*` `/api/transfer*` `/api/mask/*` |
| 备份/还原 | `/api/backup/*` |
| ER / 模型 | `/api/models*` `/api/meta/relations` `/api/meta/foreign_keys` |
| 调度 | `/api/schedule/*` `/api/tasks/runs` |
| 监控 / 管理 | `/api/admin/*` `/api/maintenance` |
| BI 图表 | `/api/bi/*` |
| 安全/审计/审批/密钥 | `/api/security/*` `/api/audit*` `/api/approvals*` `/api/api-keys*` |
| Redis / Mongo | `/api/redis/*` `/api/mongo/*` |

## 原型（本目录 preview.html）覆盖

- `查询 1` 标签：语法高亮编辑器（Ctrl+Enter 运行 / 格式化 / 解释）+ 结果表（类型标签、NULL、枚举 badge、truncated 状态条、导出）。
- `users` 标签：数据浏览（工具栏、分页、公式栏、行选中）。
- `设计 · users` 标签：列定义网格 + 键/索引 + **ALTER SQL 预览**（保存前先看执行什么）。
- `ER 图` 标签：实体框 + 关系连线（SVG）。
- 左侧对象树：连接→库→表/视图/例程/触发器，懒展开 + 过滤；点表开标签。
- 右侧查询历史：点击回填编辑器；可清空。
- 顶栏：当前连接胶囊（绿点/黄点状态）、全局搜索 ⌘K、主题切换、头像。
- 底栏：连接/库/事务状态、光标行列、编码、时钟。

## 设计系统

见同目录 `MASTER.md`（由 ui-ux-pro-max `--design-system --persist` 生成）：
深色开发者控制台（IBM Plex Sans + JetBrains Mono，背景 `#0F172A`、卡片 `#1B2336`、强调 `#22C55E`），密度 8/10。
