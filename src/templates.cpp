#include "templates.h"

#include <limits.h>
#include <unistd.h>
#include <zlib.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string_view>
#include <unordered_map>

#include "log.h"

namespace {

std::string data_folder() {
  if (const char* named = getenv("WB_VIEW_DATA")) return named;
  char self[PATH_MAX];
  if (ssize_t n = readlink("/proc/self/exe", self, sizeof self); n > 0) {
    std::string beside(self, static_cast<size_t>(n));
    beside.resize(beside.rfind('/'));
    beside += "/wb-view-data";
    if (access(beside.c_str(), R_OK) == 0) return beside;
  }
  const char* home = getenv("HOME");
  return std::string(home ? home : "") + "/.local/share/wb-view";
}

Bytes read_file(const std::string& name) {
  static const std::string folder = data_folder();
  Bytes all;
  std::string path = folder + "/" + name;
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) {
    note("no table %s: %s", path.c_str(), strerror(errno));
    return all;
  }
  uint8_t part[1 << 16];
  for (size_t n; (n = fread(part, 1, sizeof part, f)) > 0;) all.insert(all.end(), part, part + n);
  fclose(f);
  return all;
}

class Table {
 public:
  explicit Table(const char* what) {
    Bytes packed = read_file(what);
    if (packed.empty()) return;
    z_stream z{};
    inflateInit2(&z, 16 + MAX_WBITS);  // gzip
    z.next_in = packed.data();
    z.avail_in = static_cast<unsigned>(packed.size());
    uint8_t part[1 << 16];
    int result = Z_OK;
    while (result == Z_OK) {
      z.next_out = part;
      z.avail_out = sizeof part;
      result = inflate(&z, Z_NO_FLUSH);
      data_.insert(data_.end(), part, part + (sizeof part - z.avail_out));
    }
    inflateEnd(&z);
    Reader r{data_};
    while (r.remaining()) {
      ByteView reply = r.take(r.u32());
      if (!r.ok() || reply.size() < 4) break;
      entries_.emplace(Reader(reply).u32(), reply);
    }
    if (result != Z_STREAM_END || !r.done()) note("the table %s is damaged after %zu entries", what, entries_.size());
  }
  ByteView find(uint32_t entry) const {
    auto it = entries_.find(entry);
    return it == entries_.end() ? ByteView{} : it->second;
  }

 private:
  Bytes data_;
  std::unordered_map<uint32_t, ByteView> entries_;
};

// What stands behind a map's number: its name, and its zone after a tab.
std::string_view map_line(uint32_t map) {
  static const Bytes text = read_file("maps.txt");
  std::string_view rest(reinterpret_cast<const char*>(text.data()), text.size());
  std::string start = std::to_string(map) + "\t";
  while (!rest.empty()) {
    std::string_view line = rest.substr(0, rest.find('\n'));
    rest.remove_prefix(std::min(rest.size(), line.size() + 1));
    if (line.starts_with(start)) return line.substr(start.size());
  }
  return {};
}

}  // namespace

ByteView item_template(uint32_t entry) {
  static const Table table("items.gz");
  return table.find(entry);
}

ByteView creature_template(uint32_t entry) {
  static const Table table("creatures.gz");
  return table.find(entry);
}

ByteView object_template(uint32_t entry) {
  static const Table table("objects.gz");
  return table.find(entry);
}

std::string map_name(uint32_t map) {
  std::string_view name = map_line(map);
  name = name.substr(0, name.find('\t'));
  return name.empty() ? "Unknown map (" + std::to_string(map) + ")" : std::string(name);
}

uint32_t map_zone(uint32_t map) {
  std::string line(map_line(map));
  size_t tab = line.find('\t');
  return tab == std::string::npos ? 0 : static_cast<uint32_t>(strtoul(line.c_str() + tab + 1, nullptr, 10));
}
