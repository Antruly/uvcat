# 安全策略

uvcat 是**本地数据库工作台**，默认只监听 `127.0.0.1:8730`，默认拒绝未认证的 API 访问。

## 认证与授权现状

- **认证**：登录页始终生效；`/api/*` 默认需要认证（Bearer token / 本地登录 / API Key）。
- **本地直接登录**：仅回环请求（127.0.0.1 / ::1 / localhost）可使用内置 `local` 超级管理员直接登录；可在「安全 / 服务设置」关闭该开关，关闭前会校验至少保留一个启用且有管理权限的账号，防止锁死。
- **RBAC**：内置角色 + 自定义角色/用户权限（细粒度 `data:*` / `ddl:*` / `security:manage` / `terminal.execute` / `system:storage` 等）；资源清理中心需要独立权限 `system:storage`（默认仅 admin/local，可授予/撤销）。
- **API Key / MCP**：API Key 可限制 `allowed_connections` / `allowed_schemas`，支持启用/过期；MCP 与 AI 操作走权限校验、危险 SQL 守卫与审计。
- **访问控制**：服务设置支持监听地址/端口、访问白名单/黑名单（IPv4/IPv6/CIDR，实时生效）；远程监听（非回环）会给出明显警告，`local` 直接登录仅限回环。
- **审计**：关键操作写入审计日志（`data_dir/audit.jsonl` 可查询），支持日志/审计设置。

## 已知边界 / 非漏洞设计

| 项 | 说明 |
|---|---|
| 连接口令 | 选择「保存口令」时写入 `<data-dir>/connections.json`（权限 0600），**明文保存**，依赖本机文件权限；不保存时仅驻留内存 |
| 传输 | 默认 HTTP 本机回环明文，不内置 TLS；跨机访问请搭配反向代理与 TLS |
| 用户/会话凭据 | 用户认证信息保存在 `<data-dir>/security.json`（0600）；当前口令哈希为加盐摘要，后续将升级强 KDF/会话令牌哈希与过期（见 issue #155） |
| SSH 隧道 | 复用系统 `ssh -N -L`（`BatchMode=yes`），需要本机已配置免密 SSH |
| Windows 版本 | 尚未支持终端命令执行、SSH/HTTP/SOCKS 代理隧道、外部工具官方格式备份/还原与重启自切换；详见包内 `WINDOWS-NOTES.txt` |
| 发布产物 | 不含任何 Oracle 客户端二进制；数据库客户端库按需运行时加载 |

## 报告漏洞

请通过 GitHub 的「Report a vulnerability」（Security → Advisories）私下报告，不要开公开 issue。
