#pragma once

// Why the game closed, in the log file (base/log_file.h), when it didn't close normally:
// - an uncaught C++ error (std::terminate): its message. On Windows such an error closes the
//   game with 0xC0000409 and no other trace;
// - a crash: Windows' exception code and the module and offset it happened at; elsewhere the
//   signal and, on macOS, Linux and arm64 Android, a backtrace of module + offset lines;
// - abort().
// Each of these is followed by the render scale and the recent events (base/flight_recorder.h).
// The system's own handling carries on afterwards: Windows Error Reporting, Android's
// tombstones, macOS's crash reports.

namespace gt3r::platform {

// Once, from log_file::open.
void install_crash_handlers();

// The recent events (base/flight_recorder.h) as error lines in the log, for a fatal error that
// is not a crash. Once per process, shared with the crash handlers: a crash afterwards does not
// write them again.
void log_recent_events();

// GT3R_CRASH_TEST=throw|segv|abort: closes the game as a bug would (an uncaught error naming a
// path in the home folder, an invalid memory access, abort()), to check what the log says.
// Anything else does nothing.
void crash_test(const char* kind);

} // namespace gt3r::platform
