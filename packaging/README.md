# uvcat 打包与发布说明

本目录包含 uvcat v0.1.0 的可复现打包脚本与安装包定义：

- `linux/build_linux.sh`：构建 Linux x86_64 便携 tar.gz、`.deb`、`.rpm` 与 `sha256sums.txt`
- `linux/uvcat-run`：Linux 启动脚本（设置 `LD_LIBRARY_PATH` / `MARIADB_PLUGIN_DIR`，默认 `--web-root` 指向自带前端）
- `linux/uvcat.service`：systemd 单元（默认不启用）
- `linux/nfpm.yaml.in`：nfpm 打包配置模板
- `windows/build_windows.sh`：交叉编译 Windows x64 可执行文件，生成绿色 zip 与 Inno Setup 安装包
- `windows/toolchain-mingw64.cmake`：MinGW-w64 交叉编译 CMake toolchain 文件
- `windows/uvcat-run.bat`：Windows 启动脚本
- `windows/uvcat.iss`：Inno Setup 安装向导脚本
- `windows/WINDOWS-NOTES.txt`：Windows 构建的功能范围与限制说明

所有构建产物输出到仓库根目录的 `dist/`。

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

- `dist/uvcat-0.1.0-linux-x86_64.tar.gz`
- `dist/uvcat_0.1.0_amd64.deb`
- `dist/uvcat-0.1.0-1.x86_64.rpm`
- `dist/sha256sums.txt`

便携包布局：`bin/uvcat`、`bin/uvcat-verify`、`bin/uvcat-run`、`web/`、`lib/`（含 MySQL 客户端插件 `lib/mariadb/plugin/`）、`README.md`、`CHANGELOG.md`、`LICENSE`。
脚本通过 `ldd` 收集非 glibc 依赖库并按 soname 放入 `lib/`；glibc 自身（`libc`/`libm`/`libdl`/`libpthread`/`librt`/`libresolv`/`ld-linux`）不打包。

### 运行与安装

便携 tar.gz：

```bash
tar -xzf uvcat-0.1.0-linux-x86_64.tar.gz -C /opt/uvcat
/opt/uvcat/bin/uvcat-run --port 8730 --bind 127.0.0.1
```

默认监听 `127.0.0.1:8730`，浏览器打开 <http://127.0.0.1:8730/>，本机回环可使用登录页的 local 登录。
`uvcat-run` 会把 `--web-root` 默认指向包内 `web/`，传入的其他参数（`--port`、`--bind`、`--data-dir` 等）原样透传给 `uvcat`；显式传入 `--web-root` 时覆盖默认值。

Debian / Ubuntu：

```bash
sudo apt install ./uvcat_0.1.0_amd64.deb
# 手动前台运行
uvcat --port 8730 --bind 127.0.0.1
```

RHEL / Fedora / openSUSE：

```bash
sudo dnf install ./uvcat-0.1.0-1.x86_64.rpm
# 或 sudo zypper install ./uvcat-0.1.0-1.x86_64.rpm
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

产物：

- `dist/uvcat-0.1.0-windows-x64.zip`（绿色版）
- `dist/uvcat-0.1.0-windows-x64-setup.exe`（Inno Setup 安装向导）
- `dist/sha256sums-windows.txt`

### 运行与安装

绿色版：解压后运行 `uvcat-run.bat --port 8730` 或 `uvcat.exe --port 8730 --web-root web`。

安装包：双击 `uvcat-0.1.0-windows-x64-setup.exe`，按向导「欢迎 → 选择安装目录 → 安装 → 完成」操作：

- 默认安装到 `%LOCALAPPDATA%\uvcat`，普通用户无需管理员权限；
- 可选任务：创建桌面快捷方式、开机自动启动（写入当前用户 `Run` 注册表项）；
- 完成页可选启动 uvcat 并打开 <http://127.0.0.1:8730/>；
- 默认监听 `127.0.0.1:8730`，默认数据目录 `%LOCALAPPDATA%\uvcat-data`；
- 安装目录包含 `uvcat.exe`、`uvcat-verify.exe`、`uvcat-run.bat`、`web/`、`libuvcpp.dll`、`libwinpthread-1.dll`、`README.md`、`CHANGELOG.md`、`LICENSE`、`WINDOWS-NOTES.txt` 以及卸载器 `unins000.exe`。

### 卸载

在「Windows 设置 → 应用」中找到 `uvcat` 卸载，或运行安装目录中的 `unins000.exe`。用户数据目录 `%LOCALAPPDATA%\uvcat-data` 不会自动删除，如需清理请手动删除。

### Windows 构建限制

完整列表见 `windows/WINDOWS-NOTES.txt`。以下依赖 POSIX 进程/原始套接字的功能在 Windows 构建中返回明确的 unsupported 错误：

- 终端命令执行
- SSH 隧道
- HTTP CONNECT / SOCKS5 代理隧道
- 外部工具官方格式备份/还原（`mysqldump` / `pg_dump` / `mongodump` / `expdp` 等；内部 `.uvb` / `.nb3` 归档备份与 `uvcat-verify.exe` 可用）
- 设置页的服务重启自切换
- 外部子进程任务的暂停/恢复信号控制

核心 Web 服务、登录与权限、配置/历史/连接等存储、静态前端以及 libuvcpp 提供的数据库后端随 `libuvcpp.dll` 一并提供。Windows x64 包依赖系统 `msvcrt.dll` 与 UCRT（Windows 10 及以上自带），随包附带 `libuvcpp.dll` 与 `libwinpthread-1.dll`。
