# uvcat 打包与发布说明

本目录包含 uvcat v0.3.9 的可复现打包脚本与安装包定义：

- `linux/build_linux.sh`：构建 Linux x86_64 便携 tar.gz、`.deb`、`.rpm` 与 `sha256sums.txt`
- `linux/uvcat-run`：Linux 启动脚本（设置 `LD_LIBRARY_PATH` / `MARIADB_PLUGIN_DIR`，默认 `--web-root` 指向自带前端）
- `linux/uvcat.service`：systemd 单元（默认不启用）
- `linux/nfpm.yaml.in`：nfpm 打包配置模板
- `windows/build_windows.sh`：交叉编译 Windows x64 可执行文件，生成绿色 zip 与 Inno Setup 安装包
- `windows/toolchain-mingw64.cmake`：MinGW-w64 交叉编译 CMake toolchain 文件
- `windows/build_windows_win7.sh`：使用 MinGW-w64 GCC 8.1（Wine 包装）+ Windows 7 floor 构建 Windows x64 Win7 变体 zip 与 Inno Setup 6.2.2 安装包
- `windows/build_libuvcpp_win7.sh`：以 v1.16.0 源码重建启用数据库模块的 libuvcpp Win7 依赖
- `windows/toolchain-mingw64-win7.cmake` / `windows/wine-mingw-wrapper.py`：GCC 8.1 Windows 原生工具链的 Wine CMake toolchain 与参数转换包装
- `windows/uvcat-run.bat`：Windows 启动脚本
- `windows/uvcat.iss`：Inno Setup 安装向导脚本（`MinVersion=6.1sp1`）
- `windows/WINDOWS-NOTES.txt` / `windows/WINDOWS-NOTES-win7.txt`：Windows 现代版与 Win7 变体的功能范围、DLL 与限制说明

所有构建产物输出到仓库根目录的 `dist/`。

## 自动发布（GitHub Actions）

推送版本 tag（`v*`，如 `v0.3.9`）时会自动触发发布工作流；也可以在 Actions 页面手动运行 `Release` 工作流并填写已存在的 tag 进行补发或重跑。tag 指向的提交中 `VERSION` 应与 tag 去掉前缀 `v` 后的版本一致。

工作流会构建并汇总 Linux（tar.gz / deb / rpm / `sha256sums.txt`）、Windows x64（zip / setup.exe）与 Windows 7 SP1 x64（zip / setup.exe）全部产物及 `sha256sums-windows.txt`，随后自动创建或更新该 tag 对应的 GitHub Release 并上传全部资产；已存在 Release 时会覆盖同名资产，不会创建或移动 tag。

## Linux

### 构建

前置条件：

1. 已按根目录 `README.md` 的「快速开始」准备好 libuvcpp 与各数据库客户端库，并完成 `build/uvcat` 的构建（脚本检测到缺失时会尝试用 CMake 构建）。
2. `third_party/mysql-client/lib`（含 `libmariadb3/plugin`）与本机 `~/.local/opt/{pg,odbc,mongo,sqlite}-client/lib` 可按实际环境存在；脚本会从 `build/CMakeCache.txt` 读取 `UVCPP_ROOT` 并把上述目录加入 `ldd` 搜索路径。
3. 打包所需的 `nfpm` 由脚本自动下载到 `/tmp/uvcat-packaging-tools`，不依赖全局安装。

执行：

```bash
./packaging/linux/build_linux.sh
```

产物（版本取自根目录 `VERSION`）：

- `dist/uvcat-0.3.9-linux-x86_64.tar.gz`
- `dist/uvcat_0.3.9_amd64.deb`
- `dist/uvcat-0.3.9-1.x86_64.rpm`
- `dist/sha256sums.txt`

便携包布局：`bin/uvcat`、`bin/uvcat-verify`、`bin/uvcat-run`、`web/`、`lib/`（含 MySQL 客户端插件 `lib/mariadb/plugin/`）、`README.md`、`CHANGELOG.md`、`LICENSE`。
脚本通过 `ldd` 收集非 glibc 依赖库并按 soname 放入 `lib/`；glibc 自身（`libc`/`libm`/`libdl`/`libpthread`/`librt`/`libresolv`/`ld-linux`）不打包。

### 运行与安装

便携 tar.gz：

```bash
tar -xzf uvcat-0.3.9-linux-x86_64.tar.gz -C /opt/uvcat
/opt/uvcat/bin/uvcat-run --port 8730 --bind 127.0.0.1
```

默认监听 `127.0.0.1:8730`，浏览器打开 <http://127.0.0.1:8730/>，本机回环可使用登录页的 local 登录。
`uvcat-run` 会把 `--web-root` 默认指向包内 `web/`，传入的其他参数（`--port`、`--bind`、`--data-dir` 等）原样透传给 `uvcat`；显式传入 `--web-root` 时覆盖默认值。

Debian / Ubuntu：

```bash
sudo apt install ./uvcat_0.3.9_amd64.deb
# 手动前台运行
uvcat --port 8730 --bind 127.0.0.1
```

RHEL / Fedora / openSUSE：

```bash
sudo dnf install ./uvcat-0.3.9-1.x86_64.rpm
# 或 sudo zypper install ./uvcat-0.3.9-1.x86_64.rpm
```

deb / rpm 安装布局：

- `/opt/uvcat/bin/{uvcat,uvcat-run,uvcat-verify}`
- `/opt/uvcat/web/`
- `/opt/uvcat/lib/`（含 `mariadb/plugin/`）
- `/usr/bin/uvcat -> /opt/uvcat/bin/uvcat-run`
- `/etc/systemd/system/uvcat.service`（安装后默认不启用）

### systemd 服务

单元默认参数：`--port 8730 --web-root /opt/uvcat/web --data-dir /var/lib/uvcat --bind 127.0.0.1`，并声明 `StateDirectory=uvcat` 自动创建 `/var/lib/uvcat`。

```bash
sudo systemctl daemon-reload
sudo systemctl enable --now uvcat
systemctl status uvcat
```

修改监听端口/地址或运行用户时，使用 systemd drop-in 覆盖并用 `systemctl edit uvcat` 配置，例如：

```ini
[Service]
User=uvcat
Group=uvcat
ExecStart=
ExecStart=/usr/bin/uvcat --port 8730 --web-root /opt/uvcat/web --data-dir /var/lib/uvcat --bind 127.0.0.1
```

（若改用非 root 用户，请先创建该用户并保证其可读写 `/var/lib/uvcat`；端口 <1024 需要相应权限。）

### 卸载

```bash
# Debian / Ubuntu
sudo systemctl disable --now uvcat 2>/dev/null || true
sudo apt remove uvcat
# 如需连同数据一起删除：sudo rm -rf /var/lib/uvcat

# RHEL / Fedora
sudo systemctl disable --now uvcat 2>/dev/null || true
sudo dnf remove uvcat
# 如需连同数据一起删除：sudo rm -rf /var/lib/uvcat

# 便携包：停止进程后直接删除解压目录
```

## Windows x64

### 构建

`packaging/windows/build_windows.sh` 在 Linux 主机上交叉编译原生 Windows x64 可执行文件并编译 Inno Setup 安装包：

1. MinGW-w64 交叉工具链：默认读取 `/tmp/mingw64-root`（可用 `MINGW64_ROOT` 指定）；缺失时脚本通过 `apt-get download` 下载并解压 `g++-mingw-w64-x86-64-posix` 等 `.deb` 到该目录，无需 root。
2. libuvcpp `1.16.0` `mingw-x64` 预编译包：自动下载（优先代理地址，失败回退 GitHub release）并校验 zip 可解压。
3. Inno Setup `6.7.4`：自动下载安装器并用 `wine` 静默安装到 `/tmp/innosetup`，随后调用 `ISCC.exe` 编译 `windows/uvcat.iss`。

需要主机具备：`cmake`、`ninja`、`curl`、`unzip`、`zip`、`objdump`、`pkg-config`、`wine`。

```bash
./packaging/windows/build_windows.sh
```

产物（普通 Windows x64，基于 libuvcpp 1.16.0 mingw-x64，UCRT）：

- `dist/uvcat-0.3.9-windows-x64.zip`（绿色版）
- `dist/uvcat-0.3.9-windows-x64-setup.exe`（Inno Setup 6.7.4 安装向导）
- 随包附带完整非系统运行时 DLL：`libuvcpp.dll`、`libwinpthread-1.dll`（C++ 运行时与 libgcc 静态链接；脚本递归检查 PE 导入闭包，缺失即报错）

### Windows 7 SP1 x64 变体（GCC 8.1）

Windows 7 变体使用 Windows 原生 MinGW-w64 GCC 8.1（x86_64-posix-seh，通过 Wine 包装调用），编译选项固定 `-D_WIN32_WINNT=0x0601 -DWINVER=0x0601`，并链接以同一 Windows 7 floor 构建、启用数据库模块和静态 zlib/libuv 的 libuvcpp 1.16.0。官方 v1.16.0 的 `uvcpp-win7-x64-mingw64.zip` 资产关闭了 DB 模块（无 `include/db` 与 `uvcpp_db` 导出，且早期资产动态依赖 `zlib1__.dll`），因此 `build_libuvcpp_win7.sh` 从 v1.16.0 tag 源码重建依赖，产物不含 `zlib1__.dll`。

前置条件：GCC 8.1 工具链解压在 `/tmp/win7tool/mingw64`（`WIN7_TOOL_ROOT` 可覆盖），主机有 `7z`（`SEVENZIP` 可覆盖）与 `wine`；首次构建会自动下载 OpenSSL 1.1.1w、MSYS2 头文件包（仅编译期使用）与 SQLite amalgamation。

```bash
# 可选：单独重建 libuvcpp Win7 依赖到 /tmp/libuvcpp-win7-install
./packaging/windows/build_libuvcpp_win7.sh
# 构建 uvcat Win7 产物（缺失或未启用 DB 的 libuvcpp 会自动触发重建）
./packaging/windows/build_windows_win7.sh
```

产物：

- `dist/uvcat-0.3.9-windows-x64-win7.zip`（绿色版，含 `libuvcpp.dll`、`libuv.dll`、`libwinpthread-1.dll`）
- `dist/uvcat-0.3.9-windows-x64-win7-setup.exe`（Inno Setup 6.2.2，仍支持 Win7；`MinVersion=6.1sp1`）
- `dist/sha256sums-windows.txt`（汇总全部 Windows 产物）

Win7 包要求 Windows 7 SP1 x64 或更高版本；安装器与 `uvcat.exe` / `uvcat-verify.exe` / `libuvcpp.dll` / `libuv.dll` 均检查不得导入 Win8+/Win10-only API（`GetSystemTimePreciseAsFileTime` / `SetThreadDescription` / `GetDpiForWindow` / `CreateFile2`），且 `libuvcpp.dll` 不得导入 `zlib1*.dll`。安装向导仍为欢迎 → 目录 → 安装 → 完成，默认 `%LOCALAPPDATA%\uvcat`，可选桌面快捷方式/开机启动/完成后启动并打开 <http://127.0.0.1:8730/>。

Win7 变体的 libuvcpp 实际启用能力（`uvcpp_config.h`：`UVCPP_DB_ENABLE=1`、`UVCPP_DB_RUNTIME_LOAD=1`、`UVCPP_TARGET_WINVER=0x0601`）：

- 数据库后端：SQLite 静态内置（`UVCPP_DB_SQLITE_ENABLE=1`）；MySQL/MariaDB、PostgreSQL、ODBC、MongoDB、Oracle 后端编译在内（各自 `UVCPP_DB_*_ENABLE=1`），客户端库在运行时加载，需目标机安装对应客户端 DLL / ODBC 驱动，否则连接返回 `NO_DRIVER`/unsupported；Redis 内置（`UVCPP_REDIS_ENABLE=1`）。
- Web：HTTP/HTTPS、WebSocket、静态服务、gzip、WebApp、OpenSSL 1.1.1w、zlib、libuv 1.40.0（`UVCPP_WEBAPP_ENABLE=1`、`UVCPP_OPENSSL_ENABLE=1`、`UVCPP_ZLIB_ENABLE=1`）。
- 该 GCC 8.1 / Win7 配置未编译：Brotli、HTTP/2、HTTP/3/QUIC、C API、ORM、WSDL/SOAP、yyjson、内存池（对应宏为 0）。普通 Windows x64 版 libuvcpp 1.16.0 则包含这些模块（HTTP/2、HTTP/3/QUIC、Brotli、C API、ORM、WSDL、yyjson、内存池均开启）。

### 运行与安装

绿色版：解压后运行 `uvcat-run.bat --port 8730` 或 `uvcat.exe --port 8730 --web-root web`。

安装包：双击 `uvcat-0.3.9-windows-x64-setup.exe`，按向导「欢迎 → 选择安装目录 → 安装 → 完成」操作：

- 默认安装到 `%LOCALAPPDATA%\uvcat`，普通用户无需管理员权限；
- 可选任务：创建桌面快捷方式、开机自动启动（写入当前用户 `Run` 注册表项）；
- 完成页可选启动 uvcat 并打开 <http://127.0.0.1:8730/>；
- 默认监听 `127.0.0.1:8730`，默认数据目录 `%LOCALAPPDATA%\uvcat-data`；
- 安装目录包含 `uvcat.exe`、`uvcat-verify.exe`、`uvcat-run.bat`、`web/`、`libuvcpp.dll`、`libwinpthread-1.dll`、`README.md`、`CHANGELOG.md`、`LICENSE`、`WINDOWS-NOTES.txt` 以及卸载器 `unins000.exe`。

#### 安装为 Windows 服务（开机自动启动）

安装向导的「服务选项」中有「安装为 Windows 服务（开机自动启动，需要管理员权限）」勾选项（默认不勾选；普通 Windows x64 与 Win7 SP1 变体均支持）：

- 勾选后，安装程序在文件复制完成后通过 UAC 提权执行
  `uvcat.exe --service-install --port 8730 --bind 127.0.0.1 --web-root "<安装目录>\web" --data-dir "<ProgramData>\uvcat"`，
  注册名为 `uvcat` 的真正 Windows 服务：启动类型为自动启动，异常退出后 5 秒自动重启（失败计数每天重置），并立即启动服务；安装结束即可访问 <http://127.0.0.1:8730/>。服务运行日志写入 `%ProgramData%\uvcat\service.log`，安装/卸载诊断日志写入 `%ProgramData%\uvcat\service-setup.log`。
- 勾选服务时会跳过「开机时自动启动 uvcat（当前用户）」的自启项与完成页的 `uvcat-run.bat` 启动项，避免与系统服务重复启动造成端口冲突；桌面 / 开始菜单快捷方式在检测到 `uvcat` 服务正在运行时直接打开 <http://127.0.0.1:8730/>，在服务已安装但未运行时提示通过 `services.msc` 或管理员执行 `sc start uvcat` 启动。
- 服务模式下服务数据（连接、设置、历史等）位于 `%ProgramData%\uvcat`，与普通用户模式的 `%LOCALAPPDATA%\uvcat-data` 相互独立；服务默认以 LocalSystem 身份运行。
- 需要手动管理服务时（管理员命令提示符）：

  ```bat
  :: 安装/更新服务并启动（自动启动 + 异常退出 5 秒后恢复）
  "C:\Users\<用户>\AppData\Local\uvcat\uvcat.exe" --service-install --port 8730 --bind 127.0.0.1 --web-root "C:\Users\<用户>\AppData\Local\uvcat\web" --data-dir "C:\ProgramData\uvcat"

  :: 停止并删除服务（服务不存在时也返回成功）
  "C:\Users\<用户>\AppData\Local\uvcat\uvcat.exe" --service-uninstall

  :: 查看/控制服务
  sc query uvcat
  sc stop uvcat
  sc start uvcat
  ```

  服务进程本身由 SCM 以 `uvcat.exe --service-run --port ... --bind ... --web-root ... --data-dir ...` 方式拉起，不会打开控制台窗口。`--service-install` / `--service-uninstall` 需要管理员权限（非管理员执行时会给出明确提示并返回非 0 退出码）；`--service-run` 仅由 Windows 服务管理器调用，手动从命令行启动会报 `StartServiceCtrlDispatcherW` 失败并退出。服务模式下设置页的「重启服务」接口返回 `501 unsupported`（请用 `sc stop uvcat` / `sc start uvcat` 或 `services.msc` 重启服务）。

### 卸载

在「Windows 设置 → 应用」中找到 `uvcat` 卸载，或运行安装目录中的 `unins000.exe`。若曾勾选安装为 Windows 服务，卸载程序会在删除文件前通过 UAC 提权执行 `uvcat.exe --service-uninstall`，停止并删除 `uvcat` 服务（未安装服务时不会触发提权）。用户数据目录 `%LOCALAPPDATA%\uvcat-data` 与服务数据目录 `%ProgramData%\uvcat` 不会自动删除，如需清理请手动删除。

### Windows 构建限制

完整列表见 `windows/WINDOWS-NOTES.txt`。以下依赖 POSIX 进程/原始套接字的功能在 Windows 构建中返回明确的 unsupported 错误：

- 终端命令执行
- SSH 隧道
- HTTP CONNECT / SOCKS5 代理隧道
- 外部工具官方格式备份/还原（`mysqldump` / `pg_dump` / `mongodump` / `expdp` 等；内部 `.uvb` / `.nb3` 归档备份与 `uvcat-verify.exe` 可用）
- 设置页的服务重启自切换
- 外部子进程任务的暂停/恢复信号控制

核心 Web 服务、登录与权限、配置/历史/连接等存储、静态前端以及 libuvcpp 提供的数据库后端随 `libuvcpp.dll` 一并提供。普通 Windows x64 包依赖系统 `msvcrt.dll` 与 UCRT（Windows 10 及以上自带），随包附带 `libuvcpp.dll` 与 `libwinpthread-1.dll`；Win7 变体只依赖 Win7 系统 DLL（`msvcrt.dll` 等），随包附带 `libuvcpp.dll`、`libuv.dll` 与 `libwinpthread-1.dll`，无需 UCRT 或 `zlib1__.dll`。

### Linux libuvcpp 版本

Linux 打包脚本默认 `UVCPP_ROOT=~/.local/opt/libuvcpp/1.16.0`（若 `build/CMakeCache.txt` 已指定 `UVCPP_ROOT` 则沿用缓存值）；产物 `lib/libuvcpp.so.1` 与 `~/.local/opt/libuvcpp/1.16.0/lib/libuvcpp.so.1.16.0` 的 SHA-256 一致（`de6aad46ec2d063e2948a739327a9793e3e14c9f11349f06d226078415ad3064`）。

## Windows 客户端库策略

- 安装包与便携包根目录随附 MySQL/MariaDB 客户端库 `libmariadb.dll`（MariaDB Connector/C 3.4.11，SChannel TLS，认证插件静态编入；来源与许可见 `windows/third_party/`）与 PostgreSQL 客户端库 `libpq.dll` + `libssl-4-x64.dll`、`libcrypto-4-x64.dll`、`libintl-8.dll`、`libiconv-2.dll`。
- MongoDB（`mongoc-1.0.dll` / `bson-1.0.dll`）、Oracle Instant Client（`oci.dll`）、SQL Server ODBC 驱动不打包，需要系统已安装。`uvcat.exe` 启动时会自动搜索常见安装目录（`%ProgramFiles%\PostgreSQL\*\bin`、`%ProgramFiles%\MySQL\*`、`%ProgramFiles%\MariaDB*`、`%ProgramFiles%\MongoDB\*`、`%ORACLE_HOME%\bin`、`C:\oracle\*\bin`、`C:\instantclient*`、`C:\msys64\*\bin`、`%VCPKG_ROOT%\installed\x64-windows\bin` 等），并通过 `UVCPP_DB_*_LIBRARY` 与 PATH 让运行时加载器找到；
- 找不到时 `/api/connections/open` 的错误信息会追加 Windows 配置指引（环境变量名、放置目录、官方下载 URL）。
