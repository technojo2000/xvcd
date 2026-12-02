# Changelog

## Unreleased

Fixed the `TDI#` dump showing TMS bytes for large shifts. `-vvvv` now marks
truncated dumps, and the new `-vvvvv` level logs shift data in full (very large
output and slower transfers; redirect stderr to a file).

## 2026-07-22

This release hardens the server against client disconnects, protocol errors,
and environments without dedicated TRST hardware.

**State machine robustness:** Previously, the software JTAG state tracker
(`jtag_state`) was never reset when a client disconnected, aborted, or
sent an oversized buffer. A new client would inherit a stale state,
potentially misaligning with hardware. The fix resets the tracker and
performs a 5-cycle TMS=1 reset sequence plus an optional TRST assertion
at every connection boundary, ensuring the TAP starts in test_logic_reset
regardless of TRST availability.

**TCK frequency override:** When `-f <Hz>` is passed, TCK runs at a fixed
frequency and client `settck:` requests are stored but not applied—protecting
hardware from accidental over-clocking by XVC clients. Not passing `-f`
(or `-f 0`) keeps client-controlled behavior. In client-controlled mode,
the default TCK speed is 1 kHz until the client sends a `settck:` command.

**Structured logging:** All output migrated to `[ISO timestamp] [LEVEL]`
format with millisecond precision, written to stderr. This aids debugging
and integration with log tooling.

**Resource cleanup:** The listen socket and any remaining client file
descriptors are now closed on exit, fixing a leak on SIGINT/SIGTERM.

### Added
- `io_tap_reset()` function: drives TMS=1 for 5 TCK cycles to reset the JTAG TAP controller to test_logic_reset via the FSM path, covering targets without TRST support.
- Structured logging with `[<ISO timestamp>] [<level>]` format (ERROR, INFO, DEBUG).
- Millisecond precision in log timestamps (`YYYY-MM-DDTHH:MM:SS.mmm`).
- `jtag_state_name()` helper: log messages now include human-readable state names alongside numeric values.
- Startup log message when TCK frequency is forced via `-f`.

### Changed
- All `printf`, `fprintf(stderr, ...)`, and `perror` calls replaced with structured `log_write()`.
- Verbose hex dumps (TMS#, TDI#, TDO#) now output as single log lines.
- TCK frequency override via `-f` stores client-requested period without applying it; response returns the fixed period. Not passing `-f` (or `-f 0`) keeps client-controlled behavior.
- Help text for `-f` flag corrected (was incorrectly showing port number).

### Removed
- Sub-make call to `src/` removed; `zig build` used directly. `clean` target now removes `bin/` and `.zig-cache/`.

### Fixed
- JTAG software state machine (`jtag_state`) now explicitly initialized to `test_logic_reset`.
- `jtag_state` reset to `test_logic_reset` on client disconnect, connection abort, and buffer overflow to prevent state mismatch with hardware.
- `io_tap_reset()` called on new connection acceptance and on disconnect to ensure TAP is in a known state regardless of TRST availability.
- File descriptor leak: listen socket and all open client fds are now closed on server exit.
