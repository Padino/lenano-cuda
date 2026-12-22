cmake_minimum_required(VERSION 3.24)
project(LenanoCUDA VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(BUILD_SHARED_LIBS OFF)

# Target Ada Lovelace (SM 89: RTX 4070 / RTX 4070 Ti Super), Ampere (SM 86), Blackwell (SM 120)
if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES OR CMAKE_CUDA_ARCHITECTURES STREQUAL "")
  set(CMAKE_CUDA_ARCHITECTURES "89" CACHE STRING "CUDA architectures (default SM 89 Ada Lovelace)" FORCE)
endif()

# Allow Visual Studio 2026 / newer MSVC compilers with CUDA nvcc
if(MSVC)
  string(APPEND CMAKE_CUDA_FLAGS " -allow-unsupported-compiler")
  add_compile_options(
    "$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8;/bigobj>"
    "$<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8,/bigobj>"
  )
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

set(LLAMA_BUILD_TOOLS ON CACHE BOOL "" FORCE)
set(LLAMA_BUILD_SERVER ON CACHE BOOL "" FORCE)
set(LLAMA_BUILD_COMMON ON CACHE BOOL "" FORCE)
set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_APP OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_UI OFF CACHE BOOL "" FORCE)
set(LLAMA_USE_PREBUILT_UI OFF CACHE BOOL "" FORCE)
set(LLAMA_OPENSSL OFF CACHE BOOL "" FORCE)

set(GGML_CUDA ON CACHE BOOL "" FORCE)
set(GGML_CUDA_FA_ALL_QUANTS ON CACHE BOOL "" FORCE)
set(GGML_CUDA_GRAPHS ON CACHE BOOL "" FORCE)
set(GGML_CUDA_F16 ON CACHE BOOL "" FORCE)
set(GGML_NATIVE ON CACHE BOOL "" FORCE)

set(UPSTREAM "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llama.cpp")
if(NOT EXISTS "${UPSTREAM}/CMakeLists.txt")
  message(FATAL_ERROR "Missing third_party/llama.cpp. Run scripts/build-windows.ps1 or clone ggml-org/llama.cpp at 20dfac5 and apply patches/llama/0001-lenano-cuda-engine.patch")
endif()

include_directories("${CMAKE_CURRENT_SOURCE_DIR}/include")
add_subdirectory(third_party/llama.cpp EXCLUDE_FROM_ALL)

# Core Lenano-CUDA server
add_executable(lenano-cuda-server
  apps/lenano-cuda-server.cpp
  src/cuda/gpu_governor_cuda.cpp
  src/runtime/moe_telemetry.cpp
  src/runtime/telemetry.cpp
  src/runtime/http.cpp
)
target_include_directories(lenano-cuda-server PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${UPSTREAM}/vendor"
)
target_compile_definitions(lenano-cuda-server PRIVATE LENANO_HOME="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(lenano-cuda-server PRIVATE llama-server-impl)

if(WIN32)
  target_link_libraries(lenano-cuda-server PRIVATE psapi)

  # Native zero-dependency Windows System Tray app matching Lenano macOS menu bar UI
  add_executable(lenano-tray WIN32
    windows-tray/lenano_tray.cpp
  )
  target_include_directories(lenano-tray PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${UPSTREAM}/vendor"
  )
  target_compile_definitions(lenano-tray PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    LENANO_HOME="${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_link_libraries(lenano-tray PRIVATE
    user32 gdi32 gdiplus shell32 advapi32 dwmapi winhttp psapi iphlpapi ws2_32
  )

  # Single-file zero-dependency Windows GUI Setup Wizard (LenanoCUDA-Setup.exe)
  add_executable(lenano-setup WIN32
    installer/lenano_setup.cpp
  )
  set_target_properties(lenano-setup PROPERTIES OUTPUT_NAME "LenanoCUDA-Setup")
  target_compile_definitions(lenano-setup PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(lenano-setup PRIVATE
    user32 gdi32 gdiplus shell32 ole32 advapi32 dwmapi comctl32 winhttp
  )
else()
  target_link_libraries(lenano-cuda-server PRIVATE dl pthread)
endif()
