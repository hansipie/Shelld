cmake_minimum_required(VERSION 3.16)
project(shelld VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Sources
set(SOURCES
    main.cpp
    Daemon.cpp
    PTYSession.cpp
    UnixSocket.cpp
)

# Exécutable principal
add_executable(shelld ${SOURCES})

# Warnings stricts (comme clippy en Rust)
target_compile_options(shelld PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror
)

# Threads requis pour std::mutex
find_package(Threads REQUIRED)
target_link_libraries(shelld PRIVATE Threads::Threads)

# Installation
install(TARGETS shelld RUNTIME DESTINATION bin)
