# uvcat v0.1.0 发布打包结果

日期：2026-12-20。仓库基线：`master` / `6196582`，本 worktree 分支 `chore/release-0.1.0-packaging`（含前序提交 `aacbb2f`）。产物保留在本地 `dist/`，未 push、未创建/修改 tag 或 Release、未重启 8730 端口服务。

## 产物与 SHA-256

`dist/sha256sums.txt`（Linux，全部链接 libuvcpp 1.16.0）：

```
0c197da4a25721ddf73ef9e981cba55ee7d0e2cc5c933b26c7c8d3ad30cc859f  uvcat-0.1.0-linux-x86_64.tar.gz
dddd9f97a6e93417932d8b99f261feef3da4dc1c506dd66f3bb255217b0314d9  uvcat_0.1.0_amd64.deb
aa1450d2151e1482828d44a4e9b049313f4181967ade9932dac921ab550bb071  uvcat-0.1.0-1.x86_64.rpm
```

`dist/sha256sums-windows.txt`（普通 Windows x64 + Windows 7 SP1 x64）：

```
cfda24f46e5f2e4b467e753d18b77c6e95d381d804812c23ec4854dc0e19b660  uvcat-0.1.0-windows-x64-setup.exe
45ed5d153fdb3ae0f65d109daf92f9fb4abf17ae333f9f197fc8b96943320ccf  uvcat-0.1.0-windows-x64-win7-setup.exe
3677c69a8af07c1215e12de8eb71aa8e5d0c99f1cbad59075c73dba202ee0ae2  uvcat-0.1.0-windows-x64-win7.zip
30beca607b29712ed5be47920f57608bdb810a796a84b827f957c030715f7512  uvcat-0.1.0-windows-x64.zip
```

`sha256sum -c` 两份校验文件全部 OK。文件大小：Linux tar 17M / deb 17M / rpm 18M；普通 Windows zip 14M / setup 11M；Win7 zip 9.0M / setup 7.5M。

## 一、Linux（libuvcpp 1.16.0）

- `packaging/linux/build_linux.sh` 默认 `UVCPP_ROOT` 已从 `1.15.1` 改为 `~/.local/opt/libuvcpp/1.16.0`（仍优先沿用 `build/CMakeCache.txt` 中的 `UVCPP_ROOT`）。
- `build116/uvcat` 链接复核（`env -u LD_LIBRARY_PATH ldd build116/uvcat`）：

```
libuvcpp.so.1 => /home/zwy/.local/opt/libuvcpp/1.16.0/lib/pkgconfig/../../lib/libuvcpp.so.1
libuv.so.1 => /home/zwy/.local/opt/libuvcpp/1.16.0/lib/pkgconfig/../../lib/libuv.so.1
```

- 三件套内 `libuvcpp.so.1` SHA-256 均等于 `~/.local/opt/libuvcpp/1.16.0/lib/libuvcpp.so.1.16.0` 的 `de6aad46ec2d063e2948a739327a9793e3e14c9f11349f06d226078415ad3064`：tar 解包、deb 提取（`dpkg-deb --fsys-tarfile`）、rpm payload（Python 解析 RPM header + gzip + cpio，`/opt/uvcat/lib/libuvcpp.so.1`）逐一核对一致。
- Linux 包内 `libuvcpp.so.1` 与 `libuv.so.1` 等共享库、MySQL 插件、web 与 systemd 单元沿用前轮布局；本轮只更新脚本默认路径并重新生成 `dist/sha256sums.txt`。

## 二、Windows x64（普通版，libuvcpp 1.16.0 mingw-x64）

产物：`dist/uvcat-0.1.0-windows-x64.zip`、`dist/uvcat-0.1.0-windows-x64-setup.exe`（Inno Setup 6.7.4，`MinVersion=6.1sp1`、默认 `%LOCALAPPDATA%\uvcat`、可选桌面快捷方式/开机启动/完成后启动并打开 `http://127.0.0.1:8730/`）。

zip 内容（不含 `web/`）：`README.md`、`CHANGELOG.md`、`WINDOWS-NOTES.txt`、`uvcat.exe`、`uvcat-verify.exe`、`uvcat-run.bat`、`libuvcpp.dll`、`libwinpthread-1.dll`、`LICENSE`。

PE 导入闭包（`objdump -p`）：

```
uvcat.exe:            KERNEL32.dll msvcrt.dll libwinpthread-1.dll WS2_32.dll libuvcpp.dll
uvcat-verify.exe:     KERNEL32.dll msvcrt.dll libwinpthread-1.dll
libuvcpp.dll:         ADVAPI32.dll bcrypt.dll CRYPT32.dll dbghelp.dll IPHLPAPI.DLL KERNEL32.dll
                      api-ms-win-crt-convert-l1-1-0.dll api-ms-win-crt-environment-l1-1-0.dll
                      api-ms-win-crt-filesystem-l1-1-0.dll api-ms-win-crt-heap-l1-1-0.dll
                      api-ms-win-crt-locale-l1-1-0.dll api-ms-win-crt-math-l1-1-0.dll
                      api-ms-win-crt-private-l1-1-0.dll api-ms-win-crt-runtime-l1-1-0.dll
                      api-ms-win-crt-stdio-l1-1-0.dll api-ms-win-crt-string-l1-1-0.dll
                      api-ms-win-crt-time-l1-1-0.dll api-ms-win-crt-utility-l1-1-0.dll
                      ole32.dll SHELL32.dll USER32.dll USERENV.dll WS2_32.dll
libwinpthread-1.dll:  KERNEL32.dll msvcrt.dll
win-x64-setup.exe:    kernel32.dll comctl32.dll user32.dll oleaut32.dll advapi32.dll
```

- 非系统 DLL 仅 `libuvcpp.dll` 与 `libwinpthread-1.dll`，均已随 zip/setup 放在 exe 同目录；`libuvcpp.dll` 依赖 UCRT（`api-ms-win-crt-*.dll`，Windows 10 及以上系统自带）且不导入 `libuv.dll` / `zlib1*.dll` / `libgcc_s_*` / `libstdc++-*`（C++ 运行时与 libgcc 静态链接）。
- `build_windows.sh` 已改为对 stage 内全部 exe/DLL 做递归 PE 导入闭包检查（缺任何非系统 DLL 即失败），并汇总全部 Windows 产物生成 `sha256sums-windows.txt`。

## 三、Windows x64 Windows 7 SP1 变体（MinGW-w64 GCC 8.1）

### 依赖现状与处理

- 官方 `github.com/Antruly/libuvcpp/releases/download/v1.16.0/uvcpp-win7-x64-mingw64.zip` 最新资产（`sha256:cd27d094adecf77e15e914b15243d7b0070081d2e80378b39a4f3aba708ec183`）已改为静态 zlib（DLL 不再导入 `zlib1__.dll`），但工作流只传 `UVCPP_FEATURES=full`（不含 DB 开关），实际配置为 `UVCPP_DB_ENABLE=0`：压缩包没有 `include/db`，`libuvcpp.dll.a` 与 DLL 均无 `uvcpp_db*` 导出，且不包含 `libuvcpp_db.h`/`uvcpp_mongo.h`，无法编译/链接 uvcat 数据库后端。
- 因此新增 `packaging/windows/build_libuvcpp_win7.sh`：从 libuvcpp tag `v1.16.0`（commit `906b796f948807d79f974c6bc1cd256201a0656c`）源码，用同一套 MinGW-w64 GCC 8.1（Windows 原生 exe 经 `wine-mingw-wrapper.py` 在 Wine 下调用）和 `UVCPP_WINVER=0x0601` 重建，启用 `UVCPP_FEATURES=full` + `UVCPP_ENABLE_DB=ON` + SQLite 源码 amalgamation（3.54.0）+ MySQL/PostgreSQL/ODBC/MongoDB/Oracle 运行时加载（`UVCPP_DB_RUNTIME_LOAD=ON`），OpenSSL 1.1.1w、libuv 1.40.0、zlib 1.2.11 静态链接。本机构建结果装在 `/tmp/libuvcpp-win7-install`。
- 实际 `include/uvcpp/uvcpp_config.h` 宏（Win7 构建）：

```
UVCPP_TARGET_WINVER 0x0601
UVCPP_DB_ENABLE 1, UVCPP_DB_RUNTIME_LOAD 1
UVCPP_DB_SQLITE_ENABLE 1, UVCPP_DB_MYSQL_ENABLE 1, UVCPP_DB_PGSQL_ENABLE 1,
UVCPP_DB_ODBC_ENABLE 1, UVCPP_DB_MONGODB_ENABLE 1, UVCPP_DB_ORACLE_ENABLE 1
UVCPP_REDIS_ENABLE 1
UVCPP_NET_ENABLE 1, UVCPP_WEB_ENABLE 1, UVCPP_WEB_SERVER_ENABLE 1,
UVCPP_WEB_CLIENT_ENABLE 1, UVCPP_WEB_WS_ENABLE 1, UVCPP_WEB_STATIC_ENABLE 1,
UVCPP_WEBAPP_ENABLE 1, UVCPP_OPENSSL_ENABLE 1, UVCPP_ZLIB_ENABLE 1
UVCPP_BROTLI_ENABLE 0, UVCPP_NGHTTP2_ENABLE 0, UVCPP_QUIC_ENABLE 0,
UVCPP_HTTP3_ENABLE 0, UVCPP_CAPI_ENABLE 0, UVCPP_ORM_ENABLE 0,
UVCPP_WSDL_ENABLE 0, UVCPP_YYJSON_ENABLE 0, UVCPP_ENABLE_MEMORY_POOL 0
UVCPP_LIBUV_HEX 0x12800
```

  即 Win7 变体真实能力：SQLite 静态内置；MySQL/MariaDB、PostgreSQL、ODBC、MongoDB、Oracle 后端编译在内但客户端库运行时加载（目标机需安装对应客户端 DLL/ODBC 驱动，否则返回 NO_DRIVER/unsupported）；Redis 内置；不含 Brotli、HTTP/2、HTTP/3/QUIC、C API、ORM、WSDL/SOAP、yyjson、内存池（普通版 libuvcpp 1.16.0 这些宏均为 1，libuv 为 0x13300）。
- 编译适配：uvcat 在 GCC 8.1 下唯一代码改动是 `src/main.cpp` 将 `_set_fmode(_O_BINARY)` 改为对 stdin/stdout/stderr 分别 `_setmode(_fileno(...), _O_BINARY)`（GCC 8.1 的 `libmsvcrt.a` 缺 `__imp__set_fmode`）；CMake Win7 toolchain 增加 `-Wa,-mbig-obj`（`server.cpp` 生成 >32767 COFF section 需要）与 `-D_WIN32_WINNT=0x0601 -DWINVER=0x0601`；对 Linux/现代 Windows 无影响。`wine-mingw-wrapper.py` 过滤 CMake 注入的 `-isystem <toolchain>/x86_64-w64-mingw32/include`（否则 GCC 8.1 的 `#include_next <stdlib.h>` 找不到头文件）。

### 产物

- `dist/uvcat-0.1.0-windows-x64-win7.zip`（绿色版，含 `uvcat.exe`、`uvcat-verify.exe`、`uvcat-run.bat`、`web/`、`libuvcpp.dll`、`libuv.dll`、`libwinpthread-1.dll`、`README.md`、`CHANGELOG.md`、`LICENSE`、`WINDOWS-NOTES.txt`）
- `dist/uvcat-0.1.0-windows-x64-win7-setup.exe`（Inno Setup 6.2.2；`uvcat.iss` 加 `MinVersion=6.1sp1`；Win7 变体使用 `/DArchAllowed=x64`，因 6.2.2 不识别 `x64compatible`；脚本使用 UTF-8 BOM 以兼容 6.2.2 的中文文案；默认安装到 `%LOCALAPPDATA%\uvcat`，普通用户无需管理员权限，可选桌面快捷方式/开机启动/完成后启动并打开 `http://127.0.0.1:8730/`）

PE 导入/API 检查（`objdump -p`，zip 内文件）：

```
uvcat.exe:            libuvcpp.dll KERNEL32.dll msvcrt.dll libwinpthread-1.dll WS2_32.dll
uvcat-verify.exe:     KERNEL32.dll msvcrt.dll libwinpthread-1.dll
libuvcpp.dll:         ADVAPI32.dll CRYPT32.dll IPHLPAPI.DLL KERNEL32.dll msvcrt.dll USER32.dll USERENV.dll WS2_32.dll
libuv.dll:            ADVAPI32.dll IPHLPAPI.DLL KERNEL32.dll msvcrt.dll USER32.dll USERENV.dll WS2_32.dll
libwinpthread-1.dll:  KERNEL32.dll msvcrt.dll
win7-setup.exe:       kernel32.dll comctl32.dll version.dll user32.dll oleaut32.dll netapi32.dll advapi32.dll
```

- 闭包完整：非系统 DLL `libuvcpp.dll`、`libuv.dll`、`libwinpthread-1.dll` 均在 zip 与安装目录中；`uvcat.exe` 依赖的 `libuvcpp.dll`、`libwinpthread-1.dll` 均已附带；`libuvcpp.dll` 自身仅导入 Win7 系统 DLL（无 `zlib1*.dll`、无 `api-ms-win-crt-*`/UCRT、无 `libuv.dll` 导入，libuv/zlib 静态链接；`libuv.dll` 仍按完整环境随包附带）。
- `uvcat.exe`、`uvcat-verify.exe`、`libuvcpp.dll`、`libuv.dll`、`libwinpthread-1.dll` 与 Win7/现代 setup 的 `objdump -p` 均未出现 `GetSystemTimePreciseAsFileTime|SetThreadDescription|GetDpiForWindow|CreateFile2`；Win7 setup 子系统版本 6.1。

## 四、wine 实测输出（wine 10.0，独立临时目录）

对最终 zip 解压目录与 setup 静默安装目录分别启动，原始输出：

```
win7-zip files: ['CHANGELOG.md', 'LICENSE', 'README.md', 'WINDOWS-NOTES.txt', 'libuv.dll', 'libuvcpp.dll', 'libwinpthread-1.dll', 'uvcat-run.bat', 'uvcat-verify.exe', 'uvcat.exe', 'web']
win7-zip health: 200 {"ok":true,"service":"uvcat"}
win7-zip GET / HTTP 200 bytes=13448
win7-zip local-login HTTP 200 ok=True user=local token_len=64
win7-setup setup install exit=0
win7-setup installed files: ['CHANGELOG.md', 'LICENSE', 'README.md', 'WINDOWS-NOTES.txt', 'libuv.dll', 'libuvcpp.dll', 'libwinpthread-1.dll', 'unins000.dat', 'unins000.exe', 'uvcat-run.bat', 'uvcat-verify.exe', 'uvcat.exe', 'web']
win7-installed health: 200 {"ok":true,"service":"uvcat"}
win7-installed GET / HTTP 200 bytes=13448
win7-installed local-login HTTP 200 ok=True user=local token_len=64
zip files: ['CHANGELOG.md', 'LICENSE', 'README.md', 'WINDOWS-NOTES.txt', 'libuvcpp.dll', 'libwinpthread-1.dll', 'uvcat-run.bat', 'uvcat-verify.exe', 'uvcat.exe', 'web']
zip health: 200 {"ok":true,"service":"uvcat"}
zip GET / HTTP 200 bytes=13448
zip local-login HTTP 200 ok=True user=local token_len=64
setup setup install exit=0
setup installed files: ['CHANGELOG.md', 'LICENSE', 'README.md', 'WINDOWS-NOTES.txt', 'libuvcpp.dll', 'libwinpthread-1.dll', 'unins000.dat', 'unins000.exe', 'uvcat-run.bat', 'uvcat-verify.exe', 'uvcat.exe', 'web']
installed health: 200 {"ok":true,"service":"uvcat"}
installed GET / HTTP 200 bytes=13448
installed local-login HTTP 200 ok=True user=local token_len=64
```

## 五、文档与脚本同步

- 更新 `packaging/README.md`、`README.md` 下载与 Windows/Win7 说明（含 Win7 真实数据库后端能力与与普通版的差异）。
- 新增 `packaging/windows/WINDOWS-NOTES-win7.txt`（Win7 SP1 x64、GCC 8.1、libuvcpp 1.16.0 重建说明、完整 DLL、数据库真实能力与限制）；更新 `packaging/windows/WINDOWS-NOTES.txt`（普通版完整能力与 Win7 差异）。
- 新增 `packaging/windows/build_windows_win7.sh`、`packaging/windows/build_libuvcpp_win7.sh`、`packaging/windows/toolchain-mingw64-win7.cmake`、`packaging/windows/wine-mingw-wrapper.py`；更新 `packaging/windows/build_windows.sh`（递归 DLL 闭包检查、校验文件汇总）、`packaging/windows/uvcat.iss`（`MinVersion=6.1sp1`、可覆盖 OutputBaseName/ArchAllowed、UTF-8 BOM）与 `packaging/linux/build_linux.sh`（默认 libuvcpp 1.16.0）。

## 六、未完成 / 未实测项

1. Win7 包仅在 Linux 主机 Wine 10.0 下实测启动、`/api/health`、`GET /`、`/api/auth/local-login` 与静默安装；未在真实 Windows 7 SP1 虚拟机/实体机上运行验证。
2. 未连接真实数据库逐一验证各后端；Win7 版 MySQL/MariaDB、PostgreSQL、ODBC、MongoDB、Oracle 的客户端库均为运行时加载，目标机未安装对应 DLL/驱动时应返回 NO_DRIVER/unsupported，也未在 Win7 目标机实测这些客户端库。
3. 未在真实 Windows 上执行安装向导交互式点击（wine 静默安装/启动已实测）。
4. Linux 未执行 `apt install`/`dnf install`/`systemctl enable --now uvcat`（无 sudo，且不触碰现有 8730 服务）；RPM 无 `rpm`/`rpm2cpio`，通过 Python 解析 header+payload 验证内容与哈希。
5. `build_libuvcpp_win7.sh` 需要本机准备 GCC 8.1 工具链（`/tmp/win7tool/mingw64`）与 `7z`、可访问 GitHub/MSYS2/sqlite.org 下载依赖；本机已完整跑通并生成 `/tmp/libuvcpp-win7-install`。
6. 未 push、未创建/修改 GitHub tag 或 Release、未重启 8730 端口服务。


## 七、重新打包记录

- 合并 master（含透明底 favicon 提交 `ee58807`）后重新执行三个打包脚本，`dist/` 全部产物已包含透明圆角 favicon（tar/两个 zip 内 `web/favicon.ico` 角落 alpha=0 已核对），SHA-256 已更新为上面列出的最终值。
