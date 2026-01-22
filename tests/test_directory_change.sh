#!/bin/bash
# Test directory change persistence

# Load common test utilities
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/test_common.sh"

echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo -e "${BLUE}Testing Directory Change Persistence${NC}"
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

# Create test directory structure
TEST_DIR=$(create_test_dir)
mkdir -p "$TEST_DIR/subdir1/subdir2"
echo "Test directory: $TEST_DIR"
echo ""

# Test initial pwd
echo -e "${BLUE}[Test 1/6]${NC} Getting initial working directory..."
initial_pwd=$(send_command "EXEC $SESSION_NAME pwd")
assert_contains "$initial_pwd" "/" "Initial pwd should return a path"
echo ""

# Test cd to /tmp
echo -e "${BLUE}[Test 2/6]${NC} Changing to /tmp..."
send_command "EXEC $SESSION_NAME cd /tmp" >/dev/null
output=$(send_command "EXEC $SESSION_NAME pwd")
assert_contains "$output" "/tmp" "pwd should return /tmp after cd /tmp"
echo ""

# Test cd to test directory
echo -e "${BLUE}[Test 3/6]${NC} Changing to test directory..."
send_command "EXEC $SESSION_NAME cd '$TEST_DIR'" >/dev/null
output=$(send_command "EXEC $SESSION_NAME pwd")
assert_contains "$output" "$TEST_DIR" "pwd should return test directory"
echo ""

# Test cd to subdirectory
echo -e "${BLUE}[Test 4/6]${NC} Changing to subdirectory..."
send_command "EXEC $SESSION_NAME cd subdir1/subdir2" >/dev/null
output=$(send_command "EXEC $SESSION_NAME pwd")
assert_contains "$output" "subdir1/subdir2" "pwd should show subdirectory"
echo ""

# Test cd with relative path (..)
echo -e "${BLUE}[Test 5/6]${NC} Testing cd with relative path (..)..."
send_command "EXEC $SESSION_NAME cd .." >/dev/null
output=$(send_command "EXEC $SESSION_NAME pwd")
assert_contains "$output" "subdir1" "pwd should show parent directory"
assert_not_contains "$output" "subdir2" "pwd should not contain subdir2"
echo ""

# Test cd to home directory
echo -e "${BLUE}[Test 6/6]${NC} Changing to home directory..."
send_command "EXEC $SESSION_NAME cd ~" >/dev/null
output=$(send_command "EXEC $SESSION_NAME pwd")
home_dir=$(eval echo "~")
assert_contains "$output" "$home_dir" "pwd should return home directory"
echo ""

# Cleanup
cleanup_test_dir "$TEST_DIR"
cleanup_session "$SESSION_NAME"

# Print summary
print_summary
exit $?
