add_executable(thump main.cpp client.cpp commands/ping.cpp commands/submit.cpp commands/wake.cpp)
target_link_libraries(thump PRIVATE common)
target_compile_options(thump PRIVATE -Wall -Wextra)
install(TARGETS thump)
