cmake_minimum_required(VERSION 3.16)
project(shelld VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Sources
set(SOURCES
    main.cpp
    Daemon.cpp
    PTYSession.cpp
    UnixSocket.cpp
    VirtualTerminal.cpp
)

# Exécutable principal
add_executable(shelld ${SOURCES})

# Version header generated from project(VERSION)
configure_file(Version.hpp.in ${CMAKE_CURRENT_BINARY_DIR}/generated/Version.hpp @ONLY)
target_include_directories(shelld PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)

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

# libghostty-vt (terminal emulation), linked statically so the binary has no
# runtime dependency. Found through pkg-config; if it lives in ~/.local, run:
#   PKG_CONFIG_PATH=$HOME/.local/lib/pkgconfig cmake ..
find_package(PkgConfig REQUIRED)
pkg_check_modules(GHOSTTY_VT REQUIRED libghostty-vt-static>=1.0)
# The .pc lists the archive as a raw linker flag, which CMake would place
# before our objects; reference the archive explicitly instead.
find_library(GHOSTTY_VT_ARCHIVE NAMES libghostty-vt.a
             HINTS ${GHOSTTY_VT_LIBDIR} REQUIRED NO_DEFAULT_PATH)
target_include_directories(shelld PRIVATE ${GHOSTTY_VT_INCLUDE_DIRS})
target_compile_options(shelld PRIVATE ${GHOSTTY_VT_CFLAGS_OTHER})
target_link_libraries(shelld PRIVATE ${GHOSTTY_VT_ARCHIVE})

# Installation
install(TARGETS shelld RUNTIME DESTINATION bin)
