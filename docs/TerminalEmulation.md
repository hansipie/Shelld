# Terminal Emulation with libghostty-vt

This document describes how Shelld interprets PTY output with
[libghostty-vt](https://lib.ghostty.org/vt/), why we chose it, and where the
approach can go next.

---

## Table of Contents

1. [Why a Terminal Emulator?](#why-a-terminal-emulator)
2. [About libghostty-vt](#about-libghostty-vt)
3. [Architecture](#architecture)
4. [Command Wrapping Protocol](#command-wrapping-protocol)
5. [What It Fixed](#what-it-fixed)
6. [The SCREEN Command](#the-screen-command)
7. [Building](#building)
8. [Limitations](#limitations)
9. [Next Steps](#next-steps)

---

## Why a Terminal Emulator?

A PTY gives programs a real terminal, so they emit terminal output: colors,
carriage returns, cursor movement, line erases, alternate screen. Shelld used
to remove escape sequences with a regex and return the remaining bytes. That
approach breaks on anything that rewrites the screen:

| Program output | Regex stripping returned | A real terminal shows |
|----------------|--------------------------|-----------------------|
| `printf 'progress 10%%\rprogress 100%%\n'` | `progress 10%\rprogress 100%` | `progress 100%` |
| `printf 'abcdef\033[2K\rXY\n'` | `abcdef\rXY` | `XY` |
| `top`, `vim`, `less` | Unreadable sequence soup | The current screen |

Other problems came from the same root cause:

- **Markers were text**: command boundaries were detected with
  `echo '__SHELLD_START_<id>__'`, the working directory with
  `echo '__PWD__:'$(pwd)`, and the first output line was skipped because
  readline echoed the command.
- **Terminal queries went unanswered**: programs that ask the terminal for the
  cursor position or its identity got no reply and could hang.
- **Memory was bounded by chunk count**: the output ring buffer kept 1000 read
  chunks, regardless of their size.

The fix is to do what a terminal does: feed the bytes to a VT emulator and read
back the rendered screen.

---

## About libghostty-vt

libghostty-vt is the terminal emulation core of the
[Ghostty](https://ghostty.org) terminal, exposed as a C library.

| Property | Value |
|----------|-------|
| Language | Zig, with a C API (`#include <ghostty/vt.h>`) |
| License | MIT |
| Version used | 1.0.2 |
| ABI | Stable across 1.x (additive changes only) |
| Runtime dependencies | libc only |
| Build requirement | Zig 0.17.x exactly |
| Scope | Parsing, screen grid, scrollback, modes, OSC handling, formatting |
| Out of scope | Rendering and PTY ownership (the caller provides both) |

The APIs Shelld uses:

| API | Purpose |
|-----|---------|
| `ghostty_terminal_new` / `_free` / `_resize` | Terminal lifecycle |
| `ghostty_terminal_vt_write` | Feed raw bytes |
| `ghostty_terminal_vt_write_until` | Feed bytes up to an OSC end boundary |
| `ghostty_terminal_set` | Callbacks and options (scrollback limits, userdata) |
| `ghostty_terminal_get` | Read cwd, active screen, cursor position |
| `ghostty_terminal_grid_ref` | Build a viewport selection |
| `ghostty_formatter_*` | Render the screen as plain text |

Callbacks installed on the session terminal:

| Option | Shelld uses it for |
|--------|--------------------|
| `GHOSTTY_TERMINAL_OPT_WRITE_PTY` | Write terminal replies (CPR, DA...) back to the PTY |
| `GHOSTTY_TERMINAL_OPT_PWD_CHANGED` | Update the session's working directory (OSC 7) |
| `GHOSTTY_TERMINAL_OPT_SEMANTIC_PROMPT` | Read command exit codes (OSC 133;D) |
| `GHOSTTY_TERMINAL_OPT_UNKNOWN_SEQUENCE` | Receive Shelld's private OSC 6973 markers |

### Alternatives considered

| Library | Notes |
|---------|-------|
| Regex stripping (previous) | Cannot model screen state |
| libvterm | Mature C library, but no shell-integration helpers (OSC 133) |
| `shpool_vt100` / `vt100` crate | Rust only; used by shpool for session restore |
| libghostty-vt | C ABI, OSC 133/7 parsing, plain/VT/HTML formatter, query replies |

---

## Architecture

Each `PTYSession` owns two kinds of emulators, wrapped by the RAII class
`VirtualTerminal` (`src/VirtualTerminal.{hpp,cpp}`):

```
                        PTY master (bash output)
                                 │
                                 ▼
                        ┌──────────────────┐
                        │  Reader thread   │  holds output_mutex_
                        └────────┬─────────┘
                                 │ vt_write_until(OSC_END)
                 ┌───────────────┴────────────────┐
                 ▼                                ▼
   ┌───────────────────────────┐    ┌───────────────────────────┐
   │ Session terminal (screen_)│    │ Capture terminal          │
   │ 120x40, 2 MiB scrollback  │    │ one per running command   │
   │ receives ALL bytes        │    │ 16 MiB scrollback         │
   │                           │    │ receives only the bytes   │
   │ • SCREEN command          │    │ between its markers       │
   │ • query replies → PTY     │    │                           │
   │ • OSC 7 → working dir     │    │ at end marker: rendered   │
   │ • OSC 133;D → exit code   │    │ as plain text, then freed │
   │ • OSC 6973 → markers      │    │                           │
   └───────────────────────────┘    └───────────────────────────┘
```

### Why two kinds of terminals?

The session terminal shows the whole session history, so it cannot tell which
lines belong to which command. A fresh capture terminal per command starts
empty at its start marker, so its rendered content is exactly that command's
output. Formatting uses `UNWRAP` to join soft-wrapped lines, so a 300-character
line comes back as one line.

Only the session terminal has callbacks. Capture terminals are silent, so a
query is answered once, not once per terminal.

### Splitting the stream at markers

The reader feeds each chunk to the session terminal with
`ghostty_terminal_vt_write_until(..., GHOSTTY_TERMINAL_BOUNDARY_OSC_END)`. The
call stops right after each OSC string ends, and the same bytes are then
forwarded to the active capture. Markers reported by the callback are applied
after the slice is forwarded, so:

- bytes before a start marker never reach the new capture;
- bytes after an end marker never reach the finished capture.

Callbacks only set flags (`pending_marker_`, `pwd_changed_`). They never call
back into the terminal, because libghostty-vt is not reentrant.

### Capture lifecycle

```
register (captures_[id] = {})       ← EXEC / EXEC_ASYNC, before writing to the PTY
   │
   ▼  OSC 6973;S;<id>
started: capture terminal allocated, becomes active
   │
   ▼  OSC 133;D;<rc>, OSC 7, OSC 6973;E;<id>
finished: output rendered, exit code stored, terminal freed
   │
   ▼
collected by execute() or the scheduler thread, then erased
```

A capture that is abandoned (EXEC timeout, `JOB_CANCEL`, `JOB_TIMEOUT`,
`JOB_CLEANUP`) is erased right away. Later bytes and markers for its ID are
ignored. Its command is removed from the queue if it has not run yet, or
interrupted if it is running. If the shell exits, every unfinished capture is
marked failed and keeps what it displayed.

### Locking

| Mutex | Protects | Order |
|-------|----------|-------|
| `jobs_mutex_` | `jobs_` map | 1 |
| `output_mutex_` | both terminals, `captures_`, marker state, command queue | 2 |
| `state_mutex_` | working directory, env vars | 3 |

Locks are always taken in that order. The reader thread never takes
`jobs_mutex_`.

---

## Command Wrapping Protocol

At session start, bash is launched with
`--norc --noprofile --noediting`, with empty `PS1` and `PS2`, and with
`TERM=xterm-256color`. `--noediting` turns readline off, so input lines are no
longer echoed. Shelld then defines two helpers and installs the second one as a
read-only `PROMPT_COMMAND`:

```bash
__shelld_urlenc() { ... }                 # percent-encode a path for OSC 7
__shelld_end() {
    local rc=$?
    if [ -n "$__shelld_id" ]; then
        printf '\033]133;D;%d\007\033]7;file://%s%s\007\033]6973;E;%s\007' \
            "$rc" "${HOSTNAME:-localhost}" "$(__shelld_urlenc "$PWD")" "$__shelld_id"
        __shelld_id=
    fi
    return $rc
}
readonly PROMPT_COMMAND=__shelld_end
```

Every command is sent as:

```bash
__shelld_id=42; printf '\033]6973;S;%s\007\033]133;C\007' 42; {
<command>
}
```

**Why `PROMPT_COMMAND`?** Bash runs it each time it is back at its prompt,
including after SIGINT made it abandon a command line. A `; __shelld_end 42`
at the end of the line would be skipped in that case, so the end of a
cancelled command would never be seen. The variable is read-only so that a
command cannot disable the markers.

**One command at a time**: commands wait in a per-session queue and the next
one is written only when the end marker of the previous one has arrived. This
makes it possible to cancel a queued command before it runs, and to signal only
the command that is actually running.

| Sequence | Meaning |
|----------|---------|
| `OSC 6973;S;<id>` | Private marker: output of command `<id>` starts here |
| `OSC 133;C` | Semantic prompt: a command is running |
| `OSC 133;D;<rc>` | Semantic prompt: the command ended with exit code `<rc>` |
| `OSC 7;file://host/path` | Current working directory (percent-encoded) |
| `OSC 6973;E;<id>` | Private marker: output of command `<id>` ends here |

All of these are invisible: they update terminal state but print nothing.

**Why the `{ ... }` group?** Bash reads input line by line. Without the
group, a command that reads stdin (`read`, a program waiting for a terminal
reply) consumed the next line, which was the end marker, and the session hung
until the timeout. With the group, bash reads the whole block before running
it, so stdin is empty when the command starts.

**Marker IDs** come from one per-session counter shared by `EXEC` and jobs.
Previously both started at 1 and could collide.

---

## What It Fixed

| Point | Before | After |
|-------|--------|-------|
| Rendered output | Regex stripping | Plain text rendered by the emulator |
| Full-screen programs | Unreadable | `SCREEN` shows the current screen |
| Command boundaries | Echoed text markers, first line skipped | Invisible OSC 6973 markers |
| Working directory | Parsed from `__PWD__:` text | OSC 7, percent-encoded |
| Exit codes | Not available | OSC 133;D → `exit_code=N`, `FAILED` state |
| Terminal queries | No reply | CPR / DA answered via `WRITE_PTY` |
| Output memory | 1000 chunks in a ring buffer | Byte-bounded scrollback per terminal |
| stdin-reading commands | Swallowed the end marker | Command grouped with `{ }` |

Verified examples:

```bash
$ echo "EXEC s printf 'progress 10%%\rprogress 50%%\rprogress 100%%\n'; echo done" | nc -U /tmp/shelld.sock
progress 100%
done

$ echo "EXEC s printf 'ab\033[6n'; IFS= read -rs -d R -t 2 pos; echo; echo got:\${pos#*[}" | nc -U /tmp/shelld.sock
ab
got:3;3

$ echo "EXEC_ASYNC s ls /nonexistent" | nc -U /tmp/shelld.sock
OK: Job 2
$ echo "JOB_STATUS s 2" | nc -U /tmp/shelld.sock
FAILED elapsed_ms=233 exit_code=2
```

---

## The SCREEN Command

```
SCREEN <session>
```

Returns a header line followed by the visible rows of the session terminal:

```
# screen=alternate cols=120 rows=40 cursor=1,39
1
2
3
...
:
```

| Field | Meaning |
|-------|---------|
| `screen` | `primary`, or `alternate` while a full-screen program runs |
| `cols`, `rows` | Terminal geometry |
| `cursor` | Cursor position (0-based `x,y`) |

Use it to see what `top`, `vim`, `less` or an interactive installer is
displaying, for example from an AI agent that drives the session.

---

## Building

libghostty-vt is linked statically, so the `shelld` binary has no runtime
dependency on it.

```bash
# 1. Build libghostty-vt (needs Zig 0.17.x exactly)
curl -LO https://release.files.ghostty.org/libghostty-vt/1.0.2/libghostty-vt-1.0.2.tar.gz
tar xzf libghostty-vt-1.0.2.tar.gz && cd libghostty-vt-1.0.2
zig build -Doptimize=ReleaseFast --prefix "$HOME/.local"

# 2. Build shelld
cd src
PKG_CONFIG_PATH=$HOME/.local/lib/pkgconfig cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Notes:

- Use the release tarball, not the GitHub archive. The GitHub archive lacks a
  file the library build needs.
- `src/CMakeLists.txt` finds the library through `libghostty-vt-static.pc`, then
  references `libghostty-vt.a` explicitly. The `.pc` lists the archive as a raw
  linker flag, which CMake would place before the object files.
- A stale in-source `src/CMakeCache.txt` hijacks `cmake ..` run from
  `src/build`, so pass `-S` and `-B` explicitly.

---

## Limitations

- **Programs that ignore SIGINT** (`less`, some TUIs) are only stopped by the
  SIGTERM (after 3 s) or SIGKILL (after 6 s) that follow `JOB_CANCEL`. Later
  commands wait in the queue meanwhile instead of being read as keystrokes.
- **Single-line requests**: the Daemon reads only the first line of a request,
  so multi-line commands are truncated.
- **Capture size**: output beyond the capture scrollback (~16 MiB, page-granular)
  drops the oldest lines.
- **Fixed geometry**: sessions start at 120x40 and no protocol command resizes
  them.
- **Build toolchain**: Zig 0.17.x is required to build the library (not to run
  shelld).

---

## Next Steps

| Idea | libghostty-vt support | Benefit |
|------|----------------------|---------|
| `SEND_KEYS <session> <keys>` | Key encoder API (`ghostty/vt/key/encoder.h`) | Answer prompts, quit `less`/`vim`, real interactive stdin |
| `RESIZE <session> <cols> <rows>` | `ghostty_terminal_resize` (already wrapped) | Match the client's screen |
| `SCREEN <session> vt` / `html` | Formatter `GHOSTTY_FORMATTER_FORMAT_VT` / `_HTML` | Replay the exact screen with colors on reattach |
| `SCREEN <session> full` | Formatter without selection | Include scrollback |
| Title and progress reporting | `TITLE_CHANGED`, `PROGRESS_REPORT` callbacks | Expose OSC 0/2 titles and OSC 9;4 progress in `JOB_STATUS` |
| Session snapshots | `ghostty/vt/snapshot.h` | Persist screen state across daemon restarts |

---

## References

- libghostty-vt documentation: https://lib.ghostty.org/vt/
- ABI stability policy: https://lib.ghostty.org/vt/stability.html
- Semantic prompts (OSC 133): https://gitlab.freedesktop.org/Per_Bothner/specifications/blob/master/proposals/semantic-prompts.md
- [zmx](https://github.com/neurosnap/zmx): session persistence with terminal state replay on libghostty
