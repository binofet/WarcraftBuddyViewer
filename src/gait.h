// How the watched character walks in the viewer.
//
// The game server never tells a client about that client's own steps, so the character's own movement packets are
// handed to the viewer as if they came from the server. That gives legs that run instead of a model that slides. It
// holds only on the ground and by its own will. Where the server moves the character (a knockback, a taxi, a root), its
// own packets are left out and the server's do the work; and where the steps have a hole, the character is placed.
#pragma once
#include <optional>

#include "objects.h"

struct Packet {
  uint16_t op = 0;
  Bytes body;
};

class Gait {
 public:
  Gait(uint64_t self, uint32_t map) : self_(self), map_(map) {}

  // A packet of the server's, after it went out. True if it brought the watched character into the world.
  bool server(uint16_t op, ByteView body, int64_t now_us);
  // To be sent before this packet of the server's: it takes control away and does not say where from.
  std::optional<Packet> before(uint16_t op, ByteView body);
  // What the viewer gets for the character's own packet: that packet, another, or nothing.
  std::optional<Packet> own(uint16_t op, ByteView body, int64_t at_us, int64_t late_us);
  // The character whose control the viewer must give up again after this packet. Zero for none.
  uint64_t returns_control(uint16_t op, ByteView body) const;

  bool present() const { return present_; }
  // The unit flags the server last gave the character.
  uint32_t unit_flags() const { return unit_flags_; }
  // Whether the last packet had them.
  bool told_flags() const { return told_flags_; }

 private:
  void objects(uint16_t op, ByteView body, bool& created);
  void motion(uint16_t op, ByteView body, int64_t now_us);
  void lift() { anchored_ = moving_ = false; }
  Packet place(const Pose& pose, uint32_t time);

  uint64_t self_;
  uint32_t unit_flags_ = 0;
  bool told_flags_ = false;
  uint32_t map_;
  bool present_ = false, control_ = true, rooted_ = false, knocked_ = false;
  bool spline_ = false, aboard_ = false;
  int64_t spline_until_ = 0;  // Zero: its end is not known.
  bool anchored_ = false, moving_ = false;
  bool placed_ = false;  // Standing where it was placed. Only a start makes it run again.
  Pose last_;
  int64_t last_at_ = 0;
  uint32_t last_time_ = 0, order_ = 0;
};

// The stationary place of a character, as a teleport on the same map.
Bytes teleport(uint64_t guid, const Pose& pose, uint32_t order, uint32_t time);
