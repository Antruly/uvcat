# Windows 安装程序支持安装为 Windows 服务（issue #164）结果

日期：2026-12-20。分支：`feat/windows-service-install`（基线 `master` `2f56ca6`），仅本地提交，未 push / 未建 PR 或 tag；未停止/重启 8730 服务、未改动主工作区。

## 改动文件

- `include/uvcat/config.h`：`AppConfig` 新增 `service_mode`（`--service-run` 设置）。
- `src/config.cpp`：`usage()` 补充 Windows 服务选项；`_WIN32` 下解析 `--service-run`。
- `src/main.cpp`：在 `_setmode` / `parse_config` 之前拦截 `--service-run` / `--service-install` / `--service-uninstall`，交给服务 CLI 入口。
- `include/uvcat/winservice.h`、`src/winservice.cpp`（新增，仅 `_WIN32` 编译）：
  - `--service-run`：`SERVICE_TABLE_ENTRYW` + `ServiceMain`，`RegisterServiceCtrlHandlerExW` 处理 `STOP` / `SHUTDOWN` / `INTERROGATE`；上报 `SERVICE_START_PENDING` → `SERVICE_RUNNING` → `SERVICE_STOPPED`（失败时 `ERROR_SERVICE_SPECIFIC_ERROR` + exit code 1）；无控制台时将 stderr 重定向到 `<data-dir>\service.log`、stdout 丢弃，避免无效 std 句柄；配置仍走 `parse_config`（支持 `--port/--bind/--web-root/--data-dir` 等）；异常捕获，不 abort。
  - `--service-install`：解析 `--port/--bind/--web-root/--data-dir`（默认 `%ProgramData%\uvcat`），构造 `"<exe>" --service-run --port ... --bind ... --web-root "..." --data-dir "..."`，`OpenSCManagerW` / `CreateServiceW`（已存在则 `ChangeServiceConfigW` 更新），服务名/DisplayName `uvcat`、`SERVICE_AUTO_START`、`SERVICE_ERROR_NORMAL`；`ChangeServiceConfig2W` 设置描述 + `SERVICE_CONFIG_FAILURE_ACTIONS`（`SC_ACTION_RESTART` 延迟 5000ms，`dwResetPeriod=86400`）；停止旧实例后 `StartServiceW` 并轮询 `QueryServiceStatus` 等待 `RUNNING`（20 秒超时返回非 0）；诊断同时输出 stderr 与 `<data-dir>\service-setup.log`；非管理员访问被拒绝时明确提示需要管理员与 Win32 错误码。
  - `--service-uninstall`：停止服务（若运行）→ 等待 `STOPPED` → `DeleteService`；服务不存在返回 0（幂等）；权限/其他失败明确报错非 0。
- `src/server.cpp`：`/api/server/restart` 在 Windows 下返回明确 `501 unsupported`（服务模式提示通过 `services.msc` / `sc` 重启；非服务模式提示手动重启），不再静默返回 `restarting:true`。
- `CMakeLists.txt`：`WIN32` 下 `uvcat` 增加 `src/winservice.cpp` 并链接 `advapi32`。
- `packaging/windows/uvcat.iss`：`[Tasks]` 新增 `installservice`（未勾选，描述“安装为 Windows 服务（开机自动启动，需要管理员权限）”，分组“服务选项：”）；`[Registry]` 自启改为 `Tasks: autostart and not installservice`；`[Run]` 控制台启动项加 `Tasks: not installservice`，浏览器项加 `Check: NotServiceSetupFailed`；`[Code]` 在 `CurStepChanged(ssPostInstall)` 中 `ShellExec('runas', uvcat.exe, '--service-install --port 8730 --bind 127.0.0.1 --web-root ... --data-dir {commonappdata}\uvcat', ..., SW_HIDE, ewWaitUntilTerminated, ResultCode)`，失败弹出含退出码与 `service-setup.log` 尾部的错误框；`CurUninstallStepChanged(usUninstall)` 通过注册表检查服务是否存在后 `ShellExec('runas', ..., '--service-uninstall', ...)`。Inno 6.2.2 与 6.7.4 均编译通过。
- `packaging/windows/uvcat-run.bat`：无参数启动时 `sc query uvcat` 检测服务：运行中直接打开 `http://127.0.0.1:8730/`；已安装未运行提示通过 `services.msc` / `sc start uvcat` 启动；未安装保持原有 `uvcat.exe --web-root "%~dp0web" %*`。
- `README.md`、`packaging/README.md`、`packaging/windows/WINDOWS-NOTES.txt`、`packaging/windows/WINDOWS-NOTES-win7.txt`：说明服务勾选项、`--service-install/--service-uninstall/--service-run`、数据目录 `%ProgramData%\uvcat`、日志 `service.log` / `service-setup.log`、快捷方式行为、卸载方式与限制。
- `scripts/verify_windows_service.py`（新增）：静态检查安装脚本/批处理/文档/PE 导入与图标资源（不启动服务、不访问端口）。

## 构建命令与结果

Linux：

```bash
cmake -S . -B build -G Ninja -DUVCPP_ROOT=$HOME/.local/opt/libuvcpp/1.16.0
cmake --build build -j$(nproc)   # rc=0，最后 ninja: no work to do
```

Windows 普通 x64：

```bash
./packaging/windows/build_windows.sh > /tmp/uvcat-win-build2.log 2>&1  # rc=0
# Inno Setup 6.7.4: Successful compile (10.005 sec)
# dist/uvcat-0.2.0-windows-x64-setup.exe
```

Windows 7 SP1 x64（GCC 8.1 + Wine 包装，Inno Setup 6.2.2）：

```bash
./packaging/windows/build_windows_win7.sh > /tmp/uvcat-win7-build2.log 2>&1  # rc=0
# Inno Setup 6.2.2: Successful compile (5.284 sec)
# dist/uvcat-0.2.0-windows-x64-win7-setup.exe
```

两个脚本内置的 DLL 导入闭包检查与 Win7 API 检查均通过。

## 产物与 SHA-256

`dist/sha256sums-windows.txt`（`sha256sum -c` 全部 OK）：

```
79700d1cb25a283f4adbe6e5c8a3f43cba8c727ad6ee80b9ee40fc9267f25a4e  uvcat-0.2.0-windows-x64-setup.exe
49f50e131a88a7a52677f893318ef3b40c4abbec070a93f989faa0f9ecbe2922  uvcat-0.2.0-windows-x64-win7-setup.exe
80b637778ae94ffaa03c80cd58616f6d59efd1285e483a15f5aea9a589498a74  uvcat-0.2.0-windows-x64-win7.zip
20bd7b6582f97eae5628297e33b7ce2e1097fb4177046c58cb51d05b135140e9  uvcat-0.2.0-windows-x64.zip
```

大小：普通 setup 12M / zip 14M；Win7 setup 8.0M / zip 9.6M。

## 静态检查原始输出

`python3 scripts/verify_windows_service.py`：`PASS 37 FAIL 0`（含安装脚本 marker、批处理、文档、两个 `uvcat.exe` 的 `advapi32` 服务 API 导入、无 Win8+ API、`.rsrc` 图标节）。

PE 导入表（`objdump -p`）：

```
build-win/uvcat.exe:  ADVAPI32.dll, KERNEL32.dll, msvcrt.dll, libwinpthread-1.dll, WS2_32.dll, libuvcpp.dll
build-win7/uvcat.exe: libuvcpp.dll, ADVAPI32.dll, KERNEL32.dll, msvcrt.dll, libwinpthread-1.dll, WS2_32.dll
服务符号：ChangeServiceConfig2W / CreateServiceW / DeleteService / RegisterServiceCtrlHandlerExW / StartServiceCtrlDispatcherW
Win8+ API（GetSystemTimePreciseAsFileTime / SetThreadDescription / GetDpiForWindow / CreateFile2）：
  build-win/uvcat.exe OK；build-win7/uvcat.exe OK；
  dist/uvcat-0.2.0-windows-x64-setup.exe OK；dist/uvcat-0.2.0-windows-x64-win7-setup.exe OK
图标：build-win/uvcat.exe 与 build-win7/uvcat.exe 均含 .rsrc 节（图标资源保留）
```

说明：普通包随附的 libuvcpp 1.16.0 mingw-x64 预编译 `libuvcpp.dll` 自身导入 `GetSystemTimePreciseAsFileTime`（该包面向 Windows 10+，原有状态，不在 Win7 API 检查范围内）；Win7 包的所有 exe/DLL 检查均通过。

## Wine 实测（独立前缀 `$HOME/.wine-uvcat-winservice`，测试端口 18731/18732，未使用 8730）

1. 非服务模式（普通包，端口 18731）：
   - `curl http://127.0.0.1:18731/api/health` → `{"ok":true,"service":"uvcat"}`（rc=0），启动日志正常。
2. 非服务模式（Win7 包，端口 18732）：
   - `curl http://127.0.0.1:18732/api/health` → `{"ok":true,"service":"uvcat"}`。
3. `--service-run` 手动从命令行启动（非 SCM）：
   - 退出码 1；`service.log` 记录 `StartServiceCtrlDispatcherW 失败（Win32 错误码 1063: 无法连接服务控制器。）`，进程未崩溃、未等待输入。
4. `--service-install`（普通包，端口 18731）：
   - rc=0；输出创建/更新服务、设置描述与失败恢复策略、启动成功。
   - `wine sc query uvcat`：`STATE : 4 RUNNING`，`WIN32_EXIT_CODE : 0`。
   - `curl http://127.0.0.1:18731/api/health` → `{"ok":true,"service":"uvcat"}`。
   - 注册表 `HKLM\SYSTEM\CurrentControlSet\Services\uvcat`：`Start=0x2`（AUTO_START）、`Type=0x10`、`ErrorControl=0x1`、ImagePath 含 `--service-run --port 18731 --bind 127.0.0.1 --web-root ... --data-dir ...`，Description 已写入。
   - 服务生命周期：`wine sc stop uvcat` → STOP_PENDING → `STATE : 1 STOPPED`，health 连接失败（curl rc=7）；`wine sc start uvcat` → START_PENDING → RUNNING，health 恢复 `{"ok":true,"service":"uvcat"}`。
   - `service.log` 记录启动/收到控制请求 1/停止/已停止，无控制台崩溃。
5. 服务模式下 `/api/server/restart`：
   - `POST /api/auth/local-login` 获取 local token 后 `POST /api/server/restart` → HTTP 501，body `{"code":"unsupported","error":"Windows 服务模式下不支持从设置页重启服务，请通过服务管理器（services.msc）或 sc 命令重启 uvcat 服务","ok":false}`；随后 `sc query` 仍为 `STATE : 4 RUNNING`，health 仍正常。
6. `--service-uninstall`：
   - rc=0，输出“成功: uvcat 服务已停止并删除”；`wine sc query uvcat` rc=36（服务不存在），health 连接失败。
   - 再次执行 rc=0，输出“服务 uvcat 未安装，无需卸载”（幂等）。
7. 错误路径：
   - `--service-install` 指向不存在的 `--web-root`：rc=1，输出“错误: web-root 目录不存在: ...”，未创建服务。
8. Win7 包服务模式（端口 18732）：
   - `--service-install` rc=0；health `{"ok":true,"service":"uvcat"}`；`sc query` `STATE : 4 RUNNING`；`--service-uninstall` rc=0，卸载后 health 连接失败。
9. 批处理语法：`wine cmd /c uvcat-run.bat --help` 退出码 0，透传参数正常（带参数路径不进入服务检测分支；服务检测分支本身因需无参数测试而会启动/打开 8730，未在 Wine 中直接执行）。

## 未验证项（需真实 Windows 环境）

- 真实 Windows 上的 UAC 提权流程（Inno `ShellExec('runas', ...)`、安装器静默/交互式完整安装与卸载、开始菜单/桌面快捷方式）。
- 真实 Windows 服务管理器下的开机自启动、异常退出 5 秒自动恢复（`SERVICE_CONFIG_FAILURE_ACTIONS` 已写入并可在注册表确认，Wine 下的自动恢复时序未作为验收依据）、系统关机 SHUTDOWN 控制、LocalSystem 账户对 `{localappdata}` 安装目录与 `%ProgramData%\uvcat` 的 ACL。
- Windows 7 SP1 真机运行（Wine 使用较新 Windows 版本模拟；Win7 包 API 导入检查通过）。
- 安装器本身带 `installservice` 任务的运行未在 Wine 中执行：其固定使用 8730 端口，为避免触碰本机 18730/8730 约束，只验证了两套 Inno Setup 编译与代码逻辑编译。
