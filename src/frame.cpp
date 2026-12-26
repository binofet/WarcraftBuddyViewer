#include "frame.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "viewer.h"

bool Person::known() const {
  if (!guid || guid >> 48 || !race || !cls || gender > 1 || name.empty()) return false;
  size_t letters = 0;
  for (char c : name) {
    auto b = static_cast<uint8_t>(c);
    if (b < 0x80 && !((b | 32) >= 'a' && (b | 32) <= 'z')) return false;
    letters += (b & 0xc0) != 0x80;
  }
  return letters <= 12;  // The game's own limit for a character's name.
}

namespace {

Person person(const Json& j, uint8_t gender) {
  Person p;
  p.guid = j["guid"].u64();
  p.name = j["characterName"].text;
  p.race = j["raceId"].u8();
  p.cls = j["classId"].u8();
  const Json& look = j["appearance"];
  p.gender = look["genderKnown"].truth() ? look["gender"].u8() : gender;
  return p;
}

std::optional<Group> group(const Json& j, uint64_t self) {
  if (!j) return {};
  Group g;
  g.in_group = j["inGroup"].truth();
  if (!g.in_group) return g;
  g.raid = j["raid"].truth();
  g.subgroup = j["subgroup"].u8();
  g.leader = j["leaderGuid"].u64();
  g.loot = j["lootMethod"].u8();
  bool leader = g.leader == self;
  for (const Json& row : j["members"].items) {
    Member m;
    m.guid = row["guid"].u64();
    m.name = row["name"].text;
    m.race = row["raceId"].u8();
    m.cls = row["classId"].u8();
    m.gender = row["gender"].u8();
    m.online = row["online"].truth();
    m.subgroup = row["subgroup"].u8();
    m.flags = row["flags"].u8();
    m.level = row["level"].u32();
    m.health = row["health"].u32();
    m.max_health = row["maxHealth"].u32();
    m.power_type = row["powerType"].u8();
    m.power = row["power"].u32();
    m.max_power = row["maxPower"].u32();
    // The client draws a portrait of each member and crashes on a race that does not exist (agent-wow, live_ui.go).
    // A list that is not whole is not a list: the last good one stands.
    if (!m.known() || m.guid == self) return {};
    leader |= m.guid == g.leader;
    g.members.push_back(std::move(m));
  }
  if (g.members.empty() || !leader) return {};
  return g;
}

}  // namespace

std::optional<Frame> read_frame(const Json& sample, uint64_t self, uint8_t gender, std::string& why) {
  const Json& me = sample["self"];
  Frame f;
  if (me["guid"].u64() != self) {
    why = "buddy session changed";
    return {};
  }
  f.pose = {me["mapId"].u32(), me["x"].f32(), me["y"].f32(), me["z"].f32(), me["orientation"].f32()};
  if (!me["present"].truth() || !me["mapKnown"].truth() || !me["positionKnown"].truth() || !f.pose.finite()) {
    why = "buddy has no current map position";
    return {};
  }
  f.self = person(me, gender);
  f.level = std::max<uint8_t>(me["level"].u8(), 1);
  const Json& look = me["appearance"];
  if (look["customizationKnown"].truth()) {
    f.skin = look["skin"].u8();
    f.face = look["face"].u8();
    f.hair = look["hairStyle"].u8();
    f.hair_color = look["hairColor"].u8();
    f.facial_hair = look["facialHair"].u8();
  }
  f.people.push_back(f.self);
  for (const Json& row : sample["nearbyPlayers"].items) f.people.push_back(person(row, 0));
  f.group = group(me["group"], self);
  if (f.group)
    for (const Member& m : f.group->members) f.people.push_back(m);
  // Somebody near is told of twice, and the first is what is seen.
  std::set<uint64_t> told;
  std::erase_if(f.people, [&](const Person& p) { return !p.known() || !told.insert(p.guid).second; });
  for (const Json& row : me["pets"].items)
    if (uint64_t guid = row["guid"].u64()) f.pets[guid] = {row["entry"].u32(), row["named"].u32(), row["name"].text};
  if (const Json& rows = me["worldStates"]) {
    f.states.emplace();
    for (const auto& [id, value] : rows.fields) (*f.states)[static_cast<uint32_t>(strtoul(id.c_str(), nullptr, 10))] =
        static_cast<int32_t>(value.i64());
  }
  if (const Json& rows = me["actionButtons"]) {
    f.buttons.emplace();
    for (const Json& row : rows.items) f.buttons->push_back({row[size_t{0}].u32(), row[1].u32(), row[2].u32()});
    std::sort(f.buttons->begin(), f.buttons->end());
  }
  if (const Json& rows = me["knownSpells"]) {
    f.spells.emplace();
    for (const Json& row : rows.items) f.spells->push_back(row.u32());
    std::sort(f.spells->begin(), f.spells->end());
    f.spells->erase(std::unique(f.spells->begin(), f.spells->end()), f.spells->end());
  }
  if (const Json& bytes1 = me["unitBytes1"]) f.stand = bytes1.u32();
  return f;
}

Bytes character_list(const Frame& f) {
  Writer w;
  // The selection screen wants an area for its caption. Which one shows for a second and is not recorded.
  constexpr uint32_t kElwynnForest = 12;
  w.u8(1).u64(f.self.guid).cstr(f.self.name).u8(f.self.race).u8(f.self.cls).u8(f.self.gender);
  w.u8(f.skin).u8(f.face).u8(f.hair).u8(f.hair_color).u8(f.facial_hair).u8(f.level).u32(kElwynnForest);
  w.u32(f.pose.map).f32(f.pose.x).f32(f.pose.y).f32(f.pose.z);
  w.zeros(261 - 29);  // Guild, flags, pet and what it wears: the world shows that.
  return w.data();
}

Bytes initial_spells(const std::vector<uint32_t>& spells) {
  Writer w;
  w.u8(0).u16(static_cast<uint16_t>(spells.size()));
  for (uint32_t spell : spells) w.u32(spell).u16(0);
  w.u16(0);  // Cooldowns.
  return w.data();
}

Bytes action_buttons(const std::vector<std::array<uint32_t, 3>>& buttons) {
  constexpr size_t kSlots = 144;  // The packet's fixed size.
  Bytes body(1 + 4 * kSlots);     // Kind 0: the list of a login, which the client takes without checks.
  for (auto [slot, type, what] : buttons) {
    if (slot >= kSlots) continue;
    uint32_t word = (what & 0xffffff) | type << 24;
    memcpy(body.data() + 1 + 4 * slot, &word, 4);
  }
  return body;
}

Bytes name_reply(const Person& p) {
  Writer w;
  put_guid(w.data(), p.guid);
  w.u8(0).cstr(p.name).u8(0).u8(p.race).u8(p.gender).u8(p.cls).u8(0);
  return w.data();
}

Bytes group_list(const Group& g, uint32_t counter) {
  Writer w;
  if (!g.in_group) {
    w.u8(0x10).zeros(3).u64(0).u32(counter).u32(0).u64(0);
    return w.data();
  }
  // The group's own number is not observed and never shown. The client wants one of the right kind that stays.
  w.u8(g.raid ? 2 : 0).u8(g.subgroup).u8(0).u8(0).u64(0x1f50ull << 48 | (g.leader & 0xffffffff));
  w.u32(counter).u32(static_cast<uint32_t>(g.members.size()));
  for (const Member& m : g.members) w.cstr(m.name).u64(m.guid).u8(m.online).u8(m.subgroup).u8(m.flags).u8(0);
  w.u64(g.leader).u8(g.loot).u64(0).u8(2).u8(0).u8(0).u8(0);
  return w.data();
}

bool same_list(const Group& a, const Group& b) {
  return a.in_group == b.in_group && a.raid == b.raid && a.subgroup == b.subgroup && a.leader == b.leader &&
         a.loot == b.loot &&
         std::equal(a.members.begin(), a.members.end(), b.members.begin(), b.members.end(),
                    [](const Member& m, const Member& n) {
                      return m.guid == n.guid && m.name == n.name && m.online == n.online &&
                             m.subgroup == n.subgroup && m.flags == n.flags;
                    });
}

Bytes member_stats(const Member& m) {
  Writer w;
  put_guid(w.data(), m.guid);
  bool all = m.online && m.max_health;
  w.u32(all ? 0x7f : 1).u16(static_cast<uint16_t>(m.online | (all && !m.health ? 4 : 0)));
  if (!all) return w.data();
  auto word = [](uint32_t v) { return static_cast<uint16_t>(std::min(v, 0xffffu)); };
  w.u32(std::min(m.health, m.max_health)).u32(m.max_health).u8(m.power_type);
  w.u16(word(m.power)).u16(word(m.max_power)).u16(word(m.level));
  return w.data();
}

Bytes one_value(uint64_t guid, uint32_t field, uint32_t value) {
  Writer w;
  w.u32(1).u8(0);
  put_guid(w.data(), guid);
  w.u8(static_cast<uint8_t>(field / 32 + 1));
  for (uint32_t i = 0; i <= field / 32; ++i) w.u32(i == field / 32 ? 1u << field % 32 : 0);
  w.u32(value);
  return w.data();
}

Bytes stand_values(uint64_t guid, uint32_t bytes1) {
  constexpr uint32_t kField = 0x4a;  // UNIT_FIELD_BYTES_1
  return one_value(guid, kField, bytes1);
}

Bytes glide(uint64_t guid, const Pose& before, const Pose& now, double seconds, uint32_t number) {
  constexpr uint32_t kFlying = 0x2000;
  constexpr int64_t kLasts = 2 * kSampleUs;
  auto ahead = static_cast<float>(static_cast<double>(kLasts) / 1e6 / seconds);
  Writer w;
  put_guid(w.data(), guid);
  w.u8(0).f32(now.x).f32(now.y).f32(now.z).u32(number).u8(0).u32(kFlying);
  w.u32(static_cast<uint32_t>(kLasts / 1000)).u32(1);
  w.f32(now.x + (now.x - before.x) * ahead).f32(now.y + (now.y - before.y) * ahead).f32(now.z + (now.z - before.z) * ahead);
  return w.data();
}

Bytes walk(uint64_t guid, const Pose& from, const Pose& to, uint32_t number) {
  constexpr double kTurn = 2 * 3.14159265358979323846;
  double angle = std::fmod(double{to.o}, kTurn);
  if (angle < 0) angle += kTurn;
  bool stays = from.x == to.x && from.y == to.y && from.z == to.z;
  Writer w;
  put_guid(w.data(), guid);
  w.u8(0).f32(from.x).f32(from.y).f32(from.z).u32(number).u8(4).f32(static_cast<float>(angle)).u32(0);
  w.u32(stays ? 1 : static_cast<uint32_t>(kSampleUs / 1000)).u32(1).f32(to.x).f32(to.y).f32(to.z);
  return w.data();
}
