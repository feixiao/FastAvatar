cmake_minimum_required(VERSION 3.18.1)

project("audio_engine" CXX C)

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

# Header include search directories
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include/onnxruntime
)

# AI Audio Engine Unified Source Files
set(AE_SOURCES
    src/CpuAffinity.cpp
    src/IntentArbiter.cpp
    src/TinyIntentClassifier.cpp
    src/StreamingSentenceChunker.cpp
    src/WatchdogAndRepetition.cpp
    src/ThreeTierMemory.cpp
    src/FullDuplexAudioIO.cpp
    src/AudioAgentPipeline.cpp
    src/MnnLlmEngine.cpp
    src/SherpaOnnxPerceptionEngine.cpp
    src/SherpaOnnxTtsEngine.cpp
    src/TextFrontend.cpp
    src/TinyVocaTtsEngine.cpp
    src/EmotionPerceptor.cpp
    src/CompanionPersona.cpp
    src/MemoryStore.cpp
    src/ExplicitMemoryHandler.cpp
    src/CloudBridge.cpp
    src/MemoryExtractor.cpp
    src/EvolutionWorker.cpp
    src/PostSpeechClerk.cpp
    src/ReflectionWorker.cpp
    src/ConversationRouter.cpp
    src/SkillRegistry.cpp
    src/CharacterRegistry.cpp
    src/Harness.cpp
    src/ae_c_api.cpp
    src/HttpLlmEngine.cpp
    src/platform/PosixFileSystem.cpp
    src/platform/PosixHttpClient.cpp
)

# Optional Oboe support for Android
if(ANDROID)
    find_package(oboe CONFIG QUIET)
    if(oboe_FOUND)
        message(STATUS "Found Oboe via Android Prefab.")
        add_definitions(-DAUDIO_AGENT_USE_OBOE)
    endif()
endif()

# 1. Static library (ideal for Go cgo static linking)
add_library(ae_static STATIC ${AE_SOURCES})
set_target_properties(ae_static PROPERTIES OUTPUT_NAME "ae")

# 2. Shared library (.dylib / .so)
add_library(ae SHARED ${AE_SOURCES})
set_target_properties(ae PROPERTIES OUTPUT_NAME "ae")


# 3. Unified Unit Test Executable (25 Test Suites)
add_executable(ae_test
    ${AE_SOURCES}
    test/core_test_main.cpp
    test/harness_test_main.cpp
    test/ae_test_main.cpp
)

# 4. Benchmark Executable
add_executable(ae_bench
    ${AE_SOURCES}
    test/ae_bench_main.cpp
)

# 5. Interactive CLI Executable (Pure Text / Terminal Audio Agent)
add_executable(ae_cli
    ${AE_SOURCES}
    cli/main.cpp
)
# 6. Standalone Native TinyVoca TTS Tool & Daemon
add_executable(tiny_voca_tts
    src/TextFrontend.cpp
    src/TinyVocaTtsEngine.cpp
    cli/tiny_voca_cli.cpp
)
set_target_properties(tiny_voca_tts PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../bin")


if(ANDROID)
    target_link_libraries(ae android log OpenSLES)
    target_link_libraries(ae_test android log OpenSLES)
    target_link_libraries(ae_cli android log OpenSLES)
    if(oboe_FOUND)
        target_link_libraries(ae oboe::oboe)
        target_link_libraries(ae_cli oboe::oboe)
    endif()
elseif(APPLE)
    # macOS CoreAudio / AudioToolbox / AudioUnit (VoiceProcessingIO hardware AEC)
    target_link_libraries(ae "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox" "-framework AudioUnit")
    target_link_libraries(ae_test "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox" "-framework AudioUnit")
    target_link_libraries(ae_bench "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox" "-framework AudioUnit")
    target_link_libraries(ae_cli "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox" "-framework AudioUnit")
    target_link_libraries(tiny_voca_tts "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox" "-framework AudioUnit")

# Terminal line editing & command history support (libedit / readline)
if(APPLE)
    target_link_libraries(ae_cli edit)
    target_compile_definitions(ae_cli PRIVATE HAVE_LIBEDIT=1)
elseif(NOT ANDROID)
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(LIBEDIT QUIET libedit)
        pkg_check_modules(READLINE QUIET readline)
    endif()
    if(LIBEDIT_FOUND)
        target_link_libraries(ae_cli ${LIBEDIT_LIBRARIES})
        target_include_directories(ae_cli PRIVATE ${LIBEDIT_INCLUDE_DIRS})
        target_compile_definitions(ae_cli PRIVATE HAVE_LIBEDIT=1)
    elseif(READLINE_FOUND)
        target_link_libraries(ae_cli ${READLINE_LIBRARIES})
        target_include_directories(ae_cli PRIVATE ${READLINE_INCLUDE_DIRS})
        target_compile_definitions(ae_cli PRIVATE HAVE_READLINE=1)
    endif()
endif()
endif()
