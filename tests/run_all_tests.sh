#!/bin/bash
# Run all shelld tests

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Colors
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
CYAN='\033[0;36m'
NC='\033[0m' # No Color

# Socket path
SOCKET_PATH="${SHELLD_SOCKET:-/tmp/shelld.sock}"

# Test results tracking
TOTAL_SUITES=0
PASSED_SUITES=0
FAILED_SUITES=0

echo ""
echo "╔════════════════════════════════════════════╗"
echo "║      Shelld Test Suite Runner              ║"
echo "╚════════════════════════════════════════════╝"
echo ""

# Check if daemon is running
if [ ! -S "$SOCKET_PATH" ]; then
    echo -e "${RED}ERROR: Shelld daemon is not running!${NC}"
    echo -e "${YELLOW}Please start the daemon first:${NC}"
    echo ""
    echo "  cd ../src/build"
    echo "  ./shelld"
    echo ""
    exit 1
fi

echo -e "${GREEN}✓${NC} Shelld daemon detected at $SOCKET_PATH"
echo ""

# Function to run a test suite
run_test_suite() {
    local test_script="$1"
    local test_name=$(basename "$test_script" .sh)

    TOTAL_SUITES=$((TOTAL_SUITES + 1))

    echo "════════════════════════════════════════════"
    echo -e "${CYAN}Running: $test_name${NC}"
    echo "════════════════════════════════════════════"

    if bash "$test_script"; then
        PASSED_SUITES=$((PASSED_SUITES + 1))
        echo -e "${GREEN}✓ $test_name PASSED${NC}"
    else
        FAILED_SUITES=$((FAILED_SUITES + 1))
        echo -e "${RED}✗ $test_name FAILED${NC}"
    fi

    echo ""
}

# Run all test suites in order
run_test_suite "$SCRIPT_DIR/test_api_commands.sh"
run_test_suite "$SCRIPT_DIR/test_simple_commands.sh"
run_test_suite "$SCRIPT_DIR/test_directory_change.sh"
run_test_suite "$SCRIPT_DIR/test_long_commands.sh"
run_test_suite "$SCRIPT_DIR/test_cli.sh"

# Print final summary
echo ""
echo "╔════════════════════════════════════════════╗"
echo "║          Final Test Summary                ║"
echo "╚════════════════════════════════════════════╝"
echo ""
echo "  Total Test Suites:    $TOTAL_SUITES"
echo -e "  ${GREEN}Passed:${NC}               $PASSED_SUITES"
echo -e "  ${RED}Failed:${NC}               $FAILED_SUITES"
echo ""

if [ $FAILED_SUITES -eq 0 ]; then
    echo -e "${GREEN}╔════════════════════════════════════════════╗${NC}"
    echo -e "${GREEN}║     🎉  ALL TESTS PASSED!  🎉             ║${NC}"
    echo -e "${GREEN}╚════════════════════════════════════════════╝${NC}"
    echo ""
    exit 0
else
    echo -e "${RED}╔════════════════════════════════════════════╗${NC}"
    echo -e "${RED}║     ❌  SOME TESTS FAILED  ❌             ║${NC}"
    echo -e "${RED}╚════════════════════════════════════════════╝${NC}"
    echo ""
    exit 1
fi
