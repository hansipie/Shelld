# Shelld

A persistent shell daemon written in Rust. Shelld maintains shell sessions that persist across client connections, enabling command execution via API without spawning new shell processes for each command.

## Features

- **Persistent sessions**: Maintains context (environment variables, current directory) between commands
- **Multiple sessions**: Several independent shells running in parallel
- **PTY support**: Compatible with interactive programs (vim, less, htop, etc.)
- **Real-time streaming**: Output sent as it happens, not only at the end
- **Signal handling**: Send SIGINT, SIGTERM to running processes
- **Configurable timeout**: Execution time limit per command

## Architecture

```
┌─────────────┐     ┌──────────────────┐     ┌─────────────┐
│   Client    │────▶│  Daemon (Shell)  │────▶│   PTY/Bash  │
│  (CLI/API)  │◀────│   - Queue cmds   │◀────│             │
└─────────────┘     │   - I/O Handling │     └─────────────┘
                    └──────────────────┘
```

## Use Cases

- **Automation**: Execute scripts/commands from other applications
- **CI/CD Integration**: Entry point for automation pipelines
- **Remote execution**: Execute commands remotely via API
- **IDE/Editors**: Backend for integrated terminals

## Installation

```bash
cargo install shelld
```

Or from source:

```bash
git clone https://github.com/hansipie/shelld.git
cd shelld
cargo build --release
```

## Usage

### Start the daemon

```bash
# Via Unix socket (default)
shelld --socket /tmp/shelld.sock

# Via TCP
shelld --tcp 127.0.0.1:9000
```

### API Example

```json
// Create a session
POST /sessions
{"shell": "/bin/bash"}

// Execute a command
POST /sessions/{id}/exec
{
  "command": "ls -la",
  "timeout_ms": 5000,
  "env": {"DEBUG": "1"}
}

// Response
{
  "session_id": "abc123",
  "stdout": "total 42\ndrwxr-xr-x...",
  "stderr": "",
  "exit_code": 0,
  "duration_ms": 23
}
```

## Configuration

| Option | Description | Default |
|--------|-------------|---------|
| `--socket` | Unix socket path | `/run/user/$UID/shelld.sock` |
| `--tcp` | TCP address (disables Unix socket) | - |
| `--shell` | Default shell | `$SHELL` or `/bin/sh` |
| `--timeout` | Default timeout (ms) | 30000 |

## Security

- **Unix socket**: Filesystem permissions, client UID verification
- **TCP**: TLS support recommended for production
- **Authentication**: Tokens or client certificates (mTLS)

## Similar Projects

| Project | Description |
|---------|-------------|
| [shpool](https://github.com/shell-pool/shpool) | Lightweight tmux alternative in Rust |
| [shellmgr](https://github.com/toravir/shellmgr) | Multi-shell REST API in Go |
| [tmux](https://github.com/tmux/tmux) | Terminal multiplexer |

## License

MIT
