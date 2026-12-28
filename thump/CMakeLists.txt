add_executable(thump main.cpp client.cpp commands/cancel.cpp commands/history.cpp commands/logs.cpp commands/ping.cpp commands/sleep.cpp commands/status.cpp commands/submit.cpp commands/wait.cpp commands/wake.cpp)
target_link_libraries(thump PRIVATE common)
target_compile_options(thump PRIVATE -Wall -Wextra)
install(TARGETS thump)
