# 本机登录页 + 本地 local 直接登录开关 + 防锁死校验：验证结果

独立临时实例：`build/uvcat --port 19831 --data-dir /tmp/uvcat-ll-test`（未触碰 8730 与主工作区服务）。

## 统计摘要

| 项目 | 结果 |
| --- | --- |
| cmake --build build -j | RC=0 |
| npm --prefix frontend run build | RC=0 |
| scripts/verify_local_login.py | PASS 50 FAIL 0 |
| scripts/verify_admin.py | PASS 61 FAIL 0 SKIP 3 |
| scripts/verify_terminal.py | PASS 31 FAIL 0 |
| scripts/verify_ai_governance.py | PASS 98 FAIL 0 |
| tests/tools/check_routes_docs.py | OK 54 个路由族与 README 一致 |
| 无头浏览器验收 | BROWSER PASS 23 FAIL 0 |
| 旧 security.json 兼容 | PASS（缺省 local_login_enabled=true） |
| 非本机来源 local-login | HTTP 403 code=not_local_request |

## cmake --build build -j（RC=0）

```text
[  1%] Building CXX object CMakeFiles/uvcat_core.dir/src/server.cpp.o
In file included from /home/zwy/dev/uvcat-cc-local/include/uvcat/db/session.h:31,
                 from /home/zwy/dev/uvcat-cc-local/src/server.cpp:5:
/home/zwy/dev/uvcat-cc-local/include/uvcat/db/sql_split.h:17:46: warning: ‘/*’ within comment [-Wcomment]
   17 |  *   - `--` 行注释、（MySQL 的）`#` 行注释、`/* *​/` 块注释里的 `;` 不切
In file included from /home/zwy/dev/uvcat-cc-local/src/server.cpp:70:
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:74:40: warning: ‘/*’ within comment [-Wcomment]
   74 |  *                   [](uvcpp_work*) { /* 工作线程：这里可以放心阻塞 *\/ },
In file included from /home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_request.h:54,
                 from /home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_context.h:79,
                 from /home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:141:
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_util.h:248:53: warning: ‘/*’ within comment [-Wcomment]
  248 |  * @note 只认 `multipart/form-data`。其他 `multipart/*` 子类型（`mixed` 等）
In file included from /home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_context.h:80:
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_response.h:127:33: warning: ‘/*’ within comment [-Wcomment]
  127 |    * 实现应当走 `resp.to_string(/*include_body=*\/false)` 而不是自己拼 ——
In file included from /home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:143:
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_router.h:24:13: warning: ‘/*’ within comment [-Wcomment]
   24 |  * | `/files/*fp`  | 通配，吃掉**剩余全部**段 | `/files/a/b` → `fp = "a/b"`   |
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_router.h:26:64: warning: ‘/*’ within comment [-Wcomment]
   26 |  * 通配必须写在**最后一段**，且它**至少吃一段** —— 所以 `/files/*fp` 不匹配
In file included from /home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:144:
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_static.h:17:66: warning: ‘/*’ within comment [-Wcomment]
   17 |  * | 挂载前缀 `/static` 与 `/static/` 取不到 index | 前缀与 `前缀/*path` 两条路由都注册，等价处理 |
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:849:47: warning: ‘/*’ within comment [-Wcomment]
  849 |    * 注册的是**四条**路由：`<前缀>` 与 `<前缀>/*path`，各带 GET 和 HEAD。
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:856:23: warning: ‘/*’ within comment [-Wcomment]
  856 |    * 仍然赢过 `/assets/*path`）。
/home/zwy/dev/uvcat-cc-local/src/server.cpp:18140:40: warning: multi-character character constant [-Wmultichar]
18140 |         if (ds.size() != 1 || ds[0] == '\\r' || ds[0] == '\\n' ||
      |                                        ^~~~~
/home/zwy/dev/uvcat-cc-local/src/server.cpp:18140:58: warning: multi-character character constant [-Wmultichar]
18140 |         if (ds.size() != 1 || ds[0] == '\\r' || ds[0] == '\\n' ||
      |                                                          ^~~~~
/home/zwy/dev/uvcat-cc-local/src/server.cpp:18141:38: warning: multi-character character constant [-Wmultichar]
18141 |             ds[0] == '"' || ds[0] == '\\0') {
      |                                      ^~~~~
In file included from /home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/uvcpp/uvcpp_define.h:17,
                 from /home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:135:
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/uvcpp/uvcpp_alloc.h: In function ‘uvcpp::uvcpp_block_cache& uvcpp::uvcpp_block_cache_here()’:
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/uvcpp/uvcpp_alloc.h:222:3: warning: this ‘if’ clause does not guard... [-Wmisleading-indentation]
  222 |   if (cache == nullptr) cache = new uvcpp_block_cache();  return *cache;
      |   ^~
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/uvcpp/uvcpp_alloc.h:222:59: note: ...this statement, but the latter is misleadingly indented as if it were guarded by the ‘if’
  222 |   if (cache == nullptr) cache = new uvcpp_block_cache();  return *cache;
      |                                                           ^~~~~~
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/uvcpp/uvcpp_alloc.h: In function ‘uvcpp::uvcpp_malloc_block_cache& uvcpp::uvcpp_malloc_cache_here()’:
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/uvcpp/uvcpp_alloc.h:378:3: warning: this ‘if’ clause does not guard... [-Wmisleading-indentation]
  378 |   if (cache == nullptr) cache = new uvcpp_malloc_block_cache();  return *cache;
      |   ^~
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/uvcpp/uvcpp_alloc.h:378:66: note: ...this statement, but the latter is misleadingly indented as if it were guarded by the ‘if’
  378 |   if (cache == nullptr) cache = new uvcpp_malloc_block_cache();  return *cache;
      |                                                                  ^~~~~~
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h: In constructor ‘uvcpp::uvcpp_web_app::loop_slot::loop_slot(int)’:
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:2350:23: warning: ‘uvcpp::uvcpp_web_app::loop_slot::started’ will be initialized after [-Wreorder]
 2350 |     std::atomic<bool> started;
      |                       ^~~~~~~
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:2331:23: warning:   ‘std::atomic<bool> uvcpp::uvcpp_web_app::loop_slot::finished’ [-Wreorder]
 2331 |     std::atomic<bool> finished;
      |                       ^~~~~~~~
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:2134:14: warning:   when initialized here [-Wreorder]
 2134 |     explicit loop_slot(int i) : index(i), loop(nullptr), tid_known(false),
      |              ^~~~~~~~~
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:2375:9: warning: ‘uvcpp::uvcpp_web_app::loop_slot::init_rc’ will be initialized after [-Wreorder]
 2375 |     int init_rc;
      |         ^~~~~~~
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:2161:24: warning:   ‘long long unsigned int uvcpp::uvcpp_web_app::loop_slot::ticket’ [-Wreorder]
 2161 |     unsigned long long ticket;
      |                        ^~~~~~
/home/zwy/.local/opt/libuvcpp/1.15.1/lib/pkgconfig/../../include/webapp/uvcpp_web_app.h:2134:14: warning:   when initialized here [-Wreorder]
 2134 |     explicit loop_slot(int i) : index(i), loop(nullptr), tid_known(false),
      |              ^~~~~~~~~
/home/zwy/dev/uvcat-cc-local/src/server.cpp: In constructor ‘uvcat::UvcatServer::Impl::Impl(const uvcat::AppConfig&)’:
/home/zwy/dev/uvcat-cc-local/src/server.cpp:20354:16: warning: ‘uvcat::UvcatServer::Impl::history_’ will be initialized after [-Wreorder]
20354 |   QueryHistory history_;
      |                ^~~~~~~~
/home/zwy/dev/uvcat-cc-local/src/server.cpp:20341:25: warning:   ‘uvcat::TransferTemplateStore uvcat::UvcatServer::Impl::transfer_templates_’ [-Wreorder]
20341 |   TransferTemplateStore transfer_templates_;
      |                         ^~~~~~~~~~~~~~~~~~~
/home/zwy/dev/uvcat-cc-local/src/server.cpp:1684:12: warning:   when initialized here [-Wreorder]
 1684 |   explicit Impl(const AppConfig& cfg)
      |            ^~~~
/home/zwy/dev/uvcat-cc-local/src/server.cpp: In lambda function:
/home/zwy/dev/uvcat-cc-local/src/server.cpp:13454:14: warning: variable ‘tool_text’ set but not used [-Wunused-but-set-variable]
13454 |         auto tool_text = [](const std::string& text, bool is_error) {
      |              ^~~~~~~~~
/home/zwy/dev/uvcat-cc-local/src/server.cpp: In lambda function:
/home/zwy/dev/uvcat-cc-local/src/server.cpp:18140:37: warning: comparison is always false due to limited range of data type [-Wtype-limits]
18140 |         if (ds.size() != 1 || ds[0] == '\\r' || ds[0] == '\\n' ||
/home/zwy/dev/uvcat-cc-local/src/server.cpp:18140:55: warning: comparison is always false due to limited range of data type [-Wtype-limits]
18140 |         if (ds.size() != 1 || ds[0] == '\\r' || ds[0] == '\\n' ||
/home/zwy/dev/uvcat-cc-local/src/server.cpp:18141:35: warning: comparison is always false due to limited range of data type [-Wtype-limits]
18141 |             ds[0] == '"' || ds[0] == '\\0') {
/home/zwy/dev/uvcat-cc-local/src/server.cpp: At global scope:
/home/zwy/dev/uvcat-cc-local/src/server.cpp:1259:13: warning: ‘std::string uvcat::{anonymous}::tf_now_iso_ms()’ defined but not used [-Wunused-function]
 1259 | std::string tf_now_iso_ms() {
      |             ^~~~~~~~~~~~~
[  2%] Linking CXX static library libuvcat_core.a
[ 89%] Built target uvcat_core
[ 92%] Linking CXX executable uvcat-format-test
[ 92%] Linking CXX executable uvcat-unit-test
[ 93%] Linking CXX executable uvcat-history-test
[ 93%] Linking CXX executable uvcat-verify
[ 94%] Linking CXX executable uvcat
[ 95%] Built target uvcat-format-test
[ 96%] Built target uvcat-unit-test
[ 97%] Built target uvcat-verify
[ 98%] Built target uvcat-history-test
Copying web assets
[100%] Built target uvcat

```

## npm --prefix frontend run build（RC=0）

```text

> uvcat-web@0.1.0 build
> vite build

vite v5.4.21 building for production...
transforming...
✓ 203 modules transformed.
rendering chunks...
computing gzip size...
../web/index.html                    13.43 kB │ gzip:   5.63 kB
../web/assets/index-DqVXRLAg.css    270.36 kB │ gzip:  43.61 kB
../web/assets/index-DcZDhE5N.js   2,145.11 kB │ gzip: 675.86 kB

(!) Some chunks are larger than 500 kB after minification. Consider:
- Using dynamic import() to code-split the application
- Use build.rollupOptions.output.manualChunks to improve chunking: https://rollupjs.org/configuration-options/#output-manualchunks
- Adjust chunk size limit for this warning via build.chunkSizeWarningLimit.
✓ built in 2.97s

```

## scripts/verify_local_login.py（RC=0，PASS 50 FAIL 0）

```text

[P1] 公开接口与登录门槛
  [PASS] P1 /api/health 匿名可访问  HTTP 200 {"ok":true,"service":"uvcat"}
  [PASS] P1 /api/auth/me 匿名返回登录配置  {"auth_enabled":false,"authenticated":false,"is_local_request":true,"local_login_enabled":true,"ok":true}
  [PASS] P1 /api/auth/me 默认 local_login_enabled=true  {"auth_enabled":false,"authenticated":false,"is_local_request":true,"local_login_enabled":true,"ok":true}
  [PASS] P1 /api/security/status 匿名可读配置且未认证  {"active_template":"","auth_enabled":false,"authenticated":false,"guard":{"block_delete_without_where":true,"block_drop_database":true,"block_system_settings":true,"block_truncate":true,"block_update_without_where":true,"enabled":false},"gu
  [PASS] P1 未登录访问 /api/query → 401  {"ok":false,"code":"unauthorized","error":"需要认证令牌（Authorization: Bearer <token>）"}
  [PASS] P1 无效 token 访问 → 401  {"ok":false,"code":"unauthorized","error":"无效的令牌 / API Key"}
  [PASS] P1 未登录访问 /api/security/users → 401  {"ok":false,"code":"unauthorized","error":"需要认证令牌（Authorization: Bearer <token>）"}

[P2] 本地 local 直接登录（回环 + 开关）
  [PASS] P2 本机回环 local-login 成功（忽略 X-Forwarded-For）  {"auth_enabled":true,"local_login_enabled":true,"ok":true,"token":"0d2acb3da41a7b9f6afd5f692f927ba96faac0e0f177a3a1270a2f0444d790a1","user":{"permissions":["data:real","data:edit","ddl:create","ddl:alter","ddl:drop","ddl:maintenance","mask:manage","security:ma
  [PASS] P2 local token 认证为 local/admin  {"active_template":"","auth_enabled":false,"authenticated":true,"guard":{"block_delete_without_where":true,"block_drop_database":true,"block_system_settings":true,"block_truncate":true,"block_update_without_where":true,"enabled":false},"gua
  [PASS] P2 GET /api/security/config 返回 local_login_enabled  {"auth_enabled":false,"config":{"active_template":"","auth_enabled":false,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,"guard_block_truncate":true,"guard_block_update_without_wh
  [PASS] P2 local-login 写入审计 login（local）  {"count":1,"entries":[{"action":"login","actor":"local","actor_type":"local","code":"","connection_id":"","detail":"local","elapsed_ms":0,"error":"","id":1,"ok":true,"schema":"","sql":"","ts":"2026-12-19T18:02:56.443Z"}],"has_more":false,"n
  [PASS] P2 POST /api/security/config 接受 auth_enabled=false  {"auth_enabled":false,"config":{"active_template":"","auth_enabled":false,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":tru
  [PASS] P2 auth_enabled=false 时未登录仍 401  {"ok":false,"code":"unauthorized","error":"需要认证令牌（Authorization: Bearer <token>）"}
  [PASS] P2 恢复 auth_enabled=true  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,

[P3] 初始用户与关闭本地登录的防锁死
  [PASS] P3 独立临时实例初始无用户  count=0
  [PASS] P3 无启用管理用户时关闭 local 登录 → 400 且提示明确  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P3 拒绝后配置仍为 local_login_enabled=true  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,"guard_block_truncat

[P4] local 登录开启时允许删除最后一个用户/管理员
  [PASS] P4 创建 admin 用户  {"created":true,"ok":true,"token":"fd2506b2885c9b281f3bd5b2c6a07f94335d67ebeea185616e20cd02a4c6e9dd","user":{"created_at_ms":1797703376445,"custom_permissions":false,"enabled":true,"has_password":true
  [PASS] P4 local 登录开启时允许删除最后一个管理员  {"ok":true,"removed":true,"username":"uv_ll_admin_60115"}
  [PASS] P4 重新创建 admin 用户  {"created":true,"ok":true,"token":"bd6c430b39ba80919491b8cf75d1d62cea084644211553795c223bc9e9380a40","user":{"created_at_ms":1797703376445,"custom_permissions":false,"enabled":true,"has_password":true

[P5] 关闭 local 登录后拒绝删除/禁用/降权最后一个管理用户
  [PASS] P5 local 登录关闭成功（已有启用管理员）  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,"guard_block_truncate":true,"guard_block
  [PASS] P5 local 登录关闭后 local-login → 403 local_login_disabled  {"code":"local_login_disabled","error":"本地 local 直接登录已关闭，请使用账号密码登录","ok":false}
  [PASS] P5 关闭后旧 local token 立即失效  {"active_template":"","auth_enabled":true,"authenticated":false,"guard":{"block_delete_without_where":true,"block_drop_database":true,"block_system_settings":true,"block_truncate":true,"block_update_w
  [PASS] P5 旧 local token 访问受保护写接口 → 401  {"ok":false,"code":"unauthorized","error":"无效的令牌 / API Key"}
  [PASS] P5 禁用最后一个 admin → 400 防锁死  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P5 防锁死拒绝后用户仍启用  {"count":1,"ok":true,"users":[{"created_at_ms":1797703376445,"custom_permissions":false,"enabled":true,"has_password":true,"has_token":true,"permissions":["data:real","data:edit","ddl:create","ddl:alt
  [PASS] P5 降权最后一个 admin → 400 防锁死  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P5 防锁死拒绝后角色仍为 admin  {"count":1,"ok":true,"users":[{"created_at_ms":1797703376445,"custom_permissions":false,"enabled":true,"has_password":true,"has_token":true,"permissions":["data:real","data:edit","ddl:create","ddl:alt
  [PASS] P5 删除最后一个 admin → 400 防锁死  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P5 防锁死拒绝后用户仍存在  ['uv_ll_admin_60115']

[P6] security:manage 自定义权限用户的防锁死
  [PASS] P6 创建带 security:manage 的 real 用户  {"created":true,"ok":true,"token":"f3e2579684bcd363a6f49ee32868b607a0abac1f5fe19c64ae195e1e84ffa2d9","user":{"created_at_ms":1797703376447,"custom_permissions":true,"enabled":true,"has_password":true,"permissions":["data
  [PASS] P6 另有 security:manage 用户时允许删除 admin  {"ok":true,"removed":true,"username":"uv_ll_admin_60115"}
  [PASS] P6 移除最后一个管理用户的 security:manage → 400  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P6 拒绝后仍保留 security:manage  {"count":1,"ok":true,"users":[{"created_at_ms":1797703376447,"custom_permissions":true,"enabled":true,"has_password":true,"has_token":true,"permissions":["data:real","security:manage"],"role":"real","
  [PASS] P6 删除最后一个管理用户 → 400  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}

[P7] 角色权限去掉 security:manage 的防锁死
  [PASS] P7 创建带 security:manage 的自定义角色  {"created":true,"ok":true,"role":{"builtin":false,"description":"probe","name":"uv_ll_role_60115","permissions":["data:real","security:manage"],"role":"uv_ll_role_60115"}}
  [PASS] P7 创建使用自定义角色的用户  {"created":true,"ok":true,"token":"29ee8942724286b426f6f9d35c13eb227934bcedb49c643adff3b9c8ff80f819","user":{"created_at_ms":1797703376448,"custom_permissions":false,"enabled":true,"has_password":true
  [PASS] P7 删除前一个管理用户（角色用户仍在）  {"ok":true,"removed":true,"username":"uv_ll_mgr_60115"}
  [PASS] P7 角色权限去掉 security:manage → 400 防锁死  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P7 拒绝后角色仍保留 security:manage  {"all_permissions":["data:real","data:edit","ddl:create","ddl:alter","ddl:drop","ddl:maintenance","mask:manage","security:manage","approval:request","terminal.execute"],"ok":true,"roles":[{"builtin":t
  [PASS] P7 角色用户切换为 real（失去管理权限）→ 400  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P7 禁用最后一个管理用户 → 400  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P7 删除最后一个管理用户 → 400  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}

[P8] 重新开启 local 登录后恢复允许
  [PASS] P8 重新开启 local 登录成功  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,"guard_block_truncate":true,"guard_block
  [PASS] P8 local 登录恢复可用  {"auth_enabled":true,"local_login_enabled":true,"ok":true,"token":"9a566b5052600f61001b50ce82485d0c2299f886cc288f859ce340bf6fbac820","user":{"permissions":["data:real","data:edit",
  [PASS] P8 local 登录开启时允许删除最后一个管理用户  {"ok":true,"removed":true,"username":"uv_ll_roleuser_60115"}
  [PASS] P8 删除探针角色  {"name":"uv_ll_role_60115","ok":true,"removed":true}

[P9] 清理后再次确认无管理员时禁止关闭 local 登录
  [PASS] P9 用户已全部清理  []
  [PASS] P9 无管理用户时关闭 local 登录被拒且配置不变  {"ok":false,"error":"关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户"}
  [PASS] P9 local_login_enabled 仍为 true  {"auth_enabled":true,"config":{"active_template":"","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_database":true,"guard_block_system_settings":true,

==================================================================
PASS 50  FAIL 0

```

## scripts/verify_admin.py（RC=0，PASS 61 FAIL 0 SKIP 3）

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
  [PASS] events.列表能看到  events=['uv_admin_event'] {"ok":true,"events":[{"name":"uv_admin_event","status":"ENABLED","ddl":"CREATE DEFINER=`root`@`%` EVENT `uv_admin_event` ON SCHEDULE EVERY 1 DAY STARTS '2026-12-19 18:02:48' ON COMPLETION NOT PRESERVE
  [PASS] events.项含 status/ddl  {"name": "uv_admin_event", "status": "ENABLED", "ddl": "CREATE DEFINER=`root`@`%` EVENT `uv_admin_event` ON SCHEDULE EVERY 1 DAY STARTS '2026-12-19 18:02:48' ON COMPLETION NOT PRESERVE ENABLE DO SELEC
  [PASS] events.删除 EVENT  {"ok":true,"truncated":false,"elapsed_ms":14,"affected_rows":0,"columns":[],"rows":[]}
  [PASS] events.列表里消失  events=[]

[transfer] POST /api/transfer（dry_run 不落库 / apply 行数一致）
  [PASS] transfer.建库 uv_admin_src  {"ok":true,"truncated":false,"elapsed_ms":14,"affected_rows":1,"columns":[],"rows":[]}
  [PASS] transfer.建库 uv_admin_dst  {"ok":true,"truncated":false,"elapsed_ms":406,"affected_rows":1,"columns":[],"rows":[]}
  [PASS] transfer.建源表  {"ok":true,"truncated":false,"elapsed_ms":78,"affected_rows":0,"columns":[],"rows":[]}
  [PASS] transfer.源表 3 行  {"ok":true,"truncated":false,"elapsed_ms":12,"affected_rows":3,"columns":[],"rows":[]}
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
  [PASS] cancel.mysql 取消请求 ok  {"ok":true,"session_id":54,"sql":"KILL QUERY 54"}
  [PASS] cancel.mysql 返回 KILL QUERY  KILL QUERY 54
  [PASS] cancel.mysql 原请求已结束  elapsed=0.20235395431518555
  [PASS] cancel.mysql 原请求返回错误（被取消）  {"ok":false,"error":"MySQL 取结果失败：Query execution was interrupted","truncated":false,"elapsed_ms":200,"affected_rows":0,"columns":[],"rows":[]}
  [PASS] cancel.mysql 错误文本说明被中断  MySQL 取结果失败：Query execution was interrupted
  [PASS] cancel.mysql 取消及时（<5s，非跑满 30s）  elapsed=0.20s
  [PASS] cancel.mysql 取消后连接仍可用  {"ok":true,"truncated":false,"elapsed_ms":0,"affected_rows":1,"columns":[{"name":"1","type":"integer","type_name":"bigint"}],"rows":[["1"]]}

[cancel] POST /api/cancel（PostgreSQL）
  [PASS] cancel.pg 取消请求 ok  {"ok":true,"session_id":37,"sql":"SELECT pg_cancel_backend(37)"}
  [PASS] cancel.pg 返回 pg_cancel_backend  SELECT pg_cancel_backend(37)
  [PASS] cancel.pg 原请求已结束
  [PASS] cancel.pg 原请求返回错误（被取消）  {"ok":false,"error":"PostgreSQL 执行失败：ERROR:  canceling statement due to user request\n","truncated":false,"elapsed_ms":267,"affected_rows":0,"columns":[],"rows":[]}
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

## scripts/verify_terminal.py（RC=0，PASS 31 FAIL 0）

```text

[T1] 真实执行 echo / pwd
  [PASS] T1 HTTP 200 ok=true exit_code=0  {"cwd":"/home/zwy/dev/uvcat-cc-local/build","duration_ms":24,"exit_code":0,"ok":true,"stderr":"","stdout":"hello-terminal\n/home/zwy/dev/uvcat-cc-local/build\n"}
  [PASS] T1 stdout 含 hello-terminal 与 pwd 输出  'hello-terminal\n/home/zwy/dev/uvcat-cc-local/build\n'
  [PASS] T1 stderr 为空且 duration_ms/cwd 字段有效  {'cwd': '/home/zwy/dev/uvcat-cc-local/build', 'duration_ms': 24, 'exit_code': 0, 'ok': True, 'stderr': '', 'stdout': 'hello-terminal\n/home/zwy/dev/uvcat-cc-local/build\n'}

[T2] stdout / stderr 分离与非零退出码
  [PASS] T2 非零退出码 7 原样返回 ok=false  {"cwd":"/home/zwy/dev/uvcat-cc-local/build","duration_ms":18,"exit_code":7,"ok":false,"stderr":"err-line\n","stdout":"out-line\n"}
  [PASS] T2 stdout=out-line、stderr=err-line 互不混杂  stdout='out-line\n' stderr='err-line\n'

[T3] 不存在的命令
  [PASS] T3 exit_code=127、ok=false、stderr 非空  {"cwd":"/home/zwy/dev/uvcat-cc-local/build","duration_ms":30,"exit_code":127,"ok":false,"stderr":"bash: 行 1: definitely_not_a_cmd_uvcat_xyz: 未找到命令\n","stdout":""}

[T4] 参数校验
  [PASS] T4 空命令 → 400 empty_command  {"code":"empty_command","error":"command 不能为空","ok":false}
  [PASS] T4 缺少 command → 400  {"code":"bad_request","error":"缺少 command（字符串）","ok":false}
  [PASS] T4 非法 cwd → 400 invalid_cwd  {"code":"invalid_cwd","error":"工作目录不存在或无法访问: /no/such/dir_uvcat","ok":false}
  [PASS] T4 timeout_ms=0 → 400  {"code":"bad_request","error":"timeout_ms 必须在 1..300000 之间","ok":false}
  [PASS] T4 空请求体非法 JSON → 400  {"code":"bad_request","error":"请求体不是合法 JSON: [json.exception.parse_error.101] parse error at line 1, column 1: attempting to parse an empty 

[T5] cwd 参数
  [PASS] T5 cwd 生效且响应 cwd 一致  {"cwd":"/tmp/uvcat_terminal_cwd_59479","duration_ms":23,"exit_code":0,"ok":true,"stderr":"","stdout":"/tmp/uvcat_terminal_cwd_59479\n"}

[T6] 超时终止
  [PASS] T6 超时返回 ok=false code=timeout 且很快返回  wall=0.30s {"code":"timeout","cwd":"/home/zwy/dev/uvcat-cc-local/build","duration_ms":300,"error":"命令执行超时（300 ms），已终止进程","exit_code":137,"ok":false,"stderr":"","stdout":""}
  [PASS] T6 超时进程已被终止（exit_code 非 0）且 error 非空  {"code":"timeout","cwd":"/home/zwy/dev/uvcat-cc-local/build","duration_ms":300,"error":"命令执行超时（300 ms），已终止进程","exit_code":137,"ok":false,"stderr":"","stdout":""}

[T7] 权限校验
  [PASS] T7 创建临时管理员用户  {"created":true,"ok":true,"token":"0f25361d78d8ecc02c38c22413780eb5bfea6ba34e9141f2a66c95bcadde7c25","user":{"created_at_ms":1797703370342,"custom_permissions":
  [PASS] T7 创建临时普通用户  {"created":true,"ok":true,"token":"f1441fc9269a8424ae507a311ebb492108b4f429c61f5afc3146c2089757dcb8","user":{"created_at_ms":1797703370342,"custom_permissions":
  [PASS] T7 非管理员普通用户 → 403 forbidden  {"ok":false,"code":"forbidden","error":"需要 终端命令窗口（terminal.execute）权限"}
  [PASS] T7 无效令牌 → 401 unauthorized  {"ok":false,"code":"unauthorized","error":"无效的令牌 / API Key"}
  [PASS] T7 管理员令牌可执行  {"cwd":"/home/zwy/dev/uvcat-cc-local/build","duration_ms":20,"exit_code":0,"ok":true,"stderr":"","stdout":"admin-ok\n"}

[T7b] terminal.execute 注册与授予（角色 / 用户权限）
  [PASS] T7b all_permissions 含 terminal.execute（共 10 项）  {"all_permissions":["data:real","data:edit","ddl:create","ddl:alter","ddl:drop","ddl:maintenance","mask:manage","security:manage","approval:request","terminal.execute"],"ok":true,"roles":[{"builtin":true,"description":"管理员：真实数据、编辑、DDL、模板/隐私/用户管理","name":"admin
  [PASS] T7b 内置 admin 默认含 terminal.execute，real/masked 不含
  [PASS] T7b 创建带 terminal.execute 的自定义角色  {"created":true,"ok":true,"role":{"builtin":false,"description":"终端授权角色","name":"uv_term_role_59479","permissions":["terminal.execute"],"role":"uv_term_role_59479"}}
  [PASS] T7b 修改角色权限为 data:real + terminal.execute  {"created":false,"ok":true,"role":{"builtin":false,"description":"终端授权角色（修改）","name":"uv_term_role_59479","permissions":["data:real","terminal.execute"],"role":"uv_term_role_59479"}}
  [PASS] T7b 角色权限持久化并回读一致
  [PASS] T7b 创建使用该角色的用户  {"created":true,"ok":true,"token":"577c4f4f32ebef68df3058035a82991b462b5bd9dba90bafa16a19f7c31b8988","user":{"created_at_ms":1797703370365,"custom_permissions":
  [PASS] T7b 自定义角色授予后非 admin 可执行终端  {"cwd":"/home/zwy/dev/uvcat-cc-local/build","duration_ms":32,"exit_code":0,"ok":true,"stderr":"","stdout":"role-terminal-ok\n"}
  [PASS] T7b 创建带 permissions=[terminal.execute] 的用户  {"created":true,"ok":true,"token":"cb09bfed4c70a42d842ad162d644526f275a425c2bbbf4ebdd6cc0c27d1a3e40","user":{"created_at_ms":1797703370397,"custom_permissions":true,"enabled":true,"has_password":true,
  [PASS] T7b 用户级 terminal.execute 授权后可执行终端  {"cwd":"/home/zwy/dev/uvcat-cc-local/build","duration_ms":18,"exit_code":0,"ok":true,"stderr":"","stdout":"user-perm-ok\n"}

[T8] 审计日志
  [PASS] T8 审计用命令执行成功  {"cwd":"/home/zwy/dev/uvcat-cc-local/build","duration_ms":22,"exit_code":0,"ok":true,"stderr":"","stdout":"TERM_AUDIT_59
  [PASS] T8 审计记录存在且 actor/action/ok 正确  {"count":10,"entries":[{"action":"terminal_exec","actor":"uv_term_admin_59479","actor_type":"user","code":"","connection_id":"","detail":"cwd=/home/zwy/dev/uvcat-cc-local/build;timeout_ms=30000","elap
  [PASS] T8 超长命令在审计中截断（<=4000 字符）  audit_len=4000

==================================================================
PASS 31  FAIL 0
全部通过
==================================================================

```

## scripts/verify_ai_governance.py（RC=0，PASS 98 FAIL 0）

```text
==================================================================
MCP / API Key / 危险拦截 / 审批 / 审计回放 / Skills 验收
==================================================================

[A0] 准备库表 / 模板
  [PASS] A0 连接 MySQL(root)  {'ok': True, 'connection_id': 'c9', 'auto_reconnect': False}
  [PASS] A0 创建独立库  {'ok': True, 'truncated': False, 'elapsed_ms': 28, 'affected_rows': 1, 'columns': [], 'rows': []}
  [PASS] A0 连接测试库  {'ok': True, 'connection_id': 'c10', 'auto_reconnect': False}
  [PASS] A0 建表插数据
  [PASS] A0 扫描保存并激活模板  b'{"active_template":"uv_ai_tmpl","columns_matched":4,"name":"uv_ai_tmpl","ok":true,"saved":true,"tables_matched":1,"tables_scanned":1,"template":{"connection_id"'

[A1] API Key 管理
  [PASS] A1 创建 ai-real API Key  b'{"api_key":{"allowed_connections":["c10"],"allowed_schemas":[],"created_at_ms":1797703371121,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_59278f05","name":"ai-real","permissions":["data:real"]},'
  [PASS] A1 创建 ai-masked API Key  b'{"api_key":{"allowed_connections":["c10"],"allowed_schemas":[],"created_at_ms":1797703371121,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_c7a9b7e3","name"'
  [PASS] A1 创建 ai-appr API Key（含 approval:request）  b'{"api_key":{"allowed_connections":["c10"],"allowed_schemas":[],"created_at_ms":1797703371122,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_abe106a8","name"'
  [PASS] A1 创建 ai-admin API Key  b'{"api_key":{"allowed_connections":["c10"],"allowed_schemas":[],"created_at_ms":1797703371122,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_28292d9b","name"'
  [PASS] A1 创建连接受限 Key  b'{"api_key":{"allowed_connections":["no-such-conn"],"allowed_schemas":[],"created_at_ms":1797703371123,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_7fdbc42'
  [PASS] A1 创建 Schema 受限 Key  b'{"api_key":{"allowed_connections":["c10"],"allowed_schemas":["other_db"],"created_at_ms":1797703371124,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_3ac7e1'
  [PASS] A1 创建已过期 Key  b'{"api_key":{"allowed_connections":["c10"],"allowed_schemas":[],"created_at_ms":1797703371124,"enabled":true,"expires_at_ms":1,"key_prefix":"uvk_fa8b41a0","name"'
  [PASS] A1 API Key 不可授予 security:manage → 400  b'{"ok":false,"error":"API Key \xe4\xb8\x8d\xe5\x85\x81\xe8\xae\xb8\xe6\x8b\xa5\xe6\x9c\x89 security:manage \xe6\x9d\x83\xe9\x99\x90"}'
  [PASS] A1 Key 列表不返回明文密钥  [{'allowed_connections': ['c10'], 'allowed_schemas': [], 'created_at_ms': 1797703371121, 'enabled': True, 'expires_at_ms': 0, 'key_prefix': 'uvk_59278f05', 'name': 'ai-real', 'permissions': ['data:rea
  [PASS] A1 api_keys.json 权限 0600
  [PASS] A1 轮换 ai-real key  b'{"api_key":{"allowed_connections":["c10"],"allowed_schemas":[],"created_at_ms":1797703371121,"enabled":true,"expires_at_ms":0,"key_prefix":"uvk_158f820d","name"'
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
  [PASS] A2 技能文件落盘 SKILL.md  /tmp/uvcat-ll-test/skills/uvcat-db-query/SKILL.md
  [PASS] A2 读取技能内容
  [PASS] A2 禁用技能  b'{"ok":true,"skill":{"description":"\xe6\x8c\x87\xe5\xaf\xbc AI \xe9\x80\x9a\xe8\xbf\x87 uvcat MCP \xe5\xb7\xa5\xe5\x85\xb7\xe5\xae\x89\xe5\x85\xa8\xe5\x9c\xb0\xe6\xb5\x8f\xe8\xa7\x88\xe5\x85\x83\xe6\x95\xb0\xe6\x8d\xae\xe3\x80\x81\xe6\x89\xa7\xe8\xa1\x8c\xe5\x8f\xaa\xe8\xaf\xbb\xe6\x9f\xa5\xe8\xaf\xa2\xe3\x80\x81\xe7\x94\xb3\xe8\xaf\xb7\xe5\xae\xa1\xe6\x89\xb9\xe6\x89\xa7\xe8\xa1\x8c\xe5\x86\x99\xe6\x93\x8d\xe4\xbd\x9c\xe3\x80\x82","enabled":fa'
  [PASS] A2 上传自定义技能  b'{"ok":true,"skill":{"description":"\xe6\xb5\x8b\xe8\xaf\x95\xe8\x87\xaa\xe5\xae\x9a\xe4\xb9\x89","enabled":true,"installed":true,"name":"my-skill","path":"/tmp/uvcat-ll-test/skills/my-skill/SKILL.md","source":"custom","title"'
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
  [PASS] A3 uvcat_list_connections  {'connections': [{'connection_id': 'c10', 'database': 'uv_ai_db', 'host': '127.0.0.1', 'kind': 'mysql', 'port': 3306, 'saved_name': ''}], 'ok': True}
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
  [PASS] A4 带 WHERE 的 UPDATE 正常放行  {'ok': True, 'truncated': False, 'elapsed_ms': 14, 'affected_rows': 1, 'columns': [], 'rows': []}
  [PASS] A4 带 WHERE 的 DELETE 正常放行  {'ok': True, 'truncated': False, 'elapsed_ms': 12, 'affected_rows': 1, 'columns': [], 'rows': []}
  [PASS] A4 单项关闭 delete_without_where 配置  b'{"auth_enabled":true,"config":{"active_template":"uv_ai_tmpl","auth_enabled":true,"guard_block_delete_without_where":false,"guard_block_drop_database":true,"guard_block_system_sett'
  [PASS] A4 关闭后 DELETE 无 WHERE 放行  {'ok': True, 'truncated': False, 'elapsed_ms': 12, 'affected_rows': 1, 'columns': [], 'rows': []}
  [PASS] A4 总开关关闭后放行  {'ok': True, 'truncated': False, 'elapsed_ms': 0, 'affected_rows': 0, 'columns': [], 'rows': []}
  [PASS] A4 MCP 危险 SQL 被拦截  {'code': 'dangerous_sql', 'error': 'DELETE 必须带 WHERE 条件', 'ok': False}

[A5] 审批申请 / 审核 / 执行
  [PASS] A5 无 approval:request 权限的 Key 申请审批 → tool error  {'code': 'forbidden', 'error': '需要 approval:request 权限', 'ok': False}
  [PASS] A5 无 approval:request 权限的 Key 调用审批接口 → 403 forbidden  b'{"ok":false,"code":"forbidden","error":"\xe9\x9c\x80\xe8\xa6\x81 approval:request \xe6\x9d\x83\xe9\x99\x90"}'
  [PASS] A5 MCP 提交审批申请成功  {'guard_rule': '', 'id': 1, 'ok': True, 'requester': 'apikey:ai-appr', 'risk': 'low', 'status': 'pending'}
  [PASS] A5 危险 SQL 申请记录 risk=high  {'guard_rule': 'delete_without_where', 'id': 2, 'ok': True, 'requester': 'apikey:ai-appr', 'risk': 'high', 'status': 'pending'}
  [PASS] A5 审批列表包含 pending 申请  b'{"approvals":[{"api_key_name":"ai-appr","approver":"","connection_id":"c10","created_at_ms":1797703371200,"decided_at_ms":0,"error":"","executed_at_ms":0,"guard_rule":"delete_witho'
  [PASS] A5 非管理员不能审批 → 403 forbidden  b'{"ok":false,"code":"forbidden","error":"API Key \xe4\xb8\x8d\xe5\x85\x81\xe8\xae\xb8\xe8\xae\xbf\xe9\x97\xae\xe5\xae\xa1\xe6\x89\xb9\xe7\xae\xa1\xe7\x90\x86\xe6\x8e\xa5\xe5\x8f\xa3"}'
  [PASS] A5 管理员 approve（不立即执行）  b'{"approval":{"api_key_name":"ai-appr","approver":"local","connection_id":"c10","created_at_ms":1797703371198,"decided_at_ms":1797703371202,"error":"","executed_at_ms":0,"guard_rule":"","id":1,"note":"\xe5\x90\x8c\xe6\x84\x8f","reason":"AI'
  [PASS] A5 approve 未执行 SQL（备注未变）
  [PASS] A5 执行已批准的 SQL  b'{"approval":{"api_key_name":"ai-appr","approver":"local","connection_id":"c10","created_at_ms":1797703371198,"decided_at_ms":1797703371202,"error":"","executed_at_ms":1797703371597,"guard_rule":"","id":1,"note":"\xe5\x90\x8c\xe6\x84\x8f",'
  [PASS] A5 执行结果生效
  [PASS] A5 已执行申请不可重复执行 → bad_state  b'{"code":"bad_state","error":"\xe5\x8f\xaa\xe6\x9c\x89 approved \xe7\x8a\xb6\xe6\x80\x81\xe5\x8f\xaf\xe4\xbb\xa5\xe6\x89\xa7\xe8\xa1\x8c\xef\xbc\x8c\xe5\xbd\x93\xe5\x89\x8d: executed","ok":false}'
  [PASS] A5 危险 SQL approve+execute 成功  b'{"approval":{"api_key_name":"ai-appr","approver":"local","connection_id":"c10","created_at_ms":1797703371200,"decided_at_ms":1797703371604,"error":"","executed_at_ms":1797703371637,"guard_rule":"delete_without_where","id'
  [PASS] A5 危险 SQL 执行结果生效
  [PASS] A5 驳回申请  b'{"approval":{"api_key_name":"ai-appr","approver":"local","connection_id":"c10","created_at_ms":1797703371642,"decided_at_ms":1797703371644,"error":"","executed_at_ms":0,"guard_rule'
  [PASS] A5 rejected 申请不可执行 → bad_state  b'{"code":"bad_state","error":"\xe5\x8f\xaa\xe6\x9c\x89 approved \xe7\x8a\xb6\xe6\x80\x81\xe5\x8f\xaf\xe4\xbb\xa5\xe6\x89\xa7\xe8\xa1\x8c\xef\xbc\x8c\xe5\xbd\x93\xe5\x89\x8d: rejected","ok":false}'
  [PASS] A5 rejected 未改库
  [PASS] A5 MCP 查询审批状态  {'approver': 'local', 'error': '', 'guard_rule': '', 'id': 1, 'note': '同意', 'ok': True, 'result_summary': 'affected_rows=1 rows=0', 'risk': 'low', 'sql': "UPDAT

[A6] 审计与历史回放
  [PASS] A6 审计列表 ok 且包含核心动作  ['api_key_denied', 'approval_approve', 'approval_execute', 'approval_reject', 'approval_request', 'guard_blocked', 'login', 'mcp_query', 'query', 'terminal_exec']
  [PASS] A6 audit.jsonl 权限 0600
  [PASS] A6 action 过滤 guard_blocked  8
  [PASS] A6 ok=false 过滤
  [PASS] A6 limit 截断与 next_before_id  {'count': 2, 'entries': [{'action': 'query', 'actor': 'local', 'actor_type': 'local', 'code': '', 'connection_id': 'c10', 'detail': '', 'elapsed_ms': 0, 'error': '', 'id': 82, 'ok'
  [PASS] A6 /api/audit/replay 历史回放成功  b'{"ok":true,"replayed_id":82,"executed":true,"sql":"SELECT note FROM users WHERE id=1","masked":false,"result":{"ok":true,"truncated":false,"elapsed_ms":0,"affected_rows":1,"columns":[{"name":"note","type":"text","type_na'
  [PASS] A6 replay execute=false 只返回 SQL  b'{"executed":false,"ok":true,"replayed_id":82,"sql":"SELECT note FROM users WHERE id=1"}'
  [PASS] A6 replay 不存在记录 → 404  b'{"ok":false,"error":"\xe5\xae\xa1\xe8\xae\xa1\xe8\xae\xb0\xe5\xbd\x95\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8"}'
  [PASS] A6 无权限 Key 不可回放 → 403  b'{"ok":false,"code":"forbidden","error":"API Key \xe4\xb8\x8d\xe5\x85\x81\xe8\xae\xb8\xe8\xae\xbf\xe9\x97\xae\xe8\xaf\xa5\xe7\xae\xa1\xe7\x90\x86\xe6\x8e\xa5\xe5\x8f\xa3"}'

[A7] 认证开启后 API Key / MCP 与管理隔离
  [PASS] A7 启用认证  b'{"auth_enabled":true,"config":{"active_template":"uv_ai_tmpl","auth_enabled":true,"guard_block_delete_without_where":true,"guard_block_drop_'
  [PASS] A7 无令牌访问 API → 401  b'{"ok":false,"code":"unauthorized","error":"\xe9\x9c\x80\xe8\xa6\x81\xe8\xae\xa4\xe8\xaf\x81\xe4\xbb\xa4\xe7\x89\x8c\xef\xbc\x88Authorization: Bearer <token>\xef\xbc\x89"}'
  [PASS] A7 认证开启后 API Key 仍可调 MCP  {'affected_rows': 1, 'columns': [{'name': 'phone', 'type': 'text'}], 'elapsed_ms': 0, 'masked': False, 'ok': True, 'rows': [['13396639333']]}
  [PASS] A7 API Key 不可管理 API Key → 403 forbidden  b'{"ok":false,"code":"forbidden","error":"API Key \xe4\xb8\x8d\xe5\x85\x81\xe8\xae\xb8\xe8\xae\xbf\xe9\x97\xae\xe8\xaf\xa5\xe7\xae\xa1\xe7\x90\x86\xe6\x8e\xa5\xe5\x8f\xa3"}'
  [PASS] A7 管理员密码登录  b'{"auth_enabled":true,"ok":true,"token":"f147411b714f2b418a49512a6c34321f9985a90332aa96afebdc7d28df35ec58","user":{"custom_permissions":false,"permissions":["dat'
  [PASS] A7 管理员令牌可管理 API Key  b'{"count":7,"keys":[{"allowed_connections":["c10"],"allowed_schemas":[],"created_at_ms":1797703371121,"enabled":true,"expires_at_ms":0,"key_p'
  [PASS] A7 关闭认证恢复  b'{"auth_enabled":false,"config":{"active_template":"uv_ai_tmpl","auth_enabled":false,"guard_block_delete_without_where":true,"guard_block_dro'

PASS 98  FAIL 0

```

## tests/tools/check_routes_docs.py（RC=0，OK 54 个路由族与 README 一致）

```text
OK 54 个路由族与 README 一致

```

## 无头浏览器验收（RC=0，BROWSER PASS 23 FAIL 0）

```text
  [PASS] B1 本机登录页显示账号密码 + 本地 local 登录按钮
  [PASS] B1 账号密码表单始终显示  {'user': True, 'pass': True, 'local': True, 'disabledHint': False, 'localText': '本地 local 登录（超级管理员）', 'cardText': 'uvcat\n数据库工作台 v0.14\n登录 uvcat\n\n登录后即可访问数据库工作台\n\n用户名\n密码\n记住用户名\n中文 · 浏览器语言自动识别\n登录\n或\n本地 local 登录（超级管理员）\n\n仅本机回环地址可用；以 local / admin 身份直接进入工作台。\n\n使用 uvcat 账号登录；若忘记密码，请联系管理员在「用户角色」中重置。'}
  [PASS] B1 local 按钮文案含本地 local 登录  本地 local 登录（超级管理员）
  [PASS] B1 开启时不显示已关闭提示  {'user': True, 'pass': True, 'local': True, 'disabledHint': False, 'localText': '本地 local 登录（超级管理员）', 'cardText': 'uvcat\n数据库工作台 v0.14\n登录 uvcat\n\n登录后即可访问数据库工作台\n\n用户名\n密码\n记住用户名\n中文 · 浏览器语言自动识别\n登录\n或\n本地 local 登录（超级管理员）\n\n仅本机回环地址可用；以 local / admin 身份直接进入工作台。\n\n使用 uvcat 账号登录；若忘记密码，请联系管理员在「用户角色」中重置。'}
  [PASS] B2 点击本地 local 登录进入工作台并保存 token
  [PASS] B2 本地登录 token 非空
  [PASS] B2 工作台已渲染（存在模块列表/停靠区）
  [PASS] B2 /api/auth/me 为 local/admin  {'auth_enabled': True, 'authenticated': True, 'is_local_request': True, 'local_login_enabled': True, 'ok': True, 'permissions': ['data:real', 'data:edit', 'ddl:create', 'ddl:alter', 'ddl:drop', 'ddl:maintenance', 'mask:manage', 'security:manage', 'approval:request', 'terminal.execute'], 'role': 'admin', 'user': {'permissions': ['data:real', 'data:edit', 'ddl:create', 'ddl:alter', 'ddl:drop', 'ddl:maintenance', 'mask:manage', 'security:manage', 'approval:request', 'terminal.execute'], 'role': 'admin', 'username': 'local'}, 'username': 'local'}
  [PASS] B3 可从模块列表打开用户角色并显示开关
  [PASS] B3 checkbox 已勾选且展示说明文字  {'checked': True, 'authChecked': True, 'hint': '登录页始终生效（未登录不能进入工作台）。关闭「允许本地 local 直接登录」后，本机也只能使用账号密码登录；关闭前必须保留至少一个启用且具有管理权限（如 admin / security:manage）的用户，否则后端会拒绝并保持原配置。'}
  [PASS] B4 关闭被拒时 checkbox 回滚为开启  {'checked': True, 'err': '关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户（HTTP 400）'}
  [PASS] B4 页面显示后端防锁死原文  关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户（HTTP 400）
  [PASS] B4 后端配置仍为 local_login_enabled=true  {'auth_enabled': True, 'config': {'active_template': '', 'auth_enabled': True, 'guard_block_delete_without_where': True, 'guard_block_drop_database': True, 'guard_block_system_settings': True, 'guard_block_truncate': True, 'guard_block_update_without_where': True, 'guard_enabled': False, 'local_login_enabled': True, 'privacy_mode': False}, 'local_login_enabled': True, 'ok': True}
  [PASS] B4 创建浏览器验收用 admin 用户  {'created': True, 'ok': True, 'token': '7bd8e8f0b2c87c13daa25b99f84ed79c1d9b949296dd3b76bc9b722108f756c0', 'user': {'created_at_ms': 1797703413204, 'custom_permissions': False, 'enabled': True, 'has_password': True, 'permissions': ['data:real', 'data:edit', 'ddl:create', 'ddl:alter', 'ddl:drop', 'ddl:maintenance', 'mask:manage', 'security:manage', 'approval:request', 'terminal.execute'], 'role': 'admin', 'username': 'browser_admin'}}
  [PASS] B5 勾选取消后保存成功且后端配置 false  {'auth_enabled': True, 'config': {'active_template': '', 'auth_enabled': True, 'guard_block_delete_without_where': True, 'guard_block_drop_database': True, 'guard_block_system_settings': True, 'guard_block_truncate': True, 'guard_block_update_without_where': True, 'guard_enabled': False, 'local_login_enabled': False, 'privacy_mode': False}, 'local_login_enabled': False, 'ok': True}
  [PASS] B5 关闭后旧 local token 立即失效 → 401  {'ok': False, 'code': 'unauthorized', 'error': '无效的令牌 / API Key'}
  [PASS] B6 关闭后刷新登录页只显示账号密码（无 local 按钮）  {'user': True, 'pass': True, 'local': False, 'disabledHint': True, 'hintText': '本地 local 直接登录已关闭，请使用账号密码登录。'}
  [PASS] B6 本地请求显示已关闭说明  {'user': True, 'pass': True, 'local': False, 'disabledHint': True, 'hintText': '本地 local 直接登录已关闭，请使用账号密码登录。'}
  [PASS] B7 关闭 local 登录后账号密码登录成功  {'auth_enabled': True, 'authenticated': True, 'is_local_request': True, 'local_login_enabled': False, 'ok': True, 'permissions': ['data:real', 'data:edit', 'ddl:create', 'ddl:alter', 'ddl:drop', 'ddl:maintenance', 'mask:manage', 'security:manage', 'approval:request', 'terminal.execute'], 'role': 'admin', 'user': {'permissions': ['data:real', 'data:edit', 'ddl:create', 'ddl:alter', 'ddl:drop', 'ddl:maintenance', 'mask:manage', 'security:manage', 'approval:request', 'terminal.execute'], 'role': 'admin', 'username': 'browser_admin'}, 'username': 'browser_admin'}
  [PASS] B8 重新开启 local 登录（账号密码管理员）  {'auth_enabled': True, 'config': {'active_template': '', 'auth_enabled': True, 'guard_block_delete_without_where': True, 'guard_block_drop_database': True, 'guard_block_system_settings': True, 'guard_block_truncate': True, 'guard_block_update_without_where': True, 'guard_enabled': False, 'local_login_enabled': True, 'privacy_mode': False}, 'local_login_enabled': True, 'ok': True}
  [PASS] B8 清理浏览器验收用户  {'ok': True, 'removed': True, 'username': 'browser_admin'}
  [PASS] B9 重新开启后本机登录页再次显示 local 按钮
  [PASS] B10 非本机来源登录页不显示 local 按钮  {'local': False, 'disabledHint': False, 'user': True}

BROWSER PASS 23 FAIL 0

```

## 旧 security.json 兼容（缺少 local_login_enabled 字段）

```text
### old security.json compatibility (missing local_login_enabled)
GET /api/auth/me => {"auth_enabled":false,"authenticated":false,"is_local_request":true,"local_login_enabled":true,"ok":true}
POST /api/query no token => HTTP 401 {"ok":false,"code":"unauthorized","error":"需要认证令牌（Authorization: Bearer <token>）"}
POST /api/auth/local-login => {'ok': True, 'auth_enabled': True, 'local_login_enabled': True} user= local admin token_len= 64

```

## 非本机来源拒绝

```text
### 非本机来源 local-login（经 LAN IP 192.168.2.112 访问临时实例）
$ curl -s -o /tmp/nonlocal_final.out -w "HTTP %{http_code}\n" -X POST -H 'Content-Type: application/json' -d '{}' http://192.168.2.112:19831/api/auth/local-login
HTTP 403
{"code":"not_local_request","error":"仅本机回环地址（127.0.0.1 / ::1 / localhost）允许本地 local 直接登录","ok":false}

$ curl -s http://192.168.2.112:19831/api/auth/me
{"auth_enabled":true,"authenticated":false,"is_local_request":false,"local_login_enabled":true,"ok":true}
```
