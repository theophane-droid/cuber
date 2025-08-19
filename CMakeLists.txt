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

# ---------- [libffi detection] ----------
find_package(PkgConfig)
if(PkgConfig_FOUND)
  pkg_check_modules(LIBFFI libffi)
endif()

set(LIBFFI_STATIC_LIB "")

# Si pkg-config a trouvé quelque chose, regarder si c’est un .a
if(LIBFFI_FOUND)
  foreach(lib ${LIBFFI_LIBRARIES})
    if(EXISTS "${lib}")
      if(lib MATCHES "\\.a$")
        set(LIBFFI_STATIC_LIB ${lib})
        break()
      endif()
    endif()
  endforeach()
endif()

# Sinon essayer explicitement /usr/local/lib/libffi.a
if(NOT LIBFFI_STATIC_LIB AND EXISTS "/usr/local/lib/libffi.a")
  set(LIBFFI_STATIC_LIB "/usr/local/lib/libffi.a")
  set(LIBFFI_INCLUDE_DIRS "/usr/local/include")
endif()

if(NOT LIBFFI_STATIC_LIB)
  message(FATAL_ERROR "Static libffi not found (.a). Please install libffi static dev package or build libffi from source")
endif()

message(STATUS "libffi include dirs: ${LIBFFI_INCLUDE_DIRS}")
message(STATUS "libffi static lib: ${LIBFFI_STATIC_LIB}")

include_directories(${LIBFFI_INCLUDE_DIRS})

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
  target_link_libraries(bcvm ws2_32)
  target_compile_definitions(bcvm_lib PRIVATE _WIN32_WINNT=0x0601)
endif()

# Tests (simple built-in runner)
add_executable(bcvm_tests tests/tests.c)
target_link_libraries(bcvm_tests bcvm_lib ${LIBFFI_STATIC_LIB})
if(WIN32)
  target_link_libraries(bcvm_tests ws2_32)
endif()
