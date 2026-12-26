#include "source.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

void Rpc::close() {
  if (fd_ >= 0) ::close(fd_);
  fd_ = -1;
}

void Rpc::fail(const std::string& why) {
  close();
  failure_ = method_ + ": " + why;
}

void Rpc::ask(const std::string& method, const std::string& params) {
  close();
  method_ = method;
  in_.clear();
  failure_.clear();
  ended_ = false;
  std::string body = R"({"jsonrpc":"2.0","id":1,"params":)" + params + R"(,"method":")" + method + "\"}";
  out_ = "POST /rpc HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port_) +
         "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
         "\r\nConnection: close\r\n\r\n" + body;
  fd_ = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(static_cast<uint16_t>(port_));
  to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (fd_ < 0 || (connect(fd_, reinterpret_cast<sockaddr*>(&to), sizeof to) != 0 && errno != EINPROGRESS))
    fail(strerror(errno));
}

short Rpc::events() const { return out_.empty() ? POLLIN : POLLOUT; }

bool Rpc::step() {
  if (!failure_.empty()) return true;
  if (fd_ < 0) return false;
  while (!out_.empty()) {
    ssize_t n = send(fd_, out_.data(), out_.size(), MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EAGAIN || errno == EINTR || errno == ENOTCONN) return false;
      fail(strerror(errno));
      return true;
    }
    out_.erase(0, static_cast<size_t>(n));
  }
  char part[1 << 16];
  for (;;) {
    ssize_t n = recv(fd_, part, sizeof part, 0);
    if (n < 0) {
      if (errno == EAGAIN || errno == EINTR) return false;
      fail(strerror(errno));
      return true;
    }
    if (n == 0) break;
    in_.append(part, static_cast<size_t>(n));
    // The length is told first: no need to wait for the other side to hang up.
    size_t head = in_.find("\r\n\r\n");
    if (head == std::string::npos) continue;
    for (size_t at = in_.find("\r\n"); at < head; at = in_.find("\r\n", at + 2)) {
      static constexpr char kLength[] = "content-length:";
      if (strncasecmp(in_.c_str() + at + 2, kLength, sizeof kLength - 1) == 0 &&
          in_.size() - head - 4 >= strtoull(in_.c_str() + at + 2 + sizeof kLength - 1, nullptr, 10)) {
        ended_ = true;
        close();
        return true;
      }
    }
  }
  ended_ = true;
  close();
  return true;
}

std::optional<Json> Rpc::take(std::string& why) {
  auto failed = [&](const std::string& reason) -> std::optional<Json> {
    why = reason;
    failure_.clear();
    return {};
  };
  if (!failure_.empty()) return failed(failure_);
  size_t head = in_.find("\r\n\r\n");
  if (!ended_ || head == std::string::npos) return failed(method_ + ": the source hung up");
  size_t space = in_.find(' ');
  int status = space < head ? atoi(in_.c_str() + space) : 0;
  if (status != 200) return failed(method_ + ": HTTP status " + std::to_string(status));
  largest_ = std::max(largest_, in_.size());
  auto reply = Json::parse(std::string_view(in_).substr(head + 4));
  in_.clear();
  if (!reply || (*reply)["jsonrpc"].text != "2.0" || (*reply)["id"].u64() != 1) return failed(method_ + ": invalid RPC reply");
  if ((*reply)["error"]) return failed(method_ + ": RPC error " + (*reply)["error"]["code"].text);
  for (auto& [name, value] : reply->fields)
    if (name == "result" && value) return std::move(value);
  return failed(method_ + ": invalid RPC result");
}

void Rpc::move_to(int port) {
  close();
  port_ = port;
  method_.clear();
  out_.clear();
  in_.clear();
  failure_.clear();
  ended_ = false;
}
