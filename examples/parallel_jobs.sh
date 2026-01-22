#!/bin/bash
# parallel_jobs.sh - Run and monitor multiple async jobs in parallel
#
# Usage: ./parallel_jobs.sh <session_name> <command1> <command2> [command3...]
#
# Example:
#   ./parallel_jobs.sh test "npm run test:unit" "npm run test:integration" "npm run test:e2e"

set -euo pipefail

# Configuration
SOCKET="${SHELLD_SOCKET:-/tmp/shelld.sock}"
SESSION="${1:-}"
shift || { echo "Usage: $0 <session_name> <command1> <command2> ..."; exit 1; }

# Colors
GREEN='\033[0;32m'
RED='\033[0;31m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
CYAN='\033[0;36m'
NC='\033[0m'

# Helper function
send_cmd() {
    echo "$1" | nc -U "$SOCKET" 2>/dev/null
}

# Check socket
if [ ! -S "$SOCKET" ]; then
    echo -e "${RED}Error: Socket $SOCKET not found${NC}"
    exit 1
fi

# Arrays to store job info
declare -a job_ids
declare -a job_commands

# Start all jobs
echo -e "${BLUE}Starting parallel jobs in session '$SESSION'...${NC}"
echo ""

for cmd in "$@"; do
    response=$(send_cmd "EXEC_ASYNC $SESSION $cmd")
    job_id=$(echo "$response" | grep -oP 'Job \K\d+')

    if [ -z "$job_id" ]; then
        echo -e "${RED}Failed to start: $cmd${NC}"
        echo "$response"
        continue
    fi

    job_ids+=("$job_id")
    job_commands+=("$cmd")

    echo -e "${GREEN}✓ Job $job_id started:${NC} $cmd"
done

echo ""
echo -e "${YELLOW}Monitoring ${#job_ids[@]} jobs...${NC}"
echo ""

# Monitor loop
while true; do
    clear
    echo -e "${CYAN}=== Parallel Jobs Dashboard ===${NC}"
    echo -e "Session: ${BLUE}$SESSION${NC}"
    echo -e "Socket: ${BLUE}$SOCKET${NC}"
    echo ""

    all_done=true

    for i in "${!job_ids[@]}"; do
        job_id="${job_ids[$i]}"
        cmd="${job_commands[$i]}"

        # Get status
        status=$(send_cmd "JOB_STATUS $SESSION $job_id")
        state=$(echo "$status" | cut -d' ' -f1)
        elapsed=$(echo "$status" | grep -oP 'elapsed_ms=\K\d+')
        elapsed_sec=$((elapsed / 1000))

        # Color based on state
        case "$state" in
            RUNNING)
                color=$YELLOW
                all_done=false
                ;;
            COMPLETED)
                color=$GREEN
                ;;
            TIMEOUT|FAILED)
                color=$RED
                ;;
            CANCELLED)
                color=$CYAN
                ;;
        esac

        # Display job info
        echo -e "${color}Job $job_id [$state - ${elapsed_sec}s]:${NC}"
        echo "  Command: $cmd"

        # Show partial output (last 3 lines)
        output=$(send_cmd "JOB_OUTPUT $SESSION $job_id partial" | tail -n 3)
        if [ -n "$output" ]; then
            echo "$output" | sed 's/^/  > /'
        fi
        echo ""
    done

    # Check if all jobs finished
    if [ "$all_done" = true ]; then
        echo -e "${GREEN}All jobs completed!${NC}"
        break
    fi

    sleep 2
done

# Summary
echo ""
echo -e "${CYAN}=== Summary ===${NC}"
echo ""

success_count=0
failed_count=0

for i in "${!job_ids[@]}"; do
    job_id="${job_ids[$i]}"
    cmd="${job_commands[$i]}"

    status=$(send_cmd "JOB_STATUS $SESSION $job_id")
    state=$(echo "$status" | cut -d' ' -f1)
    elapsed=$(echo "$status" | grep -oP 'elapsed_ms=\K\d+')
    elapsed_sec=$((elapsed / 1000))

    case "$state" in
        COMPLETED)
            echo -e "${GREEN}✓${NC} Job $job_id (${elapsed_sec}s): $cmd"
            ((success_count++))
            ;;
        *)
            echo -e "${RED}✗${NC} Job $job_id ($state, ${elapsed_sec}s): $cmd"
            ((failed_count++))

            # Show error output
            output=$(send_cmd "JOB_OUTPUT $SESSION $job_id" | tail -n 5)
            if [ -n "$output" ]; then
                echo "$output" | sed 's/^/    /'
            fi
            ;;
    esac

    # Cleanup
    send_cmd "JOB_CLEANUP $SESSION $job_id" > /dev/null
done

echo ""
echo -e "${BLUE}Results: ${GREEN}$success_count succeeded${NC}, ${RED}$failed_count failed${NC}"

# Exit with error if any job failed
if [ "$failed_count" -gt 0 ]; then
    exit 1
fi

exit 0
