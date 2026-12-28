add_executable(hutch main.cpp logs.cpp notify.cpp queue.cpp scripts.cpp server.cpp usage.cpp wake.cpp)
target_compile_options(hutch PRIVATE -Wall -Wextra)
target_link_libraries(hutch PRIVATE common sqlite3)
