#include "objects.h"

#include <zlib.h>

#include <bit>
#include <cmath>

bool Pose::finite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && std::isfinite(o); }

Movement read_movement(Reader& r) {
  Movement m;
  auto f = [&] {
    float v = r.f32();
    m.finite &= std::isfinite(v);
    return v;
  };
  m.flags = r.u32();
  m.extra = r.u16();
  m.time = r.u32();
  m.pose.x = f(), m.pose.y = f(), m.pose.z = f(), m.pose.o = f();
  if (m.flags & moving::kAboard) {  // On a ship, a lift or a vehicle.
    r.packed_guid();
    f(), f(), f(), f();
    r.skip(4 + 1);
    if (m.extra & 0x400) r.skip(4);
  }
  if (m.flags & 0x02200000 || m.extra & 0x20) f();  // Pitch.
  m.fall_time = r.u32();
  if (m.flags & 0x1000) f(), f(), f(), f();  // The jump.
  if (m.flags & 0x04000000) f();             // Spline elevation.
  return m;
}

std::optional<Movement> own_movement(ByteView body, uint64_t self) {
  Reader r{body};
  if (!self || r.packed_guid() != self) return {};
  Movement m = read_movement(r);
  if (!r.done() || !m.finite) return {};
  return m;
}

void put_guid(Bytes& out, uint64_t guid) {
  size_t at = out.size();
  out.push_back(0);
  for (int i = 0; i < 8; ++i)
    if (auto b = static_cast<uint8_t>(guid >> (8 * i))) {
      out[at] = static_cast<uint8_t>(out[at] | 1u << i);
      out.push_back(b);
    }
}

Bytes packed_guid(uint64_t guid) {
  Bytes out;
  put_guid(out, guid);
  return out;
}

std::pair<uint64_t, size_t> mover_of(ByteView body) {
  Reader r{body};
  uint64_t guid = r.packed_guid();
  size_t size = body.size() - r.remaining();
  if (!r.ok() || !guid || packed_guid(guid).size() != size) return {};
  return {guid, size};
}

Bytes unzip(ByteView data, size_t size) {
  z_stream z{};
  Bytes out;
  if (inflateInit(&z) != Z_OK) return out;
  z.next_in = const_cast<uint8_t*>(data.data());
  z.avail_in = static_cast<unsigned>(data.size());
  // The size comes from the packet: grow with what is really there.
  uint8_t part[1 << 16];
  int result = Z_OK;
  while (result == Z_OK) {
    z.next_out = part;
    z.avail_out = sizeof part;
    result = inflate(&z, Z_NO_FLUSH);
    out.insert(out.end(), part, part + (sizeof part - z.avail_out));
  }
  inflateEnd(&z);
  if (result != Z_STREAM_END || out.size() != size) out.clear();
  return out;
}

namespace {

void skip_spline(Reader& r) {
  uint32_t flags = r.u32();
  if (flags & 0x20000) r.skip(4);
  else if (flags & 0x10000) r.skip(8);
  else if (flags & 0x8000) r.skip(12);
  r.skip(12 + 12 + 4);  // Elapsed, duration, number; two factors and the height; when it takes effect.
  r.skip(size_t{r.u32()} * 12);
  r.skip(1 + 12);
}

void read_block_movement(Reader& r, ObjectBlock& b) {
  b.update_flags = r.u16();
  uint16_t f = b.update_flags;
  if (f & 0x20) {
    b.living = read_movement(r);
    r.skip(9 * 4);
    if (b.living->flags & moving::kSpline) skip_spline(r);
  } else if (f & 0x100) {
    r.packed_guid();
    r.skip(12 + 12 + 4 + 4);
  } else if (f & 0x40) {
    r.skip(16);
  }
  if (f & 0x08) r.skip(4);
  if (f & 0x10) r.skip(4);
  if (f & 0x04) r.packed_guid();
  if (f & 0x02) r.skip(4);
  if (f & 0x80) r.skip(8);
  if (f & 0x200) r.skip(8);
}

}  // namespace

std::optional<std::vector<ObjectBlock>> read_objects(ByteView body, bool compressed) {
  Bytes whole;
  if (compressed) {
    Reader head{body};
    uint32_t size = head.u32();
    if (!head.ok()) return {};
    whole = unzip(body.subspan(4), size);
    body = whole;
  }
  Reader r{body};
  std::vector<ObjectBlock> blocks;
  for (uint32_t left = r.u32(); left && r.ok(); --left) {
    ObjectBlock b;
    b.kind = r.u8();
    if (b.kind > 5) return {};
    if (b.kind >= 4) {
      for (uint32_t n = r.u32(); n && r.ok(); --n) b.list.push_back(r.packed_guid());
    } else {
      b.guid = r.packed_guid();
      if (b.creates()) b.type = r.u8();
      if (b.kind != 0) read_block_movement(r, b);
      if (b.kind != 1) {
        Reader masks{r.take(size_t{r.u8()} * 4)};
        for (uint32_t field = 0; masks.remaining(); field += 32)
          for (uint32_t mask = masks.u32(); mask; mask &= mask - 1) {
            uint32_t value = r.u32();
            if (field + static_cast<uint32_t>(std::countr_zero(mask)) == kUnitFlags) b.unit_flags = value;
          }
      }
    }
    if (!r.ok()) return {};
    blocks.push_back(std::move(b));
  }
  if (!r.done()) return {};
  return blocks;
}
