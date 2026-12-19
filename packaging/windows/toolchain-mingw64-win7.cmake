# Cross-compile toolchain for uvcat on Windows x64 with Windows 7 floor,
# using the Windows-native MinGW-w64 GCC 8.1 toolchain under Wine.
# Set WIN7_WRAPPER_DIR to the directory of x86_64-w64-mingw32-* wrapper
# symlinks (created by build_windows_win7.sh / build_libuvcpp_win7.sh).
if(NOT DEFINED WIN7_WRAPPER_DIR)
  if(DEFINED ENV{WIN7_WRAPPER_DIR} AND NOT "$ENV{WIN7_WRAPPER_DIR}" STREQUAL "")
    set(WIN7_WRAPPER_DIR "$ENV{WIN7_WRAPPER_DIR}")
  else()
    set(WIN7_WRAPPER_DIR "/tmp/win7bin")
  endif()
endif()

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(CMAKE_C_COMPILER   "${WIN7_WRAPPER_DIR}/x86_64-w64-mingw32-gcc")
set(CMAKE_CXX_COMPILER "${WIN7_WRAPPER_DIR}/x86_64-w64-mingw32-g++")
set(CMAKE_AR "${WIN7_WRAPPER_DIR}/x86_64-w64-mingw32-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB "${WIN7_WRAPPER_DIR}/x86_64-w64-mingw32-ranlib" CACHE FILEPATH "")
set(CMAKE_STRIP "${WIN7_WRAPPER_DIR}/x86_64-w64-mingw32-strip" CACHE FILEPATH "")
set(CMAKE_RC_COMPILER "${WIN7_WRAPPER_DIR}/x86_64-w64-mingw32-windres")

set(CMAKE_CXX_FLAGS_INIT "-D_WIN32_WINNT=0x0601 -DWINVER=0x0601 -Wa,-mbig-obj")
set(CMAKE_C_FLAGS_INIT   "-D_WIN32_WINNT=0x0601 -DWINVER=0x0601 -Wa,-mbig-obj")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE NEVER)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
