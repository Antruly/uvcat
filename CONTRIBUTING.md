# 参与 uvcat

## 环境

- CMake ≥ 3.20、C++20 编译器（g++ 12+ / clang 15+）
- libuvcpp（DB + Web 模块）+ nlohmann/json（`nlohmann-json3-dev`）
- 测试要用的数据库：MySQL 8.x、PostgreSQL 14+、SQLite、Redis、MongoDB；
  可选 SQL Server 2022、Oracle 19c（ODBC 驱动 + Instant Client）

## 分支与提交

- 从 `master` 切分支：`feat/<短描述>`、`fix/<短描述>`、`docs/<短描述>`
- 提交信息用祈使句、说清「改了什么 + 为什么」，一次提交一件事
- 不要提交 `build*/`、`data/`、任何本地配置或凭据

## 本地门禁（提交前必须全过）

```bash
cmake --build build -j 8
./scripts/run-ci-tests.sh        # 或 ./scripts/run-all-tests.sh（本机全量）
python3 tests/tools/check_routes_docs.py
```

测试夹具与凭据约定见 [`docs/TESTING.md`](docs/TESTING.md)；`run-all-tests.sh`
会自动纳入全部 `scripts/verify_*.py`，无需手工启动 8730 服务。

## 新增一个接口

1. 在 `src/server.cpp` 里注册路由，保持现有风格（`app_.post("/api/...", ...)` 或 `register_*_routes()`）
2. 服务层不要阻塞事件循环：数据库调用走工作线程
3. 写 `scripts/verify_<名字>.py`，打印 `PASS n FAIL m`，失败打印响应原文
4. 把脚本加进 `scripts/run-all-tests.sh` 与 `scripts/run-ci-tests.sh`（依依赖决定）
5. 更新 `README.md` 的 API 分组与 `docs/GAPS.md` 的状态
6. `python3 tests/tools/check_routes_docs.py` 必须通过（它检查 README 是否漏了新路由）

## 新增一个后端

1. 实现 `DbSession` 与 `MetadataProvider`（`include/uvcat/db/`）
2. 在 `make_session()` / `make_metadata_provider()` 各加一个 case
3. 能力位（`DbCapability`）如实申报，不要声称不支持的
4. 加 `scripts/verify_<backend>.py` 并进套件

## 风格

- 错误处理用返回值/状态，不抛异常穿过服务层
- 注释写「为什么」，不写「做了什么」；中文为主
- 不引入新的第三方运行时依赖（尤其不要为了一个功能拉进一个库）
- 不宣称未经验证的能力：用例没跑过的功能在文档里标 🚧
