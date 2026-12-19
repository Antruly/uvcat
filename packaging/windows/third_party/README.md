# Windows 随附数据库客户端库

`build_windows.sh` / `build_windows_win7.sh` 会把这里的两组运行库复制到安装包与便携包根目录（与 `uvcat.exe` 同目录），因此 MySQL/MariaDB 与 PostgreSQL 在 Windows 上开箱可用。MongoDB（libmongoc/libbson）、Oracle Instant Client、SQL Server ODBC 驱动不随包分发，由系统安装；uvcat 启动时会自动搜索常见安装目录，未找到时在错误信息中给出环境变量与官方下载地址。

## mariadb/

- `libmariadb.dll`：MariaDB Connector/C 3.4.11，x64，MinGW-w64 交叉编译，TLS 使用 Windows SChannel（`WITH_SSL=SCHANNEL`），认证插件（`mysql_native_password`、`caching_sha2_password`、`sha256_password`、`dialog`、`ed25519`、`parsec`、`mysql_clear_password`）全部静态编入；仅依赖系统 DLL 与安装包已带的 `libwinpthread-1.dll`。
- 源码：https://archive.mariadb.org/connector-c-3.4.11/mariadb-connector-c-3.4.11-src.zip
- 许可：LGPL-2.1（见 `COPYING.LIB`）。

## postgresql/

- `libpq.dll`：PostgreSQL 18.7 客户端库（MSYS2 mingw64 包 `mingw-w64-x86_64-postgresql-18.7-2`）。
- 依赖：`libssl-4-x64.dll`、`libcrypto-4-x64.dll`（OpenSSL 4.1.1）、`libintl-8.dll`（gettext-runtime 1.0）、`libiconv-2.dll`（libiconv 1.19.1）。
- 许可：PostgreSQL License；OpenSSL Apache-2.0（`OPENSSL-LICENSE.txt`）；gettext LGPL（`GETTEXT-COPYING.txt`）；libiconv LGPL（`LIBICONV-COPYING.txt`）。
