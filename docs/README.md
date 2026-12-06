# Shelld Documentation

Welcome to the Shelld documentation! This directory contains comprehensive guides for using and understanding the Shelld persistent shell daemon.

## 📚 Available Documentation

### [ASYNC_COMMANDS.md](ASYNC_COMMANDS.md)
**Complete guide to asynchronous command execution**

This is the main documentation for the async job system. It includes:

- **Theoretical Overview**: Deep dive into architecture, job states, and design decisions
- **Command Reference**: Detailed documentation of all async commands
- **Practical Examples**: 6 real-world examples with code
- **Best Practices**: Tips for poll intervals, memory management, error handling
- **Troubleshooting**: Common issues and solutions
- **Advanced Topics**: Custom timeouts, job persistence, webhooks

**When to read**: If you want to use long-running commands (>30s) or need pseudo-streaming output.

**Sections**:
```
├── Theoretical Overview
│   ├── The Problem & Solution
│   ├── Key Concepts (States, Output, Pseudo-Streaming)
│   └── Trade-offs vs True Streaming
├── Architecture & Design
│   ├── Thread Model
│   ├── Data Structures
│   ├── Marker-Based Parsing
│   └── Synchronization
├── Command Reference
│   ├── EXEC_ASYNC
│   ├── JOB_STATUS
│   ├── JOB_OUTPUT
│   ├── JOB_LIST
│   ├── JOB_CANCEL
│   └── JOB_CLEANUP
├── Practical Examples
│   ├── Basic Long-Running Task
│   ├── Pseudo-Streaming Build
│   ├── Parallel Jobs Dashboard
│   ├── Job Cancellation
│   ├── Timeout Handling
│   └── Complex Pipelines
├── Best Practices
└── Troubleshooting
```

---

### [TerminalEmulation.md](TerminalEmulation.md)
**How Shelld interprets PTY output with libghostty-vt**

Design document for the terminal emulation layer. It includes:

- **Why**: limits of regex ANSI stripping and echoed text markers
- **libghostty-vt**: what the library is, the APIs and callbacks Shelld uses
- **Architecture**: session terminal vs per-command capture terminals
- **Command wrapping protocol**: OSC 6973 markers, OSC 133 exit codes, OSC 7 cwd
- **SCREEN command**: see what full-screen programs display
- **Building**: compiling libghostty-vt with Zig and linking it statically
- **Limitations and next steps**: SEND_KEYS, RESIZE, VT/HTML screen export

**When to read**: If you want to understand how output, exit codes and the
working directory are captured, or plan to extend the terminal features.

---

### [ProcessExecution.md](ProcessExecution.md)
**Process execution approaches (popen, fork/exec, PTY)**

Why Shelld runs bash behind a PTY, and what each approach costs.

---

### [Brainstorm.md](Brainstorm.md)
**Initial brainstorm and survey of similar projects**

Use cases, architecture options, and analyses of shellmgr, shpool and the
libghostty-vt option.

---

## 🗂️ Related Documentation

### [../CLAUDE.md](../CLAUDE.md)
**Project architecture and implementation guide for contributors**

This file provides guidance for Claude Code when working with the codebase. It includes:
- Project overview and tech stack
- Key design decisions
- Build commands and testing
- Development notes
- Architecture details (PTYSession, Daemon classes)
- Important implementation details
- Known limitations

**When to read**: If you're contributing to the codebase or want to understand internal implementation.

---

### [../README.md](../README.md)
**Quick start guide and project overview**

The main project README with:
- Feature list
- Installation instructions
- Basic usage examples
- Protocol overview (sync + async commands)
- Configuration options

**When to read**: First time using Shelld? Start here!

---

### [../examples/README.md](../examples/README.md)
**Ready-to-use example scripts**

Practical examples including:
- `stream_job.sh` - Pseudo-streaming client
- `parallel_jobs.sh` - Parallel job monitoring
- Quick manual tests
- Integration examples

**When to read**: Want to see working code? Check out the examples!

---

## 📖 Documentation Map

```
shelld/
├── README.md                    ← Start here
├── CLAUDE.md                    ← For contributors
├── docs/
│   ├── README.md               ← You are here
│   ├── ASYNC_COMMANDS.md       ← Deep dive on async jobs
│   ├── TerminalEmulation.md    ← libghostty-vt terminal emulation
│   ├── ProcessExecution.md     ← popen vs fork/exec vs PTY
│   └── Brainstorm.md           ← Initial design notes
└── examples/
    ├── README.md               ← Example usage
    ├── stream_job.sh           ← Pseudo-streaming script
    └── parallel_jobs.sh        ← Parallel job monitor
```

## 🚀 Quick Navigation

**I want to...**

| Goal | Document |
|------|----------|
| Get started quickly | [README.md](../README.md) |
| Understand async jobs in depth | [ASYNC_COMMANDS.md](ASYNC_COMMANDS.md) |
| See working examples | [examples/README.md](../examples/README.md) |
| Contribute code | [CLAUDE.md](../CLAUDE.md) |
| Run long commands (>30s) | [ASYNC_COMMANDS.md § Practical Examples](ASYNC_COMMANDS.md#practical-examples) |
| Monitor parallel jobs | [examples/parallel_jobs.sh](../examples/parallel_jobs.sh) |
| Stream build output | [examples/stream_job.sh](../examples/stream_job.sh) |
| Understand PTY internals | [CLAUDE.md § PTYSession Class](../CLAUDE.md#ptysession-class) |
| Understand output rendering | [TerminalEmulation.md](TerminalEmulation.md) |
| See what a TUI displays | [TerminalEmulation.md § The SCREEN Command](TerminalEmulation.md#the-screen-command) |
| Build libghostty-vt | [TerminalEmulation.md § Building](TerminalEmulation.md#building) |
| Fix timeout issues | [ASYNC_COMMANDS.md § Troubleshooting](ASYNC_COMMANDS.md#troubleshooting) |

---

## 📝 Quick Reference

### Async Commands Cheat Sheet

```bash
# Start async job
EXEC_ASYNC <session> <cmd>         → OK: Job <id>

# Monitor job
JOB_STATUS <session> <id>          → <STATE> elapsed_ms=<ms> [exit_code=<n>]
JOB_OUTPUT <session> <id> partial  → OK state=RUNNING exit_code=? bytes=<b> + output so far
SCREEN <session>                   → # screen=... header + visible rows

# When done
JOB_OUTPUT <session> <id>          → OK state=<S> exit_code=<n> bytes=<b> + full output
JOB_CLEANUP <session> <id>         → OK: Job removed
```

**States**: QUEUED | RUNNING | COMPLETED | FAILED (exit code ≠ 0) | TIMEOUT | CANCELLED

**Default timeout**: 10 minutes (600,000 ms)

---

## 🔗 External Resources

- [Project Repository](https://github.com/hansipie/shelld) (replace with actual URL)
- [Issue Tracker](https://github.com/hansipie/shelld/issues)
- [Contributing Guidelines](../CONTRIBUTING.md) (if exists)

---

## 📧 Contributing to Documentation

Found an error or want to improve the docs? Contributions are welcome!

1. Documentation follows Markdown format
2. Include practical examples where possible
3. Use diagrams for complex concepts (ASCII art is fine)
4. Test all code examples before submitting

---

**Last updated**: 2026-11-14
**Shelld version**: 2.0 (libghostty-vt terminal emulation, async jobs)
