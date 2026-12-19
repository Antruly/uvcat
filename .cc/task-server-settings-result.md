# 服务设置 / 重启自切换 / 访问白名单黑名单 / local 内置账号语义 — 验收结果

## 变更摘要

- 新增 `include/uvcat/server_settings.h`、`src/db/server_settings.cpp`：
  - 持久化 `<data_dir>/server_settings.json`（0600，原子写入）；
  - 默认 `bind=127.0.0.1`、`port=8730`，白/黑名单关闭；
  - IPv4/IPv6 地址与 CIDR 校验、去空白/去重、单列表最多 256 条；
  - 黑名单优先于白名单，按真实对端 IP 匹配。
- 启动优先级：`--bind/--port/--allow-remote` 或 `UVCAT_PORT` > `server_settings.json` > 默认值；
  CLI 覆盖不写回设置文件；启动日志打印实际监听地址/端口与设置文件路径。
- 新增 API（需 `security:manage`）：
  - `GET /api/server/settings`：保存值、当前监听、`restart_required`、`data_dir`、`binary_path` 等；
  - `POST /api/server/settings`：校验保存，非法返回 400 且不落盘；访问规则立即生效并写审计；
    会锁死当前管理来源时返回 400 `would_lock_out`（可传 `confirm_lockout:true` 确认）；
  - `POST /api/server/restart`：检查目标端口占用，响应后 detached 子进程等待端口释放并
    `execv` 同一二进制（继承环境/工作目录，参数保留 data-dir/web-root 等），失败写入
    `<data_dir>/restart.log`；父进程优雅退出。
- 新增访问控制中间件：所有 HTTP 请求（含首页、静态、`/api/health`、登录页）在鉴权前检查
  真实 peer IP，命中返回 403（`ip_blacklisted` / `ip_not_allowed`），不信任 X-Forwarded-For。
- `local` 内置账号：用户创建/修改与删除接口明确拒绝 `username == "local"`（400）。
- 前端：
  - 新增系统模块 `server-settings`（服务设置），`MODS` / `SYS_MODS` 注册；
  - 新增 `frontend/src/components/modules/shared/server-settings.vue`：当前监听信息、监听地址/端口表单、
    保存设置、重启服务（重启后轮询新地址 `/api/health` 成功后跳转）、白/黑名单配置与说明、中英文；
  - `perm.js` 新增 `server.settings`（由 `security:manage` 展开），无权限不显示/拒绝；
  - 重新构建 `web/` 静态资源；README 补充 `/api/server/*` 路由族文档。
- 验证脚本：新增 `scripts/verify_server_settings.py`（临时 data-dir + 随机端口，不触碰 8730）；
  `scripts/verify_local_login.py` 补充 local 内置账号不可创建/删除用例。

## 验证结果汇总

| 检查项 | 结果 |
| --- | --- |
| `scripts/verify_server_settings.py` | PASS 55 / FAIL 0 |
| `scripts/verify_local_login.py` | PASS 52 / FAIL 0 |
| `scripts/verify_admin.py` | PASS 61 / FAIL 0 / SKIP 3（redis/mongodb 容器不可用） |
| `scripts/verify_ai_governance.py` | PASS 98 / FAIL 0 |
| `scripts/verify_terminal.py` | PASS 31 / FAIL 0 |
| `tests/tools/check_routes_docs.py` | OK 55 个路由族与 README 一致 |

说明：回归脚本均针对探针临时实例（随机端口 + 临时 data-dir）运行，未触碰 8730 端口的服务。

## 原始输出

### scripts/verify_server_settings.py
```text
  [PASS] 临时实例启动成功（随机端口 36089）
  [PASS] 启动日志打印实际生效 bind/port 与设置文件路径  uvcat 0.1.0 |   listening : http://127.0.0.1:36089 |   settings  : /tmp/uvcat-srvset-main-w0uquoo4/server_settings.json |   web root  : /home/zwy/dev/uvcat-cc-server/web |   data dir  : /tmp/uvcat-srvset-main-w0uquoo4 |   max rows  : 10000 |   history   : 200 | 2026-12-20 0

[S1] 默认配置 / 首次启动登录门槛 / 鉴权与权限
  [PASS] S1 空 data-dir 首次访问未认证（显示登录页而非直接放行）  {"auth_enabled":true,"authenticated":false,"is_local_request":true,"local_login_enabled":true,"ok":true}
  [PASS] S1 未登录访问受保护接口 → 401  {"ok":false,"code":"unauthorized","error":"需要认证令牌（Authorization: Bearer <token>）"}
  [PASS] S1 未登录访问 GET /api/server/settings → 401  {"ok":false,"code":"unauthorized","error":"需要认证令牌（Authorization: Bearer <token>）"}
  [PASS] S1 首页 HTML 可正常返回（前端登录页壳）  HTTP 200 len=13434
  [PASS] S1 本机 local 登录成功
  [PASS] S1 GET settings 字段完整（保存值/当前值/restart_required/data_dir/binary_path）  {"access":{"blacklist":[],"blacklist_enabled":false,"whitelist":["127.0.0.1"],"whitelist_enabled":false},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvcat","bind":"127.0.0.1","current_bind":"127.0.0.1","current_port":36089,"data_dir":"/tmp/uvcat-srvset-main-w0uquoo4","ok":true,"port":8730,"restart_required":true
  [PASS] S1 默认只监听 127.0.0.1 而非 0.0.0.0（CLI 覆盖未写回设置文件）
  [PASS] S1 创建普通 real 用户  {"created":true,"ok":true,"token":"a4ea4b54a7b8c9cffbe7ba714cad5777b976be6f898f04657818061e5ef6ee03","user":{"created_at_ms":1797705416273,"custom_permissions":false,"enabled":true
  [PASS] S1 无 security:manage 权限 GET settings → 403  {"ok":false,"code":"forbidden","error":"需要 security:manage 权限"}
  [PASS] S1 无 security:manage 权限 POST settings → 403  {"ok":false,"code":"forbidden","error":"需要 security:manage 权限"}

[S2] 非法配置校验（400 且旧配置不变）
  [PASS] S2 非法主机名 bind → 400  {"code":"invalid_bind","error":"监听地址非法：仅支持 IPv4 / IPv6 地址（如 127.0.0.1、0.0.0.0、::1），不接受主机名","ok":false}
  [PASS] S2 非法 IPv4 bind → 400  {"code":"invalid_bind","error":"监听地址非法：仅支持 IPv4 / IPv6 地址（如 127.0.0.1、0.0.0.0、::1），不接受主机名","ok":false}
  [PASS] S2 空 bind → 400  {"code":"invalid_bind","error":"监听地址非法：仅支持 IPv4 / IPv6 地址（如 127.0.0.1、0.0.0.0、::1），不接受主机名","ok":false}
  [PASS] S2 端口 0 → 400  {"code":"invalid_port","error":"port 必须在 1..65535 之间（不能为 0）","ok":false}
  [PASS] S2 端口 65536 → 400  {"code":"invalid_port","error":"port 必须在 1..65535 之间（不能为 0）","ok":false}
  [PASS] S2 端口非整数 → 400  {"code":"invalid_port","error":"port 必须是 1..65535 的整数","ok":false}
  [PASS] S2 端口负数 → 400  {"code":"invalid_port","error":"port 必须在 1..65535 之间（不能为 0）","ok":false}
  [PASS] S2 非法 CIDR（前缀超界） → 400  {"code":"invalid_access","error":"access.whitelist 非法: 非法 IP 或 CIDR：10.0.0.0/33","ok":false}
  [PASS] S2 非法 IPv6 CIDR → 400  {"code":"invalid_access","error":"access.blacklist 非法: 非法 IP 或 CIDR：::1/129","ok":false}
  [PASS] S2 非法 IP 列表项 → 400  {"code":"invalid_access","error":"access.whitelist 非法: 非法 IP 或 CIDR：not-an-ip","ok":false}
  [PASS] S2 空列表项 → 400  {"code":"invalid_access","error":"access.blacklist 非法: 访问控制列表项不能为空","ok":false}
  [PASS] S2 非法 CIDR 多斜杠 → 400  {"code":"invalid_access","error":"access.whitelist 非法: 非法 IP 或 CIDR：192.168.1.0/24/1","ok":false}
  [PASS] S2 超过 256 条上限 → 400  {"code":"invalid_access","error":"access.whitelist 非法: 访问控制列表最多 256 条","ok":false}
  [PASS] S2 非法请求后旧配置保持不变  {"access":{"blacklist":[],"blacklist_enabled":false,"whitelist":["127.0.0.1"],"whitelist_enabled":false},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvcat","bind":"127.0.0.1","current_bind":"127.0.0.1","current_port":36089,"data_dir"

[S3] 合法保存：去空白/去重/IPv6 CIDR + 白名单本机放行 + 审计
  [PASS] S3 列表去空白/去重且接受 IPv6 CIDR  {"access":{"blacklist":["10.0.0.0/8"],"blacklist_enabled":false,"whitelist":["127.0.0.1","::1/128"],"whitelist_enabled":false},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvcat","bind":"127.0.0.1","current_bind":"127.0.0.1","current_
  [PASS] S3 保存为当前端口后 restart_required=false  restart_required=False
  [PASS] S3 白名单启用仅 127.0.0.1 保存成功  {"access":{"blacklist":[],"blacklist_enabled":false,"whitelist":["127.0.0.1"],"whitelist_enabled":true},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvcat","bind":"127.0.0.1","current_bind":"127
  [PASS] S3 白名单命中本机 → health 放行  {"ok":true,"service":"uvcat"}
  [PASS] S3 白名单下本机管理请求正常  {"access":{"blacklist":[],"blacklist_enabled":false,"whitelist":["127.0.0.1"],"whitelist_enabled":true},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvcat
  [PASS] S3 规则变更记录审计（操作者 local + 新旧内容）  {"count":2,"entries":[{"action":"server_settings_update","actor":"local","actor_type":"local","code":"","connection_id":"","detail":"{\"new\":{\"access\":{\"blacklist\":[],\"blacklist_enabled\":false,\"whitelist\":[\"127.0.0.1\"],\"whitelist_enabled\":true},\"
  [PASS] S3 会锁死当前管理的规则 → 400 would_lock_out  {"code":"would_lock_out","error":"新的访问规则会阻止当前管理连接（来源 IP: 127.0.0.1）。请将当前 IP 加入白名单，或传入 confirm_lockout:true 确认","ok":false}
  [PASS] S3 锁死拒绝后白名单仍包含 127.0.0.1  {"access":{"blacklist":[],"blacklist_enabled":false,"whitelist":["127.0.0.1"],"whitelist_enabled":true},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvcat","bind":"127.0.0.1","current_bind":"127
  [PASS] S3 关闭白名单恢复默认  {"access":{"blacklist":[],"blacklist_enabled":false,"whitelist":["127.0.0.1"],"whitelist_enabled":false},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvca

[S4] local 内置账号不可创建/删除
  [PASS] S4 创建/覆盖 username=local → 400  {"ok":false,"error":"local 是内置账号，不可创建或修改"}
  [PASS] S4 删除 username=local → 400  {"ok":false,"code":"builtin_account","error":"local 是内置账号，不可删除"}
  [PASS] S4 local 不在用户列表且未被创建  ['probe_real']

[S5] 重启前端口占用检查
  [PASS] S5 保存占用中的端口成功  {"access":{"blacklist":[],"blacklist_enabled":false,"whitelist":["127.0.0.1"],"whitelist_enabled":false},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvcat","bind":"127.0.0.1","current_bind":"12
  [PASS] S5 目标端口被占用时 restart → 400 port_in_use  {"code":"port_in_use","error":"目标监听地址 127.0.0.1:43833 已被占用，无法重启：Address already in use","ok":false}

[S6] 修改端口 → 重启自切换 → 新端口验证 → 持久化
  [PASS] S6 保存新端口 → restart_required=true  {"access":{"blacklist":[],"blacklist_enabled":false,"whitelist":["127.0.0.1"],"whitelist_enabled":false},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvcat","bind":"127.0.0.1","current_bind":"12
  [PASS] S6 POST restart 返回 restarting/bind/port/url  {"bind":"127.0.0.1","ok":true,"port":34931,"restarting":true,"url":"http://127.0.0.1:34931"}
  [PASS] S6 新端口 /api/health 返回 ok
  [PASS] S6 旧端口已关闭
  [PASS] S6 新端口首页/登录页可访问  HTTP 200
  [PASS] S6 新端口 local 登录与 API 正常
  [PASS] S6 重启后配置持久化且实际监听匹配  {"access":{"blacklist":[],"blacklist_enabled":false,"whitelist":["127.0.0.1"],"whitelist_enabled":false},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvcat","bind":"127.0.0.1","current_bind":"127.0.0.1","current_port":34931,"data_dir":"/tmp/uvcat-srvset-main-w0uquoo4","ok":true,"port":34931,"r
  [PASS] S6 server_settings.json 落盘 0600 且内容为新端口  mode=600 {'access': {'blacklist': [], 'blacklist_enabled': False, 'whitelist': ['127.0.0.1'], 'whitelist_enabled': False}, 'bind': '127.0.0.1', 'port': 34931}

[S7] 独立实例：黑名单命中本机 → 403（含 health）
  [PASS] S7 独立实例启动
  [PASS] S7 黑名单会阻止当前管理来源 → 400 would_lock_out  {"code":"would_lock_out","error":"新的访问规则会阻止当前管理连接（来源 IP: 127.0.0.1）。请将当前 IP 加入白名单，或传入 confirm_lockout:true 确认","ok":false}
  [PASS] S7 拒绝后 health 仍可访问  {"ok":true,"service":"uvcat"}
  [PASS] S7 confirm_lockout=true 允许保存黑名单  {"access":{"blacklist":["127.0.0.1"],"blacklist_enabled":true,"whitelist":["127.0.0.1"],"whitelist_enabled":false},"binary_path":"/home/zwy/dev/uvcat-cc-server/build/uvcat","bind":"127.0.0.1","current
  [PASS] S7 黑名单命中本机 → /api/health 403 ip_blacklisted  {"ok":false,"code":"ip_blacklisted","error":"来源 IP 已被禁止访问"}
  [PASS] S7 黑名单命中 → 其他 API 403（X-Forwarded-For 无法绕过）  {"ok":false,"code":"ip_blacklisted","error":"来源 IP 已被禁止访问"}
  [PASS] S7 黑名单命中 → 首页同样 403  {"ok":false,"code":"ip_blacklisted","error":"来源 IP 已被禁止访问"}

==================================================================
PASS 55  FAIL 0
```

### scripts/verify_local_login.py
```text

[P1] 公开接口与登录门槛
  [PASS] P1 /api/health 匿名可访问  HTTP 200 {"ok":true,"service":"uvcat"}
  [PASS] P1 /api/auth/me 匿名返回登录配置  {"auth_enabled":true,"authenticated":false,"is_local_request":true,"local_login_enabled":true,"ok":true}
  [PASS] P1 /api/auth/me 默认 local_login_enabled=true  {"auth_enabled":true,"authenticated":false,"is_local_request":true,"local_login_enabled":true,"ok":true}
  [PASS] P1 /api/security/status 匿名可读配置且未认证  {"active_template":"","auth_enabled":true,"authenticated":false,"guard":{"block_delete_without_where":true,"block_drop_database":true,"block_system_settings":true,"block_truncate":true,"block_update_without_where":true,"enabled":false},"gua
  [PASS] P1 未登录访问 /api/query → 401  {"ok":false,"code":"unauthorized","error":"需要认证令牌（Authorization: Bearer <token>）"}
  [PASS] P1 无效 token 访问 → 401  {"ok":false,"code":"unauthorized","error":"无效的令牌 / API Key"}
  [PASS] P1 未登录访问 /api/security/users → 401  {"ok":false,"code":"unauthorized","error":"需要认证令牌（Authorization: Bearer <token>）"}

[P2] 本地 local 直接登录（回环 + 开关）
  [PASS] P2 本机回环 local-login 成功（忽略 X-Forwarded-For）  {"auth_enabled":true,"local_login_enabled":true,"ok":true,"token":"58a363317f5cedefa0cb3390cbfa7d063d4c3276585bb4e77bcd7cb86cd7ccc1","user":{"permissions":["data:real","data:edit","ddl:create","ddl:alter","ddl:drop","ddl:maintenance","mask:manage","security:ma
  [PASS] P2 local token 认证为 local/admin  {"active_template":"","auth_enabled":true,"authenticated":true,"guard":{"block_delete_without_where":true,"block_drop_database":true,"block_system_settings":true,"block_truncate":true,"block_update_without_where":true,"enabled":false},"guar
  [PASS] P2 GET /api/security/config 返回 local_login_enabled  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,"guard_block_truncate":true,"guard_block_update_without_wher
  [PASS] P2 local-login 写入审计 login（local）  {"count":1,"entries":[{"action":"login","actor":"local","actor_type":"local","code":"","connection_id":"","detail":"local","elapsed_ms":0,"error":"","id":1,"ok":true,"schema":"","sql":"","ts":"2026-12-19T18:37:02.036Z"}],"has_more":false,"n
  [PASS] P2 POST /api/security/config 接受 auth_enabled=false  {"auth_enabled":false,"config":{"active_template":"","auth_enabled":false,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":tru
  [PASS] P2 auth_enabled=false 时未登录仍 401  {"ok":false,"code":"unauthorized","error":"需要认证令牌（Authorization: Bearer <token>）"}
  [PASS] P2 恢复 auth_enabled=true  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,

[P3] 初始用户与关闭本地登录的防锁死
  [PASS] P3 独立临时实例初始无用户  count=0
  [PASS] P3 内置账号 local 不可创建/覆盖 → 400  {"ok":false,"error":"local 是内置账号，不可创建或修改"}
  [PASS] P3 内置账号 local 不可删除 → 400  {"ok":false,"code":"builtin_account","error":"local 是内置账号，不可删除"}
  [PASS] P3 无启用管理用户时关闭 local 登录 → 400 且提示明确  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P3 拒绝后配置仍为 local_login_enabled=true  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,"guard_block_truncat

[P4] local 登录开启时允许删除最后一个用户/管理员
  [PASS] P4 创建 admin 用户  {"created":true,"ok":true,"token":"0dcc5f884f08e9f8133a18f45b904c7266657b9e20b8a5e3b8b55b84435a20d4","user":{"created_at_ms":1797705422038,"custom_permissions":false,"enabled":true,"has_password":true
  [PASS] P4 local 登录开启时允许删除最后一个管理员  {"ok":true,"removed":true,"username":"uv_ll_admin_666685"}
  [PASS] P4 重新创建 admin 用户  {"created":true,"ok":true,"token":"8bb32435fb7e06d70e93c499c0824804ba9536099aaefee641c68b091293cb06","user":{"created_at_ms":1797705422039,"custom_permissions":false,"enabled":true,"has_password":true

[P5] 关闭 local 登录后拒绝删除/禁用/降权最后一个管理用户
  [PASS] P5 local 登录关闭成功（已有启用管理员）  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,"guard_block_truncate":true,"guard_block
  [PASS] P5 local 登录关闭后 local-login → 403 local_login_disabled  {"code":"local_login_disabled","error":"本地 local 直接登录已关闭，请使用账号密码登录","ok":false}
  [PASS] P5 关闭后旧 local token 立即失效  {"active_template":"","auth_enabled":true,"authenticated":false,"guard":{"block_delete_without_where":true,"block_drop_database":true,"block_system_settings":true,"block_truncate":true,"block_update_w
  [PASS] P5 旧 local token 访问受保护写接口 → 401  {"ok":false,"code":"unauthorized","error":"无效的令牌 / API Key"}
  [PASS] P5 禁用最后一个 admin → 400 防锁死  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P5 防锁死拒绝后用户仍启用  {"count":1,"ok":true,"users":[{"created_at_ms":1797705422039,"custom_permissions":false,"enabled":true,"has_password":true,"has_token":true,"permissions":["data:real","data:edit","ddl:create","ddl:alt
  [PASS] P5 降权最后一个 admin → 400 防锁死  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P5 防锁死拒绝后角色仍为 admin  {"count":1,"ok":true,"users":[{"created_at_ms":1797705422039,"custom_permissions":false,"enabled":true,"has_password":true,"has_token":true,"permissions":["data:real","data:edit","ddl:create","ddl:alt
  [PASS] P5 删除最后一个 admin → 400 防锁死  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P5 防锁死拒绝后用户仍存在  ['uv_ll_admin_666685']

[P6] security:manage 自定义权限用户的防锁死
  [PASS] P6 创建带 security:manage 的 real 用户  {"created":true,"ok":true,"token":"e0be5633bd2ae1f22d0e634ac592c6e912b218c7b94acd3ffdba555520231ce4","user":{"created_at_ms":1797705422040,"custom_permissions":true,"enabled":true,"has_password":true,"permissions":["data
  [PASS] P6 另有 security:manage 用户时允许删除 admin  {"ok":true,"removed":true,"username":"uv_ll_admin_666685"}
  [PASS] P6 移除最后一个管理用户的 security:manage → 400  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P6 拒绝后仍保留 security:manage  {"count":1,"ok":true,"users":[{"created_at_ms":1797705422040,"custom_permissions":true,"enabled":true,"has_password":true,"has_token":true,"permissions":["data:real","security:manage"],"role":"real","
  [PASS] P6 删除最后一个管理用户 → 400  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}

[P7] 角色权限去掉 security:manage 的防锁死
  [PASS] P7 创建带 security:manage 的自定义角色  {"created":true,"ok":true,"role":{"builtin":false,"description":"probe","name":"uv_ll_role_666685","permissions":["data:real","security:manage"],"role":"uv_ll_role_666685"}}
  [PASS] P7 创建使用自定义角色的用户  {"created":true,"ok":true,"token":"8c534aa4a8f1fe59faf6a596704fc18637fcd32eb672171574cecf9e6990518f","user":{"created_at_ms":1797705422042,"custom_permissions":false,"enabled":true,"has_password":true
  [PASS] P7 删除前一个管理用户（角色用户仍在）  {"ok":true,"removed":true,"username":"uv_ll_mgr_666685"}
  [PASS] P7 角色权限去掉 security:manage → 400 防锁死  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P7 拒绝后角色仍保留 security:manage  {"all_permissions":["data:real","data:edit","ddl:create","ddl:alter","ddl:drop","ddl:maintenance","mask:manage","security:manage","approval:request","terminal.execute"],"ok":true,"roles":[{"builtin":t
  [PASS] P7 角色用户切换为 real（失去管理权限）→ 400  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P7 禁用最后一个管理用户 → 400  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P7 删除最后一个管理用户 → 400  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}

[P8] 重新开启 local 登录后恢复允许
  [PASS] P8 重新开启 local 登录成功  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,"guard_block_truncate":true,"guard_block
  [PASS] P8 local 登录恢复可用  {"auth_enabled":true,"local_login_enabled":true,"ok":true,"token":"537216ef40c66cb7b2751aaadcf3e25673b9909639476d6ecf4c8c9697cab120","user":{"permissions":["data:real","data:edit",
  [PASS] P8 local 登录开启时允许删除最后一个管理用户  {"ok":true,"removed":true,"username":"uv_ll_roleuser_666685"}
  [PASS] P8 删除探针角色  {"name":"uv_ll_role_666685","ok":true,"removed":true}

[P9] 清理后再次确认无管理员时禁止关闭 local 登录
  [PASS] P9 用户已全部清理  []
  [PASS] P9 无管理用户时关闭 local 登录被拒且配置不变  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P9 local_login_enabled 仍为 true  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,

==================================================================
PASS 52  FAIL 0
```

### scripts/verify_admin.py
```text
======================================================================
管理类路由验收（用户 / 事件 / 权限 / 传输 / 取消 / 健康检查）
======================================================================

[health] GET /api/health
  [PASS] health.ok  HTTP 200 {"ok":true,"service":"uvcat"}
  [PASS] health.service  service='uvcat'
  [PASS] admin.mysql 连接（root）

[meta/users] GET /api/meta/users
  [PASS] users.ok  HTTP 200 {"ok":true,"users":[{"user":"dev","name":"dev","host":"%","plugin":"caching_sha2_password","privileges":""},{"user":"mysql.infoschema","name":"mysql.infoschema","host":"localhost","plugin":"caching_sh
  [PASS] users.至少 1 个用户  12 个
  [PASS] users.项含 user/host  {"user": "dev", "name": "dev", "host": "%", "plugin": "caching_sha2_password", "privileges": ""}
  [PASS] users.不含口令字段  泄露字段=[]
  [PASS] users.响应原文不含口令值

[meta/user_details] GET /api/meta/user_details
  [PASS] details.ok  HTTP 200 {"ok":true,"users":[{"name":"dev","host":"%","attributes":"plugin=caching_sha2_password","created":""},{"name":"mysql.infoschema","host":"localhost","attributes":"plugin=caching_sha2_password LOCKED",
  [PASS] details.含 users 里的第一个用户  查找 name='dev'
  [PASS] details.字段齐全（name/host/attributes/created）  {"name": "dev", "host": "%", "attributes": "plugin=caching_sha2_password", "created": ""}
  [PASS] details.attributes 非空  plugin=caching_sha2_password
  [PASS] details.响应原文不含口令值

[meta/server_privileges] GET /api/meta/server_privileges
  [PASS] server_privs.ok  HTTP 200 {"ok":true,"privileges":[{"grantee":"'dev'","host":"%","privilege":"ALLOW_NONEXISTENT_DEFINER","object":"*.*"},{"grantee":"'dev'","host":"%","privilege":"ALTER","object":"*.*"},{"grantee":"'dev'","hos
  [PASS] server_privs.返回数组  type=list {"ok":true,"privileges":[{"grantee":"'dev'","host":"%","privilege":"ALLOW_NONEXISTENT_DEFINER","object":"*.*"},{"grantee":"'dev'","host":"%","privilege":"ALTER","object":"*.*"},{"grantee":"'dev'","hos
  [PASS] server_privs.项含 grantee/privilege/object  {"grantee": "'dev'", "host": "%", "privilege": "ALLOW_NONEXISTENT_DEFINER", "object": "*.*"}

[user/alter] POST /api/user/alter（建 → 改口令 → 真连 → 删 → 连失败）
  [PASS] alter.建临时用户  {"ok":true,"sql":"CREATE USER 'uv_test_user'@'%' IDENTIFIED BY '***'"}
  [PASS] alter.初始口令可连接  uv_test_user
  [PASS] alter.改口令 ok  {"ok":true,"sql":"ALTER USER 'uv_test_user'@'%' IDENTIFIED BY '***'"}
  [PASS] alter.改口令 SQL 为 ALTER USER  ALTER USER 'uv_test_user'@'%' IDENTIFIED BY '***'
  [PASS] alter.旧口令已失效
  [PASS] alter.新口令可建立新会话  uv_test_user
  [PASS] alter.新会话可查询  {"ok":true,"truncated":false,"elapsed_ms":0,"affected_rows":1,"columns":[{"name":"1","type":"integer","type_name":"bigint"}],"rows":[["1"]]}
  [PASS] alter.删用户 ok  {"ok":true,"sql":"DROP USER 'uv_test_user'@'%'"}
  [PASS] alter.删用户 SQL 为 DROP USER  DROP USER 'uv_test_user'@'%'
  [PASS] alter.删除后连接失败
  [PASS] alter.attributes 分支 ok  {"ok":true,"sql":"ALTER USER 'uv_test_user'@'%' PASSWORD EXPIRE INTERVAL 90 DAY"}
  [PASS] alter.attributes SQL 为 ALTER USER  ALTER USER 'uv_test_user'@'%' PASSWORD EXPIRE INTERVAL 90 DAY

[meta/events] GET /api/meta/events
  [PASS] events.建一次性 EVENT  {"ok":true,"sql":"CREATE EVENT `uvcat_test`.`uv_admin_event` ON SCHEDULE EVERY 1 DAY ENABLE DO SELECT 1"}
  [PASS] events.建 EVENT 的 SQL 正确  CREATE EVENT `uvcat_test`.`uv_admin_event` ON SCHEDULE EVERY 1 DAY ENABLE DO SELECT 1
  [PASS] events.列表能看到  events=['uv_admin_event'] {"ok":true,"events":[{"name":"uv_admin_event","status":"ENABLED","ddl":"CREATE DEFINER=`root`@`%` EVENT `uv_admin_event` ON SCHEDULE EVERY 1 DAY STARTS '2026-12-19 18:37:03' ON COMPLETION NOT PRESERVE
  [PASS] events.项含 status/ddl  {"name": "uv_admin_event", "status": "ENABLED", "ddl": "CREATE DEFINER=`root`@`%` EVENT `uv_admin_event` ON SCHEDULE EVERY 1 DAY STARTS '2026-12-19 18:37:03' ON COMPLETION NOT PRESERVE ENABLE DO SELEC
  [PASS] events.删除 EVENT  {"ok":true,"truncated":false,"elapsed_ms":23,"affected_rows":0,"columns":[],"rows":[]}
  [PASS] events.列表里消失  events=[]

[transfer] POST /api/transfer（dry_run 不落库 / apply 行数一致）
  [PASS] transfer.建库 uv_admin_src  {"ok":true,"truncated":false,"elapsed_ms":17,"affected_rows":1,"columns":[],"rows":[]}
  [PASS] transfer.建库 uv_admin_dst  {"ok":true,"truncated":false,"elapsed_ms":28,"affected_rows":1,"columns":[],"rows":[]}
  [PASS] transfer.建源表  {"ok":true,"truncated":false,"elapsed_ms":125,"affected_rows":0,"columns":[],"rows":[]}
  [PASS] transfer.源表 3 行  {"ok":true,"truncated":false,"elapsed_ms":23,"affected_rows":3,"columns":[],"rows":[]}
  [PASS] transfer.两条连接
  [PASS] transfer.dry_run ok  {"ok":true,"applied":false,"structure_changes":1,"data_inserts":3,"data_updates":0,"structure_script":"-- 表 uv_admin_t 在目标库不存在\nCREATE TABLE `uv_admin_dst`.`uv_admin_t` (\n  `id` int NOT NULL,\n  `v` varchar(32) DEFAULT NULL,\n  PRIMARY KEY (`id`)\n) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf
  [PASS] transfer.dry_run 生成结构脚本  -- 表 uv_admin_t 在目标库不存在
CREATE TABLE `uv_admin_dst`.`uv_admin_t` (
  `id` int NOT NULL,
  `v` varchar(32) DEFAULT NULL,
  PRIMARY KEY (`id`)
) ENGINE=
  [PASS] transfer.dry_run 生成 3 条 INSERT  data_inserts=3
  [PASS] transfer.dry_run 不落库（目标表不存在）  count=0
  [PASS] transfer.apply ok  {"ok":true,"applied":true,"structure_changes":1,"data_inserts":3,"data_updates":0,"structure_script":"-- 表 uv_admin_t 在目标库不存在\nCREATE TABLE `uv_admin_dst`.`uv_admin_t` (\n  `id` int NOT NULL,\n  `v` varchar(32) DEFAULT NULL,\n  PRIMARY KEY (`id`)\n) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8
  [PASS] transfer.apply 目标库行数与源一致  src=3 dst=3
  [PASS] transfer.apply 数据内容一致  v=a,b,c

[cancel] POST /api/cancel（MySQL）
  [PASS] cancel.mysql 连接
  [PASS] cancel.mysql 取消请求 ok  {"ok":true,"session_id":118,"sql":"KILL QUERY 118"}
  [PASS] cancel.mysql 返回 KILL QUERY  KILL QUERY 118
  [PASS] cancel.mysql 原请求已结束  elapsed=0.202559232711792
  [PASS] cancel.mysql 原请求返回错误（被取消）  {"ok":false,"error":"MySQL 取结果失败：Query execution was interrupted","truncated":false,"elapsed_ms":201,"affected_rows":0,"columns":[],"rows":[]}
  [PASS] cancel.mysql 错误文本说明被中断  MySQL 取结果失败：Query execution was interrupted
  [PASS] cancel.mysql 取消及时（<5s，非跑满 30s）  elapsed=0.20s
  [PASS] cancel.mysql 取消后连接仍可用  {"ok":true,"truncated":false,"elapsed_ms":0,"affected_rows":1,"columns":[{"name":"1","type":"integer","type_name":"bigint"}],"rows":[["1"]]}

[cancel] POST /api/cancel（PostgreSQL）
  [PASS] cancel.pg 取消请求 ok  {"ok":true,"session_id":81,"sql":"SELECT pg_cancel_backend(81)"}
  [PASS] cancel.pg 返回 pg_cancel_backend  SELECT pg_cancel_backend(81)
  [PASS] cancel.pg 原请求已结束
  [PASS] cancel.pg 原请求返回错误（被取消）  {"ok":false,"error":"PostgreSQL 执行失败：ERROR:  canceling statement due to user request\n","truncated":false,"elapsed_ms":269,"affected_rows":0,"columns":[],"rows":[]}
  [PASS] cancel.pg 错误文本说明被取消  PostgreSQL 执行失败：ERROR:  canceling statement due to user request

  [PASS] cancel.pg 取消后连接仍可用  {"ok":true,"truncated":false,"elapsed_ms":0,"affected_rows":1,"columns":[{"name":"?column?","type":"integer","type_name":"int4"}],"rows":[["1"]]}

[cancel] 能力位（非 MySQL/PG 后端）
  [PASS] cancel.sqlite 如实拒绝（无取消能力）  {"ok":false,"error":"backend does not expose a session id"}
  [SKIP] cancel.redis 能力位  后端容器/库不可用
  [SKIP] cancel.mongodb 能力位  后端容器/库不可用
  [SKIP] cancel.非 MySQL/PG 取消  这些后端不暴露 server session id，按能力位 SKIP（未计入 PASS）

======================================================================
PASS 61  FAIL 0  SKIP 3

跳过项:
  - cancel.redis 能力位
  - cancel.mongodb 能力位
  - cancel.非 MySQL/PG 取消
======================================================================
```

### scripts/verify_ai_governance.py
```text
==================================================================
MCP / API Key / 危险拦截 / 审批 / 审计回放 / Skills 验收
==================================================================

[A0] 准备库表 / 模板
  [PASS] A0 连接 MySQL(root)  {'ok': True, 'connection_id': 'c1', 'auto_reconnect': False}
  [PASS] A0 创建独立库  {'ok': True, 'truncated': False, 'elapsed_ms': 359, 'affected_rows': 1, 'columns': [], 'rows': []}
  [PASS] A0 连接测试库  {'ok': True, 'connection_id': 'c2', 'auto_reconnect': False}
  [PASS] A0 建表插数据
  [PASS] A0 扫描保存并激活模板  b'{"active_template":"uv_ai_tmpl","columns_matched":4,"name":"uv_ai_tmpl","ok":true,"saved":true,"tables_matched":1,"tables_scanned":1,"template":{"connection_id"'

[A1] API Key 管理
  [PASS] A1 创建 ai-real API Key  b'{"api_key":{"allowed_connections":["c2"],"allowed_schemas":[],"created_at_ms":1797705426982,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_8b34c817","name":"ai-real","permissions":["data:real"]},"'
  [PASS] A1 创建 ai-masked API Key  b'{"api_key":{"allowed_connections":["c2"],"allowed_schemas":[],"created_at_ms":1797705426983,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_2e6037e5","name":'
  [PASS] A1 创建 ai-appr API Key（含 approval:request）  b'{"api_key":{"allowed_connections":["c2"],"allowed_schemas":[],"created_at_ms":1797705426984,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_51e186e2","name":'
  [PASS] A1 创建 ai-admin API Key  b'{"api_key":{"allowed_connections":["c2"],"allowed_schemas":[],"created_at_ms":1797705426986,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_2cff76b5","name":'
  [PASS] A1 创建连接受限 Key  b'{"api_key":{"allowed_connections":["no-such-conn"],"allowed_schemas":[],"created_at_ms":1797705426987,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_c1e04e0'
  [PASS] A1 创建 Schema 受限 Key  b'{"api_key":{"allowed_connections":["c2"],"allowed_schemas":["other_db"],"created_at_ms":1797705426989,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_7ea5062'
  [PASS] A1 创建已过期 Key  b'{"api_key":{"allowed_connections":["c2"],"allowed_schemas":[],"created_at_ms":1797705426991,"enabled":true,"expires_at_ms":1,"key_prefix":"uvk_553096dc","name":'
  [PASS] A1 API Key 不可授予 security:manage → 400  b'{"ok":false,"error":"API Key \xe4\xb8\x8d\xe5\x85\x81\xe8\xae\xb8\xe6\x8b\xa5\xe6\x9c\x89 security:manage \xe6\x9d\x83\xe9\x99\x90"}'
  [PASS] A1 Key 列表不返回明文密钥  [{'allowed_connections': ['c2'], 'allowed_schemas': [], 'created_at_ms': 1797705426982, 'enabled': True, 'expires_at_ms': 0, 'key_prefix': 'uvk_8b34c817', 'name': 'ai-real', 'permissions': ['data:real
  [PASS] A1 api_keys.json 权限 0600
  [PASS] A1 轮换 ai-real key  b'{"api_key":{"allowed_connections":["c2"],"allowed_schemas":[],"created_at_ms":1797705426982,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_8fc04523","name":'
  [PASS] A1 轮换后旧 Key → 401  b'{"ok":false,"code":"unauthorized","error":"\xe6\x97\xa0\xe6\x95\x88\xe7\x9a\x84\xe4\xbb\xa4\xe7\x89\x8c / API Key"}'
  [PASS] A1 新 Key 可访问允许的连接  b'{"ok":true,"truncated":false,"elapsed_ms":0,"affected_rows":1,"columns":[{"name":"user_name","type":"text","type_name":"varchar"},{"name":"phone","type":"text","type_name":"varchar"}],"rows":[["\xe5\xbc\xa0\xe4\xb8\x89'
  [PASS] A1 无 data:real 的 Key 查询自动脱敏  [['叶勇', '13920197573']]
  [PASS] A1 越权连接 Key → 403 api_key_forbidden  b'{"ok":false,"code":"api_key_forbidden","error":"API Key \xe6\x97\xa0\xe6\x9d\x83\xe8\xae\xbf\xe9\x97\xae\xe8\xaf\xa5\xe8\xbf\x9e\xe6\x8e\xa5"}'
  [PASS] A1 越权 Schema Key → 403 api_key_forbidden  b'{"ok":false,"code":"api_key_forbidden","error":"API Key \xe6\x97\xa0\xe6\x9d\x83\xe8\xae\xbf\xe9\x97\xae\xe8\xaf\xa5 Schema"}'
  [PASS] A1 过期 Key → 401  b'{"ok":false,"code":"unauthorized","error":"\xe6\x97\xa0\xe6\x95\x88\xe7\x9a\x84\xe4\xbb\xa4\xe7\x89\x8c / API Key"}'
  [PASS] A1 伪造 Key → 401  b'{"ok":false,"code":"unauthorized","error":"\xe6\x97\xa0\xe6\x95\x88\xe7\x9a\x84\xe4\xbb\xa4\xe7\x89\x8c / API Key"}'

[A2] Skills 官方技能下载/安装/配置
  [PASS] A2 skills 列表含官方 uvcat-db-query  b'{"count":2,"ok":true,"skills":[{"description":"\xe6\x8c\x87\xe5\xaf\xbc AI \xe9\x80\x9a\xe8\xbf\x87 uvcat MCP \xe5\xb7\xa5\xe5\x85\xb7\xe5\xae\x89\xe5\x85\xa8\xe5\x9c\xb0\xe6\xb5\x8f\xe8\xa7\x88\xe5\x85\x83\xe6\x95\xb0\xe6\x8d\xae\xe3\x80\x81\xe6\x89\xa7\xe8\xa1\x8c\xe5\x8f\xaa\xe8\xaf\xbb\xe6\x9f\xa5\xe8\xaf\xa2\xe3\x80\x81\xe7\x94\xb3\xe8\xaf\xb7\xe5\xae\xa1\xe6\x89\xb9\xe6\x89\xa7\xe8\xa1\x8c\xe5\x86\x99\xe6\x93\x8d\xe4\xbd\x9c\xe3\x80\x82","enabled":true,"installed":false,"name":"uvcat-db-query","pa'
  [PASS] A2 下载官方技能 SKILL.md  # UVcat 数据库查询技能

## 可用 MCP 工具
- `uvcat_list_connections`：列出当前已连接且 API Key 有权访问的连接。
- `uvcat_list_schemas` / `uvcat_list_
  [PASS] A2 安装官方技能到本地  b'{"ok":true,"skill":{"description":"\xe6\x8c\x87\xe5\xaf\xbc AI \xe9\x80\x9a\xe8\xbf\x87 uvcat MCP \xe5\xb7\xa5\xe5\x85\xb7\xe5\xae\x89\xe5\x85\xa8\xe5\x9c\xb0\xe6\xb5\x8f\xe8\xa7\x88\xe5\x85\x83\xe6\x95\xb0\xe6\x8d\xae\xe3\x80\x81\xe6\x89\xa7\xe8\xa1\x8c\xe5\x8f\xaa\xe8\xaf\xbb\xe6\x9f\xa5\xe8\xaf\xa2\xe3\x80\x81\xe7\x94\xb3\xe8\xaf\xb7\xe5\xae\xa1\xe6\x89\xb9\xe6\x89\xa7\xe8\xa1\x8c\xe5\x86\x99\xe6\x93\x8d\xe4\xbd\x9c\xe3\x80\x82","enabled":tr'
  [PASS] A2 技能文件落盘 SKILL.md  /tmp/uvreg-Bb4WaJ/skills/uvcat-db-query/SKILL.md
  [PASS] A2 读取技能内容
  [PASS] A2 禁用技能  b'{"ok":true,"skill":{"description":"\xe6\x8c\x87\xe5\xaf\xbc AI \xe9\x80\x9a\xe8\xbf\x87 uvcat MCP \xe5\xb7\xa5\xe5\x85\xb7\xe5\xae\x89\xe5\x85\xa8\xe5\x9c\xb0\xe6\xb5\x8f\xe8\xa7\x88\xe5\x85\x83\xe6\x95\xb0\xe6\x8d\xae\xe3\x80\x81\xe6\x89\xa7\xe8\xa1\x8c\xe5\x8f\xaa\xe8\xaf\xbb\xe6\x9f\xa5\xe8\xaf\xa2\xe3\x80\x81\xe7\x94\xb3\xe8\xaf\xb7\xe5\xae\xa1\xe6\x89\xb9\xe6\x89\xa7\xe8\xa1\x8c\xe5\x86\x99\xe6\x93\x8d\xe4\xbd\x9c\xe3\x80\x82","enabled":fa'
  [PASS] A2 上传自定义技能  b'{"ok":true,"skill":{"description":"\xe6\xb5\x8b\xe8\xaf\x95\xe8\x87\xaa\xe5\xae\x9a\xe4\xb9\x89","enabled":true,"installed":true,"name":"my-skill","path":"/tmp/uvreg-Bb4WaJ/skills/my-skill/SKILL.md","source":"custom","title":'
  [PASS] A2 技能列表含自定义
  [PASS] A2 删除自定义技能

[A3] MCP JSON-RPC：握手 / 工具 / 资源
  [PASS] A3 无 API Key 访问 MCP → 401  b'{"error":{"code":-32001,"message":"\xe9\x9c\x80\xe8\xa6\x81\xe6\x9c\x89\xe6\x95\x88\xe7\x9a\x84 API Key\xef\xbc\x88Authorization: Bearer <key> \xe6\x88\x96 X-API-Key\xef\xbc\x89"},"id":1,"jsonrpc":"2.0"}'
  [PASS] A3 无效 API Key 访问 MCP → 401  b'{"error":{"code":-32001,"message":"\xe9\x9c\x80\xe8\xa6\x81\xe6\x9c\x89\xe6\x95\x88\xe7\x9a\x84 API Key\xef\xbc\x88Authorization: Bearer <key> \xe6\x88\x96 X-API-Key\xef\xbc\x89"},"id":1,"jsonrpc":"2.0"}'
  [PASS] A3 initialize 成功  b'{"id":1,"jsonrpc":"2.0","result":{"capabilities":{"prompts":{"listChanged":false},"resources":{"listChanged":false},"tools":{"listChanged":false}},"instructions":"UVcat local database service. Use uvcat_list_connections / uvcat_query to ins'
  [PASS] A3 notifications/initialized → 202  st=202
  [PASS] A3 tools/list 含完整工具集  ['uvcat_list_connections', 'uvcat_list_schemas', 'uvcat_list_tables', 'uvcat_describe_table', 'uvcat_query', 'uvcat_request_approval', 'uvcat_get_approval', 'uvcat_list_skills', 'uvcat_read_skill']
  [PASS] A3 ping  b'{"id":3,"jsonrpc":"2.0","result":{}}'
  [PASS] A3 未知方法 → JSON-RPC -32601  b'{"error":{"code":-32601,"message":"Method not found: no/such/method"},"id":4,"jsonrpc":"2.0"}'
  [PASS] A3 uvcat_list_connections  {'connections': [{'connection_id': 'c2', 'database': 'uv_ai_db', 'host': '127.0.0.1', 'kind': 'mysql', 'port': 3306, 'saved_name': ''}], 'ok': True}
  [PASS] A3 uvcat_list_tables  ['approval_t', 'guard_t', 'users']
  [PASS] A3 uvcat_describe_table（含注释/数据类别）  {'id': {'column_type': 'int', 'comment': '', 'data_class': 'number', 'data_type': 'int', 'key': 'PRI', 'name': 'id', 'nullable': 'NO'}, 'user_name': {'column_type': 'varchar(64)', 'comment': '用户姓名', 'data_class': 'string', 'data_type': 'var
  [PASS] A3 MCP uvcat_query 真实 Key 返回真实值  {'affected_rows': 1, 'columns': [{'name': 'user_name', 'type': 'text'}, {'name': 'phone', 'type': 'text'}, {'name': 'idcard', 'type': 'text'}], 'elapsed_ms': 0, 'masked': False, 'ok': True, 'rows': [[
  [PASS] A3 MCP uvcat_query 脱敏 Key 返回脱敏值  {'affected_rows': 1, 'columns': [{'name': 'user_name', 'type': 'text'}, {'name': 'phone', 'type': 'text'}, {'name': 'idcard', 'type': 'text'}], 'elapsed_ms': 0, 'masked': True, 'ok': True, 'rows': [['
  [PASS] A3 MCP 只读 Key 执行 UPDATE → tool error  {'code': 'read_only', 'error': '当前用户没有 data:edit 权限，只允许执行只读查询', 'ok': False}
  [PASS] A3 MCP 越权连接 Key → tool error  {'code': 'bad_request', 'error': 'API Key 无权访问该连接', 'ok': False}
  [PASS] A3 MCP uvcat_list_skills  {'ok': True, 'skills': [{'description': '指导 AI 通过 uvcat MCP 工具安全地浏览元数据、执行只读查询、申请审批执行写操作。', 'enabled': True, 'installed': True, 'name': 'uvcat-db-query', 'source': 'official', 'titl
  [PASS] A3 MCP resources/list 暴露已安装技能  ['skill://uvcat-db-query']
  [PASS] A3 MCP resources/read 读取技能  b'{"id":14,"jsonrpc":"2.0","result":{"contents":[{"mimeType":"text/markdown","text":"# UVcat \xe6\x95\xb0\xe6\x8d\xae\xe5\xba\x93\xe6\x9f\xa5\xe8\xaf\xa2\xe6\x8a\x80\xe8\x83\xbd\\n\\n## \xe5\x8f\xaf\xe7\x94\xa8 MCP \xe5\xb7\xa5\xe5\x85\xb7\\n- `uvcat_list_connections`\xef\xbc\x9a\xe5\x88\x97\xe5\x87\xba\xe5\xbd\x93\xe5\x89\x8d\xe5'
  [PASS] A3 MCP uvcat_read_skill  {'content': '# UVcat 数据库查询技能\n\n## 可用 MCP 工具\n- `uvcat_list_connections`：列出当前已连接且 API Key 有权访问的连接。\n- `uvcat_list_schemas` / `uvcat_list_tables` / `uvcat_descri

[A4] 危险命令拦截（可配置）
  [PASS] A4 初始 guard_enabled=false  b'{"active_template":"uv_ai_tmpl","auth_enabled":true,"authenticated":true,"guard":{"block_delete_without_where":true,"block_drop_database":true,"block_system_settings":true,"block_truncate":true,"block_update_without_wher'
  [PASS] A4 启用危险命令拦截  b'{"auth_enabled":true,"config":{"active_template":"uv_ai_tmpl","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,"guard_blo'
  [PASS] A4 DROP DATABASE 被拦截 → 403 dangerous_sql  b'{"ok":false,"code":"dangerous_sql","error":"\xe7\xa6\x81\xe6\xad\xa2\xe5\x88\xa0\xe9\x99\xa4\xe6\x95\xb0\xe6\x8d\xae\xe5\xba\x93/Schema\xef\xbc\x88DROP DATABASE/SCHEMA\xef\xbc\x89 [drop_database]"}'
  [PASS] A4 DELETE 无 WHERE 被拦截 → 403 dangerous_sql  b'{"ok":false,"code":"dangerous_sql","error":"DELETE \xe5\xbf\x85\xe9\xa1\xbb\xe5\xb8\xa6 WHERE \xe6\x9d\xa1\xe4\xbb\xb6 [delete_without_where]"}'
  [PASS] A4 UPDATE 无 WHERE 被拦截 → 403 dangerous_sql  b'{"ok":false,"code":"dangerous_sql","error":"UPDATE \xe5\xbf\x85\xe9\xa1\xbb\xe5\xb8\xa6 WHERE \xe6\x9d\xa1\xe4\xbb\xb6 [update_without_where]"}'
  [PASS] A4 TRUNCATE 被拦截 → 403 dangerous_sql  b'{"ok":false,"code":"dangerous_sql","error":"\xe7\xa6\x81\xe6\xad\xa2 TRUNCATE \xe6\xb8\x85\xe7\xa9\xba\xe8\xa1\xa8 [truncate]"}'
  [PASS] A4 SET GLOBAL 被拦截 → 403 dangerous_sql  b'{"ok":false,"code":"dangerous_sql","error":"\xe7\xa6\x81\xe6\xad\xa2\xe4\xbf\xae\xe6\x94\xb9\xe6\x95\xb0\xe6\x8d\xae\xe5\xba\x93\xe7\xb3\xbb\xe7\xbb\x9f\xe8\xae\xbe\xe7\xbd\xae/\xe5\x85\xa8\xe5\xb1\x80\xe5\x8f\x82\xe6\x95\xb0 [system_settings]"}'
  [PASS] A4 set_variable 被拦截 → 403 dangerous_sql  b'{"ok":false,"code":"dangerous_sql","error":"\xe7\xa6\x81\xe6\xad\xa2\xe4\xbf\xae\xe6\x94\xb9\xe6\x95\xb0\xe6\x8d\xae\xe5\xba\x93\xe7\xb3\xbb\xe7\xbb\x9f\xe8\xae\xbe\xe7\xbd\xae/\xe5\x85\xa8\xe5\xb1\x80\xe5\x8f\x82\xe6\x95\xb0 [system_settings]"}'
  [PASS] A4 object/op 删除数据库被拦截 → 403 dangerous_sql  b'{"ok":false,"code":"dangerous_sql","error":"\xe7\xa6\x81\xe6\xad\xa2\xe5\x88\xa0\xe9\x99\xa4\xe6\x95\xb0\xe6\x8d\xae\xe5\xba\x93\xef\xbc\x88DROP DATABASE\xef\xbc\x89 [drop_database]"}'
  [PASS] A4 带 WHERE 的 UPDATE 正常放行  {'ok': True, 'truncated': False, 'elapsed_ms': 15, 'affected_rows': 1, 'columns': [], 'rows': []}
  [PASS] A4 带 WHERE 的 DELETE 正常放行  {'ok': True, 'truncated': False, 'elapsed_ms': 19, 'affected_rows': 1, 'columns': [], 'rows': []}
  [PASS] A4 单项关闭 delete_without_where 配置  b'{"auth_enabled":true,"config":{"active_template":"uv_ai_tmpl","auth_enabled":true,"guard_block_delete_without_where":false,"guard_block_drop_database":true,"guard_block_system_sett'
  [PASS] A4 关闭后 DELETE 无 WHERE 放行  {'ok': True, 'truncated': False, 'elapsed_ms': 18, 'affected_rows': 1, 'columns': [], 'rows': []}
  [PASS] A4 总开关关闭后放行  {'ok': True, 'truncated': False, 'elapsed_ms': 0, 'affected_rows': 0, 'columns': [], 'rows': []}
  [PASS] A4 MCP 危险 SQL 被拦截  {'code': 'dangerous_sql', 'error': 'DELETE 必须带 WHERE 条件', 'ok': False}

[A5] 审批申请 / 审核 / 执行
  [PASS] A5 无 approval:request 权限的 Key 申请审批 → tool error  {'code': 'forbidden', 'error': '需要 approval:request 权限', 'ok': False}
  [PASS] A5 无 approval:request 权限的 Key 调用审批接口 → 403 forbidden  b'{"ok":false,"code":"forbidden","error":"\xe9\x9c\x80\xe8\xa6\x81 approval:request \xe6\x9d\x83\xe9\x99\x90"}'
  [PASS] A5 MCP 提交审批申请成功  {'guard_rule': '', 'id': 1, 'ok': True, 'requester': 'apikey:ai-appr', 'risk': 'low', 'status': 'pending'}
  [PASS] A5 危险 SQL 申请记录 risk=high  {'guard_rule': 'delete_without_where', 'id': 2, 'ok': True, 'requester': 'apikey:ai-appr', 'risk': 'high', 'status': 'pending'}
  [PASS] A5 审批列表包含 pending 申请  b'{"approvals":[{"api_key_name":"ai-appr","approver":"","connection_id":"c2","created_at_ms":1797705427104,"decided_at_ms":0,"error":"","executed_at_ms":0,"guard_rule":"delete_withou'
  [PASS] A5 非管理员不能审批 → 403 forbidden  b'{"ok":false,"code":"forbidden","error":"API Key \xe4\xb8\x8d\xe5\x85\x81\xe8\xae\xb8\xe8\xae\xbf\xe9\x97\xae\xe5\xae\xa1\xe6\x89\xb9\xe7\xae\xa1\xe7\x90\x86\xe6\x8e\xa5\xe5\x8f\xa3"}'
  [PASS] A5 管理员 approve（不立即执行）  b'{"approval":{"api_key_name":"ai-appr","approver":"local","connection_id":"c2","created_at_ms":1797705427102,"decided_at_ms":1797705427108,"error":"","executed_at_ms":0,"guard_rule":"","id":1,"note":"\xe5\x90\x8c\xe6\x84\x8f","reason":"AI '
  [PASS] A5 approve 未执行 SQL（备注未变）
  [PASS] A5 执行已批准的 SQL  b'{"approval":{"api_key_name":"ai-appr","approver":"local","connection_id":"c2","created_at_ms":1797705427102,"decided_at_ms":1797705427108,"error":"","executed_at_ms":1797705427138,"guard_rule":"","id":1,"note":"\xe5\x90\x8c\xe6\x84\x8f","'
  [PASS] A5 执行结果生效
  [PASS] A5 已执行申请不可重复执行 → bad_state  b'{"code":"bad_state","error":"\xe5\x8f\xaa\xe6\x9c\x89 approved \xe7\x8a\xb6\xe6\x80\x81\xe5\x8f\xaf\xe4\xbb\xa5\xe6\x89\xa7\xe8\xa1\x8c\xef\xbc\x8c\xe5\xbd\x93\xe5\x89\x8d: executed","ok":false}'
  [PASS] A5 危险 SQL approve+execute 成功  b'{"approval":{"api_key_name":"ai-appr","approver":"local","connection_id":"c2","created_at_ms":1797705427104,"decided_at_ms":1797705427140,"error":"","executed_at_ms":1797705427157,"guard_rule":"delete_without_where","id"'
  [PASS] A5 危险 SQL 执行结果生效
  [PASS] A5 驳回申请  b'{"approval":{"api_key_name":"ai-appr","approver":"local","connection_id":"c2","created_at_ms":1797705427159,"decided_at_ms":1797705427160,"error":"","executed_at_ms":0,"guard_rule"'
  [PASS] A5 rejected 申请不可执行 → bad_state  b'{"code":"bad_state","error":"\xe5\x8f\xaa\xe6\x9c\x89 approved \xe7\x8a\xb6\xe6\x80\x81\xe5\x8f\xaf\xe4\xbb\xa5\xe6\x89\xa7\xe8\xa1\x8c\xef\xbc\x8c\xe5\xbd\x93\xe5\x89\x8d: rejected","ok":false}'
  [PASS] A5 rejected 未改库
  [PASS] A5 MCP 查询审批状态  {'approver': 'local', 'error': '', 'guard_rule': '', 'id': 1, 'note': '同意', 'ok': True, 'result_summary': 'affected_rows=1 rows=0', 'risk': 'low', 'sql': "UPDAT

[A6] 审计与历史回放
  [PASS] A6 审计列表 ok 且包含核心动作  ['api_key_denied', 'approval_approve', 'approval_execute', 'approval_reject', 'approval_request', 'guard_blocked', 'login', 'mcp_query', 'query']
  [PASS] A6 audit.jsonl 权限 0600
  [PASS] A6 action 过滤 guard_blocked  8
  [PASS] A6 ok=false 过滤
  [PASS] A6 limit 截断与 next_before_id  {'count': 2, 'entries': [{'action': 'query', 'actor': 'local', 'actor_type': 'local', 'code': '', 'connection_id': 'c2', 'detail': '', 'elapsed_ms': 0, 'error': '', 'id': 41, 'ok':
  [PASS] A6 /api/audit/replay 历史回放成功  b'{"ok":true,"replayed_id":41,"executed":true,"sql":"SELECT note FROM users WHERE id=1","masked":false,"result":{"ok":true,"truncated":false,"elapsed_ms":0,"affected_rows":1,"columns":[{"name":"note","type":"text","type_na'
  [PASS] A6 replay execute=false 只返回 SQL  b'{"executed":false,"ok":true,"replayed_id":41,"sql":"SELECT note FROM users WHERE id=1"}'
  [PASS] A6 replay 不存在记录 → 404  b'{"ok":false,"error":"\xe5\xae\xa1\xe8\xae\xa1\xe8\xae\xb0\xe5\xbd\x95\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8"}'
  [PASS] A6 无权限 Key 不可回放 → 403  b'{"ok":false,"code":"forbidden","error":"API Key \xe4\xb8\x8d\xe5\x85\x81\xe8\xae\xb8\xe8\xae\xbf\xe9\x97\xae\xe8\xaf\xa5\xe7\xae\xa1\xe7\x90\x86\xe6\x8e\xa5\xe5\x8f\xa3"}'

[A7] 认证开启后 API Key / MCP 与管理隔离
  [PASS] A7 启用认证  b'{"auth_enabled":true,"config":{"active_template":"uv_ai_tmpl","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_'
  [PASS] A7 无令牌访问 API → 401  b'{"ok":false,"code":"unauthorized","error":"\xe9\x9c\x80\xe8\xa6\x81\xe8\xae\xa4\xe8\xaf\x81\xe4\xbb\xa4\xe7\x89\x8c\xef\xbc\x88Authorization: Bearer <token>\xef\xbc\x89"}'
  [PASS] A7 认证开启后 API Key 仍可调 MCP  {'affected_rows': 1, 'columns': [{'name': 'phone', 'type': 'text'}], 'elapsed_ms': 0, 'masked': False, 'ok': True, 'rows': [['13396639333']]}
  [PASS] A7 API Key 不可管理 API Key → 403 forbidden  b'{"ok":false,"code":"forbidden","error":"API Key \xe4\xb8\x8d\xe5\x85\x81\xe8\xae\xb8\xe8\xae\xbf\xe9\x97\xae\xe8\xaf\xa5\xe7\xae\xa1\xe7\x90\x86\xe6\x8e\xa5\xe5\x8f\xa3"}'
  [PASS] A7 管理员密码登录  b'{"auth_enabled":true,"ok":true,"token":"d4da4feb1de3ac101ce75a5c6fbcbfb30f493943d1d2e18db92d1949ef3da2f0","user":{"custom_permissions":false,"permissions":["dat'
  [PASS] A7 管理员令牌可管理 API Key  b'{"count":7,"keys":[{"allowed_connections":["c2"],"allowed_schemas":[],"created_at_ms":1797705426982,"enabled":true,"expires_at_ms":0,"key_pr'
  [PASS] A7 关闭认证恢复  b'{"auth_enabled":false,"config":{"active_template":"uv_ai_tmpl","auth_enabled":false,"guard_block_delete_without_where":true,"guard_block_dro'

PASS 98  FAIL 0
```

### scripts/verify_terminal.py
```text

[T1] 真实执行 echo / pwd
  [PASS] T1 HTTP 200 ok=true exit_code=0  {"cwd":"/home/zwy/dev/uvcat-cc-server","duration_ms":25,"exit_code":0,"ok":true,"stderr":"","stdout":"hello-terminal\n/home/zwy/dev/uvcat-cc-server\n"}
  [PASS] T1 stdout 含 hello-terminal 与 pwd 输出  'hello-terminal\n/home/zwy/dev/uvcat-cc-server\n'
  [PASS] T1 stderr 为空且 duration_ms/cwd 字段有效  {'cwd': '/home/zwy/dev/uvcat-cc-server', 'duration_ms': 25, 'exit_code': 0, 'ok': True, 'stderr': '', 'stdout': 'hello-terminal\n/home/zwy/dev/uvcat-cc-server\n'}

[T2] stdout / stderr 分离与非零退出码
  [PASS] T2 非零退出码 7 原样返回 ok=false  {"cwd":"/home/zwy/dev/uvcat-cc-server","duration_ms":23,"exit_code":7,"ok":false,"stderr":"err-line\n","stdout":"out-line\n"}
  [PASS] T2 stdout=out-line、stderr=err-line 互不混杂  stdout='out-line\n' stderr='err-line\n'

[T3] 不存在的命令
  [PASS] T3 exit_code=127、ok=false、stderr 非空  {"cwd":"/home/zwy/dev/uvcat-cc-server","duration_ms":20,"exit_code":127,"ok":false,"stderr":"bash: 行 1: definitely_not_a_cmd_uvcat_xyz: 未找到命令\n","stdout":""}

[T4] 参数校验
  [PASS] T4 空命令 → 400 empty_command  {"code":"empty_command","error":"command 不能为空","ok":false}
  [PASS] T4 缺少 command → 400  {"code":"bad_request","error":"缺少 command（字符串）","ok":false}
  [PASS] T4 非法 cwd → 400 invalid_cwd  {"code":"invalid_cwd","error":"工作目录不存在或无法访问: /no/such/dir_uvcat","ok":false}
  [PASS] T4 timeout_ms=0 → 400  {"code":"bad_request","error":"timeout_ms 必须在 1..300000 之间","ok":false}
  [PASS] T4 空请求体非法 JSON → 400  {"code":"bad_request","error":"请求体不是合法 JSON: [json.exception.parse_error.101] parse error at line 1, column 1: attempting to parse an empty 

[T5] cwd 参数
  [PASS] T5 cwd 生效且响应 cwd 一致  {"cwd":"/tmp/uvcat_terminal_cwd_668269","duration_ms":19,"exit_code":0,"ok":true,"stderr":"","stdout":"/tmp/uvcat_terminal_cwd_668269\n"}

[T6] 超时终止
  [PASS] T6 超时返回 ok=false code=timeout 且很快返回  wall=0.30s {"code":"timeout","cwd":"/home/zwy/dev/uvcat-cc-server","duration_ms":301,"error":"命令执行超时（300 ms），已终止进程","exit_code":137,"ok":false,"stderr":"","stdout":""}
  [PASS] T6 超时进程已被终止（exit_code 非 0）且 error 非空  {"code":"timeout","cwd":"/home/zwy/dev/uvcat-cc-server","duration_ms":301,"error":"命令执行超时（300 ms），已终止进程","exit_code":137,"ok":false,"stderr":"","stdout":""}

[T7] 权限校验
  [PASS] T7 创建临时管理员用户  {"created":true,"ok":true,"token":"c58bb8a96e9bf1ab88c1c0abf39c7beb0bc4265e8936e89690b8997a28c2391b","user":{"created_at_ms":1797705428052,"custom_permissions":
  [PASS] T7 创建临时普通用户  {"created":true,"ok":true,"token":"1ada5c420d70878b727ef15543deef4383b06aa33ad561b4385c047b0190736d","user":{"created_at_ms":1797705428054,"custom_permissions":
  [PASS] T7 非管理员普通用户 → 403 forbidden  {"ok":false,"code":"forbidden","error":"需要 终端命令窗口（terminal.execute）权限"}
  [PASS] T7 无效令牌 → 401 unauthorized  {"ok":false,"code":"unauthorized","error":"无效的令牌 / API Key"}
  [PASS] T7 管理员令牌可执行  {"cwd":"/home/zwy/dev/uvcat-cc-server","duration_ms":71,"exit_code":0,"ok":true,"stderr":"","stdout":"admin-ok\n"}

[T7b] terminal.execute 注册与授予（角色 / 用户权限）
  [PASS] T7b all_permissions 含 terminal.execute（共 10 项）  {"all_permissions":["data:real","data:edit","ddl:create","ddl:alter","ddl:drop","ddl:maintenance","mask:manage","security:manage","approval:request","terminal.execute"],"ok":true,"roles":[{"builtin":true,"description":"管理员：真实数据、编辑、DDL、模板/隐私/用户管理","name":"admin
  [PASS] T7b 内置 admin 默认含 terminal.execute，real/masked 不含
  [PASS] T7b 创建带 terminal.execute 的自定义角色  {"created":true,"ok":true,"role":{"builtin":false,"description":"终端授权角色","name":"uv_term_role_668269","permissions":["terminal.execute"],"role":"uv_term_role_668269"}}
  [PASS] T7b 修改角色权限为 data:real + terminal.execute  {"created":false,"ok":true,"role":{"builtin":false,"description":"终端授权角色（修改）","name":"uv_term_role_668269","permissions":["data:real","terminal.execute"],"role":"uv_term_role_668269"}}
  [PASS] T7b 角色权限持久化并回读一致
  [PASS] T7b 创建使用该角色的用户  {"created":true,"ok":true,"token":"227c432ef021ff2bfdc799ba88d77e585d7c302c1a7723cbd6f4fb132c8df1da","user":{"created_at_ms":1797705428142,"custom_permissions":
  [PASS] T7b 自定义角色授予后非 admin 可执行终端  {"cwd":"/home/zwy/dev/uvcat-cc-server","duration_ms":75,"exit_code":0,"ok":true,"stderr":"","stdout":"role-terminal-ok\n"}
  [PASS] T7b 创建带 permissions=[terminal.execute] 的用户  {"created":true,"ok":true,"token":"64efb76f74100d79d944f47830271e8d1c61049ef078bda55228d41f51dc454d","user":{"created_at_ms":1797705428221,"custom_permissions":true,"enabled":true,"has_password":true,
  [PASS] T7b 用户级 terminal.execute 授权后可执行终端  {"cwd":"/home/zwy/dev/uvcat-cc-server","duration_ms":58,"exit_code":0,"ok":true,"stderr":"","stdout":"user-perm-ok\n"}

[T8] 审计日志
  [PASS] T8 审计用命令执行成功  {"cwd":"/home/zwy/dev/uvcat-cc-server","duration_ms":39,"exit_code":0,"ok":true,"stderr":"","stdout":"TERM_AUDIT_668269\
  [PASS] T8 审计记录存在且 actor/action/ok 正确  {"count":10,"entries":[{"action":"terminal_exec","actor":"uv_term_admin_668269","actor_type":"user","code":"","connection_id":"","detail":"cwd=/home/zwy/dev/uvcat-cc-server;timeout_ms=30000","elapsed_
  [PASS] T8 超长命令在审计中截断（<=4000 字符）  audit_len=4000

==================================================================
PASS 31  FAIL 0
全部通过
==================================================================
```

### tests/tools/check_routes_docs.py
```text
OK 55 个路由族与 README 一致
```
