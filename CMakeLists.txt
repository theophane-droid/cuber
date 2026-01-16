cmake_minimum_required(VERSION 3.10)
project(mbc C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Os -s -fdata-sections -ffunction-sections -fno-unwind-tables -fno-asynchronous-unwind-tables")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--gc-sections")

option(BCVM_ENABLE_NETWORK "Enable network host functions" ON)
option(BCVM_ENABLE_PROCESS "Enable process execution host function" OFF)
option(BCVM_DEBUG "Enable debug logs" OFF)

if(MSVC)
  add_definitions(-D_CRT_SECURE_NO_WARNINGS)
endif()

include_directories(${PROJECT_SOURCE_DIR}/include)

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
  src/vm_cfg.c
  src/vm_core.c
  src/vm_exec.c
  ${PLATFORM_SRC}
)

add_executable(mbc src/main.c)
if(BCVM_DEBUG)
  target_compile_definitions(bcvm_lib PRIVATE BCVM_DEBUG=1)
  target_compile_definitions(mbc PRIVATE BCVM_DEBUG=1)
endif()
target_link_libraries(mbc bcvm_lib)
target_link_libraries(bcvm_lib curl)

if(WIN32)
  target_link_options(mbc PRIVATE -mconsole)
  target_link_libraries(mbc ws2_32)
  target_compile_definitions(bcvm_lib PRIVATE _WIN32_WINNT=0x0601)
endif()
