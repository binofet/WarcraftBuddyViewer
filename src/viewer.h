// One take: a login server and a world server for one WoW client on this machine, which shows it what the watched
// character's own client was told.
#pragma once
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>

#include "crypto.h"
#include "frame.h"
#include "gait.h"
#include "login.h"
#include "source.h"

// How often the source is asked who and where, and how far the picture runs behind the packets, so that their spacing
// survives the way here. Both as agent-wow had them (live.go, follow.go); the recorder's clock counts on the first.
inline constexpr int64_t kSampleUs = 250'000;
inline constexpr int64_t kDelayUs = 250'000;

struct Options {
  std::string name;
  uint64_t guid = 0;
  std::string session;
  int rpc_port = 0;
  uint8_t gender = 0;
  std::string listen_ip = "127.0.0.1";
  int auth_port = 3724, world_port = 18085;
  int watch_fd = -1;
  bool trace = false;
  bool hold = false;  // The client outlives its source.
};

class Viewer {
 public:
  explicit Viewer(const Options& options);
  ~Viewer();
  int run();  // The exit code.

 private:
  // The source.
  enum class For { Start, List, Enter, Beside };
  void sample(For what);
  void on_sample_step();
  void on_sample(const Frame& frame);
  void ask_packets(bool start);
  void on_packets();

  // The next character, in the same client. A line on standard input asks for it:
  // {"next": {"port": N, "characterGuid": "...", "sessionId": "...", "name": "...", "gender": "male"}}
  // The old one plays on until the new source has shown whom it was asked for. Then the client is logged out to its
  // character list, and all goes on as at the start.
  // With --hold the old one's source may end before there is an order: the client then waits, with the last picture or
  // at its character list, and is never told why.
  void read_orders();
  void take_order(const std::string& line);
  void on_next_step();
  void refuse_next(const std::string& why);
  void accept_next();
  void leave();
  void arrive();
  void hear(ByteView body);
  void calm(uint64_t guid);
  void fight_on();  // In the new world, without a login.

  // The client.
  bool listen_here();
  void accept_login();
  void accept_world();
  void read_world();
  void flush_world();
  void on_auth(ByteView body);
  void let_in();
  void on_client(uint32_t op, ByteView body);
  void send(uint16_t op, ByteView body);
  void send_then_take_control(uint16_t op, ByteView body, uint64_t mover);
  void put(uint16_t op, ByteView body);
  void trace_out(uint16_t op);

  // The picture.
  void enter(const Frame& frame);
  void attach();
  void beside(const Frame& frame);
  void land();
  void relay(uint16_t op, ByteView body, bool own, int64_t at_us, int64_t late_us);
  void play();
  void learn(const Frame& frame);
  void send_group(const Group& group);
  void answer_invitation();
  Bytes understood(ByteView body) const;  // Speech as this character hears it. Empty: as it is.
  void send_states(const Frame& frame);

  // Its questions.
  using Key = std::pair<uint16_t, uint64_t>;  // The answer's opcode, and about whom or what.
  static Key asked(uint32_t op, ByteView body);
  static Key told(uint16_t op, ByteView body);
  bool answer(uint32_t op, ByteView body);
  const Pet* pet_of(uint64_t guid) const;
  std::string own_name(const Pet& pet, uint32_t number) const;
  void name_pets(const Frame& frame);

  void lose(const std::string& why);  // The source.
  void end_source(const std::string& why);
  void forget_source();
  void tell_held();
  void finish(const std::string& why);

  Options opt_;
  int login_fd_ = -1, world_fd_ = -1, life_fd_ = -1, client_fd_ = -1;
  LoginServer login_;
  struct LoginConn {
    int fd;
    Login login;
    Bytes out;
  };
  std::vector<std::unique_ptr<LoginConn>> logins_;

  Rpc sampling_, feeding_, asking_;  // The last one asks a source that is to come.
  struct Next {
    int port = 0, step = 0;
    uint64_t guid = 0;
    uint8_t gender = 0;
    std::string session, name;
    bool transfer = false;
    Pose pose;
  };
  std::optional<Next> next_;
  bool orders_ = true;
  std::string order_;
  bool told_name_ = false, told_frames_ = false;  // By the client, of the one on screen.
  bool calm_ = false;       // It is shown out of combat until the client has set its frames up.
  bool moved_ = false;      // The one on screen came without a login.
  bool switching_ = false;  // From the yes to an order until the new character is on screen.
  int switches_ = 0;
  std::string held_;       // Why there is no source, while the client waits for the next.
  bool attached_ = false;  // Somebody has been on screen.
  bool listed_ = false;    // Since its last logout the client has asked for its characters.
  bool at_list_ = false;   // The order found it at its character list.
  int sample_step_ = 0;
  For sample_for_ = For::Start;
  std::deque<For> sample_next_;
  std::optional<For> sample_again_;  // It did not show the character: once more at the next tick.
  Json sample_;
  int64_t sample_began_ns_ = 0, next_sample_us_ = 0;
  Frame frame_;  // The last sample.

  enum class Stage { Auth, Select, Moving, Entering, Picture, Live, Leaving };
  Stage stage_ = Stage::Auth;
  uint32_t auth_seed_ = 0;
  int64_t let_in_us_ = INT64_MAX;  // When it is told that it may enter.
  Bytes addons_;                   // And what of its add-ons.
  std::optional<Rc4> to_client_, from_client_;
  Bytes in_, out_;
  size_t in_clear_ = 0;  // Bytes at the front of in_ already deciphered.
  int64_t stuck_since_us_ = 0;

  std::optional<Gait> gait_;
  bool created_ = false, own_steps_ = false, gliding_ = false;
  int64_t frame_us_ = 0;  // When the newest sample came.
  int64_t began_us_ = 0;
  int64_t clock_us_ = INT64_MAX;  // From the source's clock to ours, by its quickest answer.
  struct Row {
    int64_t at_us;
    uint16_t op;
    bool own;
    Bytes body;
  };
  std::deque<Row> rows_;
  uint64_t number_ = 0;
  int64_t last_due_us_ = INT64_MIN, next_ask_us_ = INT64_MAX;

  std::map<uint64_t, Person> people_;
  std::map<uint64_t, Pet> pets_;                       // Every one a sample held, gone or not.
  std::map<uint32_t, std::string> pet_names_;          // By number: the server's own answers, as they came by.
  struct PetTold {  // What the client was told last.
    std::string name;
    uint32_t date = 0;
    bool renamed = false;
  };
  std::map<uint64_t, PetTold> pet_told_;
  std::map<Key, Bytes> answers_;                       // Of the server's, as they came by.
  std::map<Key, std::pair<uint32_t, Bytes>> open_;     // Asked and not answered yet.
  std::set<Key> no_template_;
  std::optional<std::vector<uint32_t>> spells_;        // What the client has been told.
  std::map<uint32_t, int32_t> states_;
  bool scored_ = false;  // The client knows whose score to draw.
  std::optional<std::map<uint32_t, int32_t>> states_seen_;
  std::optional<Group> group_;
  bool summoned_ = false;  // Asked on screen to come, and not gone yet.
  std::optional<std::string> invited_by_;  // Asked on screen to join a group, and not answered yet.
  uint32_t group_counter_ = 0, walk_number_ = 1u << 24, walk_order_ = 0;

  struct {
    uint64_t packets = 0, own = 0, refused = 0, unknown = 0, gaps = 0;
    int64_t latest_us = 0, stuck_us = 0;
    size_t waiting = 0, asked = 0;
  } seen_;
  std::string lost_;
  bool over_ = false;
};
