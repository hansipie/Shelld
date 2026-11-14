# Process Execution: why Shelld uses a PTY

Shelld keeps one long-lived bash per session and sends it commands over a Unix
socket. This note records the three ways a daemon can run processes and why
Shelld ended up with a pseudo-terminal (PTY).

## The three approaches

### 1. `popen`

`popen(cmd)` starts `sh -c cmd` and gives back one pipe to the command's stdout
or stdin.

- **Good**: tiny API, no fd plumbing, fine for one-shot commands.
- **Bad**: every call is a new shell, so `cd`, `export` and shell functions are
  lost between commands. Only one direction of I/O. stderr is not captured
  unless the command redirects it. No terminal, so programs that check
  `isatty()` change behaviour (no colors, no progress bars, no pagers).

### 2. `fork` + `exec` with pipes

The daemon forks, wires stdin/stdout/stderr to pipes and `exec`s a program.

- **Good**: full control over the child, separate streams, no extra shell,
  precise environment.
- **Bad**: a long-lived shell still sees pipes, not a terminal, so interactive
  programs and job control misbehave. The daemon must multiplex three streams
  itself and keep their relative ordering.

### 3. PTY

The daemon opens a pseudo-terminal pair, makes the slave end the child's
controlling terminal and runs an interactive-style bash on it.

- **Good**: the shell behaves as in a real terminal. `cd`, variables and job
  control persist across commands. Programs see a TTY (colors,
  progress bars, `isatty()` checks, TUIs). Signals reach the foreground process
  group, so cancelling a command is a `SIGINT`.
- **Bad**: the output is a raw terminal byte stream (escape sequences, `\r`
  redraws, echo), and it merges stdout and stderr. Something has to interpret it.

## What Shelld does

`PTYSession` (`src/PTYSession.cpp`) opens a PTY, forks, calls `setsid()`, sets
the slave as controlling terminal and `exec`s:

```
bash --norc --noprofile --noediting
```

with empty `PS1`/`PS2`, `TERM=xterm-256color` and echo disabled on the master
side. The three problems of the PTY are handled like this:

- **Interpreting the stream**: every byte goes through a terminal emulator
  (libghostty-vt). See [TerminalEmulation.md](TerminalEmulation.md).
- **Knowing when a command ends**: each command is wrapped between private OSC
  markers; `__shelld_end`, run as `PROMPT_COMMAND`, emits the end marker and
  also reports the exit code and the working directory. Commands are sent one
  at a time from a per-session queue. See "Command Wrapping Protocol" in the
  same document.
- **Merged stdout and stderr**: accepted. A terminal shows them interleaved, and
  so does the captured output.

## Trade-offs kept

- A program that ignores `SIGINT` (for example `less`) is only stopped by the
  SIGTERM/SIGKILL escalation that follows `JOB_CANCEL`, a few seconds later.
- There is no way to answer an interactive prompt: stdin is not exposed by the
  protocol.
- One bash per session means jobs of one session run one after the other. Use
  several sessions to run commands in parallel (see `examples/parallel_jobs.sh`).
