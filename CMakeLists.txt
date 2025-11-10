cmake_minimum_required(VERSION 3.10)
project(bcvm C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Os -s -fdata-sections -ffunction-sections -fno-unwind-tables -fno-asynchronous-unwind-tables")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--gc-sections")

option(BCVM_ENABLE_NETWORK "Enable network host functions" ON)
option(BCVM_ENABLE_PROCESS "Enable process execution host function" OFF)

if(MSVC)
  add_definitions(-D_CRT_SECURE_NO_WARNINGS)
endif()

include_directories(${PROJECT_SOURCE_DIR}/include)

# ---------- [libffi detection ] ----------
find_package(PkgConfig)
if(PkgConfig_FOUND)
  pkg_check_modules(LIBFFI libffi)
endif()

set(LIBFFI_STATIC_LIB "" CACHE FILEPATH "Path to libffi static library (.a or .lib)")
set(LIBFFI_INCLUDE_DIRS "" CACHE PATH "Path to libffi include directory")

# Use explicit path
if(EXISTS "${LIBFFI_STATIC_LIB}" AND EXISTS "${LIBFFI_INCLUDE_DIRS}/ffi.h")
  message(STATUS "Using user-provided libffi:")
  message(STATUS "  lib: ${LIBFFI_STATIC_LIB}")
  message(STATUS "  include: ${LIBFFI_INCLUDE_DIRS}")
else()
# Else fallback
  if(LIBFFI_FOUND)
    foreach(lib ${LIBFFI_LIBRARIES})
      if(EXISTS "${lib}")
        if(lib MATCHES "\\.(a|lib)$")
          set(LIBFFI_STATIC_LIB ${lib})
          break()
        endif()
      endif()
    endforeach()
  endif()

  # Else fallback
  if(NOT LIBFFI_STATIC_LIB)
    if(WIN32)
      if(EXISTS "${PROJECT_SOURCE_DIR}/lib/libffi-8.lib")
        set(LIBFFI_STATIC_LIB "${PROJECT_SOURCE_DIR}/lib/libffi-8.lib")
        set(LIBFFI_INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/include")
      elseif(EXISTS "C:/libs/libffi/lib/libffi-8.lib")
        set(LIBFFI_STATIC_LIB "C:/libs/libffi/lib/libffi-8.lib")
        set(LIBFFI_INCLUDE_DIRS "C:/libs/libffi/include")
      endif()
    elseif(EXISTS "/usr/local/lib/libffi.a")
      set(LIBFFI_STATIC_LIB "/usr/local/lib/libffi.a")
      set(LIBFFI_INCLUDE_DIRS "/usr/local/include")
    endif()
  endif()
endif()

# Error
if(NOT LIBFFI_STATIC_LIB)
  message(FATAL_ERROR "libffi not found. Please set -DLIBFFI_STATIC_LIB=<path> and -DLIBFFI_INCLUDE_DIRS=<path>")
endif()

message(STATUS "libffi include dirs: ${LIBFFI_INCLUDE_DIRS}")
message(STATUS "libffi static lib: ${LIBFFI_STATIC_LIB}")

include_directories(${LIBFFI_INCLUDE_DIRS})

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_definitions(DEBUG)
endif()


if(WIN32)
  set(PLATFORM_SRC src/platform_win.c)
else()
  set(PLATFORM_SRC src/platform_posix.c)
endif()

add_library(bcvm_lib
  src/value.c
  src/bytecode.c
  src/host.c
  src/policy.c
  src/util.c
  src/vm_internal.h
  src/vm_cfg.c
  src/vm_core.c
  src/vm_exec.c
  ${PLATFORM_SRC}
  src/host_ffi.c
  src/ffi_types.c
)

add_executable(bcvm src/main.c)
target_link_libraries(bcvm bcvm_lib ${LIBFFI_STATIC_LIB})

if(WIN32)
  target_link_options(bcvm PRIVATE -mconsole)
  target_link_libraries(bcvm ws2_32)
  target_compile_definitions(bcvm_lib PRIVATE _WIN32_WINNT=0x0601)
endif()

# Tests (simple built-in runner)
# add_executable(bcvm_tests tests/tests.c)
# target_link_libraries(bcvm_tests bcvm_lib ${LIBFFI_STATIC_LIB})
# if(WIN32)
  # target_link_libraries(bcvm_tests ws2_32)
# endif()
