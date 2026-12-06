#!/bin/bash
# stream_job.sh - Pseudo-streaming client for Shelld async jobs
#
# Usage: ./stream_job.sh <session_name> <command> [poll_interval]
#
# Example:
#   ./stream_job.sh build "npm run build" 2
#
# This script demonstrates the pseudo-streaming pattern:
# 1. Start async job
# 2. Poll for partial output
# 3. Display updates in real-time
# 4. Retrieve final output when done
#
# JOB_OUTPUT partial returns the whole output rendered so far (Shelld 2.0
# renders it with a terminal emulator), so the script compares full snapshots
# and reprints when they change. On a terminal the screen is cleared before
# each reprint; when the output is redirected (CI, log file) it is not.
#
# Exit code: 0 on success, the job's own exit code when it fails (1 if
# unknown), 124 on timeout, 130 when cancelled.

set -euo pipefail

# Configuration
SOCKET="${SHELLD_SOCKET:-/tmp/shelld.sock}"
SESSION="${1:-}"
COMMAND="${2:-}"
POLL_INTERVAL="${3:-2}"  # Default: poll every 2 seconds

# Colors
GREEN='\033[0;32m'
RED='\033[0;31m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

# Usage
if [ -z "$SESSION" ] || [ -z "$COMMAND" ]; then
    echo "Usage: $0 <session_name> <command> [poll_interval]"
    echo ""
    echo "Example:"
    echo "  $0 build 'npm run build' 2"
    echo ""
    echo "Environment variables:"
    echo "  SHELLD_SOCKET - Path to shelld socket (default: /tmp/shelld.sock)"
    exit 1
fi

# Check socket exists
if [ ! -S "$SOCKET" ]; then
    echo -e "${RED}Error: Socket $SOCKET not found. Is shelld running?${NC}"
    exit 1
fi

# Defines send_cmd (picks nc, shc, socat or Python/uv)
# shellcheck source=shelld_client.sh
source "$(dirname "${BASH_SOURCE[0]}")/shelld_client.sh"

# Clear the screen only when writing to a terminal
is_tty=false
if [ -t 1 ]; then
    is_tty=true
fi

# Start async job
echo -e "${BLUE}Starting job...${NC}"
response=$(send_cmd "EXEC_ASYNC $SESSION $COMMAND" || true)

# Extract job ID
job_id=$(echo "$response" | grep -oP 'Job \K\d+' || true)

if [ -z "$job_id" ]; then
    echo -e "${RED}Failed to start job:${NC}"
    echo "$response"
    exit 1
fi

# Remove the job from the daemon if the script is interrupted
finished=false
cleanup() {
    if [ "$finished" = false ]; then
        send_cmd "JOB_CANCEL $SESSION $job_id" > /dev/null || true
        send_cmd "JOB_CLEANUP $SESSION $job_id" > /dev/null || true
    fi
}
trap cleanup EXIT

echo -e "${GREEN}✓ Job $job_id started${NC}"
printf "${BLUE}Command: %s${NC}\n" "$COMMAND"
echo -e "${YELLOW}Streaming output (polling every ${POLL_INTERVAL}s)...${NC}"
echo "========================================"

# Track last output to detect changes
last_output_hash=""

# Streaming loop
while true; do
    # Get partial output (full snapshot of what the job displayed so far)
    current_output=$(send_cmd "JOB_OUTPUT $SESSION $job_id partial" | strip_header || true)

    # Calculate hash to detect changes
    current_hash=$(echo "$current_output" | md5sum | cut -d' ' -f1)

    # Print only if output changed
    if [ "$current_hash" != "$last_output_hash" ]; then
        if [ "$is_tty" = true ]; then
            clear
        fi
        echo -e "${YELLOW}Job $job_id - Streaming output (polling every ${POLL_INTERVAL}s)${NC}"
        echo "========================================"
        echo "$current_output"
        echo "========================================"

        last_output_hash="$current_hash"
    fi

    # Check job status: "<STATE> elapsed_ms=<n> [exit_code=<n>]"
    status=$(send_cmd "JOB_STATUS $SESSION $job_id" || true)

    # Extract state, elapsed time and exit code
    state=$(echo "$status" | cut -d' ' -f1)
    elapsed=$(echo "$status" | grep -oP 'elapsed_ms=\K\d+' || echo 0)
    job_rc=$(echo "$status" | grep -oP 'exit_code=\K-?\d+' || true)

    # Show status line
    elapsed_sec=$((elapsed / 1000))
    echo -e "${BLUE}Status: $state (${elapsed_sec}s elapsed)${NC}"

    # Check if finished
    if [[ ! $status =~ ^(QUEUED|RUNNING) ]]; then
        echo ""
        if [ "$state" = COMPLETED ]; then
            echo -e "${GREEN}Job finished: $status${NC}"
        else
            echo -e "${RED}Job finished: $status${NC}"
        fi
        break
    fi

    sleep "$POLL_INTERVAL"
done

# Get final output
echo ""
echo -e "${BLUE}Retrieving final output...${NC}"
final_output=$(send_cmd "JOB_OUTPUT $SESSION $job_id" | strip_header || true)

echo "========================================"
echo "$final_output"
echo "========================================"

# Show summary
case "$state" in
    COMPLETED)
        echo -e "${GREEN}✓ Job completed successfully in ${elapsed_sec}s${NC}"
        exit_code=0
        ;;
    FAILED)
        echo -e "${RED}✗ Job failed with exit code ${job_rc:-?} after ${elapsed_sec}s${NC}"
        exit_code=${job_rc:-1}
        # Shell exit codes are 0-255; fall back to 1 for anything else
        if [ "$exit_code" -le 0 ] || [ "$exit_code" -gt 255 ]; then
            exit_code=1
        fi
        ;;
    TIMEOUT)
        echo -e "${RED}✗ Job timed out after ${elapsed_sec}s${NC}"
        exit_code=124
        ;;
    CANCELLED)
        echo -e "${YELLOW}! Job was cancelled after ${elapsed_sec}s${NC}"
        exit_code=130
        ;;
    *)
        echo -e "${RED}✗ Unexpected job status: $status${NC}"
        exit_code=1
        ;;
esac

# Cleanup
echo -e "${BLUE}Cleaning up job $job_id...${NC}"
send_cmd "JOB_CLEANUP $SESSION $job_id" > /dev/null || true
finished=true

exit "$exit_code"
