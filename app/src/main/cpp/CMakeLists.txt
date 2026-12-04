cmake_minimum_required(VERSION 3.22.1)
project(hexstrain LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Oboe comes from Maven as a prefab package (see app/build.gradle.kts)
find_package(oboe REQUIRED CONFIG)

add_library(hexstrain SHARED engine.cpp native-lib.cpp)
target_compile_options(hexstrain PRIVATE -O2 -Wall -Wno-unused-variable -Wno-misleading-indentation)
target_link_libraries(hexstrain oboe::oboe log android)
