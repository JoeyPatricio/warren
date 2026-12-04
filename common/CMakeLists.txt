add_library(common STATIC protocol.cpp)
target_include_directories(common PUBLIC ${PROJECT_SOURCE_DIR})
target_compile_options(common PRIVATE -Wall -Wextra)

add_executable(protocol_test tests/protocol_test.cpp)
target_compile_options(protocol_test PRIVATE -Wall -Wextra)
target_link_libraries(protocol_test PRIVATE common)
add_test(NAME protocol COMMAND protocol_test)
