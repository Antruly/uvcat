# uvcat v0.1.0 发布打包结果

日期：2026-12-20。仓库基线：`master` / `6196582`（本 worktree 分支 `chore/release-0.1.0-packaging`）。

产物保留在本地 `dist/`，未 push、未创建/修改 tag 或 Release、未重启 8730 端口服务。

## 产物与 SHA-256

`dist/sha256sums.txt`：

```
7274e02b0b5511a5cad6998aa032deea408613927fec5b0137e09b94884d573c  uvcat-0.1.0-linux-x86_64.tar.gz
300c3bc65fda7e960fd1188e9132ed2a0af09ba0b2fa291f6245e5a681aa6938  uvcat_0.1.0_amd64.deb
b82685dff1a95f33db79f2e8317809d1fd2ff24265c7fc14dc4893891b9475a9  uvcat-0.1.0-1.x86_64.rpm
```

`dist/sha256sums-windows.txt`：

```
9f6732574e43eaf8cd8e498792f4255caaf2f79994b011c474e787b8d3a5dc9f  uvcat-0.1.0-windows-x64.zip
e6500b3e9ace7ccc796dc04646f09d26102a037d44cb34d8ad4fc7c19fade2e1  uvcat-0.1.0-windows-x64-setup.exe
```

文件大小（`ls -lh dist/`）：

- `uvcat-0.1.0-linux-x86_64.tar.gz` 20M
- `uvcat_0.1.0_amd64.deb` 20M
- `uvcat-0.1.0-1.x86_64.rpm` 21M
- `uvcat-0.1.0-windows-x64.zip` 14M
- `uvcat-0.1.0-windows-x64-setup.exe` 11M
- `sha256sums.txt`、`sha256sums-windows.txt`

## 一、Linux

### 构建命令

```bash
env -u UVCPP_ROOT -u LD_LIBRARY_PATH cmake -S . -B build -G Ninja \
  -DUVCPP_ROOT=$HOME/.local/opt/libuvcpp/1.15.1 -DCMAKE_BUILD_TYPE=Release
env -u UVCPP_ROOT -u LD_LIBRARY_PATH cmake --build build -j$(nproc)
./packaging/linux/build_linux.sh
```

`build_linux.sh` 行为：

- 复用 `build/uvcat`、`build/uvcat-verify`，组装便携目录 `bin/`、`web/`、`lib/`、`README.md`、`CHANGELOG.md`、`LICENSE`；
- 从 `build/CMakeCache.txt` 读取 `UVCPP_ROOT`，结合 `third_party/mysql-client/lib` 与 `~/.local/opt/{pg,odbc,mongo,sqlite}-client/lib` 构造 `ldd` 搜索路径；
- 收集全部非 glibc 共享库并按 soname 复制到 `lib/`，排除 `libc/libm/libdl/libpthread/librt/libresolv/ld-linux`；
- 打包 MySQL 客户端插件目录 `third_party/mysql-client/lib/libmariadb3/plugin` 到 `lib/mariadb/plugin/`，并检查插件依赖；
- 自动下载 `nfpm 2.43.3` Linux amd64 到 `/tmp/uvcat-packaging-tools`（不依赖全局安装），生成 deb/rpm；
- 生成 `dist/sha256sums.txt`。

便携包内文件：

- `bin/uvcat`、`bin/uvcat-verify`、`bin/uvcat-run`
- `web/`（`index.html`、`assets/index-DVfuIo2g.js`、`assets/index-DZnVEal1.css`、图标等）
- `README.md`、`CHANGELOG.md`、`LICENSE`
- `lib/` 30 个共享库：`libuvcpp.so`、`libuv.so.1`、`libllhttp.so.9.2`、`libsqlite3.so.0`、`libmariadb.so.3`、`libpq.so.5`、`libodbc.so.2`、`libmongoc2.so.2`、`libbson2.so.2`、`libmongocrypt.so.0`、`libutf8proc.so.3`、`libssl.so.3`、`libssl.so.4`、`libcrypto.so.3`、`libcrypto.so.4`、`libz.so.1`、`libzstd.so.1`、`libsnappy.so.1`、`libltdl.so.7`、`libgssapi_krb5.so.2`、`libkrb5.so.3`、`libk5crypto.so.3`、`libkrb5support.so.0`、`libcom_err.so.2`、`libkeyutils.so.1`、`libldap.so.2`、`liblber.so.2`、`libsasl2.so.2`、`libstdc++.so.6`、`libgcc_s.so.1`
- `lib/mariadb/plugin/`：`caching_sha2_password.so`、`client_ed25519.so`、`dialog.so`、`mysql_clear_password.so`、`parsec.so`、`sha256_password.so`

`bin/uvcat-run` 会解析符号链接得到安装根目录，设置 `LD_LIBRARY_PATH=$DIR/lib:...` 与 `MARIADB_PLUGIN_DIR=$DIR/lib/mariadb/plugin`（存在时），默认追加 `--web-root "$DIR/web"`（调用方显式传 `--web-root` 时不追加），其余参数原样透传并 `exec "$DIR/bin/uvcat"`。

### 实测结果

tar.gz 解压到 `/tmp/uvcat-rel-test` 后执行 `./bin/uvcat-run --port 19861 --data-dir /tmp/uvcat-rel-test-data`：

```
health: {"ok":true,"service":"uvcat"}
GET / HTTP 200 bytes=13448
login_assets: index-DVfuIo2g.js index-DZnVEal1.css
local-login HTTP 200
login user=local admin token_len=64
settings HTTP 200
settings ok=True bind=127.0.0.1 current_port=19861 data_dir=/tmp/uvcat-rel-test-data
```

静态 JS 中确认存在 `local-login` / `localLogin` / `登录` 文案与资源引用。

deb 元数据（`dpkg-deb -I dist/uvcat_0.1.0_amd64.deb`）：

```
Package: uvcat
Version: 0.1.0
Section: database
Priority: optional
Architecture: amd64
License: MIT
Maintainer: zhuweiye <61441059+Antruly@users.noreply.github.com>
Depends: libc6 (>= 2.17)
Homepage: https://github.com/Antruly/uvcat
Description: uvcat database workbench
 A self-hosted web workbench and HTTP API for SQL and NoSQL databases.
```

`dpkg-deb -c` 确认布局：

- `/opt/uvcat/bin/{uvcat,uvcat-run,uvcat-verify}`
- `/opt/uvcat/lib/...`（含 `/opt/uvcat/lib/mariadb/plugin/`）
- `/opt/uvcat/web/...`、`/opt/uvcat/{README.md,CHANGELOG.md,LICENSE}`
- `/usr/bin/uvcat -> /opt/uvcat/bin/uvcat-run`
- `/etc/systemd/system/uvcat.service`（conffile，默认未启用；`ExecStart=/usr/bin/uvcat --port 8730 --web-root /opt/uvcat/web --data-dir /var/lib/uvcat --bind 127.0.0.1`，`StateDirectory=uvcat`）

deb 解包到 `/tmp/uvcat-deb-root` 后执行 `opt/uvcat/bin/uvcat-run --port 19862 --data-dir /tmp/uvcat-deb-test-data`：

```
deb health: {"ok":true,"service":"uvcat"}
deb GET / HTTP 200
```

rpm（本机无 `rpm` / `rpm2cpio` 工具，未实测安装）：`file` 识别为 `RPM v3.0 bin i386/x86_64`；用 Python 解析 RPM lead/header/payload 得到：

```
NAME: uvcat
VERSION: 0.1.0
RELEASE: 1
SUMMARY: uvcat database workbench
LICENSE: MIT
ARCH: x86_64
OS: linux
REQUIRES: ['glibc']
PAYLOADFORMAT: cpio
PAYLOADCOMPRESSOR: gzip
payload uncompressed bytes 52679176, cpio magic b'070701', files 53
/usr/bin/uvcat、/opt/uvcat/...、/etc/systemd/system/uvcat.service 均在 payload 中
```

## 二、Windows x64

### 构建路径与网络记录

- MinGW-w64 工具链：首次下载 MSYS2 基础包时 TUNA URL `https://mirrors.tuna.tsinghua.edu.cn/msys2/distrib/msys2-x86_64-latest.tar.xz` 的 GET 返回 `curl: (22) The requested URL returned error: 403`；改用 USTC 镜像 `https://mirrors.ustc.edu.cn/msys2/distrib/msys2-x86_64-latest.tar.xz` 下载成功（42M，`tar -tJf` 校验通过）并解压到 `/tmp/msys2`。MSYS2 bash 在 wine 下首次运行初始化较慢，重试后可执行。
- 实际编译采用 Linux 宿主原生 MinGW-w64 交叉工具链：通过 `apt-get download` 拉取 Ubuntu 的 `g++-mingw-w64-x86-64-posix`、`gcc-mingw-w64-x86-64-posix`、`binutils-mingw-w64-x86-64`、`mingw-w64-x86-64-dev`、`mingw-w64-common`、`libz-mingw-w64-dev` 等 `.deb`，用 `dpkg-deb -x` 解压到 `/tmp/mingw64-root`，由 `packaging/windows/toolchain-mingw64.cmake` 驱动 CMake/Ninja 编译。
- libuvcpp v1.16.0 Windows 包：从 `https://gh-proxy.com/https://github.com/Antruly/libuvcpp/releases/download/v1.16.0/libuvcpp-1.16.0-mingw-x64.zip` 下载完整 33M 文件，`unzip -tq` 校验通过并解压（包含 `bin/libuvcpp.dll`、`lib/libuvcpp.dll.a`）。
- Inno Setup：官网 `https://files.jrsoftware.org/is/6/innosetup-6.4.3.exe`、`innosetup-6.7.4.exe` 等 URL 返回 404；从 `https://gh-proxy.com/https://github.com/jrsoftware/issrc/releases/download/is-6_7_4/innosetup-6.7.4.exe` 下载 11M 安装器，wine 静默安装到 `/tmp/innosetup`（`/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /DIR=Z:\tmp\innosetup`，退出码 0），成功调用 `/tmp/innosetup/ISCC.exe` 编译安装包。

### 代码改动（Linux 零影响）

- 新增 `include/uvcat/win_compat.h`（仅在 Windows 构建通过 `-include` 引入）：POSIX 缺失项 `fsync/fdatasync/mkstemp/pread/realpath/timegm/setenv/lstat/mkdir/kill/poll` 等兼容实现、`_POSIX_THREAD_SAFE_FUNCTIONS` 声明 `localtime_r/gmtime_r`、Winsock 初始化与 `GetModuleFileNameA` 自路径获取。
- 新增 `src/win_stubs.cpp`（仅 WIN32 编译）：终端、SSH 隧道、HTTP/SOCKS5 代理隧道、外部工具备份/还原返回明确 unsupported 错误。
- `CMakeLists.txt`：WIN32 条件排除上述四个 POSIX 模块源文件并加入 `src/win_stubs.cpp`，链接 `ws2_32`，跳过 RPATH 设置，使用 `-static-libstdc++ -static-libgcc`。
- `include/uvcat/fs_compat.h`：Windows 的盘符路径逐级建目录、`MoveFileExA` 覆盖式改名。
- `src/config.cpp`：Windows `home_dir` 使用 `USERPROFILE`，默认数据目录使用 `%LOCALAPPDATA%\uvcat-data`。
- `src/server.cpp`：Windows 分支自路径、端口 bind 检测（Winsock）、重启自切换返回 false；`src/db/server_settings.cpp` 条件包含 `<arpa/inet.h>`；`src/main.cpp` Windows `_set_fmode(_O_BINARY)`。
- 所有改动均以 `_WIN32` / `WIN32` 条件隔离，Linux 构建重新编译并重新打包通过。

### Windows 产物

`packaging/windows/build_windows.sh` 生成：

- `dist/uvcat-0.1.0-windows-x64.zip`（19 个条目）：`uvcat.exe`、`uvcat-verify.exe`、`uvcat-run.bat`、`web/`、`libuvcpp.dll`、`libwinpthread-1.dll`、`README.md`、`CHANGELOG.md`、`LICENSE`、`WINDOWS-NOTES.txt`
- `dist/uvcat-0.1.0-windows-x64-setup.exe`（Inno Setup 6.7.4，WizardStyle=modern，默认 `{localappdata}\uvcat`、`PrivilegesRequired=lowest`，可选桌面快捷方式/开机启动/完成后启动并打开 `http://127.0.0.1:8730/`，生成 `unins000.exe`）
- `dist/sha256sums-windows.txt`

PE 导入表（`objdump -p`）：

- `uvcat.exe`：`KERNEL32.dll`、`libuvcpp.dll`、`libwinpthread-1.dll`、`msvcrt.dll`、`WS2_32.dll`（前两个非系统 DLL 已随包附带；`libuvcpp.dll` 仅导入 Windows/UCRT 系统 DLL，无额外 MinGW 运行时依赖）
- `uvcat-0.1.0-windows-x64-setup.exe`：`advapi32.dll comctl32.dll kernel32.dll oleaut32.dll user32.dll`

### 实测结果（wine 10.0，独立 WINEPREFIX）

绿色 zip 解压到 `/tmp/uvcat-win-zip` 后运行 `wine ./uvcat.exe --port 19865 --web-root web --data-dir Z:\tmp\uvcat-win-zip-data`：

```
zip README updated: yes
zip WINDOWS-NOTES updated: yes
zip health: {"ok":true,"service":"uvcat"}
zip GET / HTTP 200
zip local-login HTTP 200
zip login: True local token_len 64
```

安装包静默安装 `wine dist/uvcat-0.1.0-windows-x64-setup.exe /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /DIR=Z:\tmp\uvcat-installed`：

```
setup install exit=0
安装目录文件: CHANGELOG.md libuvcpp.dll libwinpthread-1.dll LICENSE README.md unins000.dat unins000.exe uvcat.exe uvcat-run.bat uvcat-verify.exe web WINDOWS-NOTES.txt
uninstaller present: yes
installed health: {"ok":true,"service":"uvcat"}
installed GET / HTTP 200
```

卸载 `wine /tmp/uvcat-installed/unins000.exe /VERYSILENT /SUPPRESSMSGBOXES /NORESTART`：

```
uninstall exit=0
剩余文件仅 unins000.exe（wine 下自删除未完成；其余安装文件已删除）
```

### Windows 版功能限制（已写入 `packaging/README.md` 与包内 `WINDOWS-NOTES.txt`）

以下功能在 Windows 构建中返回明确 unsupported 错误，不假称可用：

- 终端命令执行
- SSH 隧道
- HTTP CONNECT / SOCKS5 代理隧道
- 外部工具官方格式备份/还原（`mysqldump`/`pg_dump`/`mongodump`/`expdp` 等）；内部 `.uvb`/`.nb3` 归档与 `uvcat-verify.exe` 保留
- 服务设置页的重启自切换
- 外部子进程任务的暂停/恢复信号控制

本次在 wine 下实测了启动、`/api/health`、登录页、`/api/auth/local-login`、服务设置读取（Windows 安装版与绿色版）；未连接真实数据库逐一验证 libuvcpp 提供的各数据库后端。

## 三、未完成 / 未实测项

1. 未在本机实际执行 `apt install ./uvcat_0.1.0_amd64.deb` / `dnf install` 与 `systemctl enable --now uvcat`（无 sudo，且不触碰现有 8730 服务）；已通过解包目录运行与 `dpkg-deb -I/-c` 验证布局与启动。
2. 本机无 `rpm` / `rpm2cpio`，RPM 未做真实安装测试；已用 `file` 与 Python 解析 RPM header/payload 校验元数据、架构与文件列表。
3. Windows 安装向导的交互式点击未在 wine 中人工执行（wine 静默安装/启动/卸载已实测）；卸载器在 wine 下残留自身 `unins000.exe`，真实 Windows 上通常由 Inno 自删除逻辑清理。
4. Windows 构建未接入 MSYS2 工具链编译（虽已下载并验证 MSYS2 可运行），实际使用从 apt `.deb` 解压的 MinGW-w64 交叉工具链，产物为原生 Windows x64 PE。
5. 未 push、未创建/修改 GitHub tag 或 Release、未重启 8730。
