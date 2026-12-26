// Two places to write. The recorder reads the log line by line and ends a take at a line it does not know, so only
// what it knows goes there. Everything else worth knowing goes to the notes.
#pragma once
#include <cstdint>
#include <string>

#define WB_PRINTF __attribute__((format(printf, 1, 2)))

void print_line(const char* format, ...) WB_PRINTF;  // Standard output, bare.
void log_line(const char* format, ...) WB_PRINTF;    // Standard error, with date and time.
void note(const char* format, ...) WB_PRINTF;        // The notes file, with date, time and who is watched.
// WB_VIEW_NOTES names the file; without it ~/.local/state/wb-view/notes.log.
void open_notes(const std::string& watched);
void notes_about(const std::string& watched);  // From now on.

int64_t mono_us();  // This machine's monotonic clock.
int64_t wall_ns();
