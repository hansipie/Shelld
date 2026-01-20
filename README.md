# Shelld

A persistent shell daemon written in C++. Shelld maintains shell sessions that persist across client connections, enabling command execution via API without spawning new shell processes for each command.

## Features

- **Persistent sessions**: Maintains context (environment variables, current directory) between commands
- **Multiple sessions**: Several independent shells running in parallel
- **PTY support**: Compatible with interactive programs (vim, less, htop, etc.) *(planned)*
- **Real-time streaming**: Output sent as it happens, not only at the end *(planned)*
- **Signal handling**: Send SIGINT, SIGTERM to running processes *(planned)*
- **Configurable timeout**: Execution time limit per command *(planned)*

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

From source:

```bash
git clone https://github.com/hansipie/shelld.git
cd shelld/src

# With CMake
mkdir build && cd build
cmake ..
make

# Or direct compilation
g++ -std=c++17 -Wall -Wextra -Wpedantic -o shelld \
    main.cpp Daemon.cpp Session.cpp UnixSocket.cpp -pthread
```

## Usage

### Start the daemon

```bash
./shelld
# Listening on /tmp/shelld.sock
```

### Commands

```bash
# Show available commands
echo "HELP" | nc -U /tmp/shelld.sock

# Create a session
echo "CREATE mysession" | nc -U /tmp/shelld.sock

# List sessions
echo "LIST" | nc -U /tmp/shelld.sock

# Execute a command
echo "EXEC mysession ls -la" | nc -U /tmp/shelld.sock

# Destroy a session
echo "DESTROY mysession" | nc -U /tmp/shelld.sock

# Stop the daemon
echo "EXIT" | nc -U /tmp/shelld.sock
```

### Protocol

Simple text-based protocol over Unix socket:

| Command | Description |
|---------|-------------|
| `CREATE <name>` | Create a new session |
| `LIST` | List all active sessions |
| `EXEC <name> <cmd>` | Execute command in session |
| `DESTROY <name>` | Destroy a session |
| `HELP` | Show available commands |
| `EXIT` | Stop the daemon |

## Configuration

| Option | Description | Default |
|--------|-------------|---------|
| Socket path | Unix socket location | `/tmp/shelld.sock` |

## Security

- **Unix socket**: Filesystem permissions control access
- **Client UID verification**: Planned feature

## Similar Projects

| Project | Description |
|---------|-------------|
| [shpool](https://github.com/shell-pool/shpool) | Lightweight tmux alternative in Rust |
| [shellmgr](https://github.com/toravir/shellmgr) | Multi-shell REST API in Go |
| [tmux](https://github.com/tmux/tmux) | Terminal multiplexer |

## License

MIT
