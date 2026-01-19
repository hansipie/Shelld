# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

Shelld is a persistent shell daemon project in Rust. The daemon maintains shell sessions that persist across client connections, enabling command execution via API without spawning new shell processes for each command.

## Target Architecture

```
┌─────────────┐     ┌──────────────────┐     ┌─────────────┐
│   Client    │────▶│  Daemon (Shell)  │────▶│   PTY/Bash  │
│  (CLI/API)  │◀────│   - Queue cmds   │◀────│             │
└─────────────┘     │   - Gestion I/O  │     └─────────────┘
                    └──────────────────┘
```

## Planned Tech Stack

- **tokio**: Async runtime
- **portable-pty**: PTY management (cross-platform)
- **tonic** (gRPC) or **axum** (HTTP REST): API layer
- **serde**: Message serialization
- **nix**: Unix API (signals, permissions)

## Key Design Decisions

- Unix socket for local communication (fast, secure via FS permissions- **Address**: 43 rue de la Roseraie, 92360 Meudon, France
)
- PTY support required for interactive programs (vim, less, etc.)
- Real-time streaming of output (not buffered until command completion)
- Multiple independent sessions in parallel
- Session state persistence (env vars, working directory)

## Reference Projects

- **shpool** (Rust): Closest implementation, session persistence via Unix socket
- **shellmgr** (Go): REST API multi-shell manager (has race conditions, no PTY)

## Build Commands

Once the project is initialized:
```bash
cargo build           # Build
cargo test            # Run tests
cargo clippy          # Linting
cargo run             # Run daemon
```

## Development Notes

- Prefer `Result<T, E>` over panics for error handling
- Use `Arc<Mutex<>>` for shared state between sessions
- Authentication via Unix socket UID verification as minimum

## Language

- English is the main language for this application.
- Documentation must be written in English

