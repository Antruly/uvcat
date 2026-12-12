cmake_minimum_required(VERSION 3.20)
project(uvcat VERSION 0.1.0 LANGUAGES CXX)

# C++11 + 关掉 gnu 扩展：这是数据库工具，要能在老发行版（GCC 4.8 级别）上编。
# 代码里不许再用 std::filesystem / make_unique 这类 14/17 才有的东西，
# 需要的话用 include/uvcat/{fs_compat,compat}.h 里的兼容层。
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(PkgConfig REQUIRED)
find_package(ZLIB REQUIRED)
if(DEFINED UVCPP_ROOT)
  set(ENV{PKG_CONFIG_PATH} "${UVCPP_ROOT}/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
endif()
pkg_check_modules(UVCPP_PC QUIET uvcpp)
if(NOT UVCPP_PC_FOUND)
  message(FATAL_ERROR "libuvcpp not found. Set -DUVCPP_ROOT=<prefix>")
endif()
message(STATUS "libuvcpp ${UVCPP_PC_VERSION} @ ${UVCPP_PC_PREFIX}")

add_library(uvcat_core STATIC
  src/config.cpp
  src/types.cpp
  src/db/mysql_backend.cpp
  src/db/metadata.cpp
  src/db/row_editor.cpp
  src/db/backup.cpp
  src/db/nb3.cpp
  src/db/nb3_writer.cpp
  src/db/pg_backend.cpp
  src/db/pg_metadata.cpp
  src/db/export.cpp
  src/db/create.cpp
  src/db/sqlite_backend.cpp
  src/db/sqlite_metadata.cpp
  src/db/mssql_metadata.cpp
  src/db/oracle_metadata.cpp
  src/db/objects.cpp
  src/db/redis_backend.cpp
  src/db/odbc_backend.cpp
  src/db/mongo_backend.cpp
  src/db/sync.cpp
  src/db/native_backup.cpp
  src/db/extras.cpp
  src/db/paging.cpp
  src/db/import.cpp
  src/db/connection_store.cpp
  src/db/query_history.cpp
  src/db/timeout.cpp
  src/db/ssh_tunnel.cpp
  src/schedule.cpp
  src/server.cpp
)
target_include_directories(uvcat_core PUBLIC include PRIVATE ${UVCPP_PC_INCLUDE_DIRS})
target_link_libraries(uvcat_core PUBLIC ${UVCPP_PC_LDFLAGS} ZLIB::ZLIB)
target_compile_options(uvcat_core PRIVATE ${UVCPP_PC_CFLAGS_OTHER} -Wall -Wextra)
# 官方工具备份（mysqldump 等）需要能找到仓库自带的 MySQL 客户端库
target_compile_definitions(uvcat_core PRIVATE UVCAT_REPO_ROOT="${CMAKE_SOURCE_DIR}")

add_executable(uvcat src/main.cpp)
target_link_libraries(uvcat PRIVATE uvcat_core)
# 老设备上没有新版 libstdc++：把 C++ 运行时静态链进来，只依赖 glibc。
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_libraries(uvcat PRIVATE -static-libstdc++ -static-libgcc)
endif()

# libuvcpp 动态依赖 libmariadb，链接期需要能解析
set(PG_CLIENT_LIB "/home/zwy/.local/opt/pg-client/lib")
set(ODBC_CLIENT_LIB "/home/zwy/.local/opt/odbc-client/lib")
set(MONGO_CLIENT_LIB "/home/zwy/.local/opt/mongo-client/lib")
set(SQLITE_CLIENT_LIB "/home/zwy/.local/opt/sqlite-client/lib")
set_target_properties(uvcat PROPERTIES
  BUILD_RPATH "${CMAKE_SOURCE_DIR}/third_party/mysql-client/lib;${PG_CLIENT_LIB};${ODBC_CLIENT_LIB};${MONGO_CLIENT_LIB};${SQLITE_CLIENT_LIB};${UVCPP_PC_PREFIX}/lib"
  INSTALL_RPATH "${CMAKE_SOURCE_DIR}/third_party/mysql-client/lib;${PG_CLIENT_LIB};${ODBC_CLIENT_LIB};${MONGO_CLIENT_LIB};${SQLITE_CLIENT_LIB}")

add_custom_command(TARGET uvcat POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          ${CMAKE_CURRENT_SOURCE_DIR}/web $<TARGET_FILE_DIR:uvcat>/web
  COMMENT "Copying web assets")
