// Where the picture comes from: Party Line's reader on this machine, asked over HTTP, one connection a question.
#pragma once
#include <optional>
#include <string>

#include "json.h"

class Rpc {
 public:
  explicit Rpc(int port) : port_(port) {}
  ~Rpc() { close(); }
  Rpc(const Rpc&) = delete;
  Rpc& operator=(const Rpc&) = delete;

  void move_to(int port);  // Another source. What was asked of the old one is forgotten.
  void ask(const std::string& method, const std::string& params);
  bool busy() const { return fd_ >= 0 || !failure_.empty(); }
  int fd() const { return fd_; }
  short events() const;
  // After poll(). True once the answer is there or cannot come: then take() has it.
  bool step();
  // The result, or nothing and why.
  std::optional<Json> take(std::string& why);
  size_t largest() const { return largest_; }

 private:
  void close();
  void fail(const std::string& why);

  int port_;
  int fd_ = -1;
  std::string method_, out_, in_, failure_;
  bool ended_ = false;
  size_t largest_ = 0;
};
