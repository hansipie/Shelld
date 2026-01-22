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

# Helper function to send command
send_cmd() {
    echo "$1" | nc -U "$SOCKET" 2>/dev/null
}

# Start async job
echo -e "${BLUE}Starting job...${NC}"
response=$(send_cmd "EXEC_ASYNC $SESSION $COMMAND")

# Extract job ID
job_id=$(echo "$response" | grep -oP 'Job \K\d+')

if [ -z "$job_id" ]; then
    echo -e "${RED}Failed to start job:${NC}"
    echo "$response"
    exit 1
fi

echo -e "${GREEN}✓ Job $job_id started${NC}"
echo -e "${BLUE}Command: $COMMAND${NC}"
echo -e "${YELLOW}Streaming output (polling every ${POLL_INTERVAL}s)...${NC}"
echo "========================================"

# Track last output to detect changes
last_output=""
last_output_hash=""

# Streaming loop
while true; do
    # Get partial output
    current_output=$(send_cmd "JOB_OUTPUT $SESSION $job_id partial")

    # Calculate hash to detect changes
    current_hash=$(echo "$current_output" | md5sum | cut -d' ' -f1)

    # Print only if output changed
    if [ "$current_hash" != "$last_output_hash" ]; then
        # Clear screen and reprint (alternative: just print new lines)
        clear
        echo -e "${YELLOW}Job $job_id - Streaming output (polling every ${POLL_INTERVAL}s)${NC}"
        echo "========================================"
        echo "$current_output"
        echo "========================================"

        last_output="$current_output"
        last_output_hash="$current_hash"
    fi

    # Check job status
    status=$(send_cmd "JOB_STATUS $SESSION $job_id")

    # Extract state and elapsed time
    state=$(echo "$status" | cut -d' ' -f1)
    elapsed=$(echo "$status" | grep -oP 'elapsed_ms=\K\d+')

    # Show status line
    elapsed_sec=$((elapsed / 1000))
    echo -e "${BLUE}Status: $state (${elapsed_sec}s elapsed)${NC}"

    # Check if finished
    if [[ ! $status =~ ^RUNNING ]]; then
        echo ""
        echo -e "${GREEN}Job finished: $status${NC}"
        break
    fi

    sleep "$POLL_INTERVAL"
done

# Get final output
echo ""
echo -e "${BLUE}Retrieving final output...${NC}"
final_output=$(send_cmd "JOB_OUTPUT $SESSION $job_id")

echo "========================================"
echo "$final_output"
echo "========================================"

# Show summary
case "$state" in
    COMPLETED)
        echo -e "${GREEN}✓ Job completed successfully in ${elapsed_sec}s${NC}"
        exit_code=0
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
        echo -e "${RED}✗ Job failed: $state${NC}"
        exit_code=1
        ;;
esac

# Cleanup
echo -e "${BLUE}Cleaning up job $job_id...${NC}"
send_cmd "JOB_CLEANUP $SESSION $job_id" > /dev/null

exit $exit_code
