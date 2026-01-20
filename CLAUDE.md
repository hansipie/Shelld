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
- **popen/fork+exec**: Process execution (PTY support planned)

## Key Design Decisions

- Unix socket for local communication (fast, secure via FS permissions)
- PTY support required for interactive programs (vim, less, etc.)
- Real-time streaming of output (not buffered until command completion)
- Multiple independent sessions in parallel
- Session state persistence (env vars, working directory)

## Reference Projects

- **shpool** (Rust): Closest implementation, session persistence via Unix socket
- **shellmgr** (Go): REST API multi-shell manager (has race conditions, no PTY)

## Build Commands

```bash
# With CMake
cd src
mkdir build && cd build
cmake ..
make

# Direct compilation
cd src
g++ -std=c++17 -Wall -Wextra -Wpedantic -o shelld \
    main.cpp Daemon.cpp Session.cpp UnixSocket.cpp -pthread

# Run daemon
./shelld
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
- Use RAII for resource management (sockets, file descriptors)
- Authentication via Unix socket UID verification as minimum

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
