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
echo -e "${BLUE}[Test 1/8]${NC} Testing HELP command..."
output=$(send_command "HELP")
assert_contains "$output" "CREATE" "HELP should list CREATE command"
assert_contains "$output" "LIST" "HELP should list LIST command"
assert_contains "$output" "EXEC" "HELP should list EXEC command"
assert_contains "$output" "DESTROY" "HELP should list DESTROY command"
echo ""

# Test CREATE command
echo -e "${BLUE}[Test 2/8]${NC} Testing CREATE command..."
output=$(send_command "CREATE $SESSION_NAME")
assert_contains "$output" "OK" "CREATE should return OK"
echo ""

# Test CREATE with invalid name (invalid character)
echo -e "${BLUE}[Test 3/8]${NC} Testing CREATE with invalid session name..."
output=$(send_command "CREATE invalid!name")
assert_contains "$output" "ERROR" "CREATE with invalid name should return ERROR"
echo ""

# Test LIST command
echo -e "${BLUE}[Test 4/8]${NC} Testing LIST command..."
output=$(send_command "LIST")
assert_contains "$output" "$SESSION_NAME" "LIST should show created session"
echo ""

# Test CREATE duplicate session
echo -e "${BLUE}[Test 5/8]${NC} Testing CREATE with duplicate session name..."
output=$(send_command "CREATE $SESSION_NAME")
assert_contains "$output" "ERROR" "CREATE duplicate session should return ERROR"
echo ""

# Test EXEC on non-existent session
echo -e "${BLUE}[Test 6/8]${NC} Testing EXEC on non-existent session..."
output=$(send_command "EXEC nonexistent_session pwd")
assert_contains "$output" "ERROR" "EXEC on non-existent session should return ERROR"
echo ""

# Test job commands without a job id (regression: JOB_CANCEL <session> used an unset id)
echo -e "${BLUE}[Test 7/8]${NC} Testing job commands without a job id..."
for cmd in JOB_STATUS JOB_OUTPUT JOB_CANCEL JOB_CLEANUP; do
    output=$(send_command "$cmd $SESSION_NAME")
    assert_contains "$output" "Usage: $cmd" "$cmd without a job id should return a usage error"
done
output=$(send_command "JOB_CANCEL $SESSION_NAME abc")
assert_contains "$output" "Usage: JOB_CANCEL" "JOB_CANCEL with a non-numeric job id should return a usage error"
echo ""

# Test DESTROY command
echo -e "${BLUE}[Test 8/8]${NC} Testing DESTROY command..."
output=$(send_command "DESTROY $SESSION_NAME")
assert_contains "$output" "OK" "DESTROY should return OK"

# Verify session is destroyed
output=$(send_command "LIST")
assert_not_contains "$output" "$SESSION_NAME" "LIST should not show destroyed session"
echo ""

# Print summary
print_summary
exit $?
