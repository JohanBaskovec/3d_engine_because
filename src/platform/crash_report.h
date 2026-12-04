#ifndef ENGINE_CRASH_REPORT_H
#define ENGINE_CRASH_REPORT_H

/*
 * Error reports saved to a text file, for a phone with no computer attached:
 * the reason, a description of the device and the recent log (log_history).
 *
 * Two ways in: crash_report_write() for errors the engine catches itself
 * (FATAL), and signal handlers for crashes (a bad pointer, an abort in the
 * GPU driver), where the process is about to die and can do very little.
 */

/* `path` is where reports go, `fallback_path` where to try if that fails.
 * `device` is a line describing the machine, put at the top of each report.
 * Also installs the crash signal handlers. */
void crash_report_init(const char* path, const char* fallback_path, const char* device);

/* Saves a report for `reason`. Returns the path written, or NULL. */
const char* crash_report_write(const char* reason);

#endif
