# Shelld

A persistent shell daemon written in C++17. Shelld maintains shell sessions that persist across client connections, enabling command execution via API without spawning new shell processes for each command.

Current version: 3.0.0

**Shelld is a persistent command session, not a persistent terminal.** You send complete, non-interactive commands; the context (directory, environment, functions) persists, and each command returns its output and exit code. You can look at the screen (`SCREEN`) and interrupt a program (`INTERRUPT`), but not type into it: there is no way to answer a `sudo` password or a `[y/N]` prompt, or to drive a REPL, gdb or vim. This is a design choice, not a missing feature: input typed into a program would mix with the command queue and make the end of commands unreliable. To drive interactive programs, use a terminal multiplexer such as tmux.

## Features

- **Persistent sessions**: Maintains context (environment variables, current directory) between commands
- **Multiple sessions**: Several independent shells running in parallel
- **PTY support**: Programs run in a real terminal; full-screen ones (top, less, etc.) can be observed, not driven
- **Terminal emulation**: Output is rendered by a real VT emulator (libghostty-vt), so carriage-return progress bars, colors and line erases come out as a terminal would show them
- **Screen snapshots**: Read the current screen of a session, including full-screen programs, with `SCREEN`
- **Async job execution**: Run long-duration commands without blocking
- **Pseudo-streaming**: Poll job output for real-time progress updates
- **Exit codes**: Each job reports its exit code and ends as `COMPLETED` or `FAILED`
- **Signal handling**: Send SIGINT to running processes
- **Configurable timeout**: Execution time limit per command (10 min default for async jobs)

## Architecture

```
┌────────────┐  Unix socket   ┌──────────────────────────────────────────────┐
│ Client     │  1 cmd / conn  │ Daemon                                       │
│ (nc, CLI,  │───────────────▶│  accept loop → 1 thread per client (max 10)  │
│  agent)    │◀───────────────│  sessions map: name → PTYSession             │
└────────────┘                └──────────────────────┬───────────────────────┘
                                                     │ one per session
                              ┌──────────────────────▼───────────────────────┐
                              │ PTYSession                                   │
                              │                                              │
                              │  bash (--noediting) ◀──▶ PTY master          │
                              │                            │                 │
                              │  reader thread ◀───────────┘                 │
                              │     │  libghostty-vt                         │
                              │     ├─▶ session terminal                     │
                              │     │     SCREEN, cwd, exit codes, replies   │
                              │     └─▶ capture terminal (one per command)   │
                              │           EXEC / job output                  │
                              │                                              │
                              │  scheduler thread → command queue, jobs map  │
                              └──────────────────────────────────────────────┘
```

- **One command queue per session**: each client connection runs in its own
  thread, but commands for a session wait in a queue and the shell receives the
  next one only when the previous one has finished. A queued job can therefore be
  cancelled before it ever runs, and cancelling never hits another job.
- **One bash per session**: every session has its own PTY, bash process, reader
  thread and scheduler thread.
- **Two kinds of emulators**: the session terminal sees everything (screen
  state, working directory, exit codes, replies to terminal queries); a capture
  terminal per command renders that command's output. See
  [docs/TerminalEmulation.md](docs/TerminalEmulation.md).

## Use Cases

- **Automation**: Execute scripts/commands from other applications
- **CI/CD Integration**: Entry point for automation pipelines
- **IDE/Editors**: Run builds, tests and tools in a persistent context
- **AI agents**: Run commands in a persistent shell and read back what a full-screen program displays

## Installation

Shelld needs [libghostty-vt](https://lib.ghostty.org/vt/) (version 1.0 or later) at build time. It is linked statically, so the resulting binary has no runtime dependency on it. Building libghostty-vt requires Zig 0.17.x exactly.

### 1. Build libghostty-vt

Use the release tarball, not the GitHub archive (the archive lacks a file the library build needs):

```bash
curl -LO https://release.files.ghostty.org/libghostty-vt/1.0.2/libghostty-vt-1.0.2.tar.gz
tar xzf libghostty-vt-1.0.2.tar.gz && cd libghostty-vt-1.0.2
zig build -Doptimize=ReleaseFast --prefix "$HOME/.local"
```

### 2. Build shelld

```bash
git clone https://github.com/hansipie/shelld.git
cd shelld/src

PKG_CONFIG_PATH=$HOME/.local/lib/pkgconfig cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Pass `-S` and `-B` explicitly: a stale in-source `src/CMakeCache.txt` makes a plain `cmake ..` from `src/build` pick the wrong source tree.

## Usage

### Start the daemon

```bash
./build/shelld
# Starting shelld 3.0.0 (libghostty-vt 1.0.2) (PTY mode) on /tmp/shelld.sock
# Daemon listening...

./build/shelld /tmp/custom.sock   # custom socket path
./build/shelld --legacy-replies   # EXEC/JOB_OUTPUT without the reply header (pre-3.0, to be removed in 4.0.0)
```

Check the installed version:

```bash
./build/shelld --version
# shelld 3.0.0 (libghostty-vt 1.0.2)
```

`-V` works too.

### Using the `shelld-cli` client (recommended)

`shelld-cli` is built alongside the daemon (`build/shelld-cli`) and wraps the
raw protocol in short commands, so no netcat is needed:

```bash
shelld-cli new dev                        # create a session
shelld-cli run dev 'cd /tmp && ls | head' # run a command (30s max)
shelld-cli run dev pwd                    # → /tmp (state is kept)
shelld-cli stream dev 'make -j8'          # long command: output streamed live
shelld-cli bg dev 'sleep 60; echo done'   # background job, prints its ID
shelld-cli info dev                       # state, cwd, running command, job counts
shelld-cli jobs dev                       # list jobs
shelld-cli follow dev 2                   # stream a job's output until it ends
shelld-cli cancel dev 2                   # cancel a job
shelld-cli shell dev                      # interactive prompt (type :help)
shelld-cli ls / rm dev / stop             # list sessions, destroy one, stop daemon
```

Run `shelld-cli help` for every command. The socket is taken from `-s PATH`,
then `$SHELLD_SOCKET`, then `/tmp/shelld.sock`. Quote commands that contain
pipes, `;`, `&&` or redirections. `run` exits with the command's own exit
code. `stream` and `follow` exit with the job's exit code when it fails (1 if
it times out or is cancelled), and every command exits with 1 on daemon errors
(e.g. EXEC timeout), printed on stderr.

`stream` and `follow` poll the job's output (every 0.5 s), which is a snapshot
of its terminal rather than an append-only log. They print each new line, and
print a line again when it is rewritten in place: a progress bar shows one
state per poll, ending with its final one. Lines that scroll out of the job's
16 MiB scrollback between two polls are not shown; `shelld-cli output` returns
what is left.

### Talking to the socket

The protocol is plain text over the Unix socket: **one command per connection,
on a single line**. Any Unix-socket client works:

```bash
echo "LIST" | nc -U /tmp/shelld.sock                  # netcat (OpenBSD or nmap-ncat)
echo "LIST" | socat - UNIX-CONNECT:/tmp/shelld.sock   # socat
```

**No netcat or socat?** Use this small shell function instead. It only needs
Python, run through [uv](https://docs.astral.sh/uv/) (add it to `~/.bashrc`):

```bash
shc() {
  uv run python -c 'import socket,sys
s=socket.socket(socket.AF_UNIX); s.connect(sys.argv[1])
s.sendall((sys.argv[2]+"\n").encode()); s.shutdown(socket.SHUT_WR)
print(b"".join(iter(lambda:s.recv(65536),b"")).decode(),end="")' \
  "${SHELLD_SOCK:-/tmp/shelld.sock}" "$*"
}
```

`SHELLD_SOCK` selects another socket. The examples below use `shc`; with
netcat, replace `shc X` with `echo "X" | nc -U /tmp/shelld.sock`.
`shc HELP` lists every command.

### A session, synchronously

```bash
shc CREATE dev                     # OK: Session created  (name: [A-Za-z0-9_-], 64 chars max)
shc EXEC dev cd /path/to/project   # OK exit_code=0 bytes=0
shc EXEC dev 'git status --short'  # OK exit_code=0 bytes=<B>, then <B> bytes of output
shc SETENV dev MODE debug          # the variable stays in the session
shc EXEC dev 'echo $MODE; pwd'     # cwd and env persist from one command to the next
shc LIST                           # Sessions: - dev ALIVE
shc DESTROY dev
```

- **`EXEC` blocks** until the command finishes, with a **30-second timeout**.
- **Replies are framed**: a header line `OK exit_code=<N> bytes=<B>`, then
  exactly `B` bytes of output. `exit_code=?` means the shell did not report it.
  `ERROR: ...` only ever appears in place of the header, so a command that
  prints `ERROR:` cannot be mistaken for a daemon error.
- **Output goes through a terminal emulator** (libghostty-vt): `\r` progress
  bars, colors and line erases come out as a terminal would show them, without
  stray escape codes.

### Long commands, asynchronously

```bash
shc EXEC_ASYNC dev 'make -j8 2>&1'   # -> OK: Job 1
shc JOB_STATUS dev 1                 # -> RUNNING elapsed_ms=4200
shc JOB_OUTPUT dev 1 partial         # output produced so far, without waiting
shc JOB_STATUS dev 1                 # -> COMPLETED elapsed_ms=51230 exit_code=0
shc JOB_OUTPUT dev 1                 # -> OK state=COMPLETED exit_code=0 bytes=<B>, then the output
shc JOB_LIST dev
shc JOB_CANCEL dev 1                 # drops it if queued, else interrupts it
shc JOB_CLEANUP dev 1                # frees the job's memory
```

- **States**: `QUEUED` (waiting for the previous commands of the session), `RUNNING`,
  then `COMPLETED`, `FAILED`
  (non-zero exit code, or the shell exited), `TIMEOUT` (10 minutes of execution
  by default; the command is interrupted) or `CANCELLED`.
- **Cleanup**: finished jobs are removed automatically after one hour, except in
  a `DESYNC` or `DEAD` session, which keeps them until `DESTROY`.

Waiting for a job in a script:

```bash
id=$(shc EXEC_ASYNC dev 'sleep 5 && echo done' | grep -o '[0-9]\+')
while shc JOB_STATUS dev "$id" | grep -qE '^(QUEUED|RUNNING)'; do sleep 1; done
shc JOB_STATUS dev "$id"; shc JOB_OUTPUT dev "$id"
```

For automatic polling, see [examples/stream_job.sh](examples/stream_job.sh)
and the other scripts in [examples/](examples/).

### SCREEN for full-screen programs

To see what the session terminal displays (top, vim, a TUI...):

```bash
shc EXEC_ASYNC dev top
shc SCREEN dev
# # screen=alternate cols=120 rows=40 cursor=0,0
# ...visible rows...
shc INTERRUPT dev                    # Ctrl+C to the running command
```

`screen=alternate` means a full-screen program is active.

### Tips

- **One line per request**: chain commands with `&&` or `;`, or put the code in
  a script.
- **No interactive stdin**: nothing can answer a prompt (password, `[y/N]`).
  Use `-y`, `--yes` or similar flags.
- **Avoid pagers**: a program that ignores SIGINT (such as `less`) waits for
  input forever, and `JOB_CANCEL` needs its SIGTERM/SIGKILL escalation (a few
  seconds) to stop it. Prevent it with `shc SETENV dev PAGER cat` or
  `git --no-pager ...`.
- **Balance your quotes**: an unclosed quote leaves bash waiting for more input.
- **`EXIT` stops the daemon** for every client.

### Protocol

Simple text-based protocol over Unix socket:

#### Session Management
| Command | Description |
|---------|-------------|
| `CREATE <name>` | Create a new session |
| `LIST` | List sessions with their state: `  - <name> <ALIVE\|DESYNC\|DEAD>` |
| `INFO <name>` | Show what a session is doing (see below) |
| `DESTROY <name>` | Destroy a session and kill all its processes |
| `HELP` | Show available commands |
| `VERSION` | Show shelld and libghostty-vt versions |
| `EXIT` | Stop the daemon |

**Session States**:
- `ALIVE`: the session accepts commands
- `DESYNC`: the shell no longer reports the end of commands (see [Limitations](#limitations)); commands are refused
- `DEAD`: the shell exited (`exit`, crash, signal); commands are refused

`DESYNC` and `DEAD` are final. The session keeps its jobs and its last screen for
diagnosis (`JOB_OUTPUT`, `SCREEN`) until `DESTROY`, and `CREATE` refuses to reuse
its name before that. The shell is never respawned automatically: its working
directory, environment and functions would be silently lost.

**A session owns every process started in it**, background ones included. `DESTROY`
and a daemon shutdown send them SIGHUP, then SIGKILL to those still there after 1 s:
`nohup` and `disown` do not protect a process. `DESTROY` answers once they are gone.
To start something that must outlive the session, detach it explicitly:
`setsid my_server >/tmp/server.log 2>&1 &`. The daemon may not be
allowed to kill a program running as another user (`sudo`): the session is destroyed
anyway, and the reply says how many processes are left (those hidden from the daemon
by a `/proc` mounted with `hidepid=2` are not counted).

**INFO** returns one `key=value` per line:

| Key | Value |
|-----|-------|
| `session`, `state` | Name and session state |
| `pid` | Shell process, `none` once it exited |
| `cwd` | Working directory (`$PWD`) after the last command. Backslashes are written `\\` and control characters `\xNN`, so it always fits on one line |
| `age_ms` | Time since `CREATE` |
| `idle_ms` | Time since the last `EXEC` or job ended, `0` while one is running or queued |
| `last_exit_code` | Exit code of the last `EXEC` or job, `?` if unknown |
| `running` | `none`, `exec`, `job:<id>`, or `internal` (`SETENV`, resync probe) |
| `queue_depth` | Commands waiting for the shell |
| `processes` | Processes of the session besides the shell, background ones included (`?` if `/proc` is not usable) |
| `jobs_queued`, `jobs_running`, `jobs_completed`, `jobs_failed`, `jobs_timeout`, `jobs_cancelled` | Tracked jobs per state |

More keys may be added: ignore the ones you do not know.

#### Synchronous Execution
| Command | Description |
|---------|-------------|
| `EXEC <name> <cmd>` | Execute command (blocks, 30s timeout): `OK exit_code=<n\|?> bytes=<b>` then the output |
| `SCREEN <name>` | Show the visible screen of the session terminal (see below) |
| `INTERRUPT <name>` | Send SIGINT (Ctrl+C) to the running command; background jobs are left alone |
| `SETENV <name> <key> <value>` | Set environment variable |

#### Asynchronous Execution
| Command | Description |
|---------|-------------|
| `EXEC_ASYNC <name> <cmd>` | Queue a job and return its ID without waiting |
| `JOB_STATUS <name> <id>` | Get job status: `<STATE> elapsed_ms=<n> [exit_code=<n>]` |
| `JOB_OUTPUT <name> <id> [partial]` | Get job output: `OK state=<STATE> exit_code=<n\|?> bytes=<b>` then the output |
| `JOB_LIST <name>` | List all jobs in session |
| `JOB_CANCEL <name> <id>` | Cancel a queued or running job |
| `JOB_CLEANUP <name> <id>` | Remove finished job |

**Job States**:
- `QUEUED`: the job waits for the previous commands of the session
- `RUNNING`: the job was sent to the shell and has not finished yet
- `COMPLETED`: the command exited with code 0
- `FAILED`: the command exited with a non-zero code (reported as `exit_code=<n>`)
- `TIMEOUT`: the job exceeded its time limit (10 minutes by default, time in the queue excluded)
- `CANCELLED`: the job was stopped with `JOB_CANCEL`

`QUEUED` and `RUNNING` are the only states that are not final: a client that waits for a job must test both. `elapsed_ms` counts from `EXEC_ASYNC`, time in the queue included.

#### Screen Snapshot

`SCREEN <name>` returns a header line followed by the visible rows of the session terminal:

```
# screen=primary cols=120 rows=40 cursor=0,0
...
```

- `screen`: `primary` normally, `alternate` while a full-screen program (top, vim, less) is running
- `cols`, `rows`: terminal size (sessions start at 120x40)
- `cursor`: cursor position as 0-based `x,y`

Use it to see what a full-screen program is displaying, for example from an AI agent driving the session.

📚 **Full documentation**: See [docs/ASYNC_COMMANDS.md](docs/ASYNC_COMMANDS.md) for the complete async guide with diagrams and examples, and [docs/TerminalEmulation.md](docs/TerminalEmulation.md) for how output is interpreted with libghostty-vt.

### Output and Terminal Emulation

Shelld does not strip escape sequences with a regex. PTY output goes through a VT emulator, which:

- renders carriage returns, line erases and cursor movement, so progress bars show their final state;
- answers terminal queries such as cursor position and device attributes, so programs that ask do not hang;
- reads the working directory from OSC 7 and the exit code of each command from OSC 133;D.

Each command's output is captured as the text the terminal would show for it. Output is kept in a bounded scrollback per command.

## Configuration

| Option | Description | Default |
|--------|-------------|---------|
| Socket path | Unix socket location (first argument of `shelld`) | `/tmp/shelld.sock` |
| Session geometry | Terminal size of every new session | 120x40 |

## Session Contracts

- **A session is sequential.** It is one queue in front of one shell: commands run one at a time, in the order they arrive. `EXEC_ASYNC` means that the client does not wait, not that the job runs in parallel. Use several sessions for parallelism.
- **A session has no owner.** Any client can `cd`, change the environment, `INTERRUPT`, `JOB_CANCEL` or `DESTROY` in any session, and jobs do not record who submitted them. Use one session per client or agent.
- **State persists as long as the daemon.** Sessions and jobs survive client disconnections, not a daemon restart, a crash or a reboot. Everything is in memory: write to a file what you need to keep.
- **The socket is full access to your account.** Whoever can connect can run any command as the daemon's user, and stop the daemon with `EXIT`. See [Security](#security).

## Limitations

- **EXEC**: 30-second hard timeout (including time queued behind other commands), blocks the caller; the command is interrupted when it expires. Use `EXEC_ASYNC` for longer commands.
- **One command at a time per session**: later commands wait for the current one. Use several sessions to run things in parallel.
- **Single-line requests**: a request is one line (at most 64 KiB, sent within 10 s); multi-line requests are rejected, so write the commands to a script file and run it.
- **No interactive stdin**: Shelld cannot answer prompts, by design (see the introduction). Use non-interactive options (`apt-get -y`, `sudo -n`, `git --no-pager`) or redirect the input (`cmd < answers.txt`).
- **Cancellation and timeouts**: a queued job is removed before it runs. The running command gets SIGINT (its foreground process group, like Ctrl+C), then SIGTERM after 3 s and SIGKILL after 6 s if it is still running. `INTERRUPT` sends SIGINT to the whole session process group.
- **`PROMPT_COMMAND`** is read-only inside sessions: Shelld uses it to detect the end of each command.
- **Lost end of command**: when a command never lets bash report its end (an unclosed quote, a nested shell), it is released after the 9 s escalation and an empty probe command is sent; the session goes on once the probe comes back. If it does not (nested shell), or if a command replaced bash with `exec`, the session is **out of sync**: every command gets `ERROR: ... session is out of sync (...)`, and the session must be destroyed and recreated. The probe line can reach the stdin of the program that keeps the terminal.
- **Output memory**: each command keeps about 16 MiB of scrollback; the oldest lines are dropped beyond that. Job output stays in RAM until cleanup.
- **Job persistence**: jobs are lost when the daemon restarts.
- **Concurrency**: at most 10 concurrent client connections.
- **Fixed geometry**: sessions start at 120x40 and no protocol command resizes them, by design.

## Security

- **Unix socket**: created with mode `0600`, whatever the umask
- **Client UID verification**: connections from a user other than the daemon's are rejected (`SO_PEERCRED`)
- **Safe socket path**: shelld refuses to start over a regular file or over a socket another daemon listens on; only a stale socket is replaced, and only its own socket file is removed on exit
- **No descriptor leaks**: session shells inherit only stdin, stdout and stderr

These checks keep other users out, nothing more. There is no authentication, no per-session permission and no sandbox: access to the socket is equivalent to a shell as the daemon's user. Do not mount it into an untrusted container, and do not forward it over a network (`socat`, `ssh -L`...): the forwarding process has your UID, so the UID check no longer protects anything.

## Similar Projects

| Project | Description |
|---------|-------------|
| [shpool](https://github.com/shell-pool/shpool) | Lightweight tmux alternative in Rust |
| [shellmgr](https://github.com/toravir/shellmgr) | Multi-shell REST API in Go |
| [tmux](https://github.com/tmux/tmux) | Terminal multiplexer |

## License

MIT
