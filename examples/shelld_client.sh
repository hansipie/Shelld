#!/bin/bash
# shelld_client.sh - Shared Unix-socket client for the example scripts
#
# Source it after setting $SOCKET; it defines send_cmd "<request>".
# The first client found is used, in this order:
#   1. nc    (OpenBSD netcat or nmap-ncat)
#   2. shc   (the helper from the main README, if it is a command or an
#             exported function: `export -f shc` in ~/.bashrc)
#   3. socat
#   4. Python through uv (same code as the README's `shc`)
#
# Set SHELLD_CLIENT=nc|shc|socat|python to force one.

_shelld_pick_client() {
    local c
    for c in ${SHELLD_CLIENT:-nc shc socat python}; do
        case "$c" in
            nc) command -v nc >/dev/null 2>&1 ;;
            shc) command -v shc >/dev/null 2>&1 ;;
            socat) command -v socat >/dev/null 2>&1 ;;
            python) command -v uv >/dev/null 2>&1 ;;
            *) false ;;
        esac && { echo "$c"; return 0; }
    done
    return 1
}

SHELLD_CLIENT_USED=$(_shelld_pick_client) || {
    echo "No Unix-socket client found: install nc or socat, or install uv" >&2
    echo "and export the 'shc' function (see the main README)." >&2
    exit 1
}

send_cmd() {
    case "$SHELLD_CLIENT_USED" in
        nc) echo "$1" | nc -U "$SOCKET" 2>/dev/null ;;
        shc) SHELLD_SOCK="$SOCKET" shc "$1" 2>/dev/null ;;
        socat) echo "$1" | socat - "UNIX-CONNECT:$SOCKET" 2>/dev/null ;;
        python)
            uv run python -c 'import socket,sys
s=socket.socket(socket.AF_UNIX); s.connect(sys.argv[1])
s.sendall((sys.argv[2]+"\n").encode()); s.shutdown(socket.SHUT_WR)
print(b"".join(iter(lambda:s.recv(65536),b"")).decode(),end="")' \
                "$SOCKET" "$1" 2>/dev/null
            ;;
    esac
}

# EXEC and JOB_OUTPUT replies start with a header line,
# "OK [state=S] exit_code=<N|?> bytes=<B>"; strip_header drops it and keeps
# the command output (an ERROR: reply is passed through).
strip_header() {
    sed '1{/^OK .*bytes=[0-9]*$/d}'
}
