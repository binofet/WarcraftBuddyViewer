// Reads one JSON text whole. Numbers keep their text, so that a 64-bit GUID stays exact.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct Json {
  enum Kind : uint8_t { Null, False, True, Number, String, Array, Object };
  Kind kind = Null;
  std::string text;  // Of a number or a string.
  std::vector<Json> items;
  std::vector<std::pair<std::string, Json>> fields;

  static std::optional<Json> parse(std::string_view text);

  // A field or item that is not there reads as null, and null reads as zero, "" or false.
  const Json& operator[](std::string_view key) const;
  const Json& operator[](size_t index) const;
  explicit operator bool() const { return kind != Null; }
  bool truth() const { return kind == True; }
  uint64_t u64() const;  // Also from a string: GUIDs are written as one.
  int64_t i64() const;
  uint32_t u32() const { return static_cast<uint32_t>(u64()); }
  uint8_t u8() const { return static_cast<uint8_t>(u64()); }
  float f32() const;
};

std::vector<uint8_t> from_base64(std::string_view text);
