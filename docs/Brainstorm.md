# Brainstorm: Persistent Shell Daemon

## Potential Use Cases

- **Automation**: Execute scripts/commands from other applications without spawning new shells
- **Persistent sessions**: Maintain context (environment variables, current directory) between commands
- **CI/CD Integration**: Entry point for automation pipelines
- **Remote execution**: Execute commands remotely via API
- **IDE/Editors**: Backend for integrated terminals

## Possible Architecture

```
┌─────────────┐     ┌──────────────────┐     ┌─────────────┐
│   Client    │────▶│  Daemon (Shell)  │────▶│   PTY/Bash  │
│  (CLI/API)  │◀────│   - Queue cmds   │◀────│             │
└─────────────┘     │   - I/O Handling │     └─────────────┘
                    └──────────────────┘
```

## Client ↔ Daemon Communication

| Method | Advantages | Disadvantages |
|--------|------------|---------------|
| **Unix Socket** | Fast, secure (FS permissions) | Local only |
| **TCP/IP** | Remote, flexible | Security to manage (TLS) |
| **gRPC** | Structured, bidirectional streaming | More complex |
| **HTTP REST** | Simple, existing tools | Less suited for streaming |
| **Named pipes (FIFO)** | Simple | Unidirectional by default |

## Features to Consider

- **Multiple sessions**: Several independent shells in parallel
- **History**: Keep commands and their outputs
- **Streaming**: Real-time output (not only at the end)
- **Timeout**: Limit execution duration
- **Signals**: Send SIGINT, SIGTERM to running processes
- **Environment**: Manage env variables per session
- **Working directory**: Current directory persistence
- **Authentication**: Tokens, API keys, or Unix permissions

## Security Considerations

- **Sandboxing**: Limit allowed commands?
- **Rate limiting**: Prevent abuse
- **Logging/Audit**: Trace all executed commands
- **Permissions**: Who can connect to the daemon?
- **Isolation**: A compromised process should not affect other sessions

## Suggested Tech Stack (Rust)

- **tokio**: Async runtime for the daemon
- **tokio-pty-command** or **portable-pty**: PTY management
- **tonic**: If gRPC
- **axum/warp**: If HTTP REST
- **serde**: Message serialization
- **nix**: Unix API (signals, permissions)

## Message Protocol (example)

```json
// Request
{
  "session_id": "abc123",
  "command": "ls -la",
  "timeout_ms": 5000,
  "env": {"DEBUG": "1"}
}

// Response (streaming possible)
{
  "session_id": "abc123",
  "stdout": "total 42\ndrwxr-xr-x...",
  "stderr": "",
  "exit_code": 0,
  "duration_ms": 23
}
```

## Technical Challenges

1. **PTY Management**: Required for interactive programs (vim, less, etc.)
2. **I/O Buffering**: When to send data to the client?
3. **Long-running commands**: Heartbeat, progress, cancellation
4. **Shell state**: Synchronize cd, export between commands
5. **Cleanup**: Handle orphan sessions, zombie processes
6. **Terminal output**: A PTY emits escape sequences, carriage returns and
   full-screen redraws, so the raw byte stream is not what a user would see.
   Solved with a terminal emulator library (see
   [libghostty-vt](#terminal-emulation-libghostty-vt) below)

## Potential Project Names

- **ShellD** / **Shelld**
- **DaemonShell**
- **Persisterm**
- **RustyShell** (following RustyFTP naming)
- **Sheld** (Shell + Daemon)

## Existing Similar Projects

### Very Close to the Concept

| Project | Language | Description |
|---------|----------|-------------|
| **[shellmgr](https://github.com/toravir/shellmgr)** | Go | REST API on Unix/TCP socket, multi-shell management, endpoints `/newShell`, `/{shellId}/exec`, `/listShells` |
| **[shellnot](https://github.com/sensepost/shellnot)** | Python | Unix socket daemon with persistent PTYs, multiple sessions by ID |
| **[shpool](https://github.com/shell-pool/shpool)** | Rust | Lightweight tmux alternative, session persistence, Unix socket |
| **[remctl/remctld](https://linux.die.net/man/1/remctl)** | C | Remote execution with Kerberos auth, predefined server-side commands |

### Multiplexers with Daemon

| Project | Language | Particularity |
|---------|----------|---------------|
| **[tab-rs](https://implaustin.hashnode.dev/how-to-write-a-terminal-multiplexer-with-rust-async-and-actors-part-2)** | Rust | Tokio + actors, ~125ms for new session |
| **[zmx](https://github.com/neurosnap/zmx)** | Rust | Terminal state replay, uses libghostty |
| **[Zellij](https://zellij.dev)** | Rust | Modern multiplexer, extensible via plugins |
| **tmux / GNU Screen** | C | Historical standards, built-in daemon |

### Useful Rust Libraries

- **[russh](https://github.com/Eugeny/russh)**: Complete SSH client/server
- **[portable-pty](https://crates.io/crates/portable-pty)**: Cross-platform PTY
- **[shpool-protocol](https://crates.io/crates/shpool-protocol)**: shpool communication protocol

### Analysis and Opportunities

**shpool** is the closest to the concept and written in Rust. It differentiates from tmux by ONLY doing session persistence (no multiplexing).

**shellmgr** matches the concept exactly (REST API, multi-shells) but is written in Go.

**Potential niche** for this project:
- Richer REST/gRPC API than shellmgr
- Better real-time streaming management
- Modern authentication (JWT, mTLS)
- Written in Rust (performance, memory safety)

## Detailed Analysis of shellmgr

### General Architecture

```
┌─────────────────────────────────────────────────────────────┐
│                        main.go                               │
│  - Parse args (socket type/addr)                            │
│  - net.Listen() on Unix socket or TCP                       │
│  - http.Serve() with Gorilla Mux router                     │
└─────────────────────────────────────────────────────────────┘
                              │
                              ▼
┌─────────────────────────────────────────────────────────────┐
│                        libs/                                 │
│  ├── common.go      → activeShell structure, router, logs   │
│  ├── create_shell.go → Spawn shell with stdin/out/err pipes │
│  ├── exec_cmd.go    → Command execution via API             │
│  ├── list_shells.go → List of active shells                 │
│  └── parse_args.go  → CLI arguments (-socktype, -sockaddr)  │
└─────────────────────────────────────────────────────────────┘
```

### Main Data Structure

```go
type activeShell struct {
    stdinChan, stdoutChan, stderrChan chan []byte
    shellId       string
    state         string  // "running" / "exited"
    cmd           *exec.Cmd
    cmdTimeout    int
    shellExe      string
    readBufSize   int
    termPattern   string
}
```

### Communication Mechanism

```
HTTP Client ──POST JSON──▶ Handler ──▶ stdinChan ──▶ Shell process
                                                          │
HTTP Client ◀──JSON resp── Handler ◀── stdoutChan ◀───────┘
```

- **2 goroutines** per shell: `relayPipe2Chan` (stdout→chan) and `relayChan2Pipe` (chan→stdin)
- End-of-command detection via `terminatePattern` (e.g., bash prompt)

### shellmgr REST API

```bash
# Create a shell
POST /newShell
{"shell": "/bin/bash", "commandTimeout": 5000, "terminatePattern": "$ "}

# Execute a command
POST /{shellId}/exec
{"cmd": "ls -la", "timeout": 3000}

# List shells
GET /listShells
```

### Identified Weaknesses

| Problem | Impact |
|---------|--------|
| `panic(err)` everywhere | Daemon crashes on error |
| No mutex on `allShells` | Race conditions |
| `// TODO - add input validations` | Possible command injection |
| No PTY | Interactive programs broken |
| No auth | Accessible to everyone on the socket |
| No streaming | Output only at the end |

### Possible Improvements for Our Project

1. **Rust** → No race conditions, safe memory management
2. **PTY** via `portable-pty` → Interactive program support
3. **Streaming** → Real-time output (WebSocket or gRPC stream)
4. **Auth** → JWT, mTLS, or Unix permissions
5. **Error handling** → No panics, `Result<T, E>`
6. **Tests** → shellmgr has none

## Detailed Analysis of shpool

### Overview

**shpool** is a mature Rust project (~27 dependencies) that focuses solely on session persistence (no multiplexing like tmux).

### Architecture

```
┌─────────────────────────────────────────────────────────────────┐
│                         shpool (CLI)                            │
│  Commands: attach, detach, list, kill                           │
└──────────────────────────┬──────────────────────────────────────┘
                           │ Unix Socket
                           ▼
┌─────────────────────────────────────────────────────────────────┐
│                     libshpool (Daemon)                          │
│  ┌─────────────┐  ┌─────────────┐  ┌─────────────────────────┐  │
│  │   Server    │  │   Session   │  │     Config Manager      │  │
│  │  (server.rs)│  │  (shell.rs) │  │  (config_watcher.rs)    │  │
│  └──────┬──────┘  └──────┬──────┘  └─────────────────────────┘  │
│         │                │                                       │
│         ▼                ▼                                       │
│  ┌─────────────────────────────────────────────────────────────┐│
│  │  Arc<Mutex<HashMap<String, Box<shell::Session>>>>           ││
│  │  (session table by name)                                    ││
│  └─────────────────────────────────────────────────────────────┘│
└─────────────────────────────────────────────────────────────────┘
                           │
                           ▼
┌─────────────────────────────────────────────────────────────────┐
│                      shpool_pty                                 │
│  PTY master/slave, spawn subshell                               │
└─────────────────────────────────────────────────────────────────┘
```

### Server Structure

```rust
pub struct Server {
    config: config::Manager,
    shells: Arc<Mutex<HashMap<String, Box<shell::Session>>>>,
    runtime_dir: PathBuf,
    register_new_reapable_session: crossbeam_channel::Sender<(String, Instant)>,
    hooks: Box<dyn hooks::Hooks + Send + Sync>,
    daily_messenger: Arc<show_motd::DailyMessenger>,
    // ...
}
```

### Protocol (Binary MessagePack)

```rust
enum ConnectHeader {
    Attach { name: String, force: bool, ttl: Option<Duration>, ... },
    List,
    SessionMessage { name: String, payload: SessionMessagePayload },
    Detach { sessions: Vec<String> },
    Kill { sessions: Vec<String> },
    SetLogLevel { level: String },
}

enum AttachStatus {
    Attached,      // Existing session
    Created,       // New session
    Busy,          // Already connected
    Forbidden,     // Permissions
    UnexpectedError,
}

enum ChunkKind {
    Data,          // Shell data
    Heartbeat,     // Keep-alive
    ExitStatus,    // End of command
}
```

### Multi-thread Architecture per Session

```
┌──────────────┐     ┌──────────────┐     ┌──────────────┐
│ Shell→Client │     │ Client→Shell │     │  Supervisor  │
│    Thread    │     │    Thread    │     │    Thread    │
│              │     │              │     │              │
│ PTY read ────┼────▶│ keybindings  │     │ waitpid()    │
│ → socket     │     │ → PTY write  │     │ exit notify  │
└──────────────┘     └──────────────┘     └──────────────┘
        │                   │                    │
        └───────────────────┼────────────────────┘
                            ▼
              crossbeam_channel coordination
```

### Key Dependencies

| Crate | Usage |
|-------|-------|
| `shpool_pty` | PTY management (fork of portable-pty) |
| `shpool_vt100` | Terminal emulation for restore |
| `crossbeam-channel` | Inter-thread communication |
| `rmp-serde` | MessagePack serialization |
| `nix` | Unix API (signals, permissions) |
| `signal-hook` | Signal handling |
| `notify` | Watch config file |
| `daemonize` | Auto-daemonization |

### Notable Features

| Feature | Implementation |
|---------|----------------|
| Session restore | `shpool_vt100` terminal buffer replay |
| Keybindings | Trie for parsing sequences (Ctrl-Space Ctrl-q) |
| TTL sessions | `ttl_reaper.rs` cleans inactive sessions |
| Hooks | `Hooks` trait for events (attach, detach) |
| Resize | Double resize with 50ms delay (emacs hack) |
| Security | `check_peer()` verifies client UID |

### Comparison shpool vs shellmgr

| Aspect | shpool | shellmgr |
|--------|--------|----------|
| Language | Rust | Go |
| PTY | Yes | No |
| Streaming | Real-time | End only |
| Thread safety | `Arc<Mutex>` | Race conditions |
| Tests | Present | None |
| Error handling | `anyhow::Result` | `panic()` |
| Auth | UID check | None |

### What's Missing in shpool for Our Use Case

- **No REST/HTTP API** → Unix socket only
- **No multi-clients** → One connection per session
- **No command execution** → Interactive attach only
- **No separate stdout/stderr capture** → Direct terminal streaming

## Terminal Emulation: libghostty-vt

shpool relies on `shpool_vt100` to keep a terminal buffer it can replay on
reattach, and zmx does the same with libghostty. Shelld adopted the same idea
with [libghostty-vt](https://lib.ghostty.org/vt/), the C library extracted from
the Ghostty terminal (Zig, MIT, stable C ABI since 1.0).

### What the library brings

| Feature | Use in Shelld |
|---------|---------------|
| VT parsing + screen grid + scrollback | Command output rendered as a terminal shows it |
| Plain / VT / HTML formatter | Plain text for EXEC/JOB_OUTPUT; VT/HTML possible for replay |
| Query replies (`WRITE_PTY` callback) | Programs asking for cursor position or DA get an answer |
| OSC 7 (`PWD_CHANGED`) | Working directory tracking |
| OSC 133 semantic prompts | Exit code of each command |
| Unknown OSC callback | Private OSC 6973 command markers |
| `vt_write_until` boundaries | Split the stream exactly at markers |
| Key encoder | Future `SEND_KEYS` for interactive stdin |

### Design chosen

- One **session terminal** per session (all bytes): `SCREEN`, replies, cwd,
  exit codes, markers.
- One **capture terminal** per command (bytes between its markers): its
  rendered text is the command output.

### Trade-offs

| Pro | Con |
|-----|-----|
| Accurate output (progress bars, TUIs) | Build needs Zig 0.17.x |
| Exit codes and cwd from standard OSC sequences | Static linking makes the release binary ~14 MB |
| Bounded memory (byte-based scrollback limits) | Extra CPU per byte (negligible for shell use) |
| C ABI usable from C++ without bindings | Young 1.x library |

Full design: [TerminalEmulation.md](TerminalEmulation.md).
