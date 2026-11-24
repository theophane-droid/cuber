cmake_minimum_required(VERSION 3.10)
project(cuber C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---- Options ----
option(BCVM_ENABLE_NETWORK "Enable network host functions" ON)
option(BCVM_ENABLE_PROCESS "Enable process execution host function" OFF)
option(BCVM_DEBUG "Enable debug logs" OFF)
option(BCVM_ENABLE_CURL "Enable libcurl-based HTTP host functions" OFF)
# WinHTTP backend for the HTTP hostcalls on Windows: no external
# dependency, uses the native winhttp.dll. Default ON when building for
# Windows without libcurl; libcurl takes precedence when both are ON.
if(WIN32 AND NOT BCVM_ENABLE_CURL)
  set(BCVM_ENABLE_WINHTTP_DEFAULT ON)
else()
  set(BCVM_ENABLE_WINHTTP_DEFAULT OFF)
endif()
option(BCVM_ENABLE_WINHTTP "Enable WinHTTP-based HTTP host functions (Windows)" ${BCVM_ENABLE_WINHTTP_DEFAULT})
option(BCVM_EMBED_PAYLOAD "Embed a payload .bc module into the cuber runner" OFF)
# Aggressive size optimization in Release builds (LTO + identical code folding
# with clang/lld on ELF, tighter PE file alignment with MinGW). Turn off with
# -DBCVM_SIZEOPT=OFF if your toolchain misbehaves.
option(BCVM_SIZEOPT "Minimize Release binaries (LTO/ICF, tighter PE alignment)" ON)

# Debugger API + shared library for the Python runtime debugger.
# The shared library (libcuber.so / cuber.dll) exposes the full embedded
# API (bcvm.h + bcvm_debug.h): it doubles as the Python-debugger transport
# (tools/bcdbg_rt.py, same symbols) and as the "compile as a library"
# artifact, so it is built in EVERY profile.
option(BCVM_ENABLE_DEBUG_API "Build the embedded/debug shared library" ON)
# Windows service-host flavor: the exe registers with the SCM when launched
# by the Service Control Manager (StartServiceCtrlDispatcher), and falls
# back to the normal console behavior otherwise. Needs an embedded payload.
if(WIN32)
  option(BCVM_ENABLE_SERVICE "Windows service host (SCM dispatcher + console fallback)" ON)
else()
  set(BCVM_ENABLE_SERVICE OFF)
endif()

set(BCVM_EMBED_PAYLOAD_PATH "" CACHE STRING "Path to a .bc file to embed as payload (module-style, must RET)")

if(MSVC)
  add_definitions(-D_CRT_SECURE_NO_WARNINGS)
endif()

include_directories(${PROJECT_SOURCE_DIR}/include)

# ---- Build flags ----
if(MSVC)
  if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(/O2)
  else()
    add_compile_options(/Od /Zi)
  endif()
else()
  if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(-Os -fdata-sections -ffunction-sections -fno-unwind-tables -fno-asynchronous-unwind-tables)
    add_link_options(-Wl,--gc-sections)
    add_link_options(-s)
    if(BCVM_SIZEOPT)
      # Drop .comment and the ELF build-id note: pure metadata, zero benefit.
      add_compile_options(-fno-ident)
      if(NOT WIN32)
        add_link_options(-Wl,--build-id=none)
        if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
          # Smallest ELF text: per-TU -Oz codegen. Measured 7 KiB smaller than
          # the -flto route at any usable plugin-opt level (lld only accepts
          # O0-O3: O2 inlines for speed, O1/O0 lose the -Oz codegen entirely).
          # Dropping LTO loses cross-TU inlining (speed) but that is not what
          # this profile is for; identical code folding still needs lld.
          add_compile_options(-Oz)
          add_link_options(-fuse-ld=lld -Wl,--icf=all)
          # Clang enables -fstack-protector-strong by default; GCC (the other
          # supported compiler) does not, so dropping it here only aligns the
          # two toolchains (measured: ~3 KiB on the small build).
          add_compile_options(-fno-stack-protector)
        endif()
      endif()
      # NOTE (Windows PE): do NOT lower --file-alignment below the default
      # 512. It looks like a free ~700-byte win but produces binaries that
      # some loaders silently mangle (verified: crash under Wine with the
      # 256 alignment on a slightly different section layout). Not worth it.
    endif()
  else()
    add_compile_options(-O0 -g)
  endif()
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
  add_compile_definitions(DEBUG)
endif()

# ---- Platform sources ----
if(WIN32)
  set(PLATFORM_SRC src/platform_win.c)
else()
  set(PLATFORM_SRC src/platform_posix.c)
endif()

set(BCVM_SOURCES
  src/value.c
  src/bbuf.c
  src/bytecode.c
  src/host.c
  src/host_ffi.c
  src/host_fs.c
  src/host_introspect.c
  src/host_mem.c
  src/host_net.c
  src/host_proc.c
  src/host_text.c
  src/policy.c
  src/util.c
  src/vm_cfg.c
  src/vm_ckpt.c
  src/vm_core.c
  src/vm_exec.c
  ${PLATFORM_SRC}
)

# ---- Dependencies (linked into both bcvm_lib and bcvm_shared) ----
add_library(bcvm_deps INTERFACE)

if(NOT WIN32)
  target_link_libraries(bcvm_deps INTERFACE dl)
endif()

if(WIN32)
  target_link_libraries(bcvm_deps INTERFACE ws2_32)
  target_compile_definitions(bcvm_deps INTERFACE _WIN32_WINNT=0x0601)
  if(BCVM_ENABLE_WINHTTP)
    if(BCVM_ENABLE_CURL)
      message(WARNING "BCVM_ENABLE_WINHTTP and BCVM_ENABLE_CURL are both ON: libcurl wins, WinHTTP backend skipped.")
    else()
      target_link_libraries(bcvm_deps INTERFACE winhttp)
      target_compile_definitions(bcvm_deps INTERFACE BCVM_HAVE_WINHTTP=1)
      list(APPEND BCVM_SOURCES src/host_http_win.c)
    endif()
  endif()
endif()

# ---- Core library ----
add_library(bcvm_lib ${BCVM_SOURCES})
target_link_libraries(bcvm_lib PRIVATE bcvm_deps)

if(BCVM_DEBUG)
  target_compile_definitions(bcvm_lib PRIVATE BCVM_DEBUG=1)
endif()

# ---- Runner ----
add_executable(cuber src/main.c)
if(WIN32 AND BCVM_ENABLE_SERVICE)
  # service host + console fallback in one exe: the SCM dispatcher only
  # engages when launched by the Service Control Manager WITH an embedded
  # payload; everything else (console, module runs) goes straight to cuber_main.
  target_sources(cuber PRIVATE src/service_win.c)
  target_link_libraries(cuber advapi32)
endif()
target_link_libraries(cuber bcvm_lib)

if(BCVM_DEBUG)
  target_compile_definitions(cuber PRIVATE BCVM_DEBUG=1)
endif()

# Optional embedded payload (stored in a custom binary section). If enabled and no
# args are passed at runtime, cuber will run the embedded bootstrap and import this
# payload as proc id 1 (argc 0).
if(BCVM_EMBED_PAYLOAD)
  if(NOT BCVM_EMBED_PAYLOAD_PATH)
    message(FATAL_ERROR "BCVM_EMBED_PAYLOAD is ON but BCVM_EMBED_PAYLOAD_PATH is empty")
  endif()
  # Allow passing a path relative to the repo root.
  if(IS_ABSOLUTE "${BCVM_EMBED_PAYLOAD_PATH}")
    set(EMBED_IN "${BCVM_EMBED_PAYLOAD_PATH}")
  else()
    set(EMBED_IN "${PROJECT_SOURCE_DIR}/${BCVM_EMBED_PAYLOAD_PATH}")
  endif()
  set(EMBED_OUT ${CMAKE_CURRENT_BINARY_DIR}/embed_payload_bc.c)
  add_custom_command(
    OUTPUT ${EMBED_OUT}
    COMMAND ${CMAKE_COMMAND} -E env PYTHONIOENCODING=utf-8
            python3 ${PROJECT_SOURCE_DIR}/tools/embed_bc.py
            --input ${EMBED_IN}
            --output ${EMBED_OUT}
            --symbol BCVM_EMBED_PAYLOAD_BC
            --length_symbol BCVM_EMBED_PAYLOAD_BC_LEN
            --section .bcvm_payload
    DEPENDS ${EMBED_IN} ${PROJECT_SOURCE_DIR}/tools/embed_bc.py ${PROJECT_SOURCE_DIR}/include/embed_payload_bc.h
    VERBATIM
  )
  target_sources(cuber PRIVATE ${EMBED_OUT})
else()
  target_sources(cuber PRIVATE src/embed_payload_bc_stub.c)
endif()

# ---- libcurl (optional, DYNAMIC system library) ----
# The cuber runner links the system's shared libcurl (libcurl.so / libcurl.dll)
# when enabled - the runner stays small and HTTP/TLS fixes come with the OS.
# Windows builds prefer the native WinHTTP backend (no third-party import).
if(BCVM_ENABLE_CURL)
  find_package(CURL REQUIRED)
  target_link_libraries(bcvm_deps INTERFACE CURL::libcurl)
  target_compile_definitions(bcvm_deps INTERFACE BCVM_HAVE_CURL=1)
endif()

# ---- Debug API + shared library (Debug-only by default) ----
if(BCVM_ENABLE_DEBUG_API)
  add_library(bcvm_shared SHARED ${BCVM_SOURCES} src/debug_api.c)
  target_link_libraries(bcvm_shared PRIVATE bcvm_deps)
  target_compile_definitions(bcvm_shared PRIVATE BCVM_SHARED_BUILD=1)
  set_target_properties(bcvm_shared PROPERTIES OUTPUT_NAME "cuber")
  if(WIN32)
    # MinGW prefixes shared targets with "lib" by default: drop it so the
    # artifact is cuber.dll + cuber.dll.a (lib already ends in .so on Linux)
    set_target_properties(bcvm_shared PROPERTIES PREFIX "")
  endif()
  # Ensure symbols are visible for ctypes on non-Windows.
  if(NOT WIN32)
    target_compile_options(bcvm_shared PRIVATE -fvisibility=hidden)
  endif()
endif()

if(WIN32)
  target_link_options(cuber PRIVATE -mconsole)
endif()
