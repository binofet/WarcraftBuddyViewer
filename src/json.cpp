#include "json.h"

#include <array>
#include <charconv>

namespace {

struct Parser {
  const char* p;
  const char* end;
  bool ok = true;

  void space() {
    while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) ++p;
  }
  bool take(char c) {
    space();
    if (p == end || *p != c) return false;
    ++p;
    return true;
  }
  bool word(std::string_view w) {
    if (static_cast<size_t>(end - p) < w.size() || std::string_view(p, w.size()) != w) return ok = false;
    p += w.size();
    return true;
  }

  void utf8(std::string& out, uint32_t c) {
    if (c < 0x80) {
      out += static_cast<char>(c);
    } else if (c < 0x800) {
      out += static_cast<char>(0xc0 | c >> 6);
      out += static_cast<char>(0x80 | (c & 63));
    } else if (c < 0x10000) {
      out += static_cast<char>(0xe0 | c >> 12);
      out += static_cast<char>(0x80 | (c >> 6 & 63));
      out += static_cast<char>(0x80 | (c & 63));
    } else {
      out += static_cast<char>(0xf0 | c >> 18);
      out += static_cast<char>(0x80 | (c >> 12 & 63));
      out += static_cast<char>(0x80 | (c >> 6 & 63));
      out += static_cast<char>(0x80 | (c & 63));
    }
  }
  uint32_t hex4() {
    uint32_t v = 0;
    if (end - p < 4 || std::from_chars(p, p + 4, v, 16).ptr != p + 4) ok = false;
    else p += 4;
    return v;
  }

  std::string string() {
    std::string out;
    if (!take('"')) {
      ok = false;
      return out;
    }
    while (ok) {
      const char* from = p;
      while (p < end && *p != '"' && *p != '\\') ++p;
      out.append(from, p);
      if (p == end) {
        ok = false;
        break;
      }
      if (*p++ == '"') break;
      if (p == end) {
        ok = false;
        break;
      }
      char c = *p++;
      switch (c) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'u': {
          uint32_t v = hex4();
          if (v >= 0xd800 && v < 0xdc00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
            p += 2;
            v = 0x10000 + ((v - 0xd800) << 10) + (hex4() - 0xdc00);
          }
          utf8(out, v);
          break;
        }
        default: out += c;
      }
    }
    return out;
  }

  Json value() {
    Json v;
    space();
    if (p == end) {
      ok = false;
      return v;
    }
    switch (*p) {
      case '{':
        ++p;
        v.kind = Json::Object;
        if (take('}')) return v;
        do {
          std::string key = string();
          if (!ok || !take(':')) {
            ok = false;
            return v;
          }
          v.fields.emplace_back(std::move(key), value());
        } while (ok && take(','));
        if (!take('}')) ok = false;
        return v;
      case '[':
        ++p;
        v.kind = Json::Array;
        if (take(']')) return v;
        do v.items.push_back(value());
        while (ok && take(','));
        if (!take(']')) ok = false;
        return v;
      case '"':
        v.kind = Json::String;
        v.text = string();
        return v;
      case 't':
        if (word("true")) v.kind = Json::True;
        return v;
      case 'f':
        if (word("false")) v.kind = Json::False;
        return v;
      case 'n':
        word("null");
        return v;
      default: {
        const char* from = p;
        while (p < end && ((*p >= '0' && *p <= '9') || *p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E'))
          ++p;
        if (p == from) ok = false;
        v.kind = Json::Number;
        v.text.assign(from, p);
        return v;
      }
    }
  }
};

const Json kNothing;

template <class T>
T number(const std::string& text) {
  T v{};
  auto [at, error] = std::from_chars(text.data(), text.data() + text.size(), v);
  if (error == std::errc() && at == text.data() + text.size()) return v;
  if constexpr (std::is_integral_v<T>) return static_cast<T>(number<double>(text));  // Written as 1.0 or 1e3.
  return v;
}

}  // namespace

std::optional<Json> Json::parse(std::string_view text) {
  Parser parser{text.data(), text.data() + text.size()};
  Json v = parser.value();
  parser.space();
  if (!parser.ok || parser.p != parser.end) return {};
  return v;
}

const Json& Json::operator[](std::string_view key) const {
  for (const auto& [name, v] : fields)
    if (name == key) return v;
  return kNothing;
}

const Json& Json::operator[](size_t index) const { return index < items.size() ? items[index] : kNothing; }
uint64_t Json::u64() const { return text.empty() ? 0 : number<uint64_t>(text); }
int64_t Json::i64() const { return text.empty() ? 0 : number<int64_t>(text); }
float Json::f32() const { return text.empty() ? 0 : static_cast<float>(number<double>(text)); }

std::vector<uint8_t> from_base64(std::string_view text) {
  static constexpr auto kValue = [] {
    std::array<int8_t, 256> t{};
    for (auto& v : t) v = -1;
    const char* letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 64; ++i) t[static_cast<uint8_t>(letters[i])] = static_cast<int8_t>(i);
    return t;
  }();
  std::vector<uint8_t> out;
  out.reserve(text.size() / 4 * 3);
  uint32_t bits = 0;
  int count = 0;
  for (char c : text) {
    int8_t v = kValue[static_cast<uint8_t>(c)];
    if (v < 0) break;  // The padding.
    bits = bits << 6 | static_cast<uint32_t>(v);
    if ((count += 6) >= 8) out.push_back(static_cast<uint8_t>(bits >> (count -= 8)));
  }
  return out;
}
