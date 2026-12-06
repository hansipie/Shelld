# Changelog

All notable changes to Shelld are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

> 3.0.0 is the first tagged release. Versions before 2.0.0 were
> reconstructed from the git history: 0.1.0 is the version set in
> `src/CMakeLists.txt` at the C++ rewrite, and 1.0.0 is the version announced
> in `docs/README.md` for the PTY + async release (CMake still said 0.1.0 then).

## [Unreleased]

### Changed

- `shelld --legacy-replies` stays available in every 3.x release and will be removed
  in 4.0.0 (#24). 3.0.0 announced its removal for the next release.

## [3.0.0] - 2026-12-06

### Migrating from 2.0

What a client written for 2.0 has to change:

| Change | What to do |
|--------|------------|
| `EXEC` and `JOB_OUTPUT` replies start with a header line (#5) | Read `OK [state=<S>] exit_code=<N\|?> bytes=<B>`, then exactly `B` bytes of output |
| New job state `QUEUED` (#12) | Wait while the state is `QUEUED` or `RUNNING` |
| `LIST` shows the session state (#7) | Split the name and the state: `  - dev ALIVE` |
| A `DEAD` or `DESYNC` session refuses commands, and its name is not reused (#7, #8) | `DESTROY` it, then `CREATE` it again |
| `DESTROY` and a daemon shutdown kill every process of the session (#10) | Start what must survive with `setsid`, not `nohup` or `disown` |
| Multi-line requests are rejected (#4) | Write the commands to a script and run it |
| `shelld-cli run`, `stream` and `follow` exit with the command's exit code (#5) | Expect a non-zero status when the command fails |

`shelld --legacy-replies` only restores the old `EXEC` and `JOB_OUTPUT` format, for
one release. These replies carry no exit code, so `shelld-cli run` cannot report a
failed command in that mode. Every other change still applies.

### Added

- `INFO <session>` and `shelld-cli info` (`:info` in the interactive shell): state,
  shell pid, cwd, age, idle time, last exit code, running command, queue depth
  and job counts, one `key=value` per line (#9).
- clang-format 23.1.5 as the C++ formatter (`.clang-format`: Allman braces,
  4 spaces, 100 columns), run through `uvx`. CMake targets `format` and
  `format-check`, and a `.githooks/pre-commit` hook that rejects unformatted
  staged C++ files (`git config core.hooksPath .githooks`).
- `shelld --legacy-replies` keeps the pre-3.0 bare `EXEC`/`JOB_OUTPUT` output
  for one release, so that clients can migrate. Deprecated.

### Changed

- **Breaking:** new job state `QUEUED` for a job that waits for the previous commands
  of its session (#12). It was reported as `RUNNING`: clients that loop while a job is
  `RUNNING` must also test `QUEUED`. `INFO` has a `jobs_queued` count.
- Documented the session contracts in the README and `HELP` (#12): sequential queue,
  shared sessions, scope of persistence, security model of the socket.
- Documented the scope of the project (#11): Shelld is a persistent command
  session, not a persistent terminal. No command will type into a running program
  or resize a session.
- A session owns every process started in it (#10): `DESTROY` and a daemon
  shutdown also kill the ones started with `nohup` or `disown` (SIGHUP, then
  SIGKILL after 1 s). Use `setsid` for a process that must outlive the session.
  `DESTROY` answers once they are gone, and pending `EXEC`s of that session fail
  at once. `INFO` shows the number of `processes`.
- The pid of an exited shell stays reserved until its session is destroyed, so
  `DESTROY` can no longer signal an unrelated process that reused it.
- `LIST` shows the state of each session: `  - <name> ALIVE`, `DESYNC` or `DEAD`
  (#7). A dead session keeps its jobs and last screen until `DESTROY`, and
  `CREATE` on its name fails with an error that says so. `SETENV` on a dead
  session is an error instead of a silent no-op.
- **Breaking (protocol, version 3.0.0):** `EXEC` and `JOB_OUTPUT` replies are
  framed (#5). A header line `OK exit_code=<N|?> bytes=<B>` (`JOB_OUTPUT`:
  `OK state=<STATE> exit_code=<N|?> bytes=<B>`) is followed by exactly `B`
  bytes of output. `EXEC` now reports the command's exit code, and `ERROR: ...`
  only appears in header position: a command printing `ERROR:` is no longer
  taken as a daemon error.
- `shelld-cli run` exits with the command's exit code and prints output that
  starts with `ERROR:` on stdout. `stream` and `follow` exit with the job's
  exit code when it fails; the interactive `shell` shows `[exit N]` after a
  failing command.
- `EXEC` failures now say why: `ERROR: Execution failed: <reason>` (session
  not running, write failure, 30 s timeout with a pointer to `EXEC_ASYNC`, or
  shell died).
- `docs/ProcessExecution.md` is rewritten in English and describes the PTY
  design instead of presenting `popen` as the current approach.
- A request with more than one line is rejected with `ERROR: Multi-line
  requests are not supported ...` instead of silently running its first line
  only (#4). Trailing blank lines are still accepted. `shelld-cli` refuses
  commands containing a newline.
- `INTERRUPT` with no command running answers `OK: No command running` and
  signals nothing.
- All C++ sources reformatted with clang-format (style only, no behavior
  change; the commit is listed in `.git-blame-ignore-revs`).
- `examples/parallel_jobs.sh` creates one session per command
  (`<prefix>_job1`, `<prefix>_job2`, ...) so the jobs really run in parallel
  (jobs of one session share a single bash and run one after another). Each
  session starts in the caller's directory and is destroyed on exit, including
  on Ctrl+C. The first argument is now a session prefix.
- `examples/stream_job.sh` exits with the job's own exit code when the job
  ends `FAILED` (1 if unknown), and shows failures in red.
- Both example scripts clear the screen only when writing to a terminal, so
  they work in CI (no `TERM`) and with redirected output.

### Fixed

- A command whose end is never reported no longer desynchronizes the session
  (#8). After the forced release, the shell is probed with an empty command and
  dispatching resumes only when the probe's end marker comes back; before, the
  next command could be written into the stdin of the program that replaced
  bash. If the probe gets no answer within 5 s (nested shell), or as soon as a
  running command replaces bash with `exec`, the session goes out of sync:
  queued commands fail and `EXEC`, `EXEC_ASYNC` and `SETENV` answer
  `ERROR: ... session is out of sync (<reason>) ...` at once instead of timing
  out. `SETENV` now reports such runtime errors instead of failing silently.
- `shelld-cli stream`/`follow` (and `:follow`, `:stream`) compare output
  snapshots line by line instead of by byte offset (#6). A line rewritten in
  place (`\r` progress bars, erased lines) is printed again with its new
  content; before, it was never reprinted, and a line rewritten shorter hid
  every line after it. Lines dropped from the top of the scrollback are no
  longer printed twice.
- `INTERRUPT` stops the running command. It signalled bash's process group,
  which does not contain the command under job control (#3).
- Interrupting, cancelling or timing out a command that runs in bash itself
  (e.g. a builtin loop) no longer kills the session's background jobs
  (`cmd &`).
- `JOB_STATUS`, `JOB_OUTPUT`, `JOB_CANCEL` and `JOB_CLEANUP` without a valid
  job id return `ERROR: Usage: ...` instead of acting on an unset id.
- `SETENV` no longer writes the variable's value to the daemon's debug log.
- `JOB_CANCEL` of a job waiting its turn removed it but interrupted the job
  running at that moment, and the cancelled command still ran later. Commands
  now go through a per-session queue (one command in the shell at a time): a
  queued job is dropped before it runs, and only the running one is signalled.
- Cancelled and timed-out commands are really stopped: SIGINT to the
  terminal's foreground process group, then SIGTERM and SIGKILL. A job timeout
  counts execution time only; an `EXEC` timeout now interrupts the command.
  The end marker is emitted from a read-only `PROMPT_COMMAND`, so it also comes
  after SIGINT made bash abandon the command line.
- Jobs no longer stay `RUNNING` forever when the session shell exits: they
  become `FAILED` and keep their output.
- `EXIT` and SIGINT/SIGTERM now stop the daemon: the accept loop polls a wake
  pipe. The signal handler only writes to that pipe (it used to log and close
  the socket from signal context).
- Idle clients could hold every handler forever: a request must arrive within
  10 s and a response be read within 30 s. Shutdown wakes blocked handlers.
- Finished client threads are joined during normal operation instead of
  accumulating until shutdown.
- Requests are read up to the newline instead of from a single `read()`, so a
  fragmented request is no longer misread; requests over 64 KiB are rejected.
- Responses are written in full; a short write no longer truncates them.
- Starting the daemon no longer deletes whatever exists at the socket path: a
  regular file or a socket another daemon listens on makes it fail, and only a
  stale socket is replaced. On exit, the socket file is removed only if it is
  still the daemon's own.
- The socket is created `0600` whatever the umask, and clients running as
  another user are rejected (`SO_PEERCRED`).
- Session shells no longer inherit the listening socket, client sockets or
  other sessions' PTY masters (close-on-exec everywhere, `close_range` in the
  child). They also get the default SIGPIPE disposition back (`yes | head`
  works as in a terminal).
- Destroying a session no longer always waits 1 s: bash gets SIGHUP (it
  ignores SIGTERM), and an already reaped shell is detected.
- `examples/parallel_jobs.sh` stopped after the first completed job:
  `((count++))` returned status 1 under `set -e` when the counter was 0. Later
  jobs were neither reported nor cleaned up, and the script always failed.
- The example scripts no longer exit silently when a request fails (for
  example `ERROR: Session not found`): `grep` failures under `set -e` are
  handled and the daemon's answer is printed.
- `examples/stream_job.sh` cancels and removes its job if it is interrupted.
- Commands containing `\r` or `%` are printed verbatim by the example scripts.
- Protocol examples in `examples/README.md`, `CLAUDE.md` and
  `docs/ASYNC_COMMANDS.md` no longer wrap commands in quotes. Bash received
  the quotes literally, so the jobs failed with exit code 127.

### Removed

- The legacy popen-based `Session` class (`src/Session.hpp`/`.cpp`). It was
  not compiled or referenced since the move to `PTYSession`.
- Unused functions: `PTYSession::get_env`, `get_job_state`, `set_window_size`,
  `set_working_directory`, `working_directory`, `escape_shell_double_quotes`
  and `VirtualTerminal::handle`.

### Documentation

- Document in `examples/README.md` and `docs/ASYNC_COMMANDS.md` that jobs of
  one session run one after another, that `JOB_OUTPUT partial` returns full
  snapshots, and the `FAILED` state with `exit_code=`.
- Rewrite the README usage guide: socket clients (`nc`, `socat`) and a
  Python/uv `shc` helper for systems without netcat, synchronous and
  asynchronous workflows, `SCREEN`, tips and limitations.
- Replace the README architecture diagram with one that matches the code
  (one thread per client, one PTYSession per session, reader and job monitor
  threads, session and capture terminals).

## [2.0.0] - 2026-11-14

### Added

- Terminal emulation with [libghostty-vt](https://lib.ghostty.org/vt/) 1.0,
  linked statically (`VirtualTerminal` RAII wrapper). PTY output is rendered
  by a VT emulator instead of being stripped with a regex, so `\r` progress
  bars, colors, line erases and cursor moves come out as a terminal shows them.
- `SCREEN <name>` command: returns a `# screen=primary|alternate cols= rows=
  cursor=` header followed by the visible rows of the session terminal, which
  works for full-screen programs (top, vim, less).
- Exit codes: each command reports its exit code through OSC 133;D.
  `JOB_STATUS` now returns `<STATE> elapsed_ms=<n> [exit_code=<n>]`.
- Replies to terminal queries (cursor position report, device attributes)
  are written back to the PTY, so programs that query the terminal no longer
  hang.
- `--version` / `-V` option and `VERSION` protocol command, both printing
  `shelld <version> (libghostty-vt <version>)`. The version comes from
  `project(VERSION)` in CMake through a generated `Version.hpp`.
- `docs/TerminalEmulation.md`: design of the terminal emulation layer, the
  command wrapping protocol, `SCREEN` and the libghostty-vt build steps.

### Changed

- Command boundaries use invisible private OSC 6973 markers instead of echoed
  `__SHELLD_START_<id>__` / `__SHELLD_END_<id>__` strings.
- The working directory is tracked through OSC 7 (percent-encoded `$PWD`)
  instead of parsing an echoed `__PWD__:` line.
- Each command's output is rendered by its own capture terminal (16 MiB
  scrollback), and the session terminal keeps a 2 MiB scrollback. This
  replaces the 1000-chunk output ring buffer.
- The `FAILED` job state is now used: a job that exits with a non-zero code
  ends as `FAILED` instead of `COMPLETED`.
- Bash runs with `--noediting`, empty `PS1`/`PS2` and `TERM=xterm-256color`.
  Readline no longer echoes commands, so the first output line is no longer
  skipped.
- Sessions start with a 120x40 PTY instead of the default 0x0 size.
- `JOB_CANCEL` sends SIGINT only to bash's child processes, so the session
  survives a cancellation.
- The build requires libghostty-vt (found through pkg-config) and Zig 0.17.x
  to build that library.
- Documentation updated for the new output pipeline (`ASYNC_COMMANDS.md`,
  `Brainstorm.md`, `ProcessExecution.md`, `docs/README.md`, `CLAUDE.md`).

### Fixed

- A command that reads stdin no longer swallows the end-marker line and hangs
  the session until the timeout. The command is now sent inside a `{ ...; }`
  group, so bash reads the whole block before running it.
- `EXEC` and async jobs no longer share overlapping marker IDs: one
  per-session counter now serves both.
- Multi-line constructs no longer print a `PS2` prompt into the output.

### Removed

- `strip_ansi_codes()` and the regex-based output parsing.

## [1.0.0] - 2026-01-23

### Added

- `PTYSession`: persistent bash sessions running in a pseudo-terminal, with
  support for interactive programs, job control, environment variables and
  working directory persistence.
- `INTERRUPT <name>` (send SIGINT to the session) and
  `SETENV <name> <key> <value>` commands.
- Concurrent client handling: one thread per client connection (max 10).
- `SIGCHLD` handler that reaps zombie child processes.
- Asynchronous job execution: `EXEC_ASYNC`, `JOB_STATUS`, `JOB_OUTPUT`
  (with `partial` mode for pseudo-streaming), `JOB_LIST`, `JOB_CANCEL` and
  `JOB_CLEANUP`. Job states `RUNNING`, `COMPLETED`, `TIMEOUT`, `CANCELLED`,
  with a 10-minute default timeout and automatic cleanup one hour after a job
  finishes.
- Example scripts: `examples/stream_job.sh` (pseudo-streaming client) and
  `examples/parallel_jobs.sh` (parallel job monitor).
- Test suite in `tests/`: API commands, simple commands, directory changes,
  long-running async commands, and a `run_all_tests.sh` runner.
- Timestamped debug logging (`get_timestamp()`).
- Documentation: `QUICKSTART.md`, `docs/ASYNC_COMMANDS.md`, `docs/README.md`,
  `docs/ProcessExecution.md` (popen vs fork/exec vs PTY), and architecture
  notes in `CLAUDE.md`.

### Changed

- The Daemon executes commands through `PTYSession` instead of the
  popen-based `Session` (which remains in the tree as dead code).
- Improved error handling for client communication: `SIGPIPE` is ignored and
  write errors no longer crash the daemon.
- Documentation moved from `Docs/` to `docs/`.
- `PTYSession.cpp` reformatted.

## [0.1.0] - 2026-01-21

### Added

- C++17 rewrite of the daemon: Unix socket server (`UnixSocket` RAII
  wrapper), session map, and a plain-text protocol with `CREATE`, `LIST`,
  `EXEC`, `DESTROY`, `HELP` and `EXIT`.
- popen-based `Session` with tracking of the working directory between
  commands.
- CMake build.
- Command execution logging and better pipe resource management.

### Removed

- The initial Rust prototype (tokio, portable-pty, axum HTTP API), started on
  2026-01-19 and replaced by the C++ implementation on 2026-01-20.
