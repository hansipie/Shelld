#!/bin/bash
# parallel_jobs.sh - Run and monitor multiple async jobs in parallel
#
# Usage: ./parallel_jobs.sh <session_prefix> <command1> <command2> [command3...]
#
# Example:
#   ./parallel_jobs.sh test "npm run test:unit" "npm run test:integration" "npm run test:e2e"
#
# Jobs of a single Shelld session share one bash and run one after another,
# so this script creates one session per command (<session_prefix>_job1,
# <session_prefix>_job2, ...) to run them truly in parallel. Each session
# starts in the directory the script is run from. All these sessions are
# destroyed when the script exits, including on Ctrl+C.
#
# Exit code: 0 if every job completed, 1 if any job failed, timed out, was
# cancelled or could not be started.

set -euo pipefail

# Configuration
SOCKET="${SHELLD_SOCKET:-/tmp/shelld.sock}"
PREFIX="${1:-}"

if [ -z "$PREFIX" ] || [ $# -lt 2 ]; then
    echo "Usage: $0 <session_prefix> <command1> <command2> ..."
    exit 1
fi
shift

# Colors
GREEN='\033[0;32m'
RED='\033[0;31m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
CYAN='\033[0;36m'
NC='\033[0m'

# Defines send_cmd (picks nc, shc, socat or Python/uv)
# shellcheck source=shelld_client.sh
source "$(dirname "${BASH_SOURCE[0]}")/shelld_client.sh"

# Check socket
if [ ! -S "$SOCKET" ]; then
    echo -e "${RED}Error: Socket $SOCKET not found${NC}"
    exit 1
fi

# Clear the screen only when writing to a terminal
is_tty=false
if [ -t 1 ]; then
    is_tty=true
fi

# Arrays to store job info (same index for all three)
declare -a job_sessions=()
declare -a job_ids=()
declare -a job_commands=()
start_failures=0

# Destroy every session this script created
cleanup() {
    for session in "${job_sessions[@]}"; do
        send_cmd "DESTROY $session" > /dev/null || true
    done
}
trap cleanup EXIT

# Directory the jobs run in, quoted for bash
workdir=$(printf '%q' "$PWD")

# Start all jobs, one session each
echo -e "${BLUE}Starting ${#} parallel jobs (sessions '${PREFIX}_jobN')...${NC}"
echo ""

n=0
for cmd in "$@"; do
    n=$((n + 1))
    session="${PREFIX}_job${n}"

    response=$(send_cmd "CREATE $session" || true)
    if [[ ! $response =~ ^OK ]]; then
        printf "${RED}Failed to create session %s for: %s${NC}\n" "$session" "$cmd"
        echo "$response"
        start_failures=$((start_failures + 1))
        continue
    fi

    # Run the job from the caller's directory (cwd persists in the session)
    send_cmd "EXEC $session cd $workdir" > /dev/null || true

    response=$(send_cmd "EXEC_ASYNC $session $cmd" || true)
    job_id=$(echo "$response" | grep -oP 'Job \K\d+' || true)

    if [ -z "$job_id" ]; then
        printf "${RED}Failed to start: %s${NC}\n" "$cmd"
        echo "$response"
        send_cmd "DESTROY $session" > /dev/null || true
        start_failures=$((start_failures + 1))
        continue
    fi

    job_sessions+=("$session")
    job_ids+=("$job_id")
    job_commands+=("$cmd")

    printf "${GREEN}✓ %s started:${NC} %s\n" "$session" "$cmd"
done

if [ ${#job_ids[@]} -eq 0 ]; then
    echo -e "${RED}No job could be started${NC}"
    exit 1
fi

echo ""
echo -e "${YELLOW}Monitoring ${#job_ids[@]} jobs...${NC}"
echo ""

# Monitor loop
while true; do
    if [ "$is_tty" = true ]; then
        clear
    fi
    echo -e "${CYAN}=== Parallel Jobs Dashboard ===${NC}"
    echo -e "Sessions: ${BLUE}${PREFIX}_job*${NC}"
    echo -e "Socket: ${BLUE}$SOCKET${NC}"
    echo ""

    all_done=true

    for i in "${!job_ids[@]}"; do
        session="${job_sessions[$i]}"
        job_id="${job_ids[$i]}"
        cmd="${job_commands[$i]}"

        # Get status: "<STATE> elapsed_ms=<n> [exit_code=<n>]"
        status=$(send_cmd "JOB_STATUS $session $job_id" || true)
        state=$(echo "$status" | cut -d' ' -f1)
        elapsed=$(echo "$status" | grep -oP 'elapsed_ms=\K\d+' || echo 0)
        elapsed_sec=$((elapsed / 1000))

        # Color based on state
        case "$state" in
            QUEUED | RUNNING)
                color=$YELLOW
                all_done=false
                ;;
            COMPLETED)
                color=$GREEN
                ;;
            CANCELLED)
                color=$CYAN
                ;;
            *)
                # FAILED, TIMEOUT, or an unexpected answer such as ERROR:
                color=$RED
                ;;
        esac

        # Display job info (job IDs restart at 1 in each session, so the
        # session name identifies the job)
        echo -e "${color}${session} [$state - ${elapsed_sec}s]:${NC}"
        printf '  Command: %s\n' "$cmd"

        # Show partial output (last 3 lines)
        output=$(send_cmd "JOB_OUTPUT $session $job_id partial" | strip_header | tail -n 3 || true)
        if [ -n "$output" ]; then
            echo "$output" | sed 's/^/  > /'
        fi
        echo ""
    done

    # Check if all jobs finished
    if [ "$all_done" = true ]; then
        echo -e "${GREEN}All jobs finished!${NC}"
        break
    fi

    sleep 2
done

# Summary
echo ""
echo -e "${CYAN}=== Summary ===${NC}"
echo ""

success_count=0
failed_count=$start_failures

for i in "${!job_ids[@]}"; do
    session="${job_sessions[$i]}"
    job_id="${job_ids[$i]}"
    cmd="${job_commands[$i]}"

    status=$(send_cmd "JOB_STATUS $session $job_id" || true)
    state=$(echo "$status" | cut -d' ' -f1)
    elapsed=$(echo "$status" | grep -oP 'elapsed_ms=\K\d+' || echo 0)
    elapsed_sec=$((elapsed / 1000))
    job_rc=$(echo "$status" | grep -oP 'exit_code=\K-?\d+' || true)

    case "$state" in
        COMPLETED)
            printf "${GREEN}✓${NC} %s (%ss): %s\n" "$session" "$elapsed_sec" "$cmd"
            success_count=$((success_count + 1))
            ;;
        *)
            detail="$state"
            if [ -n "$job_rc" ]; then
                detail="$state, exit code $job_rc"
            fi
            printf "${RED}✗${NC} %s (%s, %ss): %s\n" "$session" "$detail" "$elapsed_sec" "$cmd"
            failed_count=$((failed_count + 1))

            # Show error output
            output=$(send_cmd "JOB_OUTPUT $session $job_id" | strip_header | tail -n 5 || true)
            if [ -n "$output" ]; then
                echo "$output" | sed 's/^/    /'
            fi
            ;;
    esac

    # Cleanup (the session itself is destroyed on exit)
    send_cmd "JOB_CLEANUP $session $job_id" > /dev/null || true
done

echo ""
echo -e "${BLUE}Results: ${GREEN}$success_count succeeded${NC}, ${RED}$failed_count failed${NC}"

# Exit with error if any job failed
if [ "$failed_count" -gt 0 ]; then
    exit 1
fi

exit 0
