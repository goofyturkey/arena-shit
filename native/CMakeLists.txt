cmake_minimum_required(VERSION 3.22.1)
project(dartloader LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(DARTLOADER_CORE_SOURCES
    core/src/sha256.cpp
    core/src/pe_clr.cpp
    core/src/cil_decoder.cpp
    core/src/codegen_arm64.cpp
    core/src/codegen_arm32.cpp
    core/src/translator.cpp
    core/src/disasm.cpp
    core/src/elf_emitter.cpp
    core/src/hook_engine.cpp
    core/src/il2cpp_bridge.cpp
    core/src/melon_runtime.cpp
)

add_library(dartloader_core STATIC ${DARTLOADER_CORE_SOURCES})
target_include_directories(dartloader_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core/include)
target_compile_options(dartloader_core PRIVATE -Wall -Wextra)

if(ANDROID)
    find_library(log-lib log)
    add_library(dartloader SHARED core/src/jni_bridge.cpp)
    target_link_libraries(dartloader PRIVATE dartloader_core ${log-lib} dl)
    target_compile_options(dartloader PRIVATE -Wall -Wextra)
else()
    add_executable(dartloader-cli cli/main.cpp)
    target_link_libraries(dartloader-cli PRIVATE dartloader_core dl)
endif()
