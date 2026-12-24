# Cross-compile toolchain for uvcat on Windows x64 (MinGW-w64, POSIX threads).
# Set MINGW64_ROOT to the prefix where the MinGW-w64 cross toolchain is
# extracted (containing usr/bin/x86_64-w64-mingw32-g++-posix, usr/x86_64-w64-mingw32, ...).
if(NOT DEFINED MINGW64_ROOT)
  if(DEFINED ENV{MINGW64_ROOT} AND NOT "$ENV{MINGW64_ROOT}" STREQUAL "")
    set(MINGW64_ROOT "$ENV{MINGW64_ROOT}")
  else()
    set(MINGW64_ROOT "/tmp/mingw64-root")
  endif()
endif()

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(CMAKE_C_COMPILER   "${MINGW64_ROOT}/usr/bin/x86_64-w64-mingw32-gcc-posix")
set(CMAKE_CXX_COMPILER "${MINGW64_ROOT}/usr/bin/x86_64-w64-mingw32-g++-posix")
set(CMAKE_AR "${MINGW64_ROOT}/usr/bin/x86_64-w64-mingw32-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB "${MINGW64_ROOT}/usr/bin/x86_64-w64-mingw32-ranlib" CACHE FILEPATH "")
set(CMAKE_STRIP "${MINGW64_ROOT}/usr/bin/x86_64-w64-mingw32-strip" CACHE FILEPATH "")

set(CMAKE_CXX_FLAGS_INIT "-B${MINGW64_ROOT}/usr/lib/gcc/x86_64-w64-mingw32/16-posix/ -B${MINGW64_ROOT}/usr/bin/ --sysroot=${MINGW64_ROOT} -Wa,-mbig-obj")
set(CMAKE_C_FLAGS_INIT   "-B${MINGW64_ROOT}/usr/lib/gcc/x86_64-w64-mingw32/16-posix/ -B${MINGW64_ROOT}/usr/bin/ --sysroot=${MINGW64_ROOT} -Wa,-mbig-obj")

set(CMAKE_FIND_ROOT_PATH "${MINGW64_ROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE NEVER)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_RC_COMPILER "${MINGW64_ROOT}/usr/bin/x86_64-w64-mingw32-windres")
