cmake_minimum_required(VERSION 3.18.1)

project("ai_audio_engine" CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_subdirectory(core)
add_subdirectory(harness)
