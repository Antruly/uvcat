# 安全策略

uvcat 是**本地工具**，默认只监听 `127.0.0.1`，且**没有身份认证**。

## 报告漏洞

请通过 GitHub 的「Report a vulnerability」（Security → Advisories）私下报告，不要开公开 issue。

## 已知的边界（不是漏洞，是设计）

| 项 | 说明 |
|---|---|
| 无认证 | 能访问端口的人就能查询你的数据库；`--allow-remote` 尤其危险 |
| 连接口令 | 存内存；选了保存才写 `<data-dir>/connections.json`（0600），**明文**，靠文件权限保护 |
| HTTP 明文 | 本机使用；跨机请自行加反向代理与 TLS |
| SSH 隧道 | 复用系统 `ssh`，只支持免密钥（`BatchMode=yes`）登录 |
| Oracle 客户端 | 由用户自行安装，本仓库与发布产物不含任何 Oracle 二进制 |
