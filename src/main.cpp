// wb-view: shows a WoW 3.3.5a client on this machine what a WarcraftBuddy character sees, live or from a recording.
// It takes the place of agent-wow's observer-replay and is called as that was.
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "log.h"
#include "viewer.h"

namespace {

[[noreturn]] void usage(const std::string& why) {
  fprintf(stderr,
          "%s\n"
          "usage: wb-view --observation-only --buddy-rpc-port N --buddy-session ID --buddy-guid N --buddy-name NAME\n"
          "         [--buddy-gender male|female] [--listen-ip 127.x.x.x] [--auth-port 3724] [--world-port 18085]\n"
          "         [--viewer-watch-fd N] [--trace] [--keep-open] [--hold]\n",
          why.c_str());
  exit(2);
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    std::string key = argv[i], value;
    if (key.size() < 2 || key[0] != '-') usage("unexpected argument " + key);
    key.erase(0, key[1] == '-' ? 2 : 1);
    size_t equals = key.find('=');
    bool given = equals != std::string::npos;
    if (given) {
      value = key.substr(equals + 1);
      key.resize(equals);
    }
    // Logging the packets' names, staying in the world and showing nothing but the observation: all it can do, or
    // all it has to be told.
    if (key == "trace" || key == "keep-open" || key == "observation-only" || key == "hold") {
      bool yes = !given || value == "true" || value == "1";
      if (key == "trace") opt.trace = yes;
      if (key == "hold") opt.hold = yes;
      continue;
    }
    if (!given) {
      if (++i == argc) usage("--" + key + " needs a value");
      value = argv[i];
    }
    auto number = [&](long long least, long long most) {
      char* end = nullptr;
      long long v = strtoll(value.c_str(), &end, 10);
      if (value.empty() || *end || v < least || v > most) usage("--" + key + ": not a number that fits: " + value);
      return v;
    };
    if (key == "buddy-name") opt.name = value;
    else if (key == "buddy-guid") opt.guid = static_cast<uint64_t>(number(1, (1LL << 48) - 1));
    else if (key == "buddy-session") opt.session = value;
    else if (key == "buddy-rpc-port") opt.rpc_port = static_cast<int>(number(1, 65535));
    else if (key == "buddy-gender" && (value == "male" || value == "female")) opt.gender = value == "female";
    else if (key == "listen-ip") opt.listen_ip = value;
    else if (key == "auth-port") opt.auth_port = static_cast<int>(number(0, 65535));
    else if (key == "world-port") opt.world_port = static_cast<int>(number(0, 65535));
    else if (key == "viewer-watch-fd") opt.watch_fd = static_cast<int>(number(3, INT_MAX));
    else usage("unknown: --" + key + " " + value);
  }
  if (!opt.guid || !opt.rpc_port || opt.session.empty() || opt.name.empty())
    usage("the source's port, its session, the character's GUID and name are needed");
  open_notes(opt.name + " " + std::to_string(opt.guid));
  return Viewer(opt).run();
}
