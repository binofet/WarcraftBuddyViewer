#include "viewer.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstring>

#include "log.h"
#include "opcodes.h"
#include "templates.h"

namespace {

const std::string kStopped = "live buddy feed stopped: ";
// An answer in the same millisecond as the client's proof can come before the client has its header cipher on. It then
// waits for ever, and saying it again does not help. Counted with the real client on 26 December 2026: 4 of 90 logins hung
// when answered at once, none of 296 with this wait.
constexpr int64_t kLetInUs = 100'000;
constexpr uint8_t kLoginFailed = 0x51;  // ResponseCodes: CHAR_LOGIN_FAILED.

// Login, the session and map entry belong to this server, whatever the source lets through. All else passes.
bool ours(uint16_t op) {
  switch (op) {
    case op::SMSG_AUTH_CHALLENGE:
    case op::SMSG_AUTH_RESPONSE:
    case op::SMSG_AUTH_SRP6_RESPONSE:
    case op::SMSG_WARDEN_DATA:
    case op::SMSG_REDIRECT_CLIENT:
    case op::SMSG_ADDON_INFO:
    case op::SMSG_CLIENTCACHE_VERSION:
    case op::SMSG_CHAR_ENUM:
    case op::SMSG_UPDATE_ACCOUNT_DATA:
    case op::SMSG_ACCOUNT_DATA_TIMES:
    case op::SMSG_PONG:
    case op::SMSG_TIME_SYNC_REQ:
    case op::SMSG_LOGOUT_RESPONSE:
    case op::SMSG_LOGOUT_COMPLETE:
    case op::SMSG_LOGOUT_CANCEL_ACK:
    case op::SMSG_TRIGGER_CINEMATIC:
    case op::SMSG_TRIGGER_MOVIE:
    case op::SMSG_LOGIN_VERIFY_WORLD:
    case op::SMSG_TRANSFER_PENDING:
    case op::SMSG_NEW_WORLD: return true;
    default: return false;
  }
}

std::string address_of(int fd) {
  sockaddr_in at{};
  socklen_t size = sizeof at;
  getsockname(fd, reinterpret_cast<sockaddr*>(&at), &size);
  char text[INET_ADDRSTRLEN];
  inet_ntop(AF_INET, &at.sin_addr, text, sizeof text);
  return std::string(text) + ":" + std::to_string(ntohs(at.sin_port));
}

int listen_at(const std::string& ip, int port) {
  sockaddr_in at{};
  at.sin_family = AF_INET;
  at.sin_port = htons(static_cast<uint16_t>(port));
  if (inet_pton(AF_INET, ip.c_str(), &at.sin_addr) != 1 || ntohl(at.sin_addr.s_addr) >> 24 != 127) {
    errno = EADDRNOTAVAIL;  // This machine only.
    return -1;
  }
  int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  if (bind(fd, reinterpret_cast<sockaddr*>(&at), sizeof at) != 0 || listen(fd, SOMAXCONN) != 0) {
    int why = errno;
    close(fd);
    errno = why;
    return -1;
  }
  return fd;
}

int accept_at(int listener) {
  int fd = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC), one = 1;
  if (fd >= 0) setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  return fd;
}

// Sends what goes. False: the other side is gone.
bool drain(int fd, Bytes& out) {
  size_t at = 0;
  while (at < out.size()) {
    ssize_t n = ::send(fd, out.data() + at, out.size() - at, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN) break;
      return false;
    }
    at += static_cast<size_t>(n);
  }
  out.erase(out.begin(), out.begin() + static_cast<ptrdiff_t>(at));
  return true;
}

// Takes what is there. False: the other side is gone.
bool fill(int fd, Bytes& in) {
  uint8_t part[1 << 14];
  for (;;) {
    ssize_t n = recv(fd, part, sizeof part, 0);
    if (n > 0) {
      in.insert(in.end(), part, part + n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    return n < 0 && errno == EAGAIN;
  }
}

std::string random_hex(size_t bytes) {
  Bytes raw(bytes);
  random_bytes(raw.data(), raw.size());
  std::string text;
  for (uint8_t b : raw)
    for (int nibble : {b >> 4, b & 15}) text += "0123456789ABCDEF"[nibble];
  return text;
}

// What the client asks at the world's door: which of its add-ons may run. All may.
Bytes addon_reply(ByteView body) {
  Writer w;
  Reader head{body};
  if (uint32_t size = head.u32(); head.ok() && size) {
    Bytes list = unzip(body.subspan(4), size);
    Reader r{list};
    for (uint32_t left = r.u32(); left; --left) {
      r.cstr();
      r.skip(1 + 4 + 4);
      if (!r.ok()) {
        note("the client's list of add-ons ends early");
        break;
      }
      w.u8(2).u8(0).u8(0);  // Enabled, no key of its own, no address.
    }
  }
  w.u32(0);  // None is banned.
  return w.data();
}

}  // namespace

Viewer::Viewer(const Options& options) : opt_(options), sampling_(options.rpc_port), feeding_(options.rpc_port), asking_(0) {
  signal(SIGPIPE, SIG_IGN);
}

Viewer::~Viewer() {
  // The recorder takes this event for the proof that the client is still ours. It goes before the connection does.
  for (int fd : {life_fd_, client_fd_, world_fd_, login_fd_})
    if (fd >= 0) close(fd);
  for (auto& c : logins_) close(c->fd);
}

void Viewer::finish(const std::string& why) {
  if (over_) return;
  over_ = true;
  if (switching_) log_line("Next character %s lost: %s", (next_ ? next_->name : opt_.name).c_str(), why.c_str());
  log_line("%s", why.c_str());
  note("%s", why.c_str());
  note("packets %llu, own steps %llu, ours and left out %llu, unknown and passed on %llu, numbers skipped %llu",
       static_cast<unsigned long long>(seen_.packets), static_cast<unsigned long long>(seen_.own),
       static_cast<unsigned long long>(seen_.refused), static_cast<unsigned long long>(seen_.unknown),
       static_cast<unsigned long long>(seen_.gaps));
  note("%d switches; largest: packet late by %.1f ms, client not reading for %.1f ms with %zu bytes waiting, %zu questions open, "
       "%zu answers kept, sample %zu bytes, packet reply %zu bytes",
       switches_, static_cast<double>(seen_.latest_us) / 1000, static_cast<double>(seen_.stuck_us) / 1000, seen_.waiting,
       seen_.asked, answers_.size(), sampling_.largest(), feeding_.largest());
}

// The source is no more. The client can wait for the next one, if somebody is there to name it.
void Viewer::end_source(const std::string& why) {
  if (!opt_.hold || !attached_ || !orders_) return finish(why);
  if (switching_) log_line("Next character %s lost: %s", opt_.name.c_str(), why.c_str());
  switching_ = false;
  held_ = why.starts_with(kStopped) ? why.substr(kStopped.size()) : why;
  forget_source();
  sampling_.move_to(0);
  feeding_.move_to(0);
  if (stage_ == Stage::Live) {
    land();  // Else it would run on, with the last step it was told of.
  } else if (stage_ == Stage::Entering && !moved_) {
    // It waits behind its loading screen for a world. Back to the list.
    stage_ = Stage::Select;
    send(op::SMSG_CHARACTER_LOGIN_FAILED, Writer().u8(kLoginFailed));
  }
  tell_held();
}

void Viewer::tell_held() {
  log_line("Holding: %s", held_.c_str());
  note("step: holding, %s", held_.c_str());
}

// What was asked of it, and what it said and nobody has seen.
void Viewer::forget_source() {
  rows_.clear();
  lost_.clear();
  sample_step_ = 0;
  sample_next_.clear();
  sample_again_.reset();
  next_ask_us_ = INT64_MAX;
}

// What is already here is still shown.
void Viewer::lose(const std::string& why) {
  if (lost_.empty()) lost_ = why;
  sample_step_ = 0;
  next_ask_us_ = INT64_MAX;
}

bool Viewer::listen_here() {
  login_fd_ = listen_at(opt_.listen_ip, opt_.auth_port);
  if (login_fd_ < 0) {
    finish("login listener: " + std::string(strerror(errno)));
    return false;
  }
  world_fd_ = listen_at(opt_.listen_ip, opt_.world_port);
  if (world_fd_ < 0) {
    finish("playback listener: " + std::string(strerror(errno)));
    return false;
  }
  login_.password = random_hex(8);
  login_.realm_address = address_of(world_fd_);
  login_.realm_name = "Buddy Live";  // The recorder's client template picks the realm by this name.
  print_line("Loopback login %s, playback %s\nAccount %s, one-run password %s", address_of(login_fd_).c_str(),
             login_.realm_address.c_str(), kAccount, login_.password.c_str());
  return true;
}

int Viewer::run() {
  sample(For::Start);
  while (!over_) {
    std::vector<pollfd> fds;
    auto watch = [&](int fd, int events) {
      if (fd >= 0) fds.push_back({fd, static_cast<short>(events), 0});
      return fd >= 0 ? fds.size() - 1 : SIZE_MAX;
    };
    size_t login_at = watch(login_fd_, POLLIN), world_at = watch(client_fd_ < 0 ? world_fd_ : -1, POLLIN),
           client_at = watch(client_fd_, POLLIN | (out_.empty() ? 0 : POLLOUT));
    watch(sampling_.fd(), sampling_.events());
    watch(feeding_.fd(), feeding_.events());
    watch(asking_.fd(), asking_.events());
    size_t orders_at = watch(orders_ ? STDIN_FILENO : -1, POLLIN);
    size_t logins_from = fds.size(), logins_before = logins_.size();
    for (auto& c : logins_) watch(c->fd, POLLIN | (c->out.empty() ? 0 : POLLOUT));

    int64_t now = mono_us(), wake = INT64_MAX;
    if ((stage_ == Stage::Live && lost_.empty() && held_.empty()) || sample_again_)
      if (!sampling_.busy()) wake = std::min(wake, next_sample_us_);
    if (!feeding_.busy()) wake = std::min(wake, next_ask_us_);
    wake = std::min(wake, let_in_us_);
    if (!rows_.empty() && out_.empty() && stage_ == Stage::Live)
      wake = std::min(wake, std::max(last_due_us_, clock_us_ + rows_.front().at_us + kDelayUs));
    timespec wait{}, *limit = nullptr;
    if (wake != INT64_MAX) {
      int64_t left = std::max<int64_t>(0, wake - now);
      wait = {left / 1'000'000, left % 1'000'000 * 1000};
      limit = &wait;
    }
    if (sampling_.busy() && sampling_.fd() < 0) limit = &(wait = {});  // It failed at once.
    if (feeding_.busy() && feeding_.fd() < 0) limit = &(wait = {});
    if (asking_.busy() && asking_.fd() < 0) limit = &(wait = {});
    ppoll(fds.data(), fds.size(), limit, nullptr);
    auto ready = [&](size_t i) { return i != SIZE_MAX && fds[i].revents; };

    if (ready(orders_at)) read_orders();
    if (ready(login_at)) accept_login();
    for (size_t i = 0; i < logins_before; ++i) {
      if (!ready(logins_from + i)) continue;
      LoginConn& c = *logins_[i];
      Bytes in;
      bool open = fill(c.fd, in);
      std::string why = c.login.feed(in, c.out);
      open = drain(c.fd, c.out) && open;
      if (!why.empty()) log_line("viewer connection: %s", why.c_str());
      if (open && why.empty()) continue;
      close(c.fd);
      c.fd = -1;
    }
    std::erase_if(logins_, [](const auto& c) { return c->fd < 0; });
    if (ready(world_at)) accept_world();
    if (ready(client_at) && !over_) {
      if (fds[client_at].revents & POLLOUT) flush_world();
      if (fds[client_at].revents & ~POLLOUT) read_world();
    }
    if (over_) break;
    if (sampling_.busy() && sampling_.step()) on_sample_step();
    if (over_) break;
    if (feeding_.busy() && feeding_.step()) on_packets();
    if (over_) break;
    if (asking_.busy() && asking_.step()) on_next_step();
    if (over_) break;

    now = mono_us();
    if (!sampling_.busy() && now >= next_sample_us_) {
      if (sample_again_) {
        For what = *sample_again_;
        sample_again_.reset();
        sample(what);
      } else if (stage_ == Stage::Live && lost_.empty() && held_.empty()) {
        next_sample_us_ = std::max(next_sample_us_ + kSampleUs, now);
        sample(For::Beside);
      }
    }
    if (!feeding_.busy() && now >= next_ask_us_) ask_packets(false);
    if (now >= let_in_us_) let_in();
    if (stage_ == Stage::Live) play();
    if (stage_ == Stage::Leaving && out_.empty()) leave();
    // While another is asked for, its answer decides whether this was the end.
    if (!lost_.empty() && !next_ && (rows_.empty() || stage_ != Stage::Live)) end_source(lost_);
    if (!held_.empty() && !orders_ && !next_) finish(kStopped + held_);  // Nobody can ask for another any more.
  }
  return 1;  // A take has no good end of its own: the recorder stops it, or something was lost.
}

// ---- The source ----

void Viewer::sample(For what) {
  if (sample_step_) {
    sample_next_.push_back(what);
    return;
  }
  sample_for_ = what;
  sample_began_ns_ = wall_ns();
  sample_step_ = 1;
  sampling_.ask("session.describe", "{}");
}

// Who answers is asked before and after each sample: a port can be taken over by another reader.
void Viewer::on_sample_step() {
  std::string why;
  auto reply = sampling_.take(why);
  if (!reply) return lose(kStopped + why);
  if (sample_step_ == 2) {
    sample_ = std::move(*reply);
    sample_step_ = 3;
    return sampling_.ask("session.describe", "{}");
  }
  if ((*reply)["characterGuid"].u64() != opt_.guid || (*reply)["sessionId"].text != opt_.session ||
      !(*reply)["observationOnly"].truth())
    return end_source(kStopped + "buddy session changed");
  if (!(*reply)["packets"].truth())
    return end_source(kStopped + "the watched character's client is too old, it does not pass on the server's packets");
  if (sample_step_ == 1) {
    sample_step_ = 2;
    return sampling_.ask("buddy-world.snapshot", "{}");
  }
  sample_step_ = 0;
  auto frame = read_frame(sample_, opt_.guid, opt_.gender, why);
  if (frame) {
    on_sample(*frame);
  } else {
    note("sample left out: %s", why.c_str());
    if (sample_for_ != For::Beside) {
      sample_again_ = sample_for_;
      next_sample_us_ = mono_us() + kSampleUs;
      return;
    }
  }
  if (!over_ && !sample_next_.empty()) {
    For next = sample_next_.front();
    sample_next_.pop_front();
    sample(next);
  }
}

void Viewer::on_sample(const Frame& frame) {
  switch (sample_for_) {
    case For::Start:
      frame_ = frame, frame_us_ = mono_us();
      if (!frame.self.known()) return finish("buddy has no current race or class for the viewer avatar");
      listen_here();
      break;
    case For::List:
      frame_ = frame, frame_us_ = mono_us();
      send(op::SMSG_CHAR_ENUM, character_list(frame));
      note("step: told its characters");
      break;
    case For::Enter: enter(frame); break;
    case For::Beside: beside(frame); break;
  }
}

void Viewer::ask_packets(bool start) {
  next_ask_us_ = INT64_MAX;
  feeding_.ask("buddy-world.packets", start ? R"({"start":true})" : R"({"start":false})");
}

void Viewer::on_packets() {
  std::string why;
  auto reply = feeding_.take(why);
  if (!reply) return lose(kStopped + why);
  int64_t now = mono_us();
  // Source and viewer share this machine's clock, but an answer takes its time. The quickest one knows best.
  if (const Json& at = (*reply)["nowMs"]) clock_us_ = std::min(clock_us_, now - at.i64() * 1000);
  for (const Json& row : (*reply)["rows"].items) {
    if (uint64_t n = row["n"].u64()) {
      if (n != number_ + 1) {
        if (!seen_.gaps++) note("packet %llu came after %llu", static_cast<unsigned long long>(n), static_cast<unsigned long long>(number_));
      }
      number_ = n;
    }
    auto code = static_cast<uint16_t>(row["opcode"].u32());
    bool own = row["client"].truth();
    Bytes body = from_base64(row["payload"].text);
    int64_t at = row["atMs"].i64();
    if (stage_ == Stage::Picture && at == 0) relay(code, body, own, 0, 0);  // The starting picture has no pace.
    else rows_.push_back({at * 1000, code, own, std::move(body)});
    if (over_) return;
  }
  if (stage_ == Stage::Picture) {
    if ((*reply)["more"].truth()) return ask_packets(false);
    attach();
  }
  // Half the delay for the next answer to be asked for, half for it to come.
  next_ask_us_ = now + kDelayUs / 2;
}

// ---- The next character ----

void Viewer::read_orders() {
  char part[1 << 12];
  ssize_t n = read(STDIN_FILENO, part, sizeof part);
  if (n < 0 && (errno == EINTR || errno == EAGAIN)) return;
  if (n <= 0) {
    orders_ = false;  // Nobody will ask for another.
    return;
  }
  order_.append(part, static_cast<size_t>(n));
  for (size_t end; (end = order_.find('\n')) != std::string::npos;) {
    std::string line = order_.substr(0, end);
    order_.erase(0, end + 1);
    take_order(line);
  }
}

void Viewer::take_order(const std::string& line) {
  // One at a time, and the last word counts.
  if (next_) refuse_next("another order came");
  auto order = Json::parse(line);
  const Json none;
  const Json& to = order ? (*order)["next"] : none;
  Next next;
  next.guid = to["characterGuid"].u64();
  next.session = to["sessionId"].text;
  next.name = to["name"].text.empty() ? opt_.name : to["name"].text;
  next.transfer = to["way"].text == "transfer";
  next.gender = to["gender"].text.empty() ? opt_.gender : to["gender"].text == "female";
  // The name goes into lines that others read one by one.
  const std::string& way = to["way"].text;
  bool known_way = way.empty() || way == "logout" || next.transfer;
  bool plain = std::none_of(next.name.begin(), next.name.end(), [](char c) { return static_cast<uint8_t>(c) < ' '; });
  if (!plain) next.name = opt_.name;
  next_ = next;
  uint64_t port = to["port"].u64();
  if (!plain || !known_way || !next.guid || next.session.empty() || !port || port > 65535) return refuse_next("the order is not complete");
  if (stage_ != Stage::Live && held_.empty()) return refuse_next("nobody is on screen yet");
  if (stage_ != Stage::Live && next.transfer) return refuse_next("the client is not in the world, only the way by logout is open");
  note("step: asked for the next character, %s %llu", next.name.c_str(), static_cast<unsigned long long>(next.guid));
  next_->port = static_cast<int>(port);
  next_->step = 1;
  asking_.move_to(next_->port);
  asking_.ask("session.describe", "{}");
}

void Viewer::refuse_next(const std::string& why) {
  log_line("Next character %s refused: %s", next_->name.c_str(), why.c_str());
  note("Next character %s refused: %s", next_->name.c_str(), why.c_str());
  next_.reset();
  asking_.move_to(0);
  if (!held_.empty()) tell_held();
}

void Viewer::on_next_step() {
  std::string why;
  auto reply = asking_.take(why);
  if (!next_) return;
  if (!reply) return refuse_next(why);
  if (next_->step == 1) {
    if ((*reply)["characterGuid"].u64() != next_->guid) return refuse_next("the source shows another character");
    if ((*reply)["sessionId"].text != next_->session) return refuse_next("the source has another session");
    if (!(*reply)["observationOnly"].truth()) return refuse_next("the source is not for observation only");
    if (!(*reply)["packets"].truth()) return refuse_next("the source has no packets");
    next_->step = 2;
    return asking_.ask("buddy-world.snapshot", "{}");
  }
  auto frame = read_frame(*reply, next_->guid, next_->gender, why);
  if (!frame) return refuse_next(why);
  if (!frame->self.known()) return refuse_next("it has no race or class yet");
  next_->pose = frame->pose;
  accept_next();
}

// From here on nothing of the old source is asked for or played. What is on its way to the client still arrives.
void Viewer::accept_next() {
  log_line("Next character %s accepted", next_->name.c_str());
  note("step: accepted, %zu packets of the old one not played, %zu bytes still on their way", rows_.size(), out_.size());
  switching_ = true;
  at_list_ = stage_ == Stage::Select;
  stage_ = Stage::Leaving;
  held_.clear();
  forget_source();
  sampling_.move_to(next_->port);
  feeding_.move_to(next_->port);
}

// The client has everything of the old one's. It keeps names and other answers over a logout, and so do we.
void Viewer::leave() {
  log_line("Left %s", opt_.name.c_str());
  note("step: left %s; switch %d, %zu answers and %zu people kept, %zu questions open", opt_.name.c_str(), ++switches_,
       answers_.size(), people_.size(), open_.size());
  const uint64_t old = opt_.guid;
  opt_.name = next_->name;
  opt_.guid = next_->guid;
  opt_.session = next_->session;
  opt_.gender = next_->gender;
  opt_.rpc_port = next_->port;
  moved_ = next_->transfer;
  if (moved_ && gait_) calm(old);
  calm_ = moved_;
  told_name_ = told_frames_ = false;
  Pose to = next_->pose;
  next_.reset();
  notes_about(opt_.name + " " + std::to_string(opt_.guid));
  number_ = 0;
  clock_us_ = INT64_MAX;
  last_due_us_ = INT64_MIN;
  if (moved_ && summoned_) send(op::SMSG_SUMMON_CANCEL, {});
  created_ = own_steps_ = gliding_ = summoned_ = false;
  gait_.reset();
  spells_.reset();
  states_.clear();
  scored_ = false;
  states_seen_.reset();
  if (moved_) {
    // Out of the old one's group now, while nobody looks: the client writes a line for each member.
    if (group_) send_group(Group{});
    answer_invitation();  // The next one was not asked. A logout closes the question by itself.
    stage_ = Stage::Moving;
    send(op::SMSG_TRANSFER_PENDING, Writer().u32(to.map));
    send(op::SMSG_NEW_WORLD, Writer().u32(to.map).f32(to.x).f32(to.y).f32(to.z).f32(to.o));
    return;
  }
  group_.reset();
  invited_by_.reset();
  stage_ = Stage::Select;
  if (at_list_) {
    if (listed_) sample(For::List);  // It has asked already.
    return;
  }
  listed_ = false;
  send(op::SMSG_LOGOUT_COMPLETE, {});
}

// ---- The client ----

void Viewer::accept_login() {
  for (int fd; (fd = accept_at(login_fd_)) >= 0;) {
    note("step: a client at the login door");
    logins_.push_back(std::make_unique<LoginConn>(LoginConn{fd, Login(login_), {}}));
  }
}

void Viewer::accept_world() {
  client_fd_ = accept_at(world_fd_);
  if (client_fd_ < 0) return;
  note("step: the client at the world's door");
  if (opt_.watch_fd >= 0) {
    // The recorder looks at this set at any time: 1, the client is ours; 2, another one knocks; 3, ours has gone.
    // There is one client a take, so nobody ever accepts the second.
    life_fd_ = eventfd(1, EFD_CLOEXEC | EFD_NONBLOCK);
    auto add = [&](int fd, int tag, uint32_t events) {
      epoll_event e{};
      e.events = events;
      e.data.fd = tag;
      return epoll_ctl(opt_.watch_fd, EPOLL_CTL_ADD, fd, &e) == 0;
    };
    if (!add(world_fd_, 2, EPOLLIN) || !add(client_fd_, 3, EPOLLRDHUP) || !add(life_fd_, 1, EPOLLIN))
      return finish("viewer watch: " + std::string(strerror(errno)));
  }
  random_bytes(reinterpret_cast<uint8_t*>(&auth_seed_), sizeof auth_seed_);
  uint8_t more[32];
  random_bytes(more, sizeof more);
  send(op::SMSG_AUTH_CHALLENGE, Writer().u32(1).u32(auth_seed_).bytes(more));
}

void Viewer::read_world() {
  bool open = fill(client_fd_, in_);
  constexpr size_t kHeader = 6;
  size_t at = 0;
  while (!over_ && in_.size() - at >= kHeader) {
    if (!in_clear_ && from_client_) from_client_->apply(in_.data() + at, kHeader);
    in_clear_ = kHeader;
    size_t size = static_cast<size_t>(in_[at] << 8 | in_[at + 1]) + 2;
    if (size < kHeader) return finish("invalid local viewer packet size");
    if (in_.size() - at < size) break;
    uint32_t op;
    memcpy(&op, in_.data() + at + 2, 4);
    if (opt_.trace) log_line("viewer → replay %s (0x%x)", op::name(op), op);
    ByteView body{in_.data() + at + kHeader, size - kHeader};
    if (stage_ == Stage::Auth) on_auth(body);
    else on_client(op, body);
    at += size;
    in_clear_ = 0;
  }
  in_.erase(in_.begin(), in_.begin() + static_cast<ptrdiff_t>(at));
  if (!open) finish("live buddy feed stopped: the client has gone");
}

void Viewer::flush_world() {
  if (out_.empty() || client_fd_ < 0) return;
  int64_t now = mono_us();
  if (!drain(client_fd_, out_)) return finish("live buddy feed stopped: the client has gone");
  if (out_.empty()) {
    if (stuck_since_us_) seen_.stuck_us = std::max(seen_.stuck_us, now - stuck_since_us_);
    stuck_since_us_ = 0;
  } else {
    if (!stuck_since_us_) stuck_since_us_ = now;
    seen_.waiting = std::max(seen_.waiting, out_.size());
  }
}

void Viewer::trace_out(uint16_t op) {
  if (opt_.trace) log_line("replay → viewer %s (0x%x)", op::name(op), unsigned{op});
}

void Viewer::put(uint16_t op, ByteView body) {
  size_t size = body.size() + 2;
  if (size > 0x7fffff) {  // The header has no room for a longer one.
    note("%s of %zu bytes cannot be sent", op::name(op), body.size());
    return;
  }
  uint8_t header[5];
  size_t n = 0;
  if (size > 0x7fff) header[n++] = static_cast<uint8_t>(0x80 | size >> 16);
  header[n++] = static_cast<uint8_t>(size >> 8);
  header[n++] = static_cast<uint8_t>(size);
  header[n++] = static_cast<uint8_t>(op);
  header[n++] = static_cast<uint8_t>(op >> 8);
  if (to_client_) to_client_->apply(header, n);
  out_.insert(out_.end(), header, header + n);
  out_.insert(out_.end(), body.begin(), body.end());
}

void Viewer::send(uint16_t op, ByteView body) {
  trace_out(op);
  put(op, body);
  flush_world();
  open_.erase(told(op, body));
}

// Some packets hand the keys to the client. It gives them back in the same breath, or it would begin to walk itself.
void Viewer::send_then_take_control(uint16_t op, ByteView body, uint64_t mover) {
  trace_out(op);
  if (opt_.trace) log_line("replay → viewer SMSG_CLIENT_CONTROL_UPDATE (local input off)");
  put(op, body);
  // A summons is answered by going there. The client closes the question only at a click, or when told.
  if (summoned_ && op == op::MSG_MOVE_TELEPORT_ACK && mover == opt_.guid) {
    summoned_ = false;
    put(op::SMSG_SUMMON_CANCEL, {});
  }
  Bytes off = packed_guid(mover);
  off.push_back(0);
  put(op::SMSG_CLIENT_CONTROL_UPDATE, off);
  flush_world();
}

void Viewer::on_auth(ByteView body) {
  Reader r{body};
  uint32_t build = r.u32();
  r.u32();
  std::string_view account = r.cstr();
  r.skip(4);
  ByteView seed = r.take(4);
  r.skip(20);
  ByteView proof = r.take(20);
  if (!r.ok() || build != kBuild || account != kAccount) return finish("unexpected playback world authentication");
  if (!login_.key) return finish("observer must authenticate with the local login port");
  const uint8_t zero[4] = {};
  if (!same_bytes(proof, sha1({view(account), zero, seed, Writer().u32(auth_seed_), *login_.key})))
    return finish("invalid playback world proof");
  to_client_ = header_cipher(*login_.key, true);
  from_client_ = header_cipher(*login_.key, false);
  stage_ = Stage::Select;
  note("step: let into the world, now to choose a character");
  addons_ = addon_reply(body.subspan(body.size() - r.remaining()));
  let_in_us_ = mono_us() + kLetInUs;
}

void Viewer::let_in() {
  let_in_us_ = INT64_MAX;
  send(op::SMSG_AUTH_RESPONSE, Writer().u8(0x0c).zeros(9).u8(2));  // Let in, no billing, Wrath of the Lich King.
  send(op::SMSG_ADDON_INFO, addons_);
  send(op::SMSG_CLIENTCACHE_VERSION, Writer().u32(0));
  send(op::SMSG_TUTORIAL_FLAGS, Bytes(32, 0xff));  // All of them seen.
}

void Viewer::on_client(uint32_t op, ByteView body) {
  Key key = asked(op, body);
  if (key.second) {
    if (!answer(op, body)) {
      open_[key] = {op, Bytes(body.begin(), body.end())};
      seen_.asked = std::max(seen_.asked, open_.size());
    }
    return;
  }
  switch (op) {
    case op::CMSG_CHAR_ENUM:
      note("step: asked for its characters");
      if (stage_ == Stage::Select || stage_ == Stage::Leaving) listed_ = true;  // While one is held it waits for the next.
      if (stage_ == Stage::Select && held_.empty()) sample(For::List);
      break;
    case op::CMSG_PLAYER_LOGIN:
      if (stage_ != Stage::Select) break;
      if (opt_.hold && attached_ && (!held_.empty() || body.size() != 8 || Reader(body).u64() != opt_.guid)) {
        // Chosen from the list of one that is gone.
        note("step: a character chosen that is gone");
        send(op::SMSG_CHARACTER_LOGIN_FAILED, Writer().u8(kLoginFailed));
        break;
      }
      if (body.size() != 8 || Reader(body).u64() != opt_.guid)
        return finish("viewer selected a character outside the observed session");
      stage_ = Stage::Entering;
      note("step: character chosen");
      sample(For::Enter);
      break;
    case op::MSG_MOVE_WORLDPORT_ACK:
      if (stage_ != Stage::Moving) break;
      stage_ = Stage::Entering;
      note("step: the client is in the new world");
      if (held_.empty()) sample(For::Enter);
      break;
    case op::CMSG_MESSAGECHAT: hear(body); break;
    case op::CMSG_TIME_SYNC_RESP: note("step: the client keeps time"); break;
    case op::CMSG_PING:
      if (body.size() == 8) send(op::SMSG_PONG, body.first(4));
      if (stage_ == Stage::Live) fight_on();  // Without the add-on nobody says when. By now it is ready.
      break;
    case op::CMSG_REALM_SPLIT:
      if (body.size() == 4) send(op::SMSG_REALM_SPLIT, Writer().bytes(body).u32(0).cstr("01/01/01"));
      break;
    case op::CMSG_READY_FOR_ACCOUNT_DATA_TIMES:
      send(op::SMSG_ACCOUNT_DATA_TIMES, Writer().u32(static_cast<uint32_t>(time(nullptr))).u8(1).u32(0));
      break;
    default: break;  // What the client wants to do in the world goes nowhere. An idle logout too.
  }
}

// ---- The picture ----

void Viewer::enter(const Frame& frame) {
  frame_ = frame, frame_us_ = mono_us();
  learn(frame);
  if (!moved_) send(op::SMSG_LOGIN_VERIFY_WORLD, Writer().u32(frame.pose.map).f32(frame.pose.x).f32(frame.pose.y).f32(frame.pose.z).f32(frame.pose.o));
  if (moved_) {
    // What belongs to the last place stays until the server says otherwise. The starting picture brings the new place's.
    // No map: a recording may lack the list, and the client would then show a score of which it knows half.
    send(op::SMSG_INIT_WORLD_STATES, Writer().u32(~0u).u32(0).u32(0).u16(0));
    send(op::SMSG_WEATHER, Writer().u32(0).f32(0).u8(1));
    for (uint32_t timer : {0, 1, 2}) send(op::SMSG_STOP_MIRROR_TIMER, Writer().u32(timer));  // Fatigue, breath, fire.
  }
  // The server sends both before the character itself.
  if (frame.spells) send(op::SMSG_INITIAL_SPELLS, initial_spells(*frame.spells));
  spells_ = frame.spells;
  if (frame.buttons && !moved_) send(op::SMSG_ACTION_BUTTONS, action_buttons(*frame.buttons));
  began_us_ = mono_us();
  gait_.emplace(opt_.guid, frame.pose.map);
  stage_ = Stage::Picture;
  ask_packets(true);
}

void Viewer::attach() {
  if (!created_) note("the starting picture has no watched character");
  if (moved_) arrive();
  send(op::SMSG_TIME_SYNC_REQ, Writer().u32(0));
  if (frame_.group) send_group(*frame_.group);
  // The starting picture has the field, but not the message to a player who already sits.
  constexpr uint8_t kLastStandState = 9;  // UnitStandStateType: submerged.
  if (frame_.stand && *frame_.stand) {
    send(op::SMSG_UPDATE_OBJECT, stand_values(opt_.guid, *frame_.stand));
    if (auto state = static_cast<uint8_t>(*frame_.stand); state && state <= kLastStandState)
      send(op::SMSG_STANDSTATE_UPDATE, Writer().u8(state));
  }
  states_seen_ = frame_.states;
  send_states(frame_);
  log_line("Viewer attached live to %s in %s", opt_.name.c_str(), map_name(frame_.pose.map).c_str());
  note("step: attached");
  switching_ = false;
  attached_ = true;
  stage_ = Stage::Live;
  next_sample_us_ = mono_us() + kSampleUs;
}

void Viewer::relay(uint16_t op, ByteView body, bool own, int64_t at_us, int64_t late_us) {
  if (own) {
    ++seen_.own;
    if (gliding_) land();
    own_steps_ = true;
    if (auto p = gait_->own(op, body, at_us, late_us)) {
      if (p->op == op::MSG_MOVE_TELEPORT_ACK) send_then_take_control(p->op, p->body, opt_.guid);
      else send(p->op, p->body);
    }
    return;
  }
  ++seen_.packets;
  if (ours(op)) {
    if (!seen_.refused++) note("the source sent %s, which is not its to send", op::name(op));
    return;
  }
  if (strcmp(op::name(op), "UNKNOWN") == 0 && !seen_.unknown++) note("packet 0x%x has no name here, passed on", unsigned{op});
  if (auto stop = gait_->before(op, body)) send_then_take_control(stop->op, stop->body, opt_.guid);
  if (uint64_t mover = gait_->returns_control(op, body)) {
    send_then_take_control(op, body, mover);
  } else {
    Bytes heard;
    if (moved_ && (op == op::SMSG_MESSAGECHAT || op == op::SMSG_GM_MESSAGECHAT)) heard = understood(body);
    send(op, heard.empty() ? body : ByteView(heard));
    if (Key key = told(op, body); key.second) answers_[key] = Bytes(body.begin(), body.end());
    if (op == op::SMSG_PET_NAME_QUERY_RESPONSE && body.size() > 9) {  // Shorter: the server does not know it.
      Reader pet{body};
      uint32_t number = pet.u32();
      pet_names_[number] = pet.cstr();
      name_pets(frame_);
    }
  }
  Reader r{body};
  switch (op) {
    case op::SMSG_INIT_WORLD_STATES:
      states_.clear();
      scored_ = true;
      r.skip(12);
      for (uint16_t left = r.u16(); left && r.ok(); --left) {
        uint32_t id = r.u32();
        states_[id] = static_cast<int32_t>(r.u32());
      }
      break;
    case op::SMSG_UPDATE_WORLD_STATE: {
      uint32_t id = r.u32();
      states_[id] = static_cast<int32_t>(r.u32());
      break;
    }
    case op::SMSG_GROUP_INVITE:
      if (r.u8()) invited_by_ = r.cstr();  // Else only "has invited you", without a question.
      break;
    case op::SMSG_GROUP_LIST: answer_invitation(); break;
    case op::SMSG_GROUP_CANCEL: invited_by_.reset(); break;
    case op::SMSG_SUMMON_REQUEST: summoned_ = true; break;
    case op::SMSG_SUMMON_CANCEL: summoned_ = false; break;
    case op::SMSG_LEARNED_SPELL:
    case op::SMSG_REMOVED_SPELL:
    case op::SMSG_SUPERCEDED_SPELL:
      if (spells_) {
        // The spellbook of the samples is up to a quarter of a minute old, so note what the client heard in between.
        auto known = [&](uint32_t spell, bool yes) {
          auto it = std::lower_bound(spells_->begin(), spells_->end(), spell);
          bool there = it != spells_->end() && *it == spell;
          if (yes && !there) spells_->insert(it, spell);
          if (!yes && there) spells_->erase(it);
        };
        if (op == op::SMSG_SUPERCEDED_SPELL) known(r.u32(), false);
        known(r.u32(), op != op::SMSG_REMOVED_SPELL);
      }
      break;
    default: break;
  }
  if (gait_->server(op, body, at_us + late_us)) {
    created_ = true;
    Bytes off = packed_guid(opt_.guid);
    off.push_back(0);
    send(op::SMSG_CLIENT_CONTROL_UPDATE, off);
  }
  if (calm_ && gait_->told_flags()) calm(opt_.guid);
  // In flight no step follows until the landing. A sampled hop would put a walk in the place of the path.
  if ((op == op::SMSG_MONSTER_MOVE || op == op::SMSG_MONSTER_MOVE_TRANSPORT) && mover_of(body).first == opt_.guid) own_steps_ = true;
}

// In combat the client lets no script show, hide or move its bars and raid groups. So the last one's would stay and the
// new one's would not come. Nobody is in combat while one takes the other's place.
void Viewer::calm(uint64_t guid) {
  if (uint32_t flags = gait_->unit_flags(); flags & kInCombat)
    send(op::SMSG_UPDATE_OBJECT, one_value(guid, kUnitFlags, flags & ~kInCombat));
}

void Viewer::fight_on() {
  if (!calm_) return;
  calm_ = false;
  if (uint32_t flags = gait_->unit_flags(); flags & kInCombat)
    send(op::SMSG_UPDATE_OBJECT, one_value(opt_.guid, kUnitFlags, flags));
}

// An add-on whispers what the client shows. A person never can: nobody types here.
void Viewer::hear(ByteView body) {
  std::string text(body.begin(), body.end());
  for (char& c : text)
    if (static_cast<uint8_t>(c) < ' ') c = ' ';
  note("client says: %s", text.c_str());
  constexpr std::string_view kShows = "wb-shows ";
  if (auto at = text.find(kShows); at != std::string::npos) {
    text = text.substr(at + kShows.size());
    text.erase(text.find_last_not_of(' ') + 1);
    log_line("Client shows %s", text.c_str());
    told_name_ = stage_ == Stage::Live;
  }
  if (stage_ != Stage::Live) return;  // It may still be speaking of the last one.
  constexpr std::string_view kFrames = "wb-frames ";
  if (auto at = text.find(kFrames); at != std::string::npos) {
    // How many are in the raid, and whether the raid groups are on screen. "-": this client is to show none.
    size_t raid = group_ && group_->raid ? group_->members.size() + 1 : 0;
    std::string want = std::to_string(raid) + (raid ? " 1" : " 0");
    text = text.substr(at + kFrames.size());
    told_frames_ = text.starts_with(want + ' ') || text.starts_with(std::to_string(raid) + " - ");
  }
  if (told_name_ && told_frames_) fight_on();
}

// The client garbles speech in a language its character does not know, and learns which it knows only at a login. So
// after a journey what the new one understands goes out in the language of all. What it does not stays foreign.
Bytes Viewer::understood(ByteView body) const {
  // The spell that is the knowledge of each language: Spell.dbc, effect 39, and the number of the language.
  static constexpr std::pair<uint32_t, uint32_t> kTongues[] = {
      {668, 7}, {669, 1}, {670, 3}, {671, 2}, {672, 6}, {813, 10}, {814, 11},
      {816, 9}, {7340, 13}, {7341, 14}, {17737, 33}, {29932, 35}};
  Reader r{body};
  uint8_t kind = r.u8();
  uint32_t tongue = r.u32();
  if (!r.ok() || !tongue || !spells_) return {};
  for (auto [spell, number] : kTongues)
    if (number == tongue && std::binary_search(spells_->begin(), spells_->end(), spell)) {
      Bytes all(body.begin(), body.end());
      std::fill_n(all.begin() + sizeof kind, sizeof tongue, uint8_t{0});
      return all;
    }
  return {};
}

// Without a login the client takes these only for a character that is already there.
void Viewer::arrive() {
  if (frame_.spells) send(op::SMSG_INITIAL_SPELLS, initial_spells(*frame_.spells));
  // As a server does when the talents are switched: 2 clears all slots, 1 fills them. An empty slot in a list clears none.
  send(op::SMSG_ACTION_BUTTONS, Writer().u8(2));
  if (frame_.buttons) {
    Bytes list = action_buttons(*frame_.buttons);
    list[0] = 1;
    send(op::SMSG_ACTION_BUTTONS, list);
  }
  send(op::SMSG_NAME_QUERY_RESPONSE, name_reply(frame_.self));
}

// Each packet at its own time, one delay behind. A client that does not read holds them up, and nothing is dropped.
void Viewer::play() {
  while (!rows_.empty() && out_.empty() && !over_) {
    int64_t now = mono_us(), due = std::max(last_due_us_, clock_us_ + rows_.front().at_us + kDelayUs);
    if (due > now) return;
    last_due_us_ = due;  // What was overdue from the start keeps its spacing too: the steps are judged by it.
    seen_.latest_us = std::max(seen_.latest_us, now - due);
    Row row = std::move(rows_.front());
    rows_.pop_front();
    relay(row.op, row.body, row.own, due - began_us_, now - due);
  }
}

// What no packet after login repeats. The sample also proves to the recorder that the source is alive.
// A glide goes on beyond the last sample. This ends it where the character is.
void Viewer::land() {
  gliding_ = false;
  send(op::SMSG_MONSTER_MOVE, walk(opt_.guid, frame_.pose, frame_.pose, walk_number_++));
}

void Viewer::beside(const Frame& next) {
  if (next.pose.map != frame_.pose.map)
    return end_source(kStopped + "the watched character changed maps");
  Frame before = std::move(frame_);
  frame_ = next;
  int64_t since_us = std::max(mono_us() - std::exchange(frame_us_, mono_us()), kSampleUs / 2);
  learn(next);
  for (auto& [key, question] : std::map(open_)) answer(question.first, question.second);
  bool on_taxi = gait_->unit_flags() & kOnTaxi;
  if (gliding_ && !own_steps_ && (!on_taxi || next.pose == before.pose)) land();
  if (!(next.pose == before.pose) && !own_steps_) {
    // Until its own steps come: it stands on a ship or sits on a taxi, or its client does not tell them.
    constexpr double kFlight = 16;  // Yards. agent-wow: a taxi makes 32 a second, and one sample may be missing.
    double way = std::hypot(double{next.pose.x} - before.pose.x, double{next.pose.y} - before.pose.y,
                            double{next.pose.z} - before.pose.z);
    // A busy source answers late, and then it has flown further.
    if (way > kFlight * std::max(1.0, on_taxi ? static_cast<double>(since_us) / kSampleUs : 1.0))
      send(op::MSG_MOVE_TELEPORT_ACK,
           teleport(opt_.guid, next.pose, walk_order_++, static_cast<uint32_t>((mono_us() - began_us_) / 1000)));
    else if (on_taxi) {
      // A source that does not tell the rest of a flight it was joined in.
      send(op::SMSG_MONSTER_MOVE, glide(opt_.guid, before.pose, next.pose, static_cast<double>(since_us) / 1e6, walk_number_++));
      gliding_ = true;
    } else send(op::SMSG_MONSTER_MOVE, walk(opt_.guid, before.pose, next.pose, walk_number_++));
  }
  if (!next.spells) {
    frame_.spells = before.spells;
  } else if (!spells_) {
    send(op::SMSG_INITIAL_SPELLS, initial_spells(*next.spells));
    spells_ = next.spells;
  } else if (before.spells) {
    auto has = [](const std::vector<uint32_t>& all, uint32_t spell) { return std::binary_search(all.begin(), all.end(), spell); };
    for (uint32_t spell : *before.spells)
      if (!has(*next.spells, spell) && has(*spells_, spell)) {
        send(op::SMSG_REMOVED_SPELL, Writer().u32(spell));
        spells_->erase(std::lower_bound(spells_->begin(), spells_->end(), spell));
      }
    for (uint32_t spell : *next.spells)
      if (!has(*before.spells, spell) && !has(*spells_, spell)) {
        send(op::SMSG_LEARNED_SPELL, Writer().u32(spell).u16(0));
        spells_->insert(std::lower_bound(spells_->begin(), spells_->end(), spell), spell);
      }
  }
  if (!next.buttons) frame_.buttons = before.buttons;
  else if (next.buttons != before.buttons) send(op::SMSG_ACTION_BUTTONS, action_buttons(*next.buttons));
  if (next.group) send_group(*next.group);
  // The same in two samples: what a packet said of it has reached the client by now.
  if (next.states && next.states == states_seen_) send_states(next);
  states_seen_ = next.states;
  if (opt_.trace && !over_) log_line("Observation verified %lld", static_cast<long long>(sample_began_ns_));
}

void Viewer::learn(const Frame& frame) {
  for (const Person& p : frame.people) {
    auto [it, first] = people_.emplace(p.guid, p);
    if (first || it->second == p) continue;
    it->second = p;
    send(op::SMSG_NAME_QUERY_RESPONSE, name_reply(p));
  }
  for (const auto& [guid, pet] : frame.pets) {
    auto [it, first] = pets_.emplace(guid, pet);
    if (first) continue;
    std::string before = std::exchange(it->second, pet).name;
    if (pet.name.empty()) it->second.name = before;
  }
  name_pets(frame);
}

std::string Viewer::own_name(const Pet& pet, uint32_t number) const {
  if (!pet.name.empty()) return pet.name;
  auto it = pet_names_.find(number);
  return it == pet_names_.end() ? "" : it->second;
}

// A pet called by its kind gets its own name when that comes. The client keeps the first name it is told for
// a date, so the date moves on by one, as when a hunter renames a pet, and the client asks again.
void Viewer::name_pets(const Frame& frame) {
  for (const auto& [guid, shown] : frame.pets) {
    auto told = pet_told_.find(guid);
    auto known = pets_.find(guid);
    if (told == pet_told_.end() || known == pets_.end()) continue;
    std::string name = own_name(known->second, static_cast<uint32_t>(guid >> 24 & 0xFFFFFF));
    if (name.empty() || name == told->second.name) continue;
    told->second.name = name;
    told->second.renamed = true;
    constexpr uint16_t kPetNameTimestamp = 0x4c;
    note("pet 0x%llx is %s by its own name", static_cast<unsigned long long>(guid), name.c_str());
    send(op::SMSG_UPDATE_OBJECT, one_value(guid, kPetNameTimestamp, told->second.date == shown.named ? shown.named + 1 : shown.named));
  }
}

// The character accepted with a click of its own. This client saw none, and its question would stand there for a minute.
void Viewer::answer_invitation() {
  if (auto by = std::exchange(invited_by_, {})) send(op::SMSG_GROUP_CANCEL, Writer().cstr(*by));
}

void Viewer::send_group(const Group& group) {
  std::optional<Group> before = std::exchange(group_, group);
  if (!before && !group.in_group) return;
  auto old = [&](uint64_t guid) -> const Member* {
    if (before)
      for (const Member& m : before->members)
        if (m.guid == guid) return &m;
    return nullptr;
  };
  // Names first. The client calls a frame it has no name for "Unknown".
  for (const Member& m : group.members)
    if (const Member* o = old(m.guid); !o || static_cast<const Person&>(*o) != m)
      send(op::SMSG_NAME_QUERY_RESPONSE, name_reply(m));
  if (!before || !same_list(*before, group)) {
    send(op::SMSG_GROUP_LIST, group_list(group, ++group_counter_));
    answer_invitation();
  }
  for (const Member& m : group.members)
    if (const Member* o = old(m.guid); !o || *o != m) send(op::SMSG_PARTY_MEMBER_STATS, member_stats(m));
}

// The score. The source leaves zeroes out.
void Viewer::send_states(const Frame& frame) {
  if (!frame.states) return;
  if (!scored_ && !frame.states->empty()) {
    // Joined in the middle, and the source did not hear the server open the score. Without that the client shows none.
    scored_ = true;
    states_ = *frame.states;
    Writer w;
    // The client shows some lines of a score, as who carries a flag, only in the zone they belong to.
    w.u32(frame.pose.map).u32(map_zone(frame.pose.map)).u32(0).u16(static_cast<uint16_t>(states_.size()));
    for (auto& [id, value] : states_) w.u32(id).u32(static_cast<uint32_t>(value));
    send(op::SMSG_INIT_WORLD_STATES, w.data());
    return;
  }
  std::map<uint32_t, int32_t> wanted = *frame.states;
  for (auto& [id, value] : states_) wanted.emplace(id, 0);
  for (auto& [id, value] : wanted) {
    auto it = states_.find(id);
    if (it != states_.end() ? it->second == value : value == 0) continue;
    send(op::SMSG_UPDATE_WORLD_STATE, Writer().u32(id).u32(static_cast<uint32_t>(value)));
    states_[id] = value;
  }
}

// ---- Its questions ----

namespace {
constexpr uint32_t kNoSuch = 1u << 31;  // Set in an entry that says: there is no such thing.
}

Viewer::Key Viewer::asked(uint32_t op, ByteView body) {
  uint16_t reply = 0;
  size_t size = 12;
  switch (op) {
    case op::CMSG_NAME_QUERY: return body.size() == 8 ? Key{op::SMSG_NAME_QUERY_RESPONSE, Reader(body).u64()} : Key{};
    case op::CMSG_ITEM_QUERY_SINGLE:
      reply = op::SMSG_ITEM_QUERY_SINGLE_RESPONSE;
      size = 4;
      break;
    case op::CMSG_CREATURE_QUERY: reply = op::SMSG_CREATURE_QUERY_RESPONSE; break;
    case op::CMSG_PET_NAME_QUERY:  // By the pet's number, in which every bit may be set.
      return body.size() == size ? Key{op::SMSG_PET_NAME_QUERY_RESPONSE, Reader(body).u32()} : Key{};
    case op::CMSG_GAMEOBJECT_QUERY: reply = op::SMSG_GAMEOBJECT_QUERY_RESPONSE; break;
    default: return {};
  }
  uint32_t entry = Reader(body).u32();
  if (body.size() != size || entry & kNoSuch) return {};
  return {reply, entry};
}

Viewer::Key Viewer::told(uint16_t op, ByteView body) {
  Reader r{body};
  switch (op) {
    case op::SMSG_NAME_QUERY_RESPONSE: {
      uint64_t guid = r.packed_guid();
      return r.ok() ? Key{op, guid} : Key{};
    }
    case op::SMSG_ITEM_QUERY_SINGLE_RESPONSE:
    case op::SMSG_CREATURE_QUERY_RESPONSE:
    case op::SMSG_GAMEOBJECT_QUERY_RESPONSE: return {op, r.u32() & ~kNoSuch};
    case op::SMSG_PET_NAME_QUERY_RESPONSE: return {op, r.u32()};
    default: return {};
  }
}

// The client asks once more for a pet that has just gone, and until that is answered it asks nothing
// about the same pet called anew, which it then calls "Unknown" for good. So none is forgotten, and one
// never seen is answered for by the same pet under another guid: bits 24 to 47 are the pet's number.
const Pet* Viewer::pet_of(uint64_t guid) const {
  if (auto it = pets_.find(guid); it != pets_.end()) return &it->second;
  const Pet* newest = nullptr;
  for (const auto& [other, pet] : pets_)
    if (other >> 24 == guid >> 24 && (!newest || pet.named > newest->named)) newest = &pet;
  return newest;
}

// Kept open if there is no answer yet: the client asks once and calls them "Unknown" for good.
bool Viewer::answer(uint32_t op, ByteView body) {
  Key key = asked(op, body);
  // A pet's old answer is no good after it was called anew: only the name in it is (pet_names_).
  if (auto it = answers_.find(key); it != answers_.end() && op != op::CMSG_PET_NAME_QUERY) {
    send(key.first, Bytes(it->second));
    return true;
  }
  auto entry = static_cast<uint32_t>(key.second);
  ByteView ready;
  switch (op) {
    case op::CMSG_NAME_QUERY: {
      auto it = people_.find(key.second);
      if (it == people_.end()) return false;
      send(key.first, name_reply(it->second));
      return true;
    }
    case op::CMSG_PET_NAME_QUERY: {
      uint64_t guid = Reader(body.subspan(4)).u64();
      const Pet* pet = pet_of(guid);
      std::string name = pet ? own_name(*pet, entry) : "";
      // Until its own name is known it is called by its kind, as the client does with a creature.
      if (ByteView kind = pet ? creature_template(pet->entry) : ByteView{}; name.empty() && kind.size() > 4)
        name = Reader(kind.subspan(4)).cstr();
      if (!pet || name.empty()) {
        if (no_template_.insert(key).second)
          note("no name yet for pet %u, 0x%llx", entry, static_cast<unsigned long long>(guid));
        return false;
      }
      // The client takes only a name as old as the pet says its name is. For one that was renamed here that is
      // one of two dates: ours, or the source's again once it has sent the pet anew. A wrong one makes it ask again.
      PetTold& told = pet_told_[guid];
      told.date = told.renamed && told.date == pet->named ? pet->named + 1 : pet->named;
      told.name = name;
      note("pet %u, 0x%llx: %s, named %u%s", entry, static_cast<unsigned long long>(guid), name.c_str(), told.date,
           frame_.pets.count(guid) ? "" : ", not in view");
      send(key.first, Writer().u32(entry).cstr(name).u32(told.date).u8(0));
      return true;
    }
    case op::CMSG_CREATURE_QUERY: ready = creature_template(entry); break;
    case op::CMSG_ITEM_QUERY_SINGLE: ready = item_template(entry); break;
    case op::CMSG_GAMEOBJECT_QUERY: ready = object_template(entry); break;
    default: return false;
  }
  if (ready.empty()) {
    if (no_template_.insert(key).second) note("no answer yet for %s %u", op::name(op), entry);
    return false;
  }
  send(key.first, ready);
  return true;
}
