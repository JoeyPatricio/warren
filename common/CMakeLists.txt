add_library(common STATIC protocol.cpp)
target_include_directories(common PUBLIC ${PROJECT_SOURCE_DIR})
target_compile_options(common PRIVATE -Wall -Wextra)
