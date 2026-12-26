// What the 3.3.5a protocol asks of a server: SHA-1, the header cipher and SRP6 from the server's side. None of it is
// modern cryptography, and here it never leaves the machine.
#pragma once
#include <array>
#include <initializer_list>
#include <optional>
#include <string>

#include "bytes.h"

using Digest = std::array<uint8_t, 20>;
using SessionKey = std::array<uint8_t, 40>;
using Word256 = std::array<uint8_t, 32>;  // Little-endian, as on the wire.

Digest sha1(std::initializer_list<ByteView> parts);
void random_bytes(uint8_t* out, size_t n);
bool same_bytes(ByteView a, ByteView b);  // In constant time.

class Rc4 {
 public:
  explicit Rc4(ByteView key);
  void apply(uint8_t* data, size_t n);

 private:
  uint8_t s_[256];
  uint8_t i_ = 0, j_ = 0;
};

// The cipher over packet headers. Each direction has its own.
Rc4 header_cipher(const SessionKey& key, bool to_client);

const Word256& srp6_modulus();

class Srp6Server {
 public:
  Srp6Server(const std::string& account, const std::string& password);
  const Word256& salt() const { return salt_; }
  const Word256& public_key() const { return public_; }
  struct Accepted {
    SessionKey key;
    Digest proof;
  };
  // The client's public key and proof. Nothing if it does not know the password.
  std::optional<Accepted> check(ByteView client_public, ByteView client_proof) const;

 private:
  std::string account_;
  Word256 salt_{}, private_{}, verifier_{}, public_{};
};
