#!/bin/sh
# Host-only, deterministic tests; no device access. Results stay in workspace.
set -eu
repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
out=$(mktemp -d "$repo/sam/checks/host-XXXXXXXX")
echo "Report: $out"
trap 'rc=$?; if [ "$rc" -ne 0 ]; then echo "FAILED exit=$rc" > "$out/status.txt"; fi' EXIT
for compiler in clang gcc; do
    "$compiler" --version > "$out/$compiler-version.txt"
    for suite in protocol session uart crs transport uart_hw hid_slice retry; do
        case "$suite" in
            retry) set -- "$repo/sam/retry_tests.c";;
            hid_slice) set -- "$repo/sam/hid_slice_tests.c";;
            protocol) set -- "$repo/sam/ssh_protocol.c" "$repo/sam/tests.c";;
            session) set -- "$repo/sam/ssh_protocol.c" "$repo/sam/ssh_session.c" "$repo/sam/session_tests.c";;
            crs) set -- "$repo/sam/acpi_crs.c" "$repo/sam/crs_tests.c";;
            uart) set -- "$repo/sam/dw_uart.c" "$repo/sam/uart_tests.c";;
            transport) set -- "$repo/sam/ssh_protocol.c" "$repo/sam/ssh_session.c" "$repo/sam/dw_uart.c" "$repo/sam/ssh_transport.c" "$repo/sam/transport_tests.c";;
            uart_hw) set -- "$repo/sam/dw_uart.c" "$repo/sam/dw_uart_hw.c" "$repo/sam/uart_hw_tests.c";;
        esac
        "$compiler" -std=c11 -O2 -g -Wall -Wextra -Werror "$@" \
            -o "$out/$compiler-$suite" > "$out/$compiler-$suite-build.txt" 2>&1
        if [ "$suite" = crs ]; then set -- "$repo/sam/fixtures"; else set --; fi
        "$out/$compiler-$suite" "$@" > "$out/$compiler-$suite-tests.txt" 2>&1
        if [ "$compiler" = gcc ]; then
            case "$suite" in
                retry) set -- "$repo/sam/retry_tests.c";;
                hid_slice) set -- "$repo/sam/hid_slice_tests.c";;
                protocol) set -- "$repo/sam/ssh_protocol.c" "$repo/sam/tests.c";;
                session) set -- "$repo/sam/ssh_protocol.c" "$repo/sam/ssh_session.c" "$repo/sam/session_tests.c";;
                uart) set -- "$repo/sam/dw_uart.c" "$repo/sam/uart_tests.c";;
                crs) set -- "$repo/sam/acpi_crs.c" "$repo/sam/crs_tests.c";;
                transport) set -- "$repo/sam/ssh_protocol.c" "$repo/sam/ssh_session.c" "$repo/sam/dw_uart.c" "$repo/sam/ssh_transport.c" "$repo/sam/transport_tests.c";;
                uart_hw) set -- "$repo/sam/dw_uart.c" "$repo/sam/dw_uart_hw.c" "$repo/sam/uart_hw_tests.c";;
            esac
            "$compiler" -std=c11 -O1 -g -Wall -Wextra -Werror \
                -fsanitize=address,undefined -fno-omit-frame-pointer "$@" \
                -o "$out/sanitized-$suite" > "$out/sanitized-$suite-build.txt" 2>&1
            if [ "$suite" = crs ]; then set -- "$repo/sam/fixtures"; else set --; fi
            ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
                "$out/sanitized-$suite" "$@" > "$out/sanitized-$suite-tests.txt" 2>&1
        fi
    done
done
sha256sum "$repo/sam/"*.c "$repo/sam/"*.h "$repo/sam/fixtures/"*.bin "$repo/sam/fixtures/manifest.json" "$out/"*-tests.txt > "$out/manifest.sha256"
echo HOST_PROTOCOL_SESSION_UART_CRS_TRANSPORT_SETUP_PASS_NOT_HARDWARE > "$out/status.txt"
cat "$out/status.txt"
