cmake_minimum_required(VERSION 3.18.1)

project("avatar_harness" CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Optimization & Architecture Flags
add_compile_options(
    -O3
    -fPIC
    -Wall
    -Wextra
    -Wno-unused-parameter
)

if(APPLE)
    set(CMAKE_MACOSX_RPATH 1)
elseif(ANDROID AND ANDROID_ABI STREQUAL "arm64-v8a")
    add_compile_options(-march=armv8.2-a+dotprod+fp16)
endif()

set(CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../core")

# Header include search directories
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CORE_DIR}/include
)

# Harness source files
set(HARNESS_SOURCES
    src/Harness.cpp
    src/MemoryStore.cpp
    src/CloudBridge.cpp
    src/MemoryExtractor.cpp
    src/ExplicitMemoryHandler.cpp
    src/ConversationRouter.cpp
    src/harness_c_api.cpp
    src/platform/PosixFileSystem.cpp
)

# Core source files required by Harness
set(CORE_SOURCES
    ${CORE_DIR}/src/CpuAffinity.cpp
    ${CORE_DIR}/src/IntentArbiter.cpp
    ${CORE_DIR}/src/TinyIntentClassifier.cpp
    ${CORE_DIR}/src/StreamingSentenceChunker.cpp
    ${CORE_DIR}/src/WatchdogAndRepetition.cpp
    ${CORE_DIR}/src/ThreeTierMemory.cpp
    ${CORE_DIR}/src/FullDuplexAudioIO.cpp
    ${CORE_DIR}/src/AudioAgentPipeline.cpp
    ${CORE_DIR}/src/MnnLlmEngine.cpp
    ${CORE_DIR}/src/SherpaOnnxPerceptionEngine.cpp
    ${CORE_DIR}/src/CompanionPersona.cpp
    ${CORE_DIR}/src/audio_agent_c_api.cpp
)

# 1. Static library (ideal for Go CGo and JNI static linking)
add_library(avatar_harness_static STATIC
    ${HARNESS_SOURCES}
    ${CORE_SOURCES}
)
set_target_properties(avatar_harness_static PROPERTIES OUTPUT_NAME "avatar_harness")

# 2. Shared library (.dylib / .so)
add_library(avatar_harness SHARED
    ${HARNESS_SOURCES}
    ${CORE_SOURCES}
)

# 3. Harness Unit Test Executable
add_executable(harness_test
    ${HARNESS_SOURCES}
    ${CORE_SOURCES}
    test/harness_test_main.cpp
)

if(ANDROID)
    target_link_libraries(avatar_harness android log OpenSLES)
    target_link_libraries(harness_test android log OpenSLES)
elseif(APPLE)
    target_link_libraries(avatar_harness "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
    target_link_libraries(harness_test "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
endif()
