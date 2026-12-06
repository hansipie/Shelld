#!/bin/bash
# Test shelld API commands (CREATE, LIST, DESTROY, HELP, etc.)

# Load common test utilities
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/test_common.sh"

echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo -e "${BLUE}Testing Shelld API Commands${NC}"
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo ""

# Wait for daemon to be ready
if ! wait_for_socket; then
    echo -e "${RED}Daemon not running. Please start shelld first.${NC}"
    exit 1
fi

# Generate unique session name for tests
SESSION_NAME=$(generate_session_name)

# Test HELP command
echo -e "${BLUE}[Test 1/13]${NC} Testing HELP command..."
output=$(send_command "HELP")
assert_contains "$output" "CREATE" "HELP should list CREATE command"
assert_contains "$output" "LIST" "HELP should list LIST command"
assert_contains "$output" "EXEC" "HELP should list EXEC command"
assert_contains "$output" "DESTROY" "HELP should list DESTROY command"
echo ""

# Test CREATE command
echo -e "${BLUE}[Test 2/13]${NC} Testing CREATE command..."
output=$(send_command "CREATE $SESSION_NAME")
assert_contains "$output" "OK" "CREATE should return OK"
echo ""

# Test CREATE with invalid name (invalid character)
echo -e "${BLUE}[Test 3/13]${NC} Testing CREATE with invalid session name..."
output=$(send_command "CREATE invalid!name")
assert_contains "$output" "ERROR" "CREATE with invalid name should return ERROR"
echo ""

# Test LIST command
echo -e "${BLUE}[Test 4/13]${NC} Testing LIST command..."
output=$(send_command "LIST")
assert_contains "$output" "$SESSION_NAME" "LIST should show created session"
echo ""

# Test CREATE duplicate session
echo -e "${BLUE}[Test 5/13]${NC} Testing CREATE with duplicate session name..."
output=$(send_command "CREATE $SESSION_NAME")
assert_contains "$output" "ERROR" "CREATE duplicate session should return ERROR"
echo ""

# Test EXEC on non-existent session
echo -e "${BLUE}[Test 6/13]${NC} Testing EXEC on non-existent session..."
output=$(send_command "EXEC nonexistent_session pwd")
assert_contains "$output" "ERROR" "EXEC on non-existent session should return ERROR"
echo ""

# Test job commands without a job id (regression: JOB_CANCEL <session> used an unset id)
echo -e "${BLUE}[Test 7/13]${NC} Testing job commands without a job id..."
for cmd in JOB_STATUS JOB_OUTPUT JOB_CANCEL JOB_CLEANUP; do
    output=$(send_command "$cmd $SESSION_NAME")
    assert_contains "$output" "Usage: $cmd" "$cmd without a job id should return a usage error"
done
output=$(send_command "JOB_CANCEL $SESSION_NAME abc")
assert_contains "$output" "Usage: JOB_CANCEL" "JOB_CANCEL with a non-numeric job id should return a usage error"
echo ""

# Test INTERRUPT (regression #3: SIGINT went to bash's process group and missed
# the running command, which job control puts in its own group)
echo -e "${BLUE}[Test 8/13]${NC} Testing INTERRUPT..."
output=$(send_command "INTERRUPT $SESSION_NAME")
assert_contains "$output" "No command running" "INTERRUPT with nothing running should signal nothing"
send_command "EXEC $SESSION_NAME sleep 600 &" >/dev/null
output=$(send_command "EXEC_ASYNC $SESSION_NAME sleep 30")
job_id=$(echo "$output" | grep -o '[0-9]\+')
sleep 1
output=$(send_command "INTERRUPT $SESSION_NAME")
assert_contains "$output" "Signal sent" "INTERRUPT should signal the running command"
sleep 1
output=$(send_command "JOB_STATUS $SESSION_NAME $job_id")
assert_contains "$output" "exit_code=130" "INTERRUPT should stop the running command"
output=$(send_command "EXEC $SESSION_NAME jobs")
assert_contains "$output" "sleep 600" "INTERRUPT should leave background jobs alone"
send_command "EXEC $SESSION_NAME kill %1" >/dev/null
echo ""

# Test multi-line request (regression #4: lines after the first were dropped)
echo -e "${BLUE}[Test 9/13]${NC} Testing multi-line request..."
output=$(send_command $'EXEC '"$SESSION_NAME"$' echo first\necho second')
assert_contains "$output" "Multi-line requests are not supported" "A multi-line request should be rejected"
assert_not_contains "$output" "first" "A multi-line request should not run its first line"
output=$(send_command $'EXEC '"$SESSION_NAME"$' echo single\n\n')
assert_contains "$output" "single" "Trailing blank lines should be accepted"
echo ""

# Test exec detection (regression #8: commands were written into the stdin of
# the program that replaced bash, after a long wait)
echo -e "${BLUE}[Test 10/13]${NC} Testing a session whose shell was replaced by exec..."
EXEC_SESSION=$(generate_session_name)
send_command "CREATE $EXEC_SESSION" >/dev/null
send_command "EXEC_ASYNC $EXEC_SESSION exec sleep 60" >/dev/null
sleep 1
output=$(send_command "EXEC $EXEC_SESSION echo next")
assert_contains "$output" "out of sync" "EXEC after exec should fail at once with an out of sync error"
output=$(send_command "EXEC_ASYNC $EXEC_SESSION echo next")
assert_contains "$output" "out of sync" "EXEC_ASYNC after exec should be refused"
output=$(send_command "LIST")
assert_contains "$output" "$EXEC_SESSION DESYNC" "LIST should show the session as DESYNC"
cleanup_session "$EXEC_SESSION"
echo ""

# Test a session whose shell exited (#7)
echo -e "${BLUE}[Test 11/13]${NC} Testing a dead session..."
DEAD_SESSION=$(generate_session_name)
send_command "CREATE $DEAD_SESSION" >/dev/null
output=$(send_command "LIST")
assert_contains "$output" "$DEAD_SESSION ALIVE" "LIST should show a new session as ALIVE"
output=$(send_command "CREATE $DEAD_SESSION")
assert_contains "$output" "ERROR: Session already exists" "CREATE on a live session should say it exists"
send_command "EXEC_ASYNC $DEAD_SESSION echo last words; exit 3" >/dev/null
sleep 1
output=$(send_command "LIST")
assert_contains "$output" "$DEAD_SESSION DEAD" "LIST should show the session as DEAD"
output=$(send_command "JOB_OUTPUT $DEAD_SESSION 1")
assert_contains "$output" "last words" "A dead session should keep its job output"
output=$(send_command "SCREEN $DEAD_SESSION")
assert_contains "$output" "last words" "A dead session should keep its screen"
for cmd in "EXEC $DEAD_SESSION echo hi" "EXEC_ASYNC $DEAD_SESSION echo hi" "SETENV $DEAD_SESSION K v"; do
    output=$(send_command "$cmd")
    assert_contains "$output" "^ERROR: .*session is dead" "${cmd%% *} on a dead session should be refused"
done
output=$(send_command "CREATE $DEAD_SESSION")
assert_contains "$output" "ERROR: .*DEAD.*DESTROY it first" "CREATE on a dead session should ask for DESTROY"
send_command "DESTROY $DEAD_SESSION" >/dev/null
output=$(send_command "CREATE $DEAD_SESSION")
assert_contains "$output" "OK" "The name should be free again after DESTROY"
# Everything printed before the exit is kept, even if a background process holds
# the terminal open
send_command "EXEC_ASYNC $DEAD_SESSION sleep 5 & seq 1 5000; exit" >/dev/null
for _ in $(seq 50); do
    send_command "LIST" | grep -q "$DEAD_SESSION DEAD" && break
    sleep 0.1
done
output=$(send_command "JOB_OUTPUT $DEAD_SESSION 1")
assert_contains "$output" "state=FAILED" "The job should be final as soon as the session is DEAD"
assert_contains "$output" "^5000$" "The output printed just before the exit should be complete"
cleanup_session "$DEAD_SESSION"
echo ""

# Test INFO (#9)
echo -e "${BLUE}[Test 12/13]${NC} Testing INFO..."
INFO_SESSION=$(generate_session_name)
INFO_DIR=$(create_test_dir)
send_command "CREATE $INFO_SESSION" >/dev/null
output=$(send_command "INFO $INFO_SESSION")
assert_contains "$output" "^state=ALIVE$" "INFO should show the state"
assert_contains "$output" "^pid=[0-9][0-9]*$" "INFO should show the shell pid"
assert_contains "$output" "^last_exit_code=?$" "No exit code should be known before the first command"
assert_contains "$output" "^running=none$" "Nothing should be running in a new session"
mkdir -p "$INFO_DIR/a b"$'\n'"state=FAKE"
send_command "EXEC $INFO_SESSION cd $INFO_DIR/a*; (exit 7)" >/dev/null
send_command "SETENV $INFO_SESSION K v" >/dev/null
sleep 0.5
output=$(send_command "INFO $INFO_SESSION")
assert_contains "$output" "^cwd=$INFO_DIR/a b.x0astate=FAKE$" "INFO should show the cwd on one line, escaped"
assert_contains "$output" "^last_exit_code=7$" "SETENV should not change the last exit code"
send_command "EXEC_ASYNC $INFO_SESSION sleep 30" >/dev/null
send_command "EXEC_ASYNC $INFO_SESSION echo queued" >/dev/null
sleep 0.5
output=$(send_command "INFO $INFO_SESSION")
assert_contains "$output" "^running=job:1$" "INFO should show the running job"
assert_contains "$output" "^queue_depth=1$" "INFO should show the queue depth"
assert_contains "$output" "^idle_ms=0$" "A busy session should not be idle"
send_command "JOB_CANCEL $INFO_SESSION 1" >/dev/null
for _ in $(seq 100); do
    send_command "JOB_STATUS $INFO_SESSION 2" | grep -q "^COMPLETED" && break
    sleep 0.1
done
output=$(send_command "INFO $INFO_SESSION")
assert_contains "$output" "^jobs_cancelled=1$" "INFO should count cancelled jobs"
assert_contains "$output" "^jobs_completed=1$" "INFO should count completed jobs"
send_command "EXEC $INFO_SESSION mkdir $INFO_DIR/gone && cd $INFO_DIR/gone && rmdir $INFO_DIR/gone" >/dev/null
output=$(send_command "INFO $INFO_SESSION")
assert_contains "$output" "^cwd=$INFO_DIR/gone$" "INFO should show the cwd even if it was removed"
send_command "EXEC $INFO_SESSION exit" >/dev/null
output=$(send_command "INFO $INFO_SESSION")
assert_contains "$output" "^state=DEAD$" "INFO should work on a dead session"
assert_contains "$output" "^pid=none$" "A dead session should have no pid"
output=$(send_command "INFO nonexistent_session")
assert_contains "$output" "ERROR: Session not found" "INFO on an unknown session should return an error"
cleanup_session "$INFO_SESSION"
cleanup_test_dir "$INFO_DIR"
echo ""

# Test DESTROY command
echo -e "${BLUE}[Test 10/13]${NC} Testing DESTROY command..."
output=$(send_command "DESTROY $SESSION_NAME")
assert_contains "$output" "OK" "DESTROY should return OK"

# Verify session is destroyed
output=$(send_command "LIST")
assert_not_contains "$output" "$SESSION_NAME" "LIST should not show destroyed session"
echo ""

# Print summary
print_summary
exit $?
