# Shelld Examples

This directory contains example scripts demonstrating how to use Shelld's async job execution API.

## Prerequisites

1. **Start the Shelld daemon**:
   ```bash
   cd ../src/build
   ./shelld /tmp/shelld.sock
   ```

2. **Create a test session** (needed by `stream_job.sh` and the manual tests;
   `parallel_jobs.sh` creates its own sessions):
   ```bash
   echo "CREATE mysession" | nc -U /tmp/shelld.sock
   ```

3. **A Unix-socket client**: the scripts source `shelld_client.sh`, which uses
   the first one found: `nc -U` (OpenBSD netcat or nmap-ncat), the `shc` helper
   described in the [main README](../README.md#talking-to-the-socket), `socat`,
   or Python through `uv`. A script cannot see a plain shell function, so for
   `shc` add `export -f shc` after its definition in `~/.bashrc`. Force a client
   with `SHELLD_CLIENT=shc` (or `nc`, `socat`, `python`).

> Commands are passed to bash exactly as written after the session name.
> Do not wrap them in quotes inside the request: `EXEC_ASYNC mysession 'sleep 3'`
> makes bash look for a program named `sleep 3` and the job ends `FAILED`
> with `exit_code=127`. Write `EXEC_ASYNC mysession sleep 3` instead.

## Scripts

### 1. stream_job.sh - Pseudo-Streaming Output

Demonstrates the pseudo-streaming pattern with real-time output updates.

**Usage**:
```bash
./stream_job.sh <session_name> <command> [poll_interval]
```

**Example**:
```bash
# Stream output from a build (poll every 2 seconds)
./stream_job.sh mysession "npm run build" 2

# Monitor a long-running task (poll every 5 seconds)
./stream_job.sh mysession "python train_model.py" 5
```

**Features**:
- ✓ Real-time output updates
- ✓ Progress indicator with elapsed time
- ✓ Automatic cleanup when done (the job is also cancelled and removed if the
  script is interrupted)
- ✓ Colored status messages
- ✓ Exit code of the job propagated when it fails
- ✓ Redirect-friendly: the screen is cleared only when writing to a terminal

`JOB_OUTPUT partial` returns the whole output rendered so far by the terminal
emulator, not only the new lines. The script compares full snapshots and
reprints when they change, so `\r` progress bars show their latest state.

---

### 2. parallel_jobs.sh - Parallel Job Monitoring

Run multiple commands in parallel and monitor them with a live dashboard.

**Usage**:
```bash
./parallel_jobs.sh <session_prefix> <command1> <command2> [command3...]
```

Jobs of a single session share one bash and run one after another. To run them
truly in parallel, the script creates one session per command
(`<session_prefix>_job1`, `<session_prefix>_job2`, ...), starts each one in the
directory the script is run from, and destroys them all when it exits
(including on Ctrl+C). Jobs therefore do not share environment variables or a
working directory changed by another job.

**Example**:
```bash
# Run test suites in parallel
./parallel_jobs.sh test \
    "npm run test:unit" \
    "npm run test:integration" \
    "npm run test:e2e"

# Parallel builds
./parallel_jobs.sh build \
    "gcc -o app1 app1.c" \
    "gcc -o app2 app2.c" \
    "gcc -o app3 app3.c"
```

**Features**:
- ✓ Live dashboard showing all job statuses
- ✓ Partial output preview (last 3 lines per job)
- ✓ Summary with success/failure counts and exit codes
- ✓ Automatic cleanup of jobs and sessions
- ✓ Fails if any job fails or cannot be started (useful for CI/CD)

---

## Quick Manual Tests

### Test 1: Basic Async Job

```bash
# Start a simple job
echo "EXEC_ASYNC mysession sleep 3 && echo Done" | nc -U /tmp/shelld.sock
# Output: OK: Job 1

# Check status
echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
# Output: RUNNING elapsed_ms=1234

# Wait for completion...
sleep 4

echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
# Output: COMPLETED elapsed_ms=3081 exit_code=0

# Get output
echo "JOB_OUTPUT mysession 1" | nc -U /tmp/shelld.sock
# Output: Done
```

A command that exits with a non-zero code ends as `FAILED`:

```bash
echo "EXEC_ASYNC mysession ls /nonexistent" | nc -U /tmp/shelld.sock
# Output: OK: Job 2
echo "JOB_STATUS mysession 2" | nc -U /tmp/shelld.sock
# Output: FAILED elapsed_ms=233 exit_code=2
```

### Test 2: Job Cancellation

```bash
# Start a long job
echo "EXEC_ASYNC mysession sleep 60" | nc -U /tmp/shelld.sock
# Output: OK: Job 1

# Cancel it
echo "JOB_CANCEL mysession 1" | nc -U /tmp/shelld.sock
# Output: OK: Job cancelled

# Verify
echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
# Output: CANCELLED elapsed_ms=...

# The session survives the cancellation
echo "EXEC mysession echo still alive" | nc -U /tmp/shelld.sock
# Output: still alive
```

### Test 3: Pseudo-Streaming

```bash
# Start a job with incremental output
echo "EXEC_ASYNC mysession for i in 1 2 3 4 5; do echo Line \$i; sleep 1; done" | nc -U /tmp/shelld.sock
# Output: OK: Job 1

# Poll for partial output (run multiple times)
echo "JOB_OUTPUT mysession 1 partial" | nc -U /tmp/shelld.sock
# After 2s: Line 1
#           Line 2
# After 4s: Line 1
#           Line 2
#           Line 3
#           Line 4
```

Each call returns everything the job has displayed so far, not only the new
lines.

### Test 4: Job Listing

```bash
# Start multiple jobs
echo "EXEC_ASYNC mysession sleep 5" | nc -U /tmp/shelld.sock
echo "EXEC_ASYNC mysession sleep 10" | nc -U /tmp/shelld.sock
echo "EXEC_ASYNC mysession echo Hello" | nc -U /tmp/shelld.sock

# List all jobs
echo "JOB_LIST mysession" | nc -U /tmp/shelld.sock
# Output:
# Jobs:
#   - Job 3 (QUEUED): echo Hello
#   - Job 2 (QUEUED): sleep 10
#   - Job 1 (RUNNING): sleep 5
```

`echo Hello` stays `QUEUED` until both `sleep` commands are done: jobs of one
session share a single bash and run one after another. Use one session per job
(as `parallel_jobs.sh` does) to run them at the same time.

---

## Environment Variables

All scripts support the following environment variable:

- `SHELLD_SOCKET`: Path to the shelld Unix socket (default: `/tmp/shelld.sock`)

**Example**:
```bash
export SHELLD_SOCKET=/custom/path/shelld.sock
./stream_job.sh mysession "ls -la"
```

---

## Exit Codes

Scripts return standard exit codes:

| Code | Meaning |
|------|---------|
| 0 | Success (all jobs completed) |
| 1 | General error (session not found, job could not start, any job failed in `parallel_jobs.sh`) |
| *n* | `stream_job.sh` only: the job failed with exit code *n* (`FAILED ... exit_code=n`) |
| 124 | Timeout (job exceeded time limit) |
| 130 | Cancelled (job was cancelled by user) |

---

## Troubleshooting

### Socket not found

```
Error: Socket /tmp/shelld.sock not found. Is shelld running?
```

**Solution**: Start the daemon first:
```bash
cd ../src/build && ./shelld /tmp/shelld.sock
```

### Session not found

```
Failed to start job:
ERROR: Session not found
```

**Solution**: Create the session (`stream_job.sh` and the manual tests need it):
```bash
echo "CREATE mysession" | nc -U /tmp/shelld.sock
```

### Job stuck in QUEUED or RUNNING

**Causes**:
- The command is waiting for input (interactive prompt)
- `QUEUED`: an earlier command of the same session is still running (jobs of one
  session run one after another); `INFO mysession` shows which one
- A pager or full-screen program is open (`less`, `git log`)

**Diagnose**: `echo "SCREEN mysession" | nc -U /tmp/shelld.sock` shows what the
session terminal displays.

**Solution**: Use non-interactive flags and avoid pagers:
```bash
./stream_job.sh mysession "apt-get install -y package"  # -y flag
./stream_job.sh mysession "git --no-pager log -5"
```

### Job ends FAILED with exit_code=127

**Cause**: The command was wrapped in quotes inside the request, so bash looked
for a program whose name is the whole command.

**Solution**: Send the command without surrounding quotes (see the note under
Prerequisites).

---

## Advanced Usage

### Custom Poll Interval

Adjust based on job duration:

```bash
# Quick jobs: poll frequently (1s)
./stream_job.sh build "make" 1

# Long jobs: poll less often (10s)
./stream_job.sh deploy "terraform apply" 10
```

### Output to File

```bash
# Capture output to file (no screen clearing when redirected)
./stream_job.sh build "npm run build" 2 > build.log 2>&1

# Or redirect in the command itself
./stream_job.sh build "npm run build > /tmp/build.log 2>&1" 2
```

### Integration with CI/CD

```bash
#!/bin/bash
# ci_pipeline.sh

set -e

# Run tests in parallel (creates and destroys ci_job1..ci_job3)
./parallel_jobs.sh ci \
    "npm run test:unit" \
    "npm run test:integration" \
    "npm run lint"

# If tests pass, deploy in a dedicated session
echo "CREATE ci_deploy" | nc -U /tmp/shelld.sock
echo "EXEC ci_deploy cd $(printf '%q' "$PWD")" | nc -U /tmp/shelld.sock
./stream_job.sh ci_deploy "npm run deploy" 5
echo "DESTROY ci_deploy" | nc -U /tmp/shelld.sock

echo "Pipeline completed successfully!"
```

---

## More Examples

For detailed documentation and advanced patterns, see:
- [Async Commands Guide](../docs/ASYNC_COMMANDS.md) - Complete theoretical and practical guide
- [Terminal Emulation](../docs/TerminalEmulation.md) - How output is rendered (libghostty-vt), `SCREEN`, exit codes
- [CLAUDE.md](../CLAUDE.md) - Project architecture and implementation details

---

## Contributing

Feel free to add your own example scripts! Useful patterns to demonstrate:
- Job timeout handling
- Error recovery and retry logic
- Complex pipelines with dependencies
- Integration with monitoring tools
- Webhook notifications on completion
