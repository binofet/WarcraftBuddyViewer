#include "log.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace {

int notes_fd = -1;
std::string notes_who;

std::string stamp() {
  time_t now = time(nullptr);
  tm local{};
  localtime_r(&now, &local);
  char text[32];
  strftime(text, sizeof text, "%Y/%m/%d %H:%M:%S ", &local);
  return text;
}

std::string text_of(const char* format, va_list args) {
  va_list again;
  va_copy(again, args);
  int size = vsnprintf(nullptr, 0, format, again);
  va_end(again);
  std::string text(static_cast<size_t>(size < 0 ? 0 : size), '\0');
  vsnprintf(text.data(), text.size() + 1, format, args);
  return text;
}

// A whole line in one write: the recorder may read at any moment.
void put(int fd, const std::string& line) {
  size_t at = 0;
  while (at < line.size()) {
    ssize_t n = write(fd, line.data() + at, line.size() - at);
    if (n <= 0) return;
    at += static_cast<size_t>(n);
  }
}

}  // namespace

#define WB_TEXT(name)                    \
  va_list args;                          \
  va_start(args, format);                \
  std::string name = text_of(format, args); \
  va_end(args)

void print_line(const char* format, ...) {
  WB_TEXT(text);
  put(STDOUT_FILENO, text + "\n");
}

void log_line(const char* format, ...) {
  WB_TEXT(text);
  put(STDERR_FILENO, stamp() + text + "\n");
}

void note(const char* format, ...) {
  if (notes_fd < 0) return;
  WB_TEXT(text);
  char ms[8];
  snprintf(ms, sizeof ms, "%03d ", static_cast<int>(wall_ns() / 1'000'000 % 1000));
  put(notes_fd, stamp().substr(0, 19) + "." + ms + notes_who + text + "\n");
}

void notes_about(const std::string& watched) { notes_who = "[" + std::to_string(getpid()) + " " + watched + "] "; }

void open_notes(const std::string& watched) {
  notes_about(watched);
  std::string path;
  if (const char* named = getenv("WB_VIEW_NOTES")) {
    path = named;
  } else if (const char* home = getenv("HOME")) {
    path = home;
    for (const char* part : {"/.local", "/state", "/wb-view"}) {
      path += part;
      mkdir(path.c_str(), 0700);
    }
    path += "/notes.log";
  }
  if (!path.empty()) notes_fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
}

int64_t mono_us() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1'000'000LL + t.tv_nsec / 1000;
}

int64_t wall_ns() {
  timespec t{};
  clock_gettime(CLOCK_REALTIME, &t);
  return t.tv_sec * 1'000'000'000LL + t.tv_nsec;
}
