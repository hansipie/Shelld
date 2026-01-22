#!/bin/bash
# Common test utilities for shelld testing

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

# Default socket path
SOCKET_PATH="${SHELLD_SOCKET:-/tmp/shelld.sock}"

# Test counters
TESTS_PASSED=0
TESTS_FAILED=0
TESTS_TOTAL=0

# Send command to shelld and return response
send_command() {
    local cmd="$1"
    local timeout="${2:-5}"

    if [ ! -S "$SOCKET_PATH" ]; then
        echo "ERROR: Socket $SOCKET_PATH does not exist"
        return 1
    fi

    echo "$cmd" | timeout "$timeout" nc -U "$SOCKET_PATH" 2>/dev/null
}

# Wait for socket to be available
wait_for_socket() {
    local max_wait=10
    local count=0

    while [ ! -S "$SOCKET_PATH" ] && [ $count -lt $max_wait ]; do
        sleep 0.5
        count=$((count + 1))
    done

    if [ ! -S "$SOCKET_PATH" ]; then
        echo -e "${RED}ERROR: Socket $SOCKET_PATH not available after ${max_wait}s${NC}"
        return 1
    fi
    return 0
}

# Test assertion functions
assert_contains() {
    local output="$1"
    local expected="$2"
    local test_name="$3"

    TESTS_TOTAL=$((TESTS_TOTAL + 1))

    if echo "$output" | grep -q "$expected"; then
        echo -e "${GREEN}✓${NC} $test_name"
        TESTS_PASSED=$((TESTS_PASSED + 1))
        return 0
    else
        echo -e "${RED}✗${NC} $test_name"
        echo -e "  ${YELLOW}Expected to contain:${NC} $expected"
        echo -e "  ${YELLOW}Got:${NC} $output"
        TESTS_FAILED=$((TESTS_FAILED + 1))
        return 1
    fi
}

assert_equals() {
    local output="$1"
    local expected="$2"
    local test_name="$3"

    TESTS_TOTAL=$((TESTS_TOTAL + 1))

    if [ "$output" = "$expected" ]; then
        echo -e "${GREEN}✓${NC} $test_name"
        TESTS_PASSED=$((TESTS_PASSED + 1))
        return 0
    else
        echo -e "${RED}✗${NC} $test_name"
        echo -e "  ${YELLOW}Expected:${NC} $expected"
        echo -e "  ${YELLOW}Got:${NC} $output"
        TESTS_FAILED=$((TESTS_FAILED + 1))
        return 1
    fi
}

assert_not_contains() {
    local output="$1"
    local unexpected="$2"
    local test_name="$3"

    TESTS_TOTAL=$((TESTS_TOTAL + 1))

    if ! echo "$output" | grep -q "$unexpected"; then
        echo -e "${GREEN}✓${NC} $test_name"
        TESTS_PASSED=$((TESTS_PASSED + 1))
        return 0
    else
        echo -e "${RED}✗${NC} $test_name"
        echo -e "  ${YELLOW}Should not contain:${NC} $unexpected"
        echo -e "  ${YELLOW}Got:${NC} $output"
        TESTS_FAILED=$((TESTS_FAILED + 1))
        return 1
    fi
}

# Print test summary
print_summary() {
    echo ""
    echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
    echo -e "${BLUE}Test Summary${NC}"
    echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
    echo -e "Total:  $TESTS_TOTAL"
    echo -e "${GREEN}Passed: $TESTS_PASSED${NC}"
    echo -e "${RED}Failed: $TESTS_FAILED${NC}"
    echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"

    if [ $TESTS_FAILED -eq 0 ]; then
        echo -e "${GREEN}All tests passed!${NC}"
        return 0
    else
        echo -e "${RED}Some tests failed!${NC}"
        return 1
    fi
}

# Create a temporary test directory
create_test_dir() {
    local test_dir="/tmp/shelld_test_$$"
    mkdir -p "$test_dir"
    echo "$test_dir"
}

# Cleanup test directory
cleanup_test_dir() {
    local test_dir="$1"
    if [ -d "$test_dir" ]; then
        rm -rf "$test_dir"
    fi
}

# Generate unique session name
generate_session_name() {
    echo "test_session_$$_$RANDOM"
}

# Cleanup session
cleanup_session() {
    local session_name="$1"
    send_command "DESTROY $session_name" >/dev/null 2>&1
}
