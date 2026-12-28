// Movement and object updates of the 3.3.5a wire, as far as the viewer has to understand them.
#pragma once
#include <optional>
#include <utility>
#include <vector>

#include "bytes.h"

namespace moving {
inline constexpr uint32_t kDirections = 0xff;  // Forward, back, sideways, turning, pitching. Walking pace is not one.
inline constexpr uint32_t kAboard = 0x200;
inline constexpr uint32_t kRoot = 0x800;
inline constexpr uint32_t kSpline = 0x08000000;
inline constexpr uint32_t kSwimming = 0x200000;
inline constexpr uint32_t kUpDown = 0x400000 | 0x800000;  // Ascending, descending.
inline constexpr uint32_t kPassive = 0x70000000;  // Water walking, slow fall, hovering: the layout stays that of the ground.
}  // namespace moving

struct Pose {
  uint32_t map = 0;
  float x = 0, y = 0, z = 0, o = 0;
  bool operator==(const Pose&) const = default;
  bool finite() const;
};

struct Movement {
  uint32_t flags = 0, time = 0, fall_time = 0;
  uint16_t extra = 0;
  Pose pose;  // Without the map.
  bool finite = true;
  // On the ground, by its own legs: no fall, flight, water, ship or root.
  bool ground() const { return !(flags & ~(0x1ffu | moving::kPassive)) && !extra; }
  // On a ship, a lift or a vehicle, moving with it. The packet names it and the place on it.
  bool aboard() const { return flags & moving::kAboard && !(flags & ~(0x1ffu | moving::kAboard | moving::kPassive)) && !extra; }
  // In the water by itself: the packet carries depth and pitch, so another client swims the same line.
  bool swims() const { return flags & moving::kSwimming && !(flags & ~(0x1ffu | moving::kSwimming | moving::kUpDown)) && !extra; }
};

Movement read_movement(Reader& r);
// A packet that is one mover and its movement, nothing after it.
std::optional<Movement> own_movement(ByteView body, uint64_t self);

void put_guid(Bytes& out, uint64_t guid);  // Packed.
Bytes packed_guid(uint64_t guid);
// The packed GUID a packet begins with, and its length. Zeroes if it is none.
std::pair<uint64_t, size_t> mover_of(ByteView body);

inline constexpr uint32_t kUnitFlags = 0x3b;  // UNIT_FIELD_FLAGS
inline constexpr uint32_t kInCombat = 0x80000;
inline constexpr uint32_t kOnTaxi = 0x100000;

struct ObjectBlock {
  uint8_t kind = 0;  // 0 values, 1 movement, 2 and 3 create, 4 and 5 lists of what goes and comes.
  uint8_t type = 0;
  uint16_t update_flags = 0;
  uint64_t guid = 0;
  std::optional<Movement> living;
  std::vector<uint64_t> list;
  std::optional<uint32_t> unit_flags;  // Of a unit, if the block has them.
  bool creates() const { return kind == 2 || kind == 3; }
};

std::optional<std::vector<ObjectBlock>> read_objects(ByteView body, bool compressed);
Bytes unzip(ByteView data, size_t size);  // Empty if it is not exactly that much.
