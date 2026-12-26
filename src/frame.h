// One sample of the source: who is watched, where, and what of the character's own interface no packet repeats.
#pragma once
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "json.h"
#include "objects.h"

struct Person {
  uint64_t guid = 0;
  std::string name;
  uint8_t race = 0, cls = 0, gender = 0;
  bool operator==(const Person&) const = default;
  bool known() const;  // A player with a race, a class, a gender the client knows and a real name.
};

struct Member : Person {
  bool online = false;
  uint8_t subgroup = 0, flags = 0, power_type = 0;
  uint32_t level = 0, health = 0, max_health = 0, power = 0, max_power = 0;
  bool operator==(const Member&) const = default;
};

struct Group {
  bool in_group = false, raid = false;
  uint8_t subgroup = 0, loot = 0;
  uint64_t leader = 0;
  std::vector<Member> members;  // Everybody but the watched character.
};

struct Pet {
  uint32_t entry = 0, named = 0;
  std::string name;
};

struct Frame {
  Pose pose;
  Person self;
  uint8_t level = 1, skin = 0, face = 0, hair = 0, hair_color = 0, facial_hair = 0;
  std::vector<Person> people;  // With names, the watched character too.
  std::map<uint64_t, Pet> pets;
  // What was not observed is not there, and what was sent before stands.
  std::optional<std::map<uint32_t, int32_t>> states;
  std::optional<std::vector<std::array<uint32_t, 3>>> buttons;  // Slot, type, what.
  std::optional<std::vector<uint32_t>> spells;                  // Sorted, each once.
  std::optional<Group> group;
  std::optional<uint32_t> stand;
};

// Nothing, and why, if the sample does not show the watched character in the world.
std::optional<Frame> read_frame(const Json& sample, uint64_t self, uint8_t gender, std::string& why);

Bytes character_list(const Frame& f);
Bytes initial_spells(const std::vector<uint32_t>& spells);
Bytes action_buttons(const std::vector<std::array<uint32_t, 3>>& buttons);
Bytes name_reply(const Person& p);
Bytes group_list(const Group& g, uint32_t counter);
Bytes member_stats(const Member& m);
bool same_list(const Group& a, const Group& b);  // As far as the group list tells.
Bytes one_value(uint64_t guid, uint32_t field, uint32_t value);  // An update of one field of an object.
Bytes stand_values(uint64_t guid, uint32_t bytes1);
// The server walking a unit straight from one place to another in the time between two samples.
Bytes walk(uint64_t guid, const Pose& from, const Pose& to, uint32_t number);
// On from here as it has flown in the seconds since the sample before, for twice the time between two samples. The next
// one takes its place before it ends, so the mount never stops in the air, not even when one sample is missing.
Bytes glide(uint64_t guid, const Pose& before, const Pose& now, double seconds, uint32_t number);
