cmake_minimum_required(VERSION 3.20)
project(uvcat VERSION 0.3.8 LANGUAGES CXX)
if(WIN32)
  add_compile_options(-include ${CMAKE_SOURCE_DIR}/include/uvcat/win_compat.h)
endif()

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

set(UVCAT_CORE_SOURCES
  src/config.cpp
  src/types.cpp
  src/db/mysql_backend.cpp
  src/db/sql_split.cpp
  src/db/sql_stream.cpp
  src/db/session_multi.cpp
  src/db/metadata.cpp
  src/db/row_editor.cpp
  src/db/backup.cpp
  src/db/nb3.cpp
  src/db/nb3_writer.cpp
  src/db/uvb_archive.cpp
  src/db/pg_backend.cpp
  src/db/pg_metadata.cpp
  src/db/export.cpp
  src/db/create.cpp
  src/db/alter.cpp
  src/db/alter_object.cpp
  src/db/sql_complete.cpp
  src/db/sqlite_backend.cpp
  src/db/sqlite_metadata.cpp
  src/db/mssql_metadata.cpp
  src/db/oracle_metadata.cpp
  src/db/objects.cpp
  src/db/redis_backend.cpp
  src/db/odbc_backend.cpp
  src/db/mongo_backend.cpp
  src/db/sync.cpp
  src/db/smart_sync.cpp
  src/db/type_map.cpp
  src/db/transfer.cpp
  src/db/transfer_template_store.cpp
  src/db/native_backup.cpp
  src/db/extras.cpp
  src/db/explain_tree.cpp
  src/db/paging.cpp
  src/db/import.cpp
  src/db/binary_cell.cpp
  src/db/connection_store.cpp
  src/db/mysql_expired_password.cpp
  src/db/favorite_store.cpp
  src/db/query_history.cpp
  src/db/task_history.cpp
  src/db/slow_query.cpp
  src/db/processes.cpp
  src/db/server_vars.cpp
  src/db/sql_format.cpp
  src/db/profiler.cpp
  src/db/dictionary.cpp
  src/db/masking.cpp
  src/db/pseudonymize.cpp
  src/db/mask_template_store.cpp
  src/db/security_store.cpp
  src/db/server_settings.cpp
  src/db/mask_runtime.cpp
  src/db/danger_guard.cpp
  src/db/audit_store.cpp
  src/db/log_store.cpp
  src/db/approval_store.cpp
  src/db/api_key_store.cpp
  src/db/skill_store.cpp
  src/db/snippet_store.cpp
  src/db/generator.cpp
  src/db/redis_pubsub.cpp
  src/db/redis_keys.cpp
  src/db/mongo_data.cpp
  src/db/profile_store.cpp
  src/db/server_monitor.cpp
  src/db/proxy_tunnel.cpp
  src/db/maintenance.cpp
  src/db/routine_call.cpp
  src/db/batch_edit.cpp
  src/db/dbf.cpp
  src/db/model_service.cpp
  src/db/model_store.cpp
  src/db/bi_store.cpp
  src/db/query_builder.cpp
  src/db/timeout.cpp
  src/db/ssh_tunnel.cpp
  src/schedule.cpp
  src/schedule_time.cpp
  src/xlsx_writer.cpp
  src/zip_writer.cpp
  src/terminal.cpp
  src/server.cpp

)
if(WIN32)
  list(REMOVE_ITEM UVCAT_CORE_SOURCES
    src/terminal.cpp
    src/db/native_backup.cpp
    src/db/ssh_tunnel.cpp
    src/db/proxy_tunnel.cpp)
  list(APPEND UVCAT_CORE_SOURCES src/terminal_win.cpp src/win_stubs.cpp src/win_client_libs.cpp)
endif()
add_library(uvcat_core STATIC ${UVCAT_CORE_SOURCES})
target_include_directories(uvcat_core PUBLIC include PRIVATE ${UVCPP_PC_INCLUDE_DIRS})
target_link_libraries(uvcat_core PUBLIC ${UVCPP_PC_LDFLAGS} ZLIB::ZLIB)
target_compile_options(uvcat_core PRIVATE ${UVCPP_PC_CFLAGS_OTHER} -Wall -Wextra)
if(WIN32)
  target_compile_options(uvcat_core PRIVATE -include ${CMAKE_SOURCE_DIR}/include/uvcat/win_compat.h)
  target_link_libraries(uvcat_core PUBLIC ws2_32 advapi32)
  configure_file(${CMAKE_SOURCE_DIR}/packaging/windows/uvcat.ico ${CMAKE_BINARY_DIR}/uvcat.ico COPYONLY)
endif()
# 官方工具备份（mysqldump 等）需要能找到仓库自带的 MySQL 客户端库
target_compile_definitions(uvcat_core PRIVATE UVCAT_REPO_ROOT="${CMAKE_SOURCE_DIR}")

add_executable(uvcat src/main.cpp)
target_link_libraries(uvcat PRIVATE uvcat_core)
if(WIN32)
  target_sources(uvcat PRIVATE src/winservice.cpp packaging/windows/uvcat.rc)
  target_link_libraries(uvcat PRIVATE advapi32)
endif()
# 老设备上没有新版 libstdc++：把 C++ 运行时静态链进来，只依赖 glibc。
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_libraries(uvcat PRIVATE -static-libstdc++ -static-libgcc)
endif()

# 离线校验 .uvb / .nb3 备份：纯命令行，不连服务、不联网。
# 只用到 core 里的归档解析层（uvb_archive），静态链接不会拖进未引用的对象。
add_executable(uvcat-verify src/tools/verify_main.cpp)
target_link_libraries(uvcat-verify PRIVATE uvcat_core)
if(WIN32)
  target_sources(uvcat-verify PRIVATE packaging/windows/uvcat.rc)
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_libraries(uvcat-verify PRIVATE -static-libstdc++ -static-libgcc)
endif()

# 纯字符串单测（多语句切分等）：不连数据库、不起服务。
add_executable(uvcat-unit-test tests/unit/sql_split_test.cpp)
target_link_libraries(uvcat-unit-test PRIVATE uvcat_core)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_libraries(uvcat-unit-test PRIVATE -static-libstdc++ -static-libgcc)
endif()

# SQL 美化单测（字符串/注释原样、子句换行、方言、语义保持）：不连库。
add_executable(uvcat-format-test tests/unit/sql_format_test.cpp)
target_link_libraries(uvcat-format-test PRIVATE uvcat_core)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_libraries(uvcat-format-test PRIVATE -static-libstdc++ -static-libgcc)
endif()

# 查询历史单测（表名解析 / 落盘倒读 / 过滤 / 游标翻页）：只用临时目录。
add_executable(uvcat-history-test tests/unit/query_history_test.cpp)
target_link_libraries(uvcat-history-test PRIVATE uvcat_core)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_libraries(uvcat-history-test PRIVATE -static-libstdc++ -static-libgcc)
endif()

# 调度时间计算单测（间隔/每周/指定日期/时区/校验）：不连库。
add_executable(uvcat-schedule-test tests/unit/schedule_time_test.cpp)
target_include_directories(uvcat-schedule-test PRIVATE src)
target_link_libraries(uvcat-schedule-test PRIVATE uvcat_core)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_libraries(uvcat-schedule-test PRIVATE -static-libstdc++ -static-libgcc)
endif()

# libuvcpp 动态依赖 libmariadb，链接期需要能解析
set(PG_CLIENT_LIB "/home/zwy/.local/opt/pg-client/lib")
set(ODBC_CLIENT_LIB "/home/zwy/.local/opt/odbc-client/lib")
set(MONGO_CLIENT_LIB "/home/zwy/.local/opt/mongo-client/lib")
set(SQLITE_CLIENT_LIB "/home/zwy/.local/opt/sqlite-client/lib")
if(NOT WIN32)
  set_target_properties(uvcat PROPERTIES
    BUILD_RPATH "${CMAKE_SOURCE_DIR}/third_party/mysql-client/lib;${PG_CLIENT_LIB};${ODBC_CLIENT_LIB};${MONGO_CLIENT_LIB};${SQLITE_CLIENT_LIB};${UVCPP_PC_PREFIX}/lib"
    INSTALL_RPATH "${CMAKE_SOURCE_DIR}/third_party/mysql-client/lib;${PG_CLIENT_LIB};${ODBC_CLIENT_LIB};${MONGO_CLIENT_LIB};${SQLITE_CLIENT_LIB}")
endif()

if(WIN32)
  target_link_options(uvcat PRIVATE -static-libstdc++ -static-libgcc)
  target_link_options(uvcat-verify PRIVATE -static-libstdc++ -static-libgcc)
endif()

add_custom_command(TARGET uvcat POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          ${CMAKE_CURRENT_SOURCE_DIR}/web $<TARGET_FILE_DIR:uvcat>/web
  COMMENT "Copying web assets")
