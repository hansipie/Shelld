#!/bin/bash
# Test the shelld-cli client (exit codes, stream on rewritten lines)

# Load common test utilities
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/test_common.sh"

CLI="${SHELLD_CLI:-$SCRIPT_DIR/../src/build/shelld-cli}"

echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo -e "${BLUE}Testing shelld-cli${NC}"
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo ""

if [ ! -x "$CLI" ]; then
    echo -e "${YELLOW}shelld-cli not found at $CLI (set SHELLD_CLI), skipping${NC}"
    exit 0
fi

# Wait for daemon to be ready
if ! wait_for_socket; then
    echo -e "${RED}Daemon not running. Please start shelld first.${NC}"
    exit 1
fi

cli() {
    "$CLI" -s "$SOCKET_PATH" "$@"
}

SESSION_NAME=$(generate_session_name)
echo "Creating test session: $SESSION_NAME"
cli new "$SESSION_NAME" >/dev/null
echo ""

# run exits with the command's exit code (#5)
echo -e "${BLUE}[Test 1/5]${NC} Testing run exit code..."
output=$(cli run "$SESSION_NAME" 'echo hi; (exit 3)' 2>&1)
rc=$?
assert_equals "$rc" "3" "run should exit with the command's exit code"
assert_equals "$output" "hi" "run should print the command output"
echo ""

# Output starting with ERROR: is output, not an error (#5)
echo -e "${BLUE}[Test 2/5]${NC} Testing output starting with ERROR:..."
output=$(cli run "$SESSION_NAME" "echo 'ERROR: x'" 2>/dev/null)
rc=$?
assert_equals "$rc" "0" "run should succeed when the output starts with ERROR:"
assert_equals "$output" "ERROR: x" "Output starting with ERROR: should go to stdout"
echo ""

# A progress bar rewritten in place shows its final state (#6)
echo -e "${BLUE}[Test 3/5]${NC} Testing stream on a line rewritten in place..."
output=$(cli stream "$SESSION_NAME" 'for i in 1 2 3; do printf "\rprogress $i/3"; sleep 0.7; done; echo; echo end' 2>&1)
assert_contains "$output" "progress 3/3" "stream should print the last state of a rewritten line"
assert_equals "$(echo "$output" | tail -n 1)" "end" "stream should print the lines after it"
echo ""

# A line erased and rewritten shorter does not hide the following lines (#6)
echo -e "${BLUE}[Test 4/5]${NC} Testing stream on a shorter rewritten line..."
output=$(cli stream "$SESSION_NAME" 'echo aaaaaa; sleep 0.8; printf "\033[1A\033[2Kbb\n"; sleep 0.8; echo cc' 2>&1)
rc=$?
assert_equals "$output" $'aaaaaa\nbb\ncc' "stream should print the rewritten line and the next ones"
assert_equals "$rc" "0" "stream should exit with 0 for a completed job"
echo ""

# stream waits for a job that is still queued (#12)
echo -e "${BLUE}[Test 5/5]${NC} Testing stream on a queued job..."
send_command "EXEC_ASYNC $SESSION_NAME sleep 2" >/dev/null
output=$(cli stream "$SESSION_NAME" 'echo after the queue' 2>&1)
rc=$?
assert_equals "$output" "after the queue" "stream should wait for a queued job"
assert_equals "$rc" "0" "stream should exit with 0 once the queued job completed"
echo ""

# Cleanup
cleanup_session "$SESSION_NAME"

# Print summary
print_summary
exit $?
