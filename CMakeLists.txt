cmake_minimum_required(VERSION 3.20)
project(warren VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_subdirectory(common)
add_subdirectory(hutch)
add_subdirectory(thump)
add_subdirectory(worker)

enable_testing()
add_test(NAME integration
         COMMAND ${PROJECT_SOURCE_DIR}/tests/integration.sh ${PROJECT_BINARY_DIR})
