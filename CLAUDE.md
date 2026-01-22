# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

Shelld is a persistent shell daemon project in C++. The daemon maintains shell sessions that persist across client connections, enabling command execution via API without spawning new shell processes for each command.

## Target Architecture

```
┌─────────────┐     ┌──────────────────┐     ┌─────────────┐
│   Client    │────▶│  Daemon (Shell)  │────▶│   PTY/Bash  │
│  (CLI/API)  │◀────│   - Queue cmds   │◀────│             │
└─────────────┘     │   - Gestion I/O  │     └─────────────┘
                    └──────────────────┘
```

## Tech Stack

- **C++17**: Modern C++ standard
- **std::thread / std::mutex**: Concurrency primitives
- **std::shared_ptr**: Shared ownership (equivalent to Rust's Arc)
- **Unix sockets**: Local IPC via sys/socket.h
- **PTY (Pseudo-Terminal)**: Full interactive program support via posix_openpt/fork/exec

## Key Design Decisions

- Unix socket for local communication (fast, secure via FS permissions)
- PTY-based sessions for interactive programs (vim, less, htop) and full shell behavior
- Asynchronous reader thread per session for non-blocking output capture
- Multiple independent sessions in parallel with thread-safe management
- Session state persistence (env vars, working directory) tracked by parsing command output
- Unique markers for command output delimitation and reliable working directory updates
- ANSI code stripping for clean output processing

## Reference Projects

- **shpool** (Rust): Closest implementation, session persistence via Unix socket
- **shellmgr** (Go): REST API multi-shell manager (has race conditions, no PTY)

## Build Commands

```bash
# With CMake (recommended)
cd src
mkdir -p build && cd build
cmake ..
make

# Or direct compilation
cd src
g++ -std=c++17 -Wall -Wextra -Wpedantic -o shelld \
    main.cpp Daemon.cpp PTYSession.cpp UnixSocket.cpp -pthread

# Run daemon
./build/shelld          # if built with CMake
./shelld                # if built directly

# Custom socket path
./shelld /tmp/custom.sock
```

## Testing

```bash
# Create a session
echo "CREATE mysession" | nc -U /tmp/shelld.sock

# List sessions
echo "LIST" | nc -U /tmp/shelld.sock

# Execute command
echo "EXEC mysession ls -la" | nc -U /tmp/shelld.sock

# Show help
echo "HELP" | nc -U /tmp/shelld.sock

# Stop daemon
echo "EXIT" | nc -U /tmp/shelld.sock
```

## Development Notes

- Prefer exceptions or std::optional over raw error codes
- Use `std::shared_ptr` with `std::mutex` for shared state between sessions
- Use RAII for resource management (sockets, file descriptors, PTY masters)
- PTY reader threads use select() with timeouts for responsive shutdown
- Command markers (`__SHELLD_START_*__`, `__SHELLD_END_*__`) ensure reliable output parsing
- Working directory tracked via `__PWD__:$(pwd)` injection after each command
- ANSI escape sequences stripped automatically in reader thread
- Signal handling: SIGPIPE ignored to prevent daemon crashes on client disconnection
- SIGCHLD handler reaps zombie processes from terminated sessions

## Project Structure

```
src/
├── CMakeLists.txt      # Build configuration
├── main.cpp            # Entry point
├── Daemon.hpp/cpp      # Main daemon class
├── Session.hpp/cpp     # Shell session management
└── UnixSocket.hpp/cpp  # Unix socket wrapper (RAII)
```

## Language

- English is the main language for this application.
- Documentation must be written in English
