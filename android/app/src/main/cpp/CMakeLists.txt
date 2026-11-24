cmake_minimum_required(VERSION 3.18.1)

project("audio_agent" CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Optimization & Architecture Flags (Section 3.2)
add_compile_options(
    -O3
    -fPIC
    -Wall
    -Wextra
    -Wno-unused-parameter
)

if(ANDROID_ABI STREQUAL "arm64-v8a")
    add_compile_options(-march=armv8.2-a+dotprod+fp16)
endif()

set(AE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../ae")

# Header include search directories
include_directories(
    ${AE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# Source files
set(AUDIO_AGENT_SOURCES
    ${AE_DIR}/src/CpuAffinity.cpp
    ${AE_DIR}/src/IntentArbiter.cpp
    ${AE_DIR}/src/TinyIntentClassifier.cpp
    ${AE_DIR}/src/StreamingSentenceChunker.cpp
    ${AE_DIR}/src/WatchdogAndRepetition.cpp
    ${AE_DIR}/src/ThreeTierMemory.cpp
    ${AE_DIR}/src/FullDuplexAudioIO.cpp
    ${AE_DIR}/src/AudioAgentPipeline.cpp
    ${AE_DIR}/src/MnnLlmEngine.cpp
    ${AE_DIR}/src/SherpaOnnxPerceptionEngine.cpp
    ${AE_DIR}/src/SherpaOnnxTtsEngine.cpp
    ${AE_DIR}/src/TextFrontend.cpp
    ${AE_DIR}/src/TinyVocaTtsEngine.cpp
    ${AE_DIR}/src/EmotionPerceptor.cpp
    ${AE_DIR}/src/CompanionPersona.cpp
    ${AE_DIR}/src/MemoryStore.cpp
    ${AE_DIR}/src/ExplicitMemoryHandler.cpp
    ${AE_DIR}/src/CloudBridge.cpp
    ${AE_DIR}/src/MemoryExtractor.cpp
    ${AE_DIR}/src/EvolutionWorker.cpp
    ${AE_DIR}/src/ConversationRouter.cpp
    ${AE_DIR}/src/SkillRegistry.cpp
    ${AE_DIR}/src/CharacterRegistry.cpp
    ${AE_DIR}/src/Harness.cpp
    ${AE_DIR}/src/ae_c_api.cpp
    ${AE_DIR}/src/HttpLlmEngine.cpp
    ${AE_DIR}/src/platform/PosixFileSystem.cpp
    ${AE_DIR}/src/platform/PosixHttpClient.cpp
    src/NativeJniBridge.cpp
)

# Check for Oboe package via Android Prefab
find_package(oboe CONFIG QUIET)

if(oboe_FOUND)
    message(STATUS "Found Oboe via Android Prefab.")
    add_definitions(-DAUDIO_AGENT_USE_OBOE)
else()
    message(STATUS "Oboe not found via Prefab, attempting FetchContent or fallback.")
endif()

# Build shared library libaudio_agent.so
add_library(audio_agent SHARED ${AUDIO_AGENT_SOURCES})

# Target link dependencies
target_link_libraries(
    audio_agent
    android
    log
    OpenSLES
)

if(oboe_FOUND)
    target_link_libraries(audio_agent oboe::oboe)
endif()
