# 集群管理 / 主备管理开发计划（商业授权版）

> **状态：📋 规划中，未实现。**
> 该模块按产品决策**不进入社区版本**，计划仅在**商业授权版本**提供；
> 社区版不包含以下路由、实例、配置或 UI，也不接受相关参数（会按未知字段/未知路由处理）。
>
> - 计划归属：商业授权版（License 门控的独立模块，例如 `/api/cluster/*`）
> - 配套服务：数据库代理服务 **uvdbproxy**（独立项目，功能实现在代理侧）
> - uvcat 在集群模块中的职责边界：**配置、编排、监控、拓扑展示**；
>   写入路由、读写分离、切片合并、双写镜像等数据面行为全部由 uvdbproxy 实现。

---

## 1. 目标

1. 面向可选的数据库类型（首批规划：MySQL / MariaDB；后续 PostgreSQL、
   SQL Server、Oracle 按优先级扩展）提供**主备（Primary / Standby）管理**：
   - 纳管多台主节点、多台备用节点；
   - 节点标签、服务 ID、角色（主/备）、权重、连接参数等元数据；
   - 健康监控（存活、复制延迟、binlog/GTID 或 LSN 位点、线程状态）；
   - 一键设置主/备与切换模式（单主单备、一主多备、多主多备等）；
   - 主备拓扑图（节点健康颜色、复制链路、代理挂载关系）。
2. 面向**多主（multi-primary）**场景，纳管代理服务 **uvdbproxy**：
   - 代理模式一：**镜像模式（Mirror / 热备负载均衡）**；
   - 代理模式二：**分布式切片模式（Sharding）**；
   - uvcat 只负责把代理节点、后端主备节点、模式与权重配置写入管理面并做健康监控，
     实际流量分配由 uvdbproxy 执行。
3. 一键操作（配置下发 + 健康校验 + 回滚记录），并保留操作审计。

## 2. 核心概念

| 概念 | 说明 |
|---|---|
| Cluster（集群） | 一个逻辑数据库服务单元，包含若干主节点、备用节点，可选一个代理服务 `uvdbproxy` |
| Node（节点） | 一台数据库实例，带 `service_id`（如 MySQL 的 `server_id`）、`label`（如 `primary-a` / `primary-b` / `standby-a1`）、角色（primary / standby）、地址、权重、期望状态 |
| Proxy（代理） | uvdbproxy 实例，含监听地址、管理端口、模式（`mirror` / `shard`）、后端绑定关系、权重/分片算法配置 |
| Topology（拓扑） | 主→备复制链路、代理→主路由关系、健康状态的可视化图 |
| Operation（操作） | 一键设置主备/切换/建链/加入代理等动作，包含 plan（预览）与 apply（执行）两阶段 |

## 3. 功能需求

### 3.1 主备管理

- 支持数据库：可配置的支持列表；首个实现后端为 MySQL / MariaDB（基于
  binlog / GTID 复制），接口按 `DbKind` 抽象以扩展 PostgreSQL 流复制等。
- 节点纳管：为每个节点设置标签、`service_id`（MySQL `server_id`）、连接配置、
  角色（主/备）、权重、备注。
- 监控项：
  - 节点存活 / 连接延迟 / 当前角色；
  - 复制状态：`SHOW REPLICA STATUS`（`Slave_IO_Running`、`Slave_SQL_Running`、
    `Seconds_Behind_Source`、`Exec_Source_Log_Pos`、`Retrieved_Gtid_Set` /
    `Executed_Gtid_Set`、`Last_IO_Error` / `Last_SQL_Error`）；
  - 健康分级：healthy / degraded / lagging / offline，并带最近错误；
  - 历史采样（复用 uvcat 现有 `MonitorHistory` 模式）。
- 一键操作：
  - `SET PRIMARY` / `SET STANDBY`：按指定节点设置主/备；
  - 一主多备：将多个备用节点指向同一主（自动生成 `CHANGE REPLICATION SOURCE` 配置/命令）；
  - 多主多备：为每个主节点各配置至少一个 binlog 同步备用节点（分布式切片模式下强制要求每主有备）；
  - 切换/提升（promote / demote / switchover）：先检查备节点追平延迟（可设最大允许延迟），
    再执行切换并更新集群元数据与代理配置；
  - 操作前 `dry_run/preview` 输出计划与风险；失败可回滚元数据并在审计中记录。

### 3.2 代理服务（uvdbproxy）管理

uvcat 仅保存与下发配置、监控代理健康；数据面功能由 uvdbproxy 实现。

#### 模式 A：镜像模式（Mirror）

- 多台主节点同时执行相同的写入操作（热备 + 负载均衡）；
- 查询可随机选择一台主节点读取；
- **会话粘性**：按客户端 ID 保持同一会话走同一主机，不在请求间来回切换
  （除非该主机故障，故障转移时重新绑定并记录事件）；
- 支持按节点**配置权重**（weight）分配读流量（以及写分发权重，如需要）；
- 代理健康监控：进程/端口存活、管理接口状态、后端连通性、绑定关系是否生效。

#### 模式 B：分布式切片模式（Sharding）

- 代理按特定算法计算数据归属：例如 `hash(id) % N` 路由到第 N 台主节点，
  或可配置的分片键/哈希函数/虚拟分片数；
- 写入按分片路由到对应主节点；
- 查询同时发往各主节点，由代理**合并结果**返回（聚合/排序/分页由代理处理）；
- **每个主节点必须配置至少一个 binlog 同步备用节点**（uvcat 配置时校验并给出告警/阻断）；
- uvcat 负责把分片拓扑、每个主备对的健康与复制状态统一监控并展示为拓扑图。

### 3.3 拓扑图监控

- 节点视图：集群 → 主节点（标签/服务 ID/权重）→ 备用节点（复制延迟/位点/健康）；
- 代理视图：代理节点 → 后端主节点（mirror 权重 / shard 分片范围）；
- 颜色/状态：healthy（绿）、lagging/degraded（黄）、offline/error（红）；
- 提供 `GET /api/cluster/topology`（JSON）供前端/外部可视化渲染，uvcat 不内置 Web 前端。

### 3.4 安全与授权

- 整个模块受商业 License 控制：社区版编译/运行时无 `/api/cluster/*` 路由，
  License 校验失败返回明确错误（不静默降级）；
- 一键切换等写操作需独立权限（规划 `cluster:manage`），并写审计日志；
- 节点口令沿用现有连接存储安全策略（默认不落盘，落盘 0600）。

## 4. 规划 API（商业版）

| 方法 | 路径 | 说明 |
|---|---|---|
| GET/POST | `/api/cluster/list`、`/api/cluster/save` | 集群与节点/代理配置 CRUD（持久化 `<data-dir>/clusters.json` 0600） |
| GET | `/api/cluster/status` | 全部节点/代理健康、复制延迟、位点、最近错误 |
| GET | `/api/cluster/topology` | 拓扑图 JSON（节点 + 复制链路 + 代理路由/权重/分片） |
| POST | `/api/cluster/node/role` | 一键设置主/备（`preview` / `apply`） |
| POST | `/api/cluster/proxy/configure` | 配置 uvdbproxy 模式（mirror/shard）、权重、分片算法、后端列表 |
| POST | `/api/cluster/failover` | 切换/提升/降级（带延迟阈值校验与 plan） |
| GET | `/api/cluster/operations` | 一键操作与切换历史 |

## 5. 实施阶段（商业版排期草案）

| 阶段 | 内容 | 验收方式 |
|---|---|---|
| C1 元数据与拓扑 | Cluster/Node/Proxy 模型与持久化；`list/save/status/topology`；无代理的只读监控与拓扑 JSON | 在真实 MySQL 主从容器上采集 `SHOW REPLICA STATUS`，拓扑/健康状态断言 |
| C2 主备一键操作 | 单主单备 / 一主多备 / 多主多备配置与切换；`preview/apply`；切换前延迟阈值校验；操作审计 | 真实容器做计划内切换，校验角色、复制链路与数据追平 |
| C3 uvdbproxy 纳管 | 代理实例登记、健康检查、mirror 模式权重/粘性配置下发、shard 模式分片配置下发、每主必备校验 | 启动真实 uvdbproxy 实例，验证配置生效与健康监控、拓扑展示 |
| C4 监控与告警 | 复制延迟/位点/故障历史采样、lagging/offline 分级、代理异常事件 | 人为停止节点/复制线程/代理，校验状态变化与错误信息 |
| C5 授权与社区隔离 | License 门控、`cluster:manage` 权限、社区版接口/代码裁剪确认 | 社区构建无 `/api/cluster/*`；商业构建 License 校验用例 |

## 6. 明确边界

- **社区版不提供**本模块（不实现、不暴露路由、文档标注为商业版规划）。
- 数据面（双写镜像、读写分离、会话粘性、分片路由与结果合并）属于
  **uvdbproxy** 项目；uvcat 不重复实现。
- 首批只规划 MySQL / MariaDB 复制；其他数据库在主备协议明确后再扩展。
