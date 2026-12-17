add_executable(warren-worker main.cpp client.cpp runner.cpp idle.cpp)
target_link_libraries(warren-worker PRIVATE common)
target_compile_options(warren-worker PRIVATE -Wall -Wextra)
