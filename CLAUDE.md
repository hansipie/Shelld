# CLAUDE.md

Shelld is a persistent shell daemon in C++17. It maintains bash sessions via PTY across client connections, accessible through a Unix socket protocol.

## Build Commands

Requires **libghostty-vt ≥ 1.0** (terminal emulation, linked statically).
Build it once from the release tarball (needs Zig 0.17.x exactly):

```bash
curl -LO https://release.files.ghostty.org/libghostty-vt/1.0.1/libghostty-vt-1.0.1.tar.gz
tar xzf libghostty-vt-1.0.1.tar.gz && cd libghostty-vt-1.0.1
zig build -Doptimize=ReleaseFast --prefix "$HOME/.local"
```

```bash
# CMake (recommended). Note: a stale in-source CMakeCache.txt in src/ hijacks
# `cmake ..` from src/build, so pass -S/-B explicitly.
cd src
PKG_CONFIG_PATH=$HOME/.local/lib/pkgconfig cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Direct compilation
cd src
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -DGHOSTTY_STATIC -I$HOME/.local/include \
    -o shelld main.cpp Daemon.cpp PTYSession.cpp UnixSocket.cpp VirtualTerminal.cpp \
    $HOME/.local/lib/libghostty-vt.a -pthread

# Run daemon (default socket: /tmp/shelld.sock)
./build/shelld [/tmp/custom.sock]
```

## Testing

**The daemon must be running before executing tests.**

```bash
# Start daemon first
./build/shelld &

# Run full test suite
./run_all_tests.sh

# Manual testing via nc
echo "CREATE mysession" | nc -U /tmp/shelld.sock
echo "EXEC mysession ls -la" | nc -U /tmp/shelld.sock
echo "EXEC_ASYNC mysession 'sleep 10 && echo Done'" | nc -U /tmp/shelld.sock
echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
echo "JOB_OUTPUT mysession 1 partial" | nc -U /tmp/shelld.sock
echo "JOB_OUTPUT mysession 1" | nc -U /tmp/shelld.sock
echo "JOB_LIST mysession" | nc -U /tmp/shelld.sock
echo "JOB_CANCEL mysession 1" | nc -U /tmp/shelld.sock
echo "JOB_CLEANUP mysession 1" | nc -U /tmp/shelld.sock
echo "SCREEN mysession" | nc -U /tmp/shelld.sock
echo "LIST" | nc -U /tmp/shelld.sock
echo "DESTROY mysession" | nc -U /tmp/shelld.sock
echo "EXIT" | nc -U /tmp/shelld.sock
```

## Project Structure

```
src/
├── CMakeLists.txt       # Build configuration
├── main.cpp             # Entry point, signal handlers (SIGPIPE, SIGCHLD)
├── Daemon.hpp/cpp       # Unix socket listener, session map, command dispatch
├── PTYSession.hpp/cpp   # PTY shell session, job tracking, reader thread
├── VirtualTerminal.hpp/cpp # RAII wrapper around a libghostty-vt terminal
├── UnixSocket.hpp/cpp   # Unix socket RAII wrapper
└── Session.hpp/cpp      # Dead code (legacy popen-based session, unused)
```

## Architecture

### Key Design Decisions
- Unix socket IPC (fast, secure via filesystem permissions)
- PTY-based sessions for full shell behavior (interactive programs, job control)
- One reader thread per session feeds PTY output to libghostty-vt terminals (see below)
- One job monitor thread per session checks async job completion every 500ms
- `std::shared_ptr<PTYSession>` + mutex for safe concurrent session access
- Max 10 concurrent client connections (one thread each)

### Terminal Emulation (libghostty-vt)
- **Session terminal** (`screen_`, 120x40, 2 MiB scrollback): receives every byte.
  Backs `SCREEN`, answers terminal queries (CPR, DA...) through the `WRITE_PTY`
  callback, tracks cwd (OSC 7) and exit codes (OSC 133;D).
- **Capture terminal** (one per command, 16 MiB scrollback): receives only the
  bytes between the command's start and end markers. Its rendered plain text
  (soft wraps joined) is the command output, so `\r` progress bars, colors,
  line erases and cursor moves come out as a real terminal would show them.
  Freed as soon as the command ends.
- Reader uses `ghostty_terminal_vt_write_until(OSC_END)` so markers are applied
  at their exact position in the stream.

### Command Wrapping
- Sent as: `printf '<OSC 6973;S;id><OSC 133;C>'; {\n<cmd>\n}; __shelld_end <id>\n`
- `__shelld_end` (defined at session start) emits `OSC 133;D;$?`, `OSC 7` with the
  percent-encoded `$PWD`, then `OSC 6973;E;id`
- Private OSC 6973 markers are received through the unknown-sequence callback
- `{ ...; }` grouping makes bash read the whole command before running it, so a
  program reading stdin cannot swallow the end marker line
- Marker IDs come from one per-session counter shared by EXEC and jobs
- PTY echo disabled via `tcsetattr`; bash launched `--norc --noprofile --noediting`
  (no readline echo), empty `PS1`/`PS2`, `TERM=xterm-256color`

### Thread Safety
- `state_mutex_` + `output_mutex_` protect PTYSession public methods
- `jobs_mutex_` protects job map (`std::unordered_map<uint64_t, Job>`)
- Atomic counters for command and job IDs
- `sessions_mutex_` protects Daemon session map

### Security
- Session names validated: `[A-Za-z0-9_-]{1,64}`
- Shell commands escaped in single quotes: `'cmd'` → `'\''cmd'\''`
- Env var keys validated: `^[A-Za-z_][A-Za-z0-9_]*$`

### Job States
`RUNNING` → `COMPLETED` | `FAILED` | `TIMEOUT` | `CANCELLED`

`FAILED` = non-zero exit code. `JOB_STATUS` appends `exit_code=N` when known.

### SCREEN
`SCREEN <name>` returns a header `# screen=primary|alternate cols=C rows=R cursor=X,Y`
followed by the visible rows of the session terminal (works for vim/top/less).

Auto-cleanup after 1 hour. Default timeout: 10 minutes.

## Known Limitations

- **EXEC**: 30-second hard timeout, blocks caller
- **Async jobs**: Polling-based pseudo-streaming, not real-time
- **No interactive stdin**: Cannot respond to prompts; programs ignoring SIGINT
  (e.g. `less`) keep running after `JOB_CANCEL` and eat later commands as keystrokes
- **Single-line requests**: the Daemon only reads the first line of a request,
  so multi-line commands are truncated (and leave bash waiting for the rest)
- **Cancellation**: SIGINT sent to bash's children
- **Memory**: Finished job output kept in RAM until cleanup; running output bounded
  by the capture scrollback (~16 MiB, oldest lines dropped beyond)
- **Working directory**: `cd` via `set_working_directory` bypasses OSC 7 (cached directly)
- **Job persistence**: Lost on daemon restart

## Language

English only. All code, comments, and documentation must be in English.
