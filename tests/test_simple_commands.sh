#!/bin/bash
# Test simple commands (pwd, ls, echo, etc.)

# Load common test utilities
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/test_common.sh"

echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo -e "${BLUE}Testing Simple Commands${NC}"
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

# Test pwd command
echo -e "${BLUE}[Test 1/7]${NC} Testing pwd command..."
output=$(send_command "EXEC $SESSION_NAME pwd")
assert_contains "$output" "/" "pwd should return a path"
echo ""

# Test ls command
echo -e "${BLUE}[Test 2/7]${NC} Testing ls command..."
output=$(send_command "EXEC $SESSION_NAME ls /tmp")
assert_contains "$output" "" "ls should execute without error"
echo ""

# Test echo command
echo -e "${BLUE}[Test 3/7]${NC} Testing echo command..."
output=$(send_command "EXEC $SESSION_NAME echo 'Hello Shelld'")
assert_contains "$output" "Hello Shelld" "echo should output the text"
echo ""

# Test command with pipes
echo -e "${BLUE}[Test 4/7]${NC} Testing command with pipe..."
output=$(send_command "EXEC $SESSION_NAME echo 'line1\nline2\nline3' | grep line2")
assert_contains "$output" "line2" "piped command should work"
echo ""

# Test multiple commands with &&
echo -e "${BLUE}[Test 5/7]${NC} Testing multiple commands with &&..."
output=$(send_command "EXEC $SESSION_NAME echo 'first' && echo 'second'")
assert_contains "$output" "first" "first command should execute"
assert_contains "$output" "second" "second command should execute"
echo ""

# Test exit code in the reply header (regression #5: EXEC dropped it)
echo -e "${BLUE}[Test 6/7]${NC} Testing exit code in EXEC reply..."
output=$(send_command "EXEC $SESSION_NAME echo hi")
assert_contains "$(echo "$output" | head -n 1)" "OK exit_code=0 bytes=3" "A successful command should report exit_code=0"
output=$(send_command "EXEC $SESSION_NAME (exit 3)")
assert_contains "$output" "OK exit_code=3 bytes=0" "A failing command should report its exit code"
echo ""

# Test output that looks like an error (regression #5: taken as a daemon error)
echo -e "${BLUE}[Test 7/7]${NC} Testing output starting with ERROR:..."
output=$(send_command "EXEC $SESSION_NAME echo 'ERROR: x'")
assert_contains "$(echo "$output" | head -n 1)" "OK exit_code=0" "Command output should come after an OK header"
assert_contains "$output" "ERROR: x" "Command output should be returned as is"
echo ""

# Cleanup
cleanup_session "$SESSION_NAME"

# Print summary
print_summary
exit $?
