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

# Command-line client (plain socket client, no libghostty-vt)
add_executable(shelld-cli shelld-cli.cpp)
target_compile_options(shelld-cli PRIVATE -Wall -Wextra -Wpedantic -Werror)

# Installation
install(TARGETS shelld shelld-cli RUNTIME DESTINATION bin)

# Code formatting with clang-format (style in ../.clang-format), run through
# uvx so every contributor uses the same pinned version:
#   cmake --build build --target format        # rewrite files in place
#   cmake --build build --target format-check  # fail if a file is not formatted
set(SHELLD_CLANG_FORMAT_VERSION 23.1.5)
file(GLOB SHELLD_FORMAT_SOURCES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp
     ${CMAKE_CURRENT_SOURCE_DIR}/*.hpp)
find_program(UVX_EXECUTABLE uvx)
if(UVX_EXECUTABLE)
    set(SHELLD_CLANG_FORMAT ${UVX_EXECUTABLE} clang-format==${SHELLD_CLANG_FORMAT_VERSION})
    add_custom_target(format
        COMMAND ${SHELLD_CLANG_FORMAT} -i --style=file ${SHELLD_FORMAT_SOURCES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Formatting C++ sources with clang-format ${SHELLD_CLANG_FORMAT_VERSION}"
        VERBATIM)
    add_custom_target(format-check
        COMMAND ${SHELLD_CLANG_FORMAT} --dry-run --Werror --style=file ${SHELLD_FORMAT_SOURCES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Checking C++ formatting with clang-format ${SHELLD_CLANG_FORMAT_VERSION}"
        VERBATIM)
else()
    message(STATUS "uvx not found: format and format-check targets disabled")
endif()
