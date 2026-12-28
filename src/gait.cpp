#include "gait.h"

#include <cmath>
#include <utility>

#include "log.h"
#include "opcodes.h"

namespace {

// When two steps no longer belong together. Both numbers are agent-wow's (follow_gait.go, live_motion.go), kept so that
// the two programs can be compared. Neither has been measured by us.
constexpr int64_t kHoleUs = 500'000;
constexpr double kHoleYards = 5;

// Steps, turns, pace and the heartbeat between them, and a swim that ends on the ground. Not flying, jumping or landing.
bool walks(uint16_t op) {
  switch (op) {
    case op::MSG_MOVE_START_FORWARD:
    case op::MSG_MOVE_START_BACKWARD:
    case op::MSG_MOVE_STOP:
    case op::MSG_MOVE_START_STRAFE_LEFT:
    case op::MSG_MOVE_START_STRAFE_RIGHT:
    case op::MSG_MOVE_STOP_STRAFE:
    case op::MSG_MOVE_START_TURN_LEFT:
    case op::MSG_MOVE_START_TURN_RIGHT:
    case op::MSG_MOVE_STOP_TURN:
    case op::MSG_MOVE_START_PITCH_UP:
    case op::MSG_MOVE_START_PITCH_DOWN:
    case op::MSG_MOVE_STOP_PITCH:
    case op::MSG_MOVE_SET_RUN_MODE:
    case op::MSG_MOVE_SET_WALK_MODE:
    case op::MSG_MOVE_SET_FACING:
    case op::MSG_MOVE_SET_PITCH:
    case op::MSG_MOVE_STOP_SWIM:
    case op::MSG_MOVE_HEARTBEAT: return true;
    default: return false;
  }
}

// All that a player does with its own body.
bool own_doing(uint16_t op) {
  switch (op) {
    case op::MSG_MOVE_START_SWIM:
    case op::MSG_MOVE_START_ASCEND:
    case op::MSG_MOVE_START_DESCEND:
    case op::MSG_MOVE_STOP_ASCEND:
    case op::MSG_MOVE_JUMP:
    case op::MSG_MOVE_FALL_LAND: return true;
    default: return walks(op);
  }
}

// The packets that carry one unit's movement and begin with its GUID.
bool moves_unit(uint16_t op) {
  switch (op) {
    case op::MSG_MOVE_TELEPORT:
    case op::MSG_MOVE_TELEPORT_ACK:
    case op::SMSG_MOVE_KNOCK_BACK:
    case op::MSG_MOVE_KNOCK_BACK:
    case op::SMSG_MONSTER_MOVE:
    case op::SMSG_MONSTER_MOVE_TRANSPORT:
    case op::SMSG_FORCE_MOVE_ROOT:
    case op::SMSG_FORCE_MOVE_UNROOT:
    case op::MSG_MOVE_ROOT:
    case op::MSG_MOVE_UNROOT: return true;
    default: return own_doing(op);
  }
}

// SMSG_CLIENT_CONTROL_UPDATE: who, and whether control comes or goes.
struct Control {
  uint64_t who = 0;
  bool given = false;
};
Control control_of(ByteView body) {
  auto [who, size] = mover_of(body);
  if (!who || body.size() != size + 1 || body[size] > 1) return {};
  return {who, body[size] == 1};
}

// How long the server moves the character along, if the packet fits the layout to its last byte. A flight that arrives
// ends without another packet, so this is the only word on its end.
std::optional<int64_t> spline_us(ByteView body) {
  constexpr uint32_t kParabolic = 0x800, kCurve = 0x42000, kNoEnd = 0x80000 | 0x400000, kAnimation = 0x200000;
  Reader r{body};
  if (r.u8() > 1) return {};
  Pose from{0, r.f32(), r.f32(), r.f32(), 0};
  r.skip(4);
  uint8_t kind = r.u8();
  if (!r.ok() || !from.finite()) return {};
  switch (kind) {
    case 0: break;
    case 1: return r.done() ? std::optional<int64_t>(0) : std::nullopt;
    case 2: r.skip(12); break;  // Facing a spot, a target, an angle.
    case 3: r.skip(8); break;
    case 4: r.skip(4); break;
    default: return {};
  }
  uint32_t flags = r.u32();
  if (flags & kNoEnd) return {};  // A circle, or frozen.
  if (flags & kAnimation) r.skip(5);
  uint32_t duration = r.u32();
  if (flags & kParabolic) r.skip(8);
  uint32_t points = r.u32();
  if (!r.ok() || !points || points > r.remaining()) return {};
  // A curve has every point in full; else the end is, and the points between are packed.
  r.skip(flags & kCurve ? size_t{points} * 12 : 12 + size_t{points - 1} * 4);
  if (!r.done() || !duration) return {};
  return duration * 1000LL;
}

uint16_t start_of(uint32_t flags) {
  if (flags & 1) return op::MSG_MOVE_START_FORWARD;
  if (flags & 2) return op::MSG_MOVE_START_BACKWARD;
  if (flags & 4) return op::MSG_MOVE_START_STRAFE_LEFT;
  if (flags & 8) return op::MSG_MOVE_START_STRAFE_RIGHT;
  return 0;
}

}  // namespace

Bytes teleport(uint64_t guid, const Pose& pose, uint32_t order, uint32_t time) {
  Writer w;
  put_guid(w.data(), guid);
  w.u32(order).u32(0).u16(0).u32(time).f32(pose.x).f32(pose.y).f32(pose.z).f32(pose.o).u32(0);
  return w.data();
}

Packet Gait::place(const Pose& pose, uint32_t time) {
  moving_ = false;
  placed_ = true;
  return {op::MSG_MOVE_TELEPORT_ACK, teleport(self_, pose, order_++, time)};
}

uint64_t Gait::returns_control(uint16_t op, ByteView body) const {
  if (op == op::SMSG_CLIENT_CONTROL_UPDATE) {
    Control c = control_of(body);
    return c.given ? c.who : 0;
  }
  if ((op == op::MSG_MOVE_TELEPORT || op == op::MSG_MOVE_TELEPORT_ACK) && mover_of(body).first == self_) return self_;
  return 0;
}

bool Gait::server(uint16_t op, ByteView body, int64_t now_us) {
  bool created = false;
  told_flags_ = false;
  switch (op) {
    case op::SMSG_UPDATE_OBJECT:
    case op::SMSG_COMPRESSED_UPDATE_OBJECT: objects(op, body, created); break;
    case op::SMSG_CLIENT_CONTROL_UPDATE: {
      Control c = control_of(body);
      if (c.who == self_) {
        lift();
        control_ = c.given;
      } else if (!c.who) {
        anchored_ = false;
      }
      break;
    }
    case op::SMSG_DESTROY_OBJECT:
      if (Reader(body).u64() == self_) {
        present_ = false;
        lift();
      }
      break;
    default: motion(op, body, now_us);
  }
  return created;
}

void Gait::objects(uint16_t op, ByteView body, bool& created) {
  auto blocks = read_objects(body, op == op::SMSG_COMPRESSED_UPDATE_OBJECT);
  if (!blocks) {
    // The client reads it for itself. Here only the thread of the steps is lost, and the next one is picked up.
    note("an object update of %zu bytes was not understood", body.size());
    lift();
    return;
  }
  for (const ObjectBlock& b : *blocks) {
    for (uint64_t guid : b.list)
      if (b.kind == 4 && guid == self_) {
        present_ = created = false;
        lift();
      }
    if (b.guid == self_ && b.unit_flags) {
      unit_flags_ = *b.unit_flags;
      told_flags_ = true;
    }
    if (b.guid != self_ || b.kind == 0) continue;
    lift();
    if (b.creates()) present_ = created = b.type == 4 && (b.update_flags & 0x21) == 0x21;
    if (b.living) {
      rooted_ = b.living->flags & moving::kRoot;
      spline_ = b.living->flags & moving::kSpline;
      spline_until_ = 0;
    }
  }
}

void Gait::motion(uint16_t op, ByteView body, int64_t now_us) {
  if (!moves_unit(op)) return;
  auto [who, size] = mover_of(body);
  if (who && who != self_) return;
  lift();
  if (!who) return;
  switch (op) {
    case op::SMSG_FORCE_MOVE_ROOT:
    case op::MSG_MOVE_ROOT: rooted_ = true; break;
    case op::SMSG_FORCE_MOVE_UNROOT:
    case op::MSG_MOVE_UNROOT: rooted_ = false; break;
    case op::MSG_MOVE_TELEPORT_ACK: {
      Reader r{body.subspan(size)};
      r.u32();
      Movement m = read_movement(r);
      if (r.done() && m.finite && m.ground()) {
        spline_ = knocked_ = false;
        spline_until_ = 0;
      }
      break;
    }
    case op::SMSG_MOVE_KNOCK_BACK:
    case op::MSG_MOVE_KNOCK_BACK: knocked_ = true; break;
    case op::SMSG_MONSTER_MOVE:
    case op::SMSG_MONSTER_MOVE_TRANSPORT:
      spline_ = true;
      spline_until_ = 0;
      if (op == op::SMSG_MONSTER_MOVE)
        if (auto duration = spline_us(body.subspan(size))) {
          spline_ = *duration > 0;
          spline_until_ = now_us + *duration;
        }
      break;
    default: break;
  }
}

std::optional<Packet> Gait::before(uint16_t op, ByteView body) {
  if (!present_ || !moving_) return {};
  switch (op) {
    case op::SMSG_CLIENT_CONTROL_UPDATE: {
      Control c = control_of(body);
      if (c.who != self_ || c.given) return {};
      break;
    }
    case op::SMSG_FORCE_MOVE_ROOT:
    case op::MSG_MOVE_ROOT:
      if (mover_of(body).first != self_) return {};
      break;
    default: return {};
  }
  return place(last_, last_time_);
}

std::optional<Packet> Gait::own(uint16_t op, ByteView body, int64_t at_us, int64_t late_us) {
  if (!own_doing(op) || mover_of(body).first != self_) return {};
  auto m = own_movement(body, self_);
  bool ground = m && m->ground() && !(m->flags & moving::kPassive);
  if (op == op::MSG_MOVE_FALL_LAND && present_ && ground) knocked_ = false;
  if (spline_ && spline_until_ && at_us + late_us >= spline_until_) {
    spline_ = false;
    spline_until_ = 0;
  }
  if (!present_ || !control_ || rooted_ || spline_ || knocked_) return {};
  if (m && m->aboard() && walks(op)) {
    // As it is: the client ties the character to the ship it names, and the ship carries it between two packets.
    last_ = m->pose;
    last_.map = map_;
    last_at_ = at_us;
    last_time_ = m->time;
    anchored_ = true;
    moving_ = placed_ = false;
    aboard_ = true;
    return Packet{op, Bytes(body.begin(), body.end())};
  }
  bool swims = m && m->swims();
  if (!(ground && !m->fall_time && walks(op)) && !swims) {
    anchored_ = false;
    if (moving_) return place(last_, last_time_);
    return {};
  }
  Pose next = m->pose, before = last_;
  next.map = map_;
  bool had = anchored_;
  int64_t gap = at_us - last_at_;
  last_ = next;
  last_at_ = at_us;
  last_time_ = m->time;
  anchored_ = true;
  if (std::exchange(aboard_, false)) return place(next, m->time);  // Off again. The old place is one on a ship that has sailed on.
  if (had) {
    // A packet that is only late stays what it is: to place a runner stops its legs.
    double way = std::hypot(double{next.x} - before.x, double{next.y} - before.y, double{next.z} - before.z);
    if (way > 0 && (gap < 1000 || gap > kHoleUs || way > kHoleYards)) return place(next, m->time);
  }
  moving_ = m->flags & (moving::kDirections | (swims ? moving::kUpDown : 0));
  if (placed_ && (op == op::MSG_MOVE_HEARTBEAT || op == op::MSG_MOVE_SET_FACING))
    // These two move a placed character along but leave its legs standing. The packet of a start does not.
    if (uint16_t start = start_of(m->flags)) op = start;
  placed_ = false;
  return Packet{op, Bytes(body.begin(), body.end())};
}
