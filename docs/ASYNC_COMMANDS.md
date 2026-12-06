# Asynchronous Command Execution - Complete Guide

This document provides a comprehensive guide to Shelld's asynchronous command execution system, which enables running long-duration commands without blocking the client connection.

---

## Table of Contents

1. [Theoretical Overview](#theoretical-overview)
2. [Architecture & Design](#architecture--design)
3. [Command Reference](#command-reference)
4. [Practical Examples](#practical-examples)
5. [Best Practices](#best-practices)
6. [Troubleshooting](#troubleshooting)

---

## Theoretical Overview

### The Problem

The synchronous `EXEC` command has fundamental limitations:
- **30-second hard timeout**: Commands exceeding this duration fail
- **Blocking connection**: Client must stay connected during entire execution
- **No progress visibility**: Cannot check command status while running
- **Resource waste**: Network connection held open unnecessarily

### The Solution: Background Jobs with Polling

Shelld's async system implements a **job queue pattern** with the following characteristics:

```
┌─────────────────────────────────────────────────────────────────┐
│                     ASYNC JOB LIFECYCLE                          │
└─────────────────────────────────────────────────────────────────┘

  Client                    Daemon                     PTYSession
    │                         │                            │
    │  EXEC_ASYNC cmd        │                            │
    ├────────────────────────>│                            │
    │                         │  start_job()               │
    │                         ├───────────────────────────>│
    │                         │                            │
    │                         │  <creates Job object>      │
    │                         │  <queues cmd for the PTY>  │
    │                         │                            │
    │  OK: Job 42            │                            │
    │<────────────────────────┤                            │
    │                         │                            │
    │ [disconnects]           │                            │
    │                         │                            │
    │                         │    Scheduler Thread        │
    │                         │    ─────────────────       │
    │                         │      (wakes on end marker, │
    │                         │       polls every 200ms)   │
    │                         │    ├──> dispatch next cmd  │
    │                         │    ├──> check markers      │
    │                         │    ├──> update state       │
    │                         │    └──> accumulate output  │
    │                         │                            │
    │  [later...]             │                            │
    │  JOB_STATUS 42          │                            │
    ├────────────────────────>│                            │
    │                         │  get_job_info()            │
    │                         ├───────────────────────────>│
    │  RUNNING elapsed=5234   │                            │
    │<────────────────────────┤                            │
    │                         │                            │
    │  JOB_OUTPUT 42 partial  │                            │
    ├────────────────────────>│                            │
    │  [partial output...]    │                            │
    │<────────────────────────┤                            │
    │                         │                            │
    │  [polling continues...] │                            │
    │                         │                            │
    │  JOB_STATUS 42          │                            │
    ├────────────────────────>│                            │
    │  COMPLETED elapsed=9876 │                            │
    │<────────────────────────┤                            │
    │                         │                            │
    │  JOB_OUTPUT 42          │                            │
    ├────────────────────────>│                            │
    │  [complete output]      │                            │
    │<────────────────────────┤                            │
```

### Key Concepts

#### 1. Job States

Every async job progresses through a state machine:

```
                    ┌──────────┐
                    │  QUEUED  │ ←─ Initial state (JOB_CANCEL → CANCELLED,
                    └────┬─────┘     shell exit → FAILED)
                         │ the shell is free
                         ▼
                    ┌──────────┐
                    │ RUNNING  │
                    └────┬─────┘
                         │
        ┌────────────────┼────────────────┬──────────────┐
        │                │                │              │
        ▼                ▼                ▼              ▼
  ┌──────────┐    ┌──────────┐    ┌──────────┐   ┌───────────┐
  │COMPLETED │    │  TIMEOUT │    │ CANCELLED│   │  FAILED   │
  └──────────┘    └──────────┘    └──────────┘   └───────────┘
   (success)      (>timeout)     (JOB_CANCEL)   (error / shell exit)
```

- **QUEUED**: Job waiting for the previous commands of the session. `EXEC_ASYNC`
  means that the client does not wait, not that the job runs in parallel
- **RUNNING**: Job sent to the shell, not finished yet
- **COMPLETED**: Job finished with exit code 0
- **FAILED**: Job finished with a non-zero exit code (reported through OSC 133;D),
  or the session shell exited before the job finished (output kept)
- **TIMEOUT**: Job ran longer than its timeout (default: 10 minutes, counted from
  the moment the shell starts it); the command is interrupted
- **CANCELLED**: Job removed from the queue, or interrupted, via `JOB_CANCEL`

#### 2. Output Accumulation

Output is interpreted by terminal emulators (libghostty-vt). Each job gets its
own **capture terminal**, which receives only the bytes between the job's start
and end markers. The job's output is the plain text rendered by that terminal,
so carriage returns, colors, line erases and cursor moves come out as a real
terminal would display them. See [TerminalEmulation.md](TerminalEmulation.md)
for the full design.

```
┌─────────────────────────────────────────────────────────┐
│                 OUTPUT CAPTURE FLOW                      │
└─────────────────────────────────────────────────────────┘

PTY Output Stream
      │
      ▼
┌──────────────┐   all bytes    ┌────────────────────────┐
│ Reader Thread│──────────────> │ Session terminal       │
└──────┬───────┘                │ (SCREEN, cwd, replies, │
       │                        │  markers, exit codes)  │
       │ bytes between          └────────────────────────┘
       │ OSC 6973;S;<id> and OSC 6973;E;<id>
       ▼
┌────────────────────────┐
│ Capture terminal <id>  │──── at end marker: rendered to text,
└───────────┬────────────┘     exit code stored, terminal freed
            │
            ▼  (every 200ms)
┌────────────────────┐
│ Scheduler Thread   │──── copies output + exit code into the Job,
└─────────┬──────────┘     sets COMPLETED / FAILED / TIMEOUT
          │
          │  Client polls via JOB_OUTPUT
          ▼  (partial = live render of the capture terminal)
     Client receives
     partial/full output
```

#### 3. Pseudo-Streaming

Unlike true streaming (WebSocket, Server-Sent Events), this system uses **polling-based pseudo-streaming**:

| Aspect | True Streaming | Pseudo-Streaming (Shelld) |
|--------|----------------|---------------------------|
| Latency | <10ms | 200ms + the client's poll interval |
| Server push | Yes | No (client pulls) |
| Connection | Persistent | Multiple short-lived |
| Complexity | High | Low |
| Resource usage | 1 connection/job | 1 connection/poll |

**Trade-off**: Pseudo-streaming is simpler to implement and doesn't require persistent connections, but has higher latency for real-time updates.

---

## Architecture & Design

### Thread Model

```
┌─────────────────────────────────────────────────────────┐
│                  PTYSession Instance                     │
│                                                          │
│  ┌────────────────┐  ┌──────────────────┐              │
│  │ Reader Thread  │  │ Scheduler Thread  │              │
│  │                │  │                   │              │
│  │ while(running) │  │ while(!stopping)  │              │
│  │   read PTY     │  │   wait <= 200ms   │              │
│  │   feed VT      │  │   escalate kill   │              │
│  │   apply marker │  │   dispatch next   │              │
│  │   notify CVs   │  │   check jobs,     │              │
│  │                │  │   auto-cleanup    │              │
│  └────────────────┘  └──────────────────┘              │
│          │                     │                         │
│          ▼                     ▼                         │
│  ┌──────────────┐     ┌───────────────┐                │
│  │ screen_ +    │     │   jobs_ map   │                │
│  │ captures_ +  │     │ <id -> Job>   │                │
│  │ cmd queue    │     │               │                │
│  └──────────────┘     └───────────────┘                │
│          │                     │                         │
│          └─────────────────────┘                         │
│                    │                                     │
│                    ▼                                     │
│            Protected by mutexes (lock order):           │
│            1. jobs_mutex_                               │
│            2. output_mutex_                             │
│            3. state_mutex_                              │
└─────────────────────────────────────────────────────────┘
```

### Data Structures

#### Job Structure

```cpp
struct Job {
    uint64_t id;                          // Unique job identifier
    std::string command;                   // Original command string
    JobState state;                        // Current state (enum)
    std::chrono::steady_clock::time_point start_time;
    std::chrono::steady_clock::time_point end_time;
    uint64_t marker_id;                    // Identifies the job's capture terminal
    std::string accumulated_output;        // Rendered output, set once finished
    std::optional<int> exit_code;          // Reported through OSC 133;D
    bool output_ready;                     // Flag for output availability
    std::chrono::milliseconds timeout;     // Max execution time
};
```

While the job runs, its output lives in a `Capture` entry of `captures_`
(keyed by `marker_id`), which owns the job's capture terminal.

#### Job Tracking Map

```
jobs_ : std::unordered_map<uint64_t, Job>

Example state:
{
  1: Job{id=1, state=COMPLETED, command="sleep 5", ...},
  2: Job{id=2, state=RUNNING, command="npm run build", ...},
  3: Job{id=3, state=TIMEOUT, command="long_task.sh", ...}
}
```

### Marker-Based Output Parsing

Commands are wrapped with invisible OSC escape sequences that the session
terminal reports to Shelld:

```bash
# What the client sends:
EXEC_ASYNC mysession npm run build

# What actually gets executed in bash:
__shelld_id=42; printf '\033]6973;S;%s\007\033]133;C\007' 42; {
npm run build
}

# Back at the prompt, __shelld_end (read-only PROMPT_COMMAND) emits:
#   OSC 133;D;<exit code>        → exit code
#   OSC 7;file://host/<cwd>      → working directory (percent-encoded)
#   OSC 6973;E;42                → end marker

# Result stored in Job:
accumulated_output = "> building project...\n> build complete"
exit_code          = 0
```

The markers print nothing, bash runs with `--noediting` (no command echo), and
the `{ ... }` group stops a command that reads stdin from swallowing part of
the wrapper. Because the end marker comes from `PROMPT_COMMAND`, it is emitted
even when SIGINT makes bash abandon the command line.

The session sends **one command at a time**: EXEC, EXEC_ASYNC and SETENV
commands wait in a per-session queue, and the next one is written only when the
end marker of the previous one has arrived. Details: [TerminalEmulation.md § Command Wrapping Protocol](TerminalEmulation.md#command-wrapping-protocol).

### Synchronization & Thread Safety

All job operations are protected by `jobs_mutex_`:

```cpp
// Example: get_job_state()
std::lock_guard<std::mutex> lock(jobs_mutex_);  // Acquire lock
auto it = jobs_.find(job_id);
if (it != jobs_.end()) {
    return it->second.state;  // Safe read
}
// Lock automatically released when guard goes out of scope
```

**Critical sections**:
- Job creation: `start_job()` writes to `jobs_` map
- Job monitoring: `check_job_completion()` collects the finished capture and updates job
- Job queries: All `get_*()` methods read from `jobs_` map

### Auto-Cleanup Mechanism

To prevent memory leaks, the scheduler thread automatically removes old jobs:

```cpp
// Runs every 500ms
auto now = std::chrono::steady_clock::now();
for (auto it = jobs_.begin(); it != jobs_.end(); ) {
    if (it->second.state != JobState::RUNNING &&
        duration_since(it->second.end_time) >= 1 hour) {
        jobs_.erase(it);  // Remove finished job older than 1 hour
    }
}
```

**Manual cleanup**: Use `JOB_CLEANUP <session> <id>` to remove jobs immediately.

---

## Command Reference

### EXEC_ASYNC

**Purpose**: Start an asynchronous job that runs in the background.

**Syntax**:
```
EXEC_ASYNC <session_name> <command>
```

**Parameters**:
- `session_name`: Name of the PTY session (must exist)
- `command`: Shell command to execute (can be complex with pipes, redirects, etc.).
  It is passed to bash exactly as written, so do **not** wrap it in quotes:
  `EXEC_ASYNC s 'sleep 3 && echo Done'` makes bash look for a program named
  `sleep 3 && echo Done` and the job ends `FAILED` with `exit_code=127`.

**Returns**:
```
OK: Job <id>
```
or
```
ERROR: <error_message>
```

**Behavior**:
- Command is immediately sent to the PTY
- Jobs of one session share a single bash and run one after another; use one
  session per job to run them in parallel
- Job ID is generated atomically (thread-safe counter)
- Default timeout: 10 minutes (600,000 ms)
- Client can disconnect immediately after receiving job ID

**Example**:
```bash
$ echo "EXEC_ASYNC build npm run build" | nc -U /tmp/shelld.sock
OK: Job 1
```

---

### JOB_STATUS

**Purpose**: Query the current state of a job.

**Syntax**:
```
JOB_STATUS <session_name> <job_id>
```

**Parameters**:
- `session_name`: Session containing the job
- `job_id`: Job identifier returned by EXEC_ASYNC

**Returns**:
```
<STATE> elapsed_ms=<milliseconds> [exit_code=<n>]
```
Where `<STATE>` is one of: `QUEUED`, `RUNNING`, `COMPLETED`, `TIMEOUT`, `CANCELLED`, `FAILED`.
`exit_code` is present once the shell has reported it (finished jobs, not
cancelled or timed-out ones). A non-zero exit code gives `FAILED`.

or
```
ERROR: Job not found
ERROR: Session not found
```

**Elapsed time**:
- For QUEUED and RUNNING jobs: time since `EXEC_ASYNC`
- For finished jobs: time from `EXEC_ASYNC` to the end, time in the queue included

**Example**:
```bash
$ echo "JOB_STATUS build 1" | nc -U /tmp/shelld.sock
RUNNING elapsed_ms=5234

# Later...
$ echo "JOB_STATUS build 1" | nc -U /tmp/shelld.sock
COMPLETED elapsed_ms=42156 exit_code=0

# A failing command
$ echo "JOB_STATUS build 2" | nc -U /tmp/shelld.sock
FAILED elapsed_ms=233 exit_code=2
```

---

### JOB_OUTPUT

**Purpose**: Retrieve the output of a job.

**Syntax**:
```
JOB_OUTPUT <session_name> <job_id> [partial]
```

**Parameters**:
- `session_name`: Session containing the job
- `job_id`: Job identifier
- `partial` (optional): If specified, returns accumulated output even if the job is still QUEUED (empty) or RUNNING

**Returns**:
- A header line `OK state=<STATE> exit_code=<N|?> bytes=<B>`, then exactly `B`
  bytes of output (may be empty). `exit_code=?` while the job runs, or if the
  shell did not report it. Output that starts with `ERROR:` stays after the
  header, so it is never confused with a daemon error.
- For QUEUED and RUNNING jobs without `partial` flag: `ERROR: Job not found or not ready`
- A daemon started with `--legacy-replies` returns the bare output (pre-3.0
  format, deprecated, to be removed in 4.0.0)

**Behavior**:
- Without `partial`: Only returns output for finished jobs (COMPLETED, TIMEOUT, CANCELLED)
- With `partial`: Returns current accumulated output for any job state
- Output is cleaned (command echo removed, trailing newlines trimmed)

**Example**:
```bash
# Get partial output while running
$ echo "JOB_OUTPUT build 1 partial" | nc -U /tmp/shelld.sock
> OK state=RUNNING exit_code=? bytes=44
> webpack building...
> compiling src/main.ts

# Get final output after completion
$ echo "JOB_OUTPUT build 1" | nc -U /tmp/shelld.sock
> OK state=COMPLETED exit_code=0 bytes=68
> webpack building...
> compiling src/main.ts
> build successful in 42s
```

---

### JOB_LIST

**Purpose**: List all tracked jobs in a session.

**Syntax**:
```
JOB_LIST <session_name>
```

**Parameters**:
- `session_name`: Session to query

**Returns**:
```
Jobs:
  - Job <id> (<STATE>): <command>
  - Job <id> (<STATE>): <command>
  ...
```

**Example**:
```bash
$ echo "JOB_LIST build" | nc -U /tmp/shelld.sock
Jobs:
  - Job 1 (COMPLETED): npm run build
  - Job 2 (RUNNING): npm test
  - Job 3 (TIMEOUT): stress-test.sh
```

---

### JOB_CANCEL

**Purpose**: Cancel a job, whether it is still queued or already running.

**Syntax**:
```
JOB_CANCEL <session_name> <job_id>
```

**Parameters**:
- `session_name`: Session containing the job
- `job_id`: Job to cancel

**Returns**:
```
OK: Job cancelled
```
or
```
ERROR: Job not found or already finished
ERROR: Session not found
```

**Behavior**:
- A job still waiting in the session queue is removed: it never runs
- The running job gets SIGINT on the terminal's foreground process group
  (equivalent to Ctrl+C), then SIGTERM after 3 s and SIGKILL after 6 s if it
  is still running
- Only the cancelled job is affected; other jobs keep their place in the queue
- Job state changes to CANCELLED immediately, with the output displayed so far

**Example**:
```bash
$ echo "JOB_CANCEL build 2" | nc -U /tmp/shelld.sock
OK: Job cancelled

$ echo "JOB_STATUS build 2" | nc -U /tmp/shelld.sock
CANCELLED elapsed_ms=8432
```

---

### JOB_CLEANUP

**Purpose**: Remove a finished job from the tracking map.

**Syntax**:
```
JOB_CLEANUP <session_name> <job_id>
```

**Parameters**:
- `session_name`: Session containing the job
- `job_id`: Job to remove

**Returns**:
```
OK: Job removed
```
or
```
ERROR: Job not found
ERROR: Session not found
```

**Behavior**:
- Immediately removes job from `jobs_` map
- Frees memory used by accumulated output
- Can be called on jobs in any state
- Idempotent (returns error if already removed)

**Example**:
```bash
$ echo "JOB_CLEANUP build 1" | nc -U /tmp/shelld.sock
OK: Job removed

$ echo "JOB_STATUS build 1" | nc -U /tmp/shelld.sock
ERROR: Job not found
```

---

## Practical Examples

### Example 1: Basic Long-Running Task

**Scenario**: Run a database migration that takes 5 minutes.

```bash
# Terminal 1: Start the job
$ echo "EXEC_ASYNC db_session ./migrate-prod.sh" | nc -U /tmp/shelld.sock
OK: Job 1

# Terminal 2: Monitor progress (poll every 10 seconds)
$ watch -n 10 'echo "JOB_STATUS db_session 1" | nc -U /tmp/shelld.sock'
RUNNING elapsed_ms=10234
RUNNING elapsed_ms=20456
RUNNING elapsed_ms=30782
...
COMPLETED elapsed_ms=298456 exit_code=0

# Retrieve final output
$ echo "JOB_OUTPUT db_session 1" | nc -U /tmp/shelld.sock
OK state=COMPLETED exit_code=0 bytes=<B>
Running migration 001_create_users...
Running migration 002_add_indexes...
...
Migration completed successfully.
```

---

### Example 2: Pseudo-Streaming Build Output

**Scenario**: Stream build output from a webpack compilation.

```bash
#!/bin/bash
# stream_build.sh - Pseudo-streaming client script

SESSION="build_session"
COMMAND="npm run build"
POLL_INTERVAL=2  # Poll every 2 seconds

# Start async job
response=$(echo "EXEC_ASYNC $SESSION $COMMAND" | nc -U /tmp/shelld.sock)
job_id=$(echo "$response" | grep -oP 'Job \K\d+')

if [ -z "$job_id" ]; then
    echo "Failed to start job: $response"
    exit 1
fi

echo "Job $job_id started. Streaming output..."
echo "=========================================="

last_output=""
while true; do
    # Get partial output, without the header line (an ERROR: reply is kept)
    current_output=$(echo "JOB_OUTPUT $SESSION $job_id partial" | nc -U /tmp/shelld.sock 2>/dev/null | sed '1{/^OK state=/d}')

    # Print only new lines
    if [ "$current_output" != "$last_output" ]; then
        # Calculate diff (simple approach: just print everything)
        echo "$current_output"
        last_output="$current_output"
    fi

    # Check if job finished
    status=$(echo "JOB_STATUS $SESSION $job_id" | nc -U /tmp/shelld.sock)
    if [[ ! $status =~ ^(QUEUED|RUNNING) ]]; then
        echo "=========================================="
        echo "Job finished: $status"
        break
    fi

    sleep $POLL_INTERVAL
done

# Final output
echo "Final output:"
echo "JOB_OUTPUT $SESSION $job_id" | nc -U /tmp/shelld.sock | sed '1{/^OK state=/d}'

# Cleanup
echo "JOB_CLEANUP $SESSION $job_id" | nc -U /tmp/shelld.sock
```

**Usage**:
```bash
$ chmod +x stream_build.sh
$ ./stream_build.sh
Job 1 started. Streaming output...
==========================================
> webpack building...
> compiling src/main.ts
> compiling src/utils.ts
...
==========================================
Job finished: COMPLETED elapsed_ms=42156 exit_code=0
```

---

### Example 3: Parallel Jobs with Status Dashboard

**Scenario**: Run multiple test suites in parallel and monitor them.

```bash
#!/bin/bash
# parallel_tests.sh

# One session per job: jobs of the same session run one after another
for s in unit integration e2e; do echo "CREATE test_$s" | nc -U /tmp/shelld.sock; done

# Start multiple jobs
job1=$(echo "EXEC_ASYNC test_unit npm run test:unit" | nc -U /tmp/shelld.sock | grep -oP 'Job \K\d+')
job2=$(echo "EXEC_ASYNC test_integration npm run test:integration" | nc -U /tmp/shelld.sock | grep -oP 'Job \K\d+')
job3=$(echo "EXEC_ASYNC test_e2e npm run test:e2e" | nc -U /tmp/shelld.sock | grep -oP 'Job \K\d+')

echo "Started jobs: $job1 (unit), $job2 (integration), $job3 (e2e)"

# Monitor all jobs
while true; do
    clear
    echo "=== Test Dashboard ==="
    echo ""

    status1=$(echo "JOB_STATUS test_unit $job1" | nc -U /tmp/shelld.sock)
    status2=$(echo "JOB_STATUS test_integration $job2" | nc -U /tmp/shelld.sock)
    status3=$(echo "JOB_STATUS test_e2e $job3" | nc -U /tmp/shelld.sock)

    echo "Unit tests:        $status1"
    echo "Integration tests: $status2"
    echo "E2E tests:         $status3"

    # Check if all finished
    if [[ ! "$status1 $status2 $status3" =~ QUEUED|RUNNING ]]; then
        echo ""
        echo "All tests completed!"
        break
    fi

    sleep 3
done

# Show summary
echo ""
echo "=== Results ==="
echo "JOB_OUTPUT test_unit $job1" | nc -U /tmp/shelld.sock | tail -5
echo "---"
echo "JOB_OUTPUT test_integration $job2" | nc -U /tmp/shelld.sock | tail -5
echo "---"
echo "JOB_OUTPUT test_e2e $job3" | nc -U /tmp/shelld.sock | tail -5
```

---

### Example 4: Job Cancellation

**Scenario**: Start a long task, then cancel it after 10 seconds.

```bash
# Start a 60-second sleep
$ echo "EXEC_ASYNC mysession sleep 60" | nc -U /tmp/shelld.sock
OK: Job 1

# Wait 10 seconds
$ sleep 10

# Cancel the job
$ echo "JOB_CANCEL mysession 1" | nc -U /tmp/shelld.sock
OK: Job cancelled

# Verify state
$ echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
CANCELLED elapsed_ms=10234
```

---

### Example 5: Timeout Handling

**Scenario**: Job exceeds the default 10-minute timeout.

```bash
# Start a very long task (2 hours)
$ echo "EXEC_ASYNC mysession sleep 7200" | nc -U /tmp/shelld.sock
OK: Job 1

# Check status after 11 minutes
$ echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
TIMEOUT elapsed_ms=600500

# The command was interrupted at the timeout (SIGINT, then SIGTERM/SIGKILL);
# the next queued command then runs. Output is whatever was captured before.
$ echo "JOB_OUTPUT mysession 1" | nc -U /tmp/shelld.sock
(empty or partial output)
```

**Note**: Currently, timeout is hardcoded to 10 minutes. To customize, modify the `start_job()` timeout parameter in the code.

---

### Example 6: Complex Pipeline with Error Handling

**Scenario**: Run a multi-stage deployment with failure detection.

```bash
#!/bin/bash
# deploy.sh - Safe deployment with rollback

SESSION="deploy"
TIMEOUT=600  # 10 minutes per stage

deploy_stage() {
    local stage_name=$1
    local command=$2

    echo "Starting stage: $stage_name"
    job_id=$(echo "EXEC_ASYNC $SESSION $command" | nc -U /tmp/shelld.sock | grep -oP 'Job \K\d+')

    # Wait for completion
    while true; do
        status=$(echo "JOB_STATUS $SESSION $job_id" | nc -U /tmp/shelld.sock)

        if [[ $status =~ COMPLETED ]]; then
            echo "✓ $stage_name completed"
            echo "JOB_CLEANUP $SESSION $job_id" | nc -U /tmp/shelld.sock > /dev/null
            return 0
        elif [[ $status =~ TIMEOUT|CANCELLED|FAILED ]]; then
            echo "✗ $stage_name failed: $status"
            echo "JOB_OUTPUT $SESSION $job_id" | nc -U /tmp/shelld.sock
            return 1
        fi

        sleep 2
    done
}

# Run stages sequentially
deploy_stage "Build" "npm run build" || exit 1
deploy_stage "Test" "npm test" || exit 1
deploy_stage "Deploy" "./deploy-prod.sh" || exit 1

echo "Deployment completed successfully!"
```

---

## Best Practices

### 1. Poll Interval Selection

Choose poll intervals based on job characteristics:

| Job Type | Duration | Recommended Poll Interval | Rationale |
|----------|----------|--------------------------|-----------|
| Quick scripts | <1 min | 1-2 seconds | Fast feedback |
| Builds | 1-10 min | 2-5 seconds | Balance between responsiveness and load |
| Long migrations | >10 min | 10-30 seconds | Reduce server load |
| Background jobs | >1 hour | 1-5 minutes | Minimal overhead |

### 2. Memory Management

While a job runs, its output lives in a capture terminal whose scrollback is
capped at ~16 MiB (page-granular): beyond that, the oldest lines are dropped.
Once finished, the rendered text is kept in RAM until cleanup. For large outputs:

```bash
# Bad: Stores 1GB of output in memory
EXEC_ASYNC mysession cat huge_file.bin

# Good: Redirect to file, only status in memory
EXEC_ASYNC mysession process_data.sh > /tmp/output.log 2>&1
# Then retrieve file separately via synchronous EXEC
```

### 3. Job Cleanup

Always cleanup finished jobs to prevent memory leaks:

```bash
# After retrieving output
echo "JOB_OUTPUT mysession 1" | nc -U /tmp/shelld.sock > result.txt
echo "JOB_CLEANUP mysession 1" | nc -U /tmp/shelld.sock

# Or rely on auto-cleanup (1 hour)
```

### 4. Error Detection

Rely on the exit code first, then inspect the output if needed:

```bash
status=$(echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock)

if [[ $status =~ FAILED ]]; then
    code=$(echo "$status" | grep -oP 'exit_code=\K-?[0-9]+')
    echo "Job failed with exit code $code"
    echo "JOB_OUTPUT mysession 1" | nc -U /tmp/shelld.sock
elif [[ $status =~ COMPLETED ]]; then
    output=$(echo "JOB_OUTPUT mysession 1" | nc -U /tmp/shelld.sock)

    # Some tools exit 0 but still print errors
    if echo "$output" | grep -qi error; then
        echo "Job completed but printed errors!"
    fi
fi
```

Note that the exit code is the one of the last command in the job, as with any
shell. Use `set -o pipefail` or `&&` chains when every step matters.

### 5. Session Isolation

Use separate sessions for independent workloads:

```bash
# Good: Isolated sessions
echo "CREATE build_session" | nc -U /tmp/shelld.sock
echo "CREATE test_session" | nc -U /tmp/shelld.sock
echo "EXEC_ASYNC build_session npm run build" | nc -U /tmp/shelld.sock
echo "EXEC_ASYNC test_session npm test" | nc -U /tmp/shelld.sock

# Less parallel: Shared session (npm test waits in the queue until the build
# has finished)
echo "EXEC_ASYNC shared npm run build" | nc -U /tmp/shelld.sock
echo "EXEC_ASYNC shared npm test" | nc -U /tmp/shelld.sock
```

Jobs of one session share a single bash, so they run one after another.
[examples/parallel_jobs.sh](../examples/parallel_jobs.sh) creates one session
per job to run them in parallel.

### 6. Idempotency

Design commands to be safely re-runnable:

```bash
# Non-idempotent (fails if already exists)
EXEC_ASYNC mysession mkdir /tmp/mydir

# Idempotent (safe to run multiple times)
EXEC_ASYNC mysession mkdir -p /tmp/mydir
```

---

## Troubleshooting

### Problem: Job stuck in QUEUED or RUNNING forever

**Symptoms**:
```bash
$ echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
RUNNING elapsed_ms=999999999
```

**Causes**:
1. Command is waiting for input (interactive prompt)
2. A full-screen program is still open (`less`, `vim`, `top`)
3. `QUEUED`: another command of the same session is running (see `INFO`)
4. The command has unbalanced quotes or braces, so bash waits for more input

**Diagnose with SCREEN** to see what the terminal displays right now:
```bash
$ echo "SCREEN mysession" | nc -U /tmp/shelld.sock
# screen=alternate cols=120 rows=40 cursor=1,39
...
:
```
`screen=alternate` means a full-screen program is running. A prompt on the
last line means the command is waiting for input.

**Solutions**:
```bash
# 1. Use non-interactive flags
EXEC_ASYNC mysession apt-get install -y package  # -y = non-interactive

# 2. Avoid pagers
EXEC_ASYNC mysession git --no-pager log          # or PAGER=cat

# 3. Cancel and cleanup
echo "JOB_CANCEL mysession 1" | nc -U /tmp/shelld.sock
echo "JOB_CLEANUP mysession 1" | nc -U /tmp/shelld.sock

# 4. A program ignoring SIGINT (e.g. less) is stopped by SIGTERM/SIGKILL a few
#    seconds after JOB_CANCEL; DESTROY the session as a last resort
echo "DESTROY mysession" | nc -U /tmp/shelld.sock
```

---

### Problem: Empty or partial output

**Symptoms**:
```bash
$ echo "JOB_OUTPUT mysession 1" | nc -U /tmp/shelld.sock
(empty)
```

**Causes**:
1. Output not flushed (buffered in command)
2. The program cleared the screen or used the alternate screen (`clear`,
   `tput reset`, TUIs): the capture shows what the terminal displays at the end
3. Output larger than the capture scrollback (~16 MiB): oldest lines dropped

**Solutions**:
```bash
# 1. Check status first
echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock

# 2. Force flush in command
EXEC_ASYNC mysession python -u script.py  # -u = unbuffered

# 3. Use tee for large outputs
EXEC_ASYNC mysession build.sh 2>&1 | tee /tmp/build.log
```

---

### Problem: Job timeout but should continue

**Symptoms**:
```bash
$ echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
TIMEOUT elapsed_ms=600000
```

**Solution**:

Currently, timeout is hardcoded to 10 minutes. For longer jobs, use a workaround:

```bash
# Run the task detached. With setsid it also survives DESTROY and a daemon
# shutdown, which kill every other process of the session (nohup included)
EXEC_ASYNC mysession setsid long_task.sh > /tmp/long_task.log 2>&1 &

# Monitor via log file
EXEC mysession tail -n 20 /tmp/long_task.log

# Check if still running
EXEC mysession pgrep -f long_task.sh
```

**Future enhancement**: Add timeout parameter to EXEC_ASYNC.

---

### Note: JOB_CANCEL only affects its own job

Earlier versions wrote every command straight to bash, so cancelling a job
that was still waiting its turn interrupted the job running at that moment,
and the cancelled command ran anyway later. Commands now wait in a per-session
queue: a queued job is removed, and only the running job is ever signalled.

---

### Problem: Job list grows indefinitely

**Symptoms**: `JOB_LIST` shows hundreds of old jobs.

**Cause**: Forgot to cleanup finished jobs.

**Solution**:

```bash
# Manual cleanup script
for session in $(echo "LIST" | nc -U /tmp/shelld.sock | grep -oP '^  - \K\S+'); do
    job_ids=$(echo "JOB_LIST $session" | nc -U /tmp/shelld.sock | grep -oP 'Job \K\d+')
    for job_id in $job_ids; do
        status=$(echo "JOB_STATUS $session $job_id" | nc -U /tmp/shelld.sock)
        if [[ ! $status =~ ^(QUEUED|RUNNING) ]]; then
            echo "JOB_CLEANUP $session $job_id" | nc -U /tmp/shelld.sock
        fi
    done
done
```

Auto-cleanup runs every hour by default.

---

## Advanced Topics

### Custom Timeout

Modify PTYSession.cpp to expose timeout parameter:

```cpp
// In Daemon.cpp, parse optional timeout from command
uint64_t timeout_ms = 600000;  // default 10 minutes
iss >> timeout_ms;  // read from command if provided
uint64_t job_id = session->start_job(cmd, std::chrono::milliseconds(timeout_ms));

// Usage:
EXEC_ASYNC mysession 3600000 "very_long_task.sh"  // 1 hour timeout
```

### Job Persistence

To survive daemon restarts, serialize jobs to disk:

```cpp
// In PTYSession destructor
void PTYSession::~PTYSession() {
    save_jobs_to_disk("/var/lib/shelld/" + name_ + "_jobs.json");
    // ... existing cleanup code
}

// In PTYSession constructor
PTYSession::PTYSession(const std::string& name) {
    // ... existing init code
    load_jobs_from_disk("/var/lib/shelld/" + name_ + "_jobs.json");
}
```

### Webhook Notifications

Notify external systems when jobs complete:

```cpp
void PTYSession::check_job_completion(Job& job) {
    // ... existing completion logic
    if (job.state == JobState::COMPLETED) {
        notify_webhook(job.id, job.state, job.accumulated_output);
    }
}
```

---

## Comparison with Alternatives

| Feature | Shelld Async | GNU Screen | tmux | systemd | Kubernetes Jobs |
|---------|--------------|------------|------|---------|-----------------|
| API-driven | ✓ | ✗ | ✗ | ✗ | ✓ |
| Output capture | ✓ | Manual | Manual | journalctl | kubectl logs |
| Status polling | ✓ | screenctl | tmux list | systemctl status | kubectl get |
| Cancellation | SIGINT | kill | kill | systemctl stop | kubectl delete |
| Timeout | ✓ | ✗ | ✗ | ✓ | ✓ |
| Persistence | RAM only | Disk | Disk | Disk | Cluster state |
| Complexity | Low | Medium | Medium | High | Very High |

**Use Shelld async when**:
- Building CLI tools that need programmatic job control
- Automation scripts requiring status polling
- Lightweight job orchestration without Kubernetes overhead

**Use alternatives when**:
- Need interactive terminal multiplexing (screen/tmux)
- Require complex dependency graphs (Kubernetes)
- Need system-level service management (systemd)

---

## Appendix: Complete API Quick Reference

```
┌──────────────────────────────────────────────────────────────────┐
│                    ASYNC COMMANDS CHEAT SHEET                     │
└──────────────────────────────────────────────────────────────────┘

CREATE <name>                   Create session first
EXEC_ASYNC <sess> <cmd>         → OK: Job <id>
JOB_STATUS <sess> <id>          → <STATE> elapsed_ms=<n> [exit_code=<n>]
JOB_OUTPUT <sess> <id> [partial]→ OK state=<S> exit_code=<n|?> bytes=<b>
                                  + <b> bytes of output
JOB_LIST <sess>                 → Jobs: ...
JOB_CANCEL <sess> <id>          → OK: Job cancelled
JOB_CLEANUP <sess> <id>         → OK: Job removed
SCREEN <sess>                   → # screen=... header + visible rows

States: QUEUED | RUNNING | COMPLETED | FAILED (exit code ≠ 0) | TIMEOUT | CANCELLED

Timeouts:
  - Default: 10 minutes (600,000 ms)
  - Auto-cleanup: 1 hour after completion

Pseudo-streaming pattern:
  1. EXEC_ASYNC → get job ID
  2. Loop: JOB_OUTPUT <id> partial
  3. Check: JOB_STATUS <id>
  4. When done: JOB_OUTPUT <id> (final)
  5. Cleanup: JOB_CLEANUP <id>
```

---

## Conclusion

Shelld's async command system provides a simple yet powerful API for running long-duration shell commands without blocking. While it uses pseudo-streaming instead of true real-time streaming, the polling-based approach is sufficient for most CI/CD, build automation, and administrative tasks.

Key takeaways:
- **Non-blocking**: Client disconnects immediately after job submission
- **Queryable**: Poll status and output at any interval
- **Thread-safe**: Multiple jobs per session, multiple concurrent sessions
- **Auto-cleanup**: Prevents memory leaks with 1-hour auto-removal
- **Simple protocol**: Unix socket + plain text commands

For questions or contributions, see the main project documentation.
