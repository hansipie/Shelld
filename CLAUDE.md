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

### Synchronous Commands

```bash
# Create a session
echo "CREATE mysession" | nc -U /tmp/shelld.sock

# List sessions
echo "LIST" | nc -U /tmp/shelld.sock

# Execute command (sync, 30s timeout)
echo "EXEC mysession ls -la" | nc -U /tmp/shelld.sock

# Show help
echo "HELP" | nc -U /tmp/shelld.sock

# Stop daemon
echo "EXIT" | nc -U /tmp/shelld.sock
```

### Asynchronous Commands (for long-running operations)

```bash
# Start an async job (returns job ID)
echo "EXEC_ASYNC mysession 'sleep 10 && echo Done'" | nc -U /tmp/shelld.sock
# Output: OK: Job 1

# Check job status
echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
# Output: RUNNING elapsed_ms=5234

# Get partial output (while job is running)
echo "JOB_OUTPUT mysession 1 partial" | nc -U /tmp/shelld.sock

# Get final output (after job completes)
echo "JOB_OUTPUT mysession 1" | nc -U /tmp/shelld.sock
# Output: Done

# List all jobs in session
echo "JOB_LIST mysession" | nc -U /tmp/shelld.sock

# Cancel a running job
echo "JOB_CANCEL mysession 1" | nc -U /tmp/shelld.sock

# Cleanup finished job
echo "JOB_CLEANUP mysession 1" | nc -U /tmp/shelld.sock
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
├── CMakeLists.txt       # Build configuration
├── main.cpp             # Entry point with signal handlers
├── Daemon.hpp/cpp       # Main daemon class (connection handling, session management)
├── PTYSession.hpp/cpp   # PTY-based shell session (command execution, reader thread)
├── UnixSocket.hpp/cpp   # Unix socket wrapper (RAII)
└── Session.hpp/cpp      # Legacy popen-based session (deprecated, not used)
```

## Architecture Details

### PTYSession Class
- **Purpose**: Manages a persistent bash shell process via pseudo-terminal
- **Key Components**:
  - PTY master/slave pair created via `posix_openpt`
  - Forked bash process (`--norc --noprofile`) attached to PTY slave
  - **Reader thread**: Continuously consumes PTY output into ring buffer (max 1000 entries)
  - **Job monitor thread**: Checks async job completion every 500ms
  - Command execution uses unique markers for output delimitation
  - Job tracking via `std::unordered_map<uint64_t, Job>`
- **Thread Safety**:
  - All public methods are thread-safe via `state_mutex_` and `output_mutex_`
  - Job operations protected by `jobs_mutex_`
  - Atomic counters for command and job IDs
- **Lifecycle**: Created on-demand, destroyed when session is destroyed or bash exits
- **API**:
  - **Synchronous**: `execute()` - blocks until completion (30s timeout)
  - **Asynchronous**: `start_job()`, `get_job_state()`, `get_job_info()`, `get_job_output()`, `cancel_job()`, `list_jobs()`, `cleanup_job()`

### Daemon Class
- **Purpose**: Manages Unix socket listener and session collection
- **Concurrency Model**:
  - One thread per client connection (max 10 concurrent handlers)
  - Session map protected by `sessions_mutex_`
  - Uses `std::shared_ptr<PTYSession>` for safe concurrent access
- **Commands**:
  - **Session Management**: CREATE, LIST, DESTROY, HELP, EXIT
  - **Synchronous Execution**: EXEC (30s timeout)
  - **Asynchronous Execution**: EXEC_ASYNC, JOB_STATUS, JOB_OUTPUT, JOB_LIST, JOB_CANCEL, JOB_CLEANUP
  - **Other**: INTERRUPT, SETENV

### Command Execution Flow (Synchronous)
1. Client sends `EXEC <session> <command>` via Unix socket
2. Daemon retrieves session from map (thread-safe)
3. PTYSession writes command with markers to PTY master
4. Reader thread continuously reads output into ring buffer
5. Execute method waits for end marker (30s timeout)
6. Output extracted between markers, cleaned, and returned
7. Working directory updated from `__PWD__:` marker

### Async Job Execution Flow
1. Client sends `EXEC_ASYNC <session> <command>` via Unix socket
2. Daemon creates a Job object with unique ID and markers
3. Command sent to PTY, job registered in tracking map
4. Client receives job ID immediately (non-blocking)
5. Job monitor thread checks for completion every 500ms
6. Client polls with `JOB_STATUS` to check progress
7. Client retrieves output with `JOB_OUTPUT` (partial or final)
8. Completed jobs auto-cleanup after 1 hour

**Job States**: RUNNING, COMPLETED, FAILED, TIMEOUT, CANCELLED

**Key Features**:
- Multiple concurrent jobs per session supported
- Configurable timeout (default: 10 minutes)
- Pseudo-streaming via partial output polling
- Thread-safe job tracking with `jobs_mutex_`
- SIGINT support for cancellation

## Important Implementation Details

### Output Parsing Strategy
- Commands are wrapped with unique markers: `echo '__SHELLD_START_<id>__' && <command> && echo '__SHELLD_END_<id>__'`
- Working directory tracked via: `echo '__PWD__:'$(pwd)` appended after each command
- First line after start marker is skipped (echo of command itself)
- ANSI escape sequences stripped via regex in reader thread
- 30-second timeout for command completion

### PTY Configuration
- Terminal echo disabled via `tcgetattr`/`tcsetattr` to avoid duplicate output
- Bash launched with `--norc --noprofile` for clean, predictable environment
- Empty PS1 prompt to minimize interference with output parsing
- Default window size: not explicitly set (inherits system default)

### Error Handling
- PTY creation failures throw `std::runtime_error` in constructor
- Command execution returns `std::optional<std::string>` (nullopt on failure)
- Session death detected via `kill(pid, 0)` probe
- Reader thread stops on PTY closure or read errors

### Security Considerations
- Session names validated: `[A-Za-z0-9_-]{1,64}` only
- Shell commands escaped in single quotes: `'cmd'` becomes `'\''cmd'\''`
- Environment variable keys validated: `^[A-Za-z_][A-Za-z0-9_]*$`
- No privilege separation yet (runs as user who started daemon)

## Known Limitations

- **Synchronous EXEC**: 30-second hard timeout, blocks until completion
- **Async jobs**: Pseudo-streaming only (polling-based, not real-time)
- **No interactive stdin**: Cannot respond to prompts from commands
- **Cancellation**: SIGINT sent to entire session (may affect multiple jobs)
- **Memory**: All job output stored in RAM until completion or cleanup
- **Working directory tracking**: Requires parsing, not foolproof
- **Connection limits**: Max 10 concurrent client connections
- **Authentication**: Relies solely on Unix socket filesystem permissions
- **Job persistence**: Jobs lost on daemon restart (no disk persistence)

## Language

- English is the main language for this application
- Documentation must be written in English
