// The login server of one take: one account, one password made for this run, one realm.
#pragma once
#include <optional>
#include <string>

#include "crypto.h"

inline constexpr char kAccount[] = "OBSERVER";
inline constexpr uint16_t kBuild = 12340;

struct LoginServer {
  std::string password;
  std::string realm_address;
  std::string realm_name;
  std::optional<SessionKey> key;  // Of the last login.
};

// One connection to it. Fed with what arrives, answers into `out`.
class Login {
 public:
  explicit Login(LoginServer& server) : server_(server) {}
  // Why the connection is to be closed. Empty: go on.
  std::string feed(ByteView data, Bytes& out);

 private:
  enum Stage { Hello, Proof, Again, Realms };
  std::string step(Reader& r, Bytes& out, bool& more);

  LoginServer& server_;
  Stage stage_ = Hello;
  Bytes in_;
  std::optional<Srp6Server> srp_;
  std::array<uint8_t, 16> challenge_{};
};

Bytes realm_list(const std::string& address, const std::string& name);
