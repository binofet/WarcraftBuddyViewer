// What the comparison with a recording does not reach: the parts by themselves, and what recordings do not hold.
#include <unistd.h>
#include <zlib.h>

#include <cstdio>
#include <cstdlib>

#include "frame.h"
#include "gait.h"
#include "json.h"
#include "login.h"
#include "opcodes.h"
#include "templates.h"

static int failed = 0;
#define CHECK(what)                                              \
  do {                                                           \
    if (!(what)) {                                               \
      ++failed;                                                  \
      fprintf(stderr, "line %d: %s\n", __LINE__, #what);         \
    }                                                            \
  } while (0)

static constexpr uint64_t kMe = 0x162;

static Bytes step(uint32_t flags, uint32_t time, float x, uint32_t fall = 0) {
  Writer w;
  put_guid(w.data(), kMe);
  w.u32(flags).u16(0).u32(time).f32(x).f32(20).f32(3).f32(1).u32(fall);
  return w.data();
}

static Bytes me_there(uint8_t type = 4) {
  Writer w;
  w.u32(1).u8(3);
  put_guid(w.data(), kMe);
  w.u8(type).u16(0x31).u32(0).u16(0).u32(5).f32(10).f32(20).f32(3).f32(1).u32(0);
  for (int i = 0; i < 9; ++i) w.f32(7);
  w.u32(0x2f).u8(1).u32(1).u32(static_cast<uint32_t>(kMe));
  return w.data();
}

static Bytes me_and(std::initializer_list<uint8_t> tail) {
  Bytes b = packed_guid(kMe);
  b.insert(b.end(), tail);
  return b;
}

static void walking() {
  Gait g(kMe, 1);
  CHECK(!g.own(op::MSG_MOVE_START_FORWARD, step(1, 0, 10), 0, 0));  // Not in the world yet.
  CHECK(g.server(op::SMSG_UPDATE_OBJECT, me_there(), 0));
  // The flags the server gives, and only its own.
  g.server(op::SMSG_UPDATE_OBJECT, one_value(kMe, kUnitFlags, kInCombat | 8), 0);
  CHECK(g.told_flags() && g.unit_flags() == (kInCombat | 8));
  g.server(op::SMSG_UPDATE_OBJECT, one_value(kMe + 1, kUnitFlags, 8), 0);
  CHECK(!g.told_flags() && g.unit_flags() == (kInCombat | 8));
  auto p = g.own(op::MSG_MOVE_START_FORWARD, step(1, 0, 10), 0, 0);
  CHECK(p && p->op == op::MSG_MOVE_START_FORWARD && p->body == step(1, 0, 10));
  p = g.own(op::MSG_MOVE_HEARTBEAT, step(1, 200, 11), 200'000, 0);
  CHECK(p && p->op == op::MSG_MOVE_HEARTBEAT);
  // Late is not a hole.
  p = g.own(op::MSG_MOVE_HEARTBEAT, step(1, 400, 12), 400'000, 3'000'000);
  CHECK(p && p->op == op::MSG_MOVE_HEARTBEAT);
  // A hole in time: placed. The next heartbeat must start the legs again.
  p = g.own(op::MSG_MOVE_HEARTBEAT, step(1, 1400, 14), 1'400'000, 0);
  CHECK(p && p->op == op::MSG_MOVE_TELEPORT_ACK);
  p = g.own(op::MSG_MOVE_HEARTBEAT, step(1, 1600, 15), 1'600'000, 0);
  CHECK(p && p->op == op::MSG_MOVE_START_FORWARD);
  // A jump of place: placed.
  p = g.own(op::MSG_MOVE_HEARTBEAT, step(1, 1800, 35), 1'800'000, 0);
  CHECK(p && p->op == op::MSG_MOVE_TELEPORT_ACK);
  g.own(op::MSG_MOVE_HEARTBEAT, step(1, 2000, 36), 2'000'000, 0);
  // Rooted while it runs: it stops first, where it was, and says nothing until it is free.
  Bytes root = me_and({1, 0, 0, 0});
  auto stop = g.before(op::SMSG_FORCE_MOVE_ROOT, root);
  CHECK(stop && stop->op == op::MSG_MOVE_TELEPORT_ACK);
  CHECK(!g.server(op::SMSG_FORCE_MOVE_ROOT, root, 2'000'000));
  CHECK(!g.own(op::MSG_MOVE_HEARTBEAT, step(1, 2200, 36), 2'200'000, 0));
  g.server(op::SMSG_FORCE_MOVE_UNROOT, root, 2'300'000);
  CHECK(g.own(op::MSG_MOVE_START_FORWARD, step(1, 2400, 36), 2'400'000, 0));
  // Knocked back: its own steps wait for the landing.
  g.server(op::SMSG_MOVE_KNOCK_BACK, me_and({0, 0, 0, 0}), 2'500'000);
  CHECK(!g.own(op::MSG_MOVE_HEARTBEAT, step(0x1001, 2600, 36), 2'600'000, 0));
  g.own(op::MSG_MOVE_FALL_LAND, step(0, 2700, 37), 2'700'000, 0);
  CHECK(g.own(op::MSG_MOVE_START_FORWARD, step(1, 2800, 37), 2'800'000, 0));
  // Its client tells the server that it took a teleport. That is no step.
  CHECK(!g.own(op::MSG_MOVE_TELEPORT_ACK, step(0, 0, 37), 2'900'000, 0));
  p = g.own(op::MSG_MOVE_HEARTBEAT, step(1, 3000, 38), 3'000'000, 0);
  CHECK(p && p->op == op::MSG_MOVE_HEARTBEAT);
  // Control taken and given back.
  g.server(op::SMSG_CLIENT_CONTROL_UPDATE, me_and({0}), 3'100'000);
  CHECK(!g.own(op::MSG_MOVE_HEARTBEAT, step(1, 3200, 38), 3'200'000, 0));
  CHECK(g.returns_control(op::SMSG_CLIENT_CONTROL_UPDATE, me_and({1})) == kMe);
  CHECK(!g.returns_control(op::SMSG_CLIENT_CONTROL_UPDATE, me_and({0})));
  g.server(op::SMSG_CLIENT_CONTROL_UPDATE, me_and({1}), 3'300'000);
  CHECK(g.own(op::MSG_MOVE_START_FORWARD, step(1, 3400, 38), 3'400'000, 0));
  // An update nobody understands does not end the walk for good.
  CHECK(!g.server(op::SMSG_UPDATE_OBJECT, Bytes{9, 0, 0, 0, 77}, 3'500'000));
  CHECK(g.present() && g.own(op::MSG_MOVE_HEARTBEAT, step(1, 3600, 39), 3'600'000, 0));
  Writer gone;
  gone.u64(kMe).u8(0);
  g.server(op::SMSG_DESTROY_OBJECT, gone, 3'700'000);
  CHECK(!g.present());
}

// The rest of a flight, as the server words it: where it is, the time left, the points ahead.
static Bytes flight(uint32_t points, uint32_t flags = 0x42000) {
  Writer w;
  put_guid(w.data(), kMe);
  w.u8(0).f32(10).f32(0).f32(60).u32(7).u8(0).u32(flags).u32(250).u32(points);
  for (uint32_t i = 0; i < points; ++i) w.f32(100.f * static_cast<float>(i + 1)).f32(0).f32(60);
  return w.data();
}

static void landing() {
  // No packet tells of the landing: the character walks on when the time of the path is up, and not before.
  auto walks_on = [](const Bytes& path) {
    Gait g(kMe, 1);
    g.server(op::SMSG_UPDATE_OBJECT, me_there(), 0);
    g.server(op::SMSG_MONSTER_MOVE, path, 1'000'000);
    CHECK(!g.own(op::MSG_MOVE_START_FORWARD, step(1, 0, 10), 1'100'000, 0));
    return g.own(op::MSG_MOVE_START_FORWARD, step(1, 0, 10), 1'250'000, 0).has_value();
  };
  CHECK(walks_on(flight(3)) && walks_on(flight(1, 0x2000)));
  CHECK(!walks_on(flight(3, 0xC2000)));  // A circle.
  Bytes cut = flight(3);
  cut.pop_back();
  CHECK(!walks_on(cut));
}

static void swimming() {
  // Every packet of a swimmer goes on as it is, with its depth and pitch.
  Gait g(kMe, 1);
  g.server(op::SMSG_UPDATE_OBJECT, me_there(), 0);
  uint32_t time = 0;
  float x = 10, z = 3;
  auto goes_on = [&](uint16_t op, uint32_t flags) {
    Writer w;
    put_guid(w.data(), kMe);
    w.u32(flags).u16(0).u32(time += 200).f32(x += 1).f32(20).f32(z -= .5f).f32(1);
    if (flags & moving::kSwimming) w.f32(-.4f);
    w.u32(0);
    auto p = g.own(op, w.data(), time * 1000LL, 0);
    return p && p->op == op && p->body == w.data();
  };
  // A root stops one who moves, and only such a one.
  auto stirs = [&] { return g.before(op::MSG_MOVE_ROOT, me_and({})).has_value(); };
  CHECK(goes_on(op::MSG_MOVE_START_FORWARD, 1));
  CHECK(goes_on(op::MSG_MOVE_START_SWIM, 0x200001));
  CHECK(goes_on(op::MSG_MOVE_SET_PITCH, 0x200001));
  CHECK(goes_on(op::MSG_MOVE_HEARTBEAT, 0x200001));
  CHECK(goes_on(op::MSG_MOVE_STOP, 0x200000) && !stirs());
  CHECK(goes_on(op::MSG_MOVE_START_ASCEND, 0x600000) && stirs());
  CHECK(goes_on(op::MSG_MOVE_STOP_ASCEND, 0x200000) && !stirs());
  CHECK(goes_on(op::MSG_MOVE_START_FORWARD, 0x200001));
  CHECK(goes_on(op::MSG_MOVE_STOP_SWIM, 1));
  CHECK(goes_on(op::MSG_MOVE_HEARTBEAT, 1));
  CHECK(!goes_on(op::MSG_MOVE_START_SWIM, 1));  // Without the mark of a swimmer it does not fit.
}

static void sailing() {
  Gait g(kMe, 1);
  g.server(op::SMSG_UPDATE_OBJECT, me_there(), 0);
  auto at_sea = [](uint32_t time, float x, uint32_t flags = 0x200) {
    Writer w;
    put_guid(w.data(), kMe);
    w.u32(flags).u16(0).u32(time).f32(x).f32(20).f32(3).f32(1);
    put_guid(w.data(), 0x1fc0000000000003);
    w.f32(5).f32(-7).f32(6).f32(0).u32(time).u8(0xff).u32(0);
    return w.data();
  };
  auto same = [&](const Bytes& b, int64_t at_us) {
    auto p = g.own(op::MSG_MOVE_HEARTBEAT, b, at_us, 0);
    return p && p->op == op::MSG_MOVE_HEARTBEAT && p->body == b;
  };
  CHECK(g.own(op::MSG_MOVE_START_FORWARD, step(1, 0, 10), 0, 0));
  // Every packet goes on as it is, however far the ship went since the last.
  CHECK(same(at_sea(1000, 30), 1'000'000) && same(at_sea(2000, 60), 2'000'000));
  CHECK(!g.before(op::MSG_MOVE_ROOT, me_and({})));
  // Off again: placed ashore once, then it walks.
  auto p = g.own(op::MSG_MOVE_HEARTBEAT, step(0, 2100, 62), 2'100'000, 0);
  CHECK(p && p->op == op::MSG_MOVE_TELEPORT_ACK);
  p = g.own(op::MSG_MOVE_START_FORWARD, step(1, 2200, 62), 2'200'000, 0);
  CHECK(p && p->op == op::MSG_MOVE_START_FORWARD);
}

static void letters() {
  auto j = Json::parse(R"({"a":[1,-2.5,"x\u00e9\n"],"g":"18410715276690588001","t":true,"n":null,"e":{}})");
  CHECK(j && (*j)["a"][size_t{0}].u32() == 1 && (*j)["a"][1].f32() == -2.5f && (*j)["a"][2].text == "x\xc3\xa9\n");
  CHECK(j && (*j)["g"].u64() == 18410715276690588001ull && (*j)["t"].truth() && !(*j)["n"] && !(*j)["none"]["deeper"]);
  CHECK(!Json::parse("{\"a\":1") && !Json::parse("[1,]") && !Json::parse("{} x") && !Json::parse(""));
  CHECK((from_base64("AAEC/w==") == Bytes{0, 1, 2, 255}));
}

static void people() {
  std::string why;
  auto j = Json::parse(R"({"self":{"guid":"354","characterName":"Alpha","present":true,"mapKnown":true,"positionKnown":true,
    "mapId":189,"x":1,"y":2,"z":3,"orientation":4,"raceId":1,"classId":1,"level":38,
    "appearance":{"genderKnown":true,"gender":1},"worldStates":{"1601":-3},"actionButtons":[[1,0,78],[0,0,6603]],
    "knownSpells":[78,5,78],"group":{"inGroup":true,"leaderGuid":"354","members":[
      {"guid":"7","name":"Bravo","raceId":1,"classId":5,"gender":1,"online":true,"health":0,"maxHealth":90}]}},
    "nearbyPlayers":[{"guid":"7","characterName":"Bravo","raceId":1,"classId":5,"appearance":{"genderKnown":true,"gender":0}}]})");
  auto f = read_frame(*j, 354, 0, why);
  CHECK(f && f->people.size() == 2 && f->people[1].gender == 0);  // What is seen comes before what the group says.
  CHECK(f && (*f->states)[1601] == -3 && f->spells->size() == 2 && (*f->buttons)[0][2] == 6603);
  CHECK(f && f->group && f->group->members.size() == 1 && member_stats(f->group->members[0])[6] == 5);  // Online and dead.
  CHECK(!read_frame(*j, 355, 0, why) && why == "buddy session changed");
  CHECK(f && character_list(*f).size() == 1 + 8 + 6 + 261);
  // A member of no race would crash the client: the list before it stands.
  j = Json::parse(R"({"self":{"guid":"354","present":true,"mapKnown":true,"positionKnown":true,"group":{"inGroup":true,
    "leaderGuid":"354","members":[{"guid":"7","name":"Bravo","classId":5}]}}})");
  f = read_frame(*j, 354, 0, why);
  CHECK(f && !f->group);
}

static void login() {
  LoginServer server{"0123456789ABCDEF", "127.0.0.1:18085", "Buddy Live", {}};
  Login conn(server);
  Bytes out;
  CHECK(conn.feed(Bytes{0, 8, 38}, out).empty() && out.empty());  // Half of it: wait.
  Login other(server);
  CHECK(!other.feed(Bytes{0x10, 0, 0, 0, 0}, out).empty());
  Srp6Server srp("OBSERVER", server.password);
  CHECK(!srp.check(Bytes(32, 0), Bytes(20, 0)) && !srp.check(Bytes(32, 0xff), Bytes(20, 0)));
  CHECK(!srp.check(Bytes(32, 0x11), Bytes(20, 0)));
}

// Two replies and two maps, made up here.
static void tables() {
  char folder[] = "/tmp/wb-view-test-XXXXXX";
  CHECK(mkdtemp(folder));
  setenv("WB_VIEW_DATA", folder, 1);
  std::string at = folder;
  gzFile z = gzopen((at + "/items.gz").c_str(), "wb");
  for (uint32_t entry : {25u, 26u}) {
    Bytes b = Writer().u32(8).u32(entry).u32(7).data();
    gzwrite(z, b.data(), static_cast<unsigned>(b.size()));
  }
  gzclose(z);
  FILE* f = fopen((at + "/maps.txt").c_str(), "w");
  fputs("5\tFirst Place\t38\n55\tOther: Place\n", f);
  fclose(f);
  CHECK(Reader(item_template(26)).u32() == 26 && item_template(26).size() == 8 && item_template(0).empty());
  CHECK(creature_template(3).empty());  // No such file: no answer, and no end either.
  CHECK(map_name(5) == "First Place" && map_name(55) == "Other: Place" && map_name(555) == "Unknown map (555)");
  CHECK(map_zone(5) == 38 && map_zone(55) == 0 && map_zone(555) == 0);
  unlink((at + "/items.gz").c_str());
  unlink((at + "/maps.txt").c_str());
  rmdir(folder);
}

int main() {
  tables();
  walking();
  landing();
  swimming();
  sailing();
  letters();
  people();
  login();
  CHECK(std::string(op::name(0xa9)) == "SMSG_UPDATE_OBJECT");
  CHECK(std::string(op::name(0xffff)) == "UNKNOWN");
  puts(failed ? "failed" : "all good");
  return failed != 0;
}
