# Shelld Quick Start Guide

Get up and running with Shelld in 5 minutes! This guide covers the basics of both synchronous and asynchronous command execution.

## Step 1: Build and Start Shelld

```bash
# Build the daemon
cd src
mkdir -p build && cd build
cmake ..
make

# Start the daemon
./shelld
# Output: Daemon listening...
```

The daemon is now running and listening on `/tmp/shelld.sock`.

> **Tip:** the build also produces `shelld-cli`, a friendlier client.
> `./shelld-cli shell mysession` opens an interactive prompt in a session, and
> `./shelld-cli help` lists the short commands (`run`, `stream`, `bg`, `jobs`...).
> The steps below use the raw protocol with `nc` to show what happens underneath.

---

## Step 2: Create Your First Session

In a new terminal:

```bash
# Create a session named "mysession"
echo "CREATE mysession" | nc -U /tmp/shelld.sock
# Output: OK: Session created
```

---

## Step 3: Run Synchronous Commands

**Synchronous** = client waits for command to finish (max 30s)

```bash
# List files
echo "EXEC mysession ls -la" | nc -U /tmp/shelld.sock

# Check current directory
echo "EXEC mysession pwd" | nc -U /tmp/shelld.sock
# Output: OK exit_code=0 bytes=11
#         /home/user

# Create a file
echo "EXEC mysession touch testfile.txt" | nc -U /tmp/shelld.sock

# Verify it was created
echo "EXEC mysession ls -la testfile.txt" | nc -U /tmp/shelld.sock
```

The first line of the reply is a header: the exit code of the command, then the size of the output that follows.

**Note**: The working directory and environment persist between commands!

---

## Step 4: Run Your First Async Job

**Asynchronous** = client gets job ID immediately, command runs in background

```bash
# Start a 5-second job
echo "EXEC_ASYNC mysession sleep 5" | nc -U /tmp/shelld.sock
# Output: OK: Job 1

# Check status immediately
echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
# Output: RUNNING elapsed_ms=123

# Wait a few seconds, check again
sleep 3
echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
# Output: RUNNING elapsed_ms=3456

# Wait until done
sleep 3
echo "JOB_STATUS mysession 1" | nc -U /tmp/shelld.sock
# Output: COMPLETED elapsed_ms=5234 exit_code=0
```

---

## Step 5: Get Job Output

```bash
# Start a job that produces output
echo "EXEC_ASYNC mysession echo Hello from async job" | nc -U /tmp/shelld.sock
# Output: OK: Job 2

# Get the output
sleep 1
echo "JOB_OUTPUT mysession 2" | nc -U /tmp/shelld.sock
# Output: OK state=COMPLETED exit_code=0 bytes=21
#         Hello from async job

# Cleanup when done
echo "JOB_CLEANUP mysession 2" | nc -U /tmp/shelld.sock
# Output: OK: Job removed
```

---

## Step 6: Pseudo-Streaming (Advanced)

For long commands, poll for partial output to simulate streaming:

```bash
# Start a command with incremental output
echo "EXEC_ASYNC mysession bash -c 'for i in 1 2 3 4 5; do echo Line \$i; sleep 1; done'" | nc -U /tmp/shelld.sock
# Output: OK: Job 3

# Poll for partial output (run multiple times). Each reply starts with a header,
# OK state=RUNNING exit_code=? bytes=<B>, followed by the output so far:
echo "JOB_OUTPUT mysession 3 partial" | nc -U /tmp/shelld.sock
# After 1s: Line 1
# After 2s: Line 1
#           Line 2
# After 3s: Line 1
#           Line 2
#           Line 3

# Or use the helper script for automatic polling
./examples/stream_job.sh mysession "bash -c 'for i in 1 2 3 4 5; do echo Line \$i; sleep 1; done'" 1
```

---

## Step 7: List and Manage Jobs

```bash
# List all jobs in a session
echo "JOB_LIST mysession" | nc -U /tmp/shelld.sock
# Output:
# Jobs:
#   - Job 3 (COMPLETED): bash -c 'for i in ...'
#   - Job 2 (COMPLETED): echo Hello from async job
#   - Job 1 (COMPLETED): sleep 5

# Cleanup all finished jobs
for job_id in 1 2 3; do
    echo "JOB_CLEANUP mysession $job_id" | nc -U /tmp/shelld.sock
done
```

---

## Step 8: Cancel a Running Job

```bash
# Start a long job
echo "EXEC_ASYNC mysession sleep 60" | nc -U /tmp/shelld.sock
# Output: OK: Job 4

# Cancel it immediately
echo "JOB_CANCEL mysession 4" | nc -U /tmp/shelld.sock
# Output: OK: Job cancelled

# Verify it was cancelled
echo "JOB_STATUS mysession 4" | nc -U /tmp/shelld.sock
# Output: CANCELLED elapsed_ms=234
```

---

## Step 9: Run Parallel Jobs

```bash
# Jobs of one session run one after another
echo "EXEC_ASYNC mysession sleep 3" | nc -U /tmp/shelld.sock  # Job 5
echo "EXEC_ASYNC mysession sleep 2" | nc -U /tmp/shelld.sock  # Job 6
echo "EXEC_ASYNC mysession sleep 1" | nc -U /tmp/shelld.sock  # Job 7

# Monitor them all
echo "JOB_LIST mysession" | nc -U /tmp/shelld.sock
# Output:
# Jobs:
#   - Job 7 (QUEUED): sleep 1
#   - Job 6 (QUEUED): sleep 2
#   - Job 5 (RUNNING): sleep 3

# To run them in parallel, use one session per job, as this script does
./examples/parallel_jobs.sh mysession "sleep 3" "sleep 2" "sleep 1"
```

---

## Step 10: Clean Up

```bash
# Destroy the session (kills all jobs)
echo "DESTROY mysession" | nc -U /tmp/shelld.sock
# Output: OK: Session destroyed

# Stop the daemon
echo "EXIT" | nc -U /tmp/shelld.sock
# Output: Daemon shutting down...
```

---

## Common Use Cases

### Use Case 1: Long Build Process

```bash
# Create a build session
echo "CREATE build" | nc -U /tmp/shelld.sock

# Start the build (doesn't block your terminal)
echo "EXEC_ASYNC build npm run build" | nc -U /tmp/shelld.sock
# Output: OK: Job 1

# Go do other work...

# Check if it's done
echo "JOB_STATUS build 1" | nc -U /tmp/shelld.sock
# Output: COMPLETED elapsed_ms=42156 exit_code=0

# Get the build output
echo "JOB_OUTPUT build 1" | nc -U /tmp/shelld.sock
```

### Use Case 2: Multiple Test Suites

```bash
echo "CREATE test" | nc -U /tmp/shelld.sock

# Run all test suites in parallel
./examples/parallel_jobs.sh test \
    "npm run test:unit" \
    "npm run test:integration" \
    "npm run test:e2e"

# Script will show live dashboard and fail if any test fails
```

### Use Case 3: Database Migration

```bash
echo "CREATE db" | nc -U /tmp/shelld.sock

# Stream migration output
./examples/stream_job.sh db "./migrate-database.sh" 5

# Output updates every 5 seconds until complete
```

---

## Cheat Sheet

```bash
# Session management
CREATE <name>                          # Create session
LIST                                   # List sessions and their state
INFO <name>                            # State, cwd, running command, job counts
DESTROY <name>                         # Destroy session and kill its processes

# Sync execution (blocks, 30s max)
EXEC <name> <command>                  # Execute and wait

# Async execution (non-blocking)
EXEC_ASYNC <name> <command>            # Start job → Job ID
JOB_STATUS <name> <id>                 # Check status
JOB_OUTPUT <name> <id> [partial]       # Get output
JOB_LIST <name>                        # List jobs
JOB_CANCEL <name> <id>                 # Cancel job
JOB_CLEANUP <name> <id>                # Remove job

# Helper scripts
./examples/stream_job.sh <sess> <cmd> [interval]
./examples/parallel_jobs.sh <sess> <cmd1> <cmd2> ...
```

---

## Next Steps

- 📚 **Deep dive**: Read [docs/ASYNC_COMMANDS.md](docs/ASYNC_COMMANDS.md) for complete documentation
- 🔧 **Examples**: Explore [examples/](examples/) for ready-to-use scripts
- 🏗️ **Architecture**: See [CLAUDE.md](CLAUDE.md) for implementation details
- 🚀 **Integration**: Build your own client using the protocol

---

## Troubleshooting

**"nc: unix connect failed: No such file or directory"**
→ Daemon not running. Start it with `./shelld`

**"ERROR: Session not found"**
→ Create session first: `echo "CREATE mysession" | nc -U /tmp/shelld.sock`

**"Job stuck in QUEUED"**
→ Another command of the same session is running: see `INFO <session>`. Use one session per job to run them in parallel

**"Job stuck in RUNNING"**
→ Command is waiting for input. Use non-interactive flags (e.g., `apt-get install -y`)

**"Empty output"**
→ Check if job finished: `JOB_STATUS <session> <id>`

---

**That's it!** You're now ready to use Shelld for both quick commands and long-running jobs. Happy scripting! 🎉
