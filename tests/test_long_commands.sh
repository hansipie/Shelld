#!/bin/bash
# Test long-running async commands

# Load common test utilities
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/test_common.sh"

echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo -e "${BLUE}Testing Long-Running Async Commands${NC}"
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo ""

# Wait for daemon to be ready
if ! wait_for_socket; then
    echo -e "${RED}Daemon not running. Please start shelld first.${NC}"
    exit 1
fi

# Create test session
SESSION_NAME=$(generate_session_name)
echo "Creating test session: $SESSION_NAME"
send_command "CREATE $SESSION_NAME" >/dev/null
echo ""

# Test 1: Start async job and get job ID
echo -e "${BLUE}[Test 1/12]${NC} Starting async job..."
output=$(send_command "EXEC_ASYNC $SESSION_NAME sleep 3 && echo Done")
assert_contains "$output" "Job" "EXEC_ASYNC should return job ID"

# Extract job ID from output (format: "OK: Job 1")
JOB_ID=$(echo "$output" | grep -oP 'Job \K[0-9]+')
echo "  Job ID: $JOB_ID"
echo ""

# Test 2: Check job status (should be RUNNING)
echo -e "${BLUE}[Test 2/12]${NC} Checking job status (should be RUNNING)..."
sleep 0.5
output=$(send_command "JOB_STATUS $SESSION_NAME $JOB_ID")
assert_contains "$output" "RUNNING" "Job should be RUNNING"
echo ""

# Test 3: Get partial output while job is running
echo -e "${BLUE}[Test 3/12]${NC} Getting partial output..."
output=$(send_command "JOB_OUTPUT $SESSION_NAME $JOB_ID partial")
# Partial output might be empty if command hasn't produced output yet
echo "  Partial output retrieved (may be empty)"
echo ""

# Test 4: Wait for job completion and check status
echo -e "${BLUE}[Test 4/12]${NC} Waiting for job completion..."
sleep 3
output=$(send_command "JOB_STATUS $SESSION_NAME $JOB_ID")
assert_contains "$output" "COMPLETED" "Job should be COMPLETED"
echo ""

# Test 5: Get final output
echo -e "${BLUE}[Test 5/12]${NC} Getting final output..."
output=$(send_command "JOB_OUTPUT $SESSION_NAME $JOB_ID")
assert_contains "$output" "Done" "Final output should contain 'Done'"
assert_contains "$output" "OK state=COMPLETED exit_code=0" "JOB_OUTPUT should start with a state and exit code header"
echo ""

# Test 6: List all jobs
echo -e "${BLUE}[Test 6/12]${NC} Listing all jobs..."
output=$(send_command "JOB_LIST $SESSION_NAME")
assert_contains "$output" "$JOB_ID" "JOB_LIST should show the job"
echo ""

# Test 7: Start a long job and cancel it
echo -e "${BLUE}[Test 7/12]${NC} Starting long job for cancellation..."
output=$(send_command "EXEC_ASYNC $SESSION_NAME sleep 30 && echo Never")
JOB_ID_CANCEL=$(echo "$output" | grep -oP 'Job \K[0-9]+')
echo "  Job ID: $JOB_ID_CANCEL"
sleep 1

echo "  Cancelling job..."
output=$(send_command "JOB_CANCEL $SESSION_NAME $JOB_ID_CANCEL")
assert_contains "$output" "OK" "JOB_CANCEL should return OK"

# Check job status after cancellation
sleep 0.5
output=$(send_command "JOB_STATUS $SESSION_NAME $JOB_ID_CANCEL")
assert_contains "$output" "CANCELLED" "Job should be CANCELLED"
echo ""

# Test 8: Cleanup completed job
echo -e "${BLUE}[Test 8/12]${NC} Cleaning up completed job..."
output=$(send_command "JOB_CLEANUP $SESSION_NAME $JOB_ID")
assert_contains "$output" "OK" "JOB_CLEANUP should return OK"

# Verify job is removed from list
output=$(send_command "JOB_LIST $SESSION_NAME")
assert_not_contains "$output" "^$JOB_ID\$" "Job should be removed from list after cleanup"
echo ""

# Test 9: Test job with incremental output
echo -e "${BLUE}[Test 9/12]${NC} Testing job with incremental output..."
output=$(send_command "EXEC_ASYNC $SESSION_NAME for i in 1 2 3; do echo Line \$i; sleep 1; done")
JOB_ID_INCR=$(echo "$output" | grep -oP 'Job \K[0-9]+')
echo "  Job ID: $JOB_ID_INCR"

# Poll partial output
sleep 2
output=$(send_command "JOB_OUTPUT $SESSION_NAME $JOB_ID_INCR partial")
echo "  Partial output after 2s:"
echo "$output" | sed 's/^/    /'

# Wait for completion
sleep 2
output=$(send_command "JOB_OUTPUT $SESSION_NAME $JOB_ID_INCR")
assert_contains "$output" "Line 1" "Output should contain Line 1"
assert_contains "$output" "Line 2" "Output should contain Line 2"
assert_contains "$output" "Line 3" "Output should contain Line 3"
echo ""

# Test 10: Test multiple concurrent jobs
echo -e "${BLUE}[Test 10/12]${NC} Testing multiple concurrent jobs..."
output1=$(send_command "EXEC_ASYNC $SESSION_NAME sleep 1 && echo Job1")
JOB_ID_1=$(echo "$output1" | grep -oP 'Job \K[0-9]+')
output2=$(send_command "EXEC_ASYNC $SESSION_NAME sleep 1 && echo Job2")
JOB_ID_2=$(echo "$output2" | grep -oP 'Job \K[0-9]+')
echo "  Started jobs: $JOB_ID_1 and $JOB_ID_2"

# List should show both jobs
output=$(send_command "JOB_LIST $SESSION_NAME")
assert_contains "$output" "$JOB_ID_1" "JOB_LIST should show first job"
assert_contains "$output" "$JOB_ID_2" "JOB_LIST should show second job"

# Wait for both to complete
sleep 3
output1=$(send_command "JOB_OUTPUT $SESSION_NAME $JOB_ID_1")
output2=$(send_command "JOB_OUTPUT $SESSION_NAME $JOB_ID_2")
assert_contains "$output1" "Job1" "First job output should be correct"
assert_contains "$output2" "Job2" "Second job output should be correct"
echo ""

# Test 11: EXEC timeout gives an explicit error (EXEC blocks for at most 30s)
echo -e "${BLUE}[Test 11/12]${NC} Testing EXEC timeout error message (takes ~30s)..."
TIMEOUT_SESSION=$(generate_session_name)
send_command "CREATE $TIMEOUT_SESSION" >/dev/null
output=$(send_command "EXEC $TIMEOUT_SESSION sleep 35" 40)
assert_contains "$output" "ERROR: Execution failed" "EXEC timeout should return an error"
assert_contains "$output" "timed out" "EXEC timeout error should say it timed out"
assert_contains "$output" "EXEC_ASYNC" "EXEC timeout error should point to EXEC_ASYNC"
cleanup_session "$TIMEOUT_SESSION"
echo ""

# Test 12: a command that never reports its end (unclosed quote) is released,
# then the shell is probed and the session recovers (#8)
echo -e "${BLUE}[Test 12/12]${NC} Testing resync after a lost end marker (takes ~40s)..."
RESYNC_SESSION=$(generate_session_name)
send_command "CREATE $RESYNC_SESSION" >/dev/null
send_command "EXEC $RESYNC_SESSION echo 'unclosed" 40 >/dev/null
sleep 12
output=$(send_command "EXEC $RESYNC_SESSION echo recovered")
assert_contains "$output" "OK exit_code=0" "The session should accept commands after the probe"
assert_contains "$output" "recovered" "The command after the probe should run"
cleanup_session "$RESYNC_SESSION"
echo ""

# Cleanup
cleanup_session "$SESSION_NAME"

# Print summary
print_summary
exit $?
