#include "crypto.h"

#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <cstdlib>
#include <utility>

Digest sha1(std::initializer_list<ByteView> parts) {
  Digest out{};
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  EVP_DigestInit_ex(ctx, EVP_sha1(), nullptr);
  for (ByteView part : parts) EVP_DigestUpdate(ctx, part.data(), part.size());
  unsigned int size = 0;
  EVP_DigestFinal_ex(ctx, out.data(), &size);
  EVP_MD_CTX_free(ctx);
  return out;
}

void random_bytes(uint8_t* out, size_t n) {
  if (RAND_bytes(out, static_cast<int>(n)) != 1) abort();
}

bool same_bytes(ByteView a, ByteView b) {
  return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

// OpenSSL 3 offers RC4 only through its legacy provider, which is not always installed.
Rc4::Rc4(ByteView key) {
  for (int k = 0; k < 256; ++k) s_[k] = static_cast<uint8_t>(k);
  uint8_t j = 0;
  for (size_t k = 0; k < 256; ++k) {
    j = static_cast<uint8_t>(j + s_[k] + key[k % key.size()]);
    std::swap(s_[k], s_[j]);
  }
}

void Rc4::apply(uint8_t* data, size_t n) {
  for (size_t k = 0; k < n; ++k) {
    i_ = static_cast<uint8_t>(i_ + 1);
    j_ = static_cast<uint8_t>(j_ + s_[i_]);
    std::swap(s_[i_], s_[j_]);
    data[k] ^= s_[static_cast<uint8_t>(s_[i_] + s_[j_])];
  }
}

// AzerothCore, AuthCrypt.cpp: the two seeds, and 1024 bytes dropped.
Rc4 header_cipher(const SessionKey& key, bool to_client) {
  static constexpr uint8_t kToClient[] = {0xcc, 0x98, 0xae, 0x04, 0xe8, 0x97, 0xea, 0xca,
                                          0x12, 0xdd, 0xc0, 0x93, 0x42, 0x91, 0x53, 0x57};
  static constexpr uint8_t kFromClient[] = {0xc2, 0xb3, 0x72, 0x3c, 0xc6, 0xae, 0xd9, 0xb5,
                                            0x34, 0x3c, 0x53, 0xee, 0x2f, 0x43, 0x67, 0xce};
  Digest seeded{};
  unsigned int size = 0;
  HMAC(EVP_sha1(), to_client ? kToClient : kFromClient, 16, key.data(), key.size(), seeded.data(), &size);
  Rc4 cipher{ByteView(seeded)};
  uint8_t dropped[1024];
  cipher.apply(dropped, sizeof dropped);
  return cipher;
}

namespace {

struct Big {
  BIGNUM* v = BN_new();
  Big() = default;
  explicit Big(ByteView little) { BN_lebin2bn(little.data(), static_cast<int>(little.size()), v); }
  ~Big() { BN_clear_free(v); }
  Big(const Big&) = delete;
  Big& operator=(const Big&) = delete;
  operator BIGNUM*() { return v; }
  Word256 little() const {
    Word256 out{};
    BN_bn2lebinpad(v, out.data(), 32);
    return out;
  }
};

struct Context {
  BN_CTX* v = BN_CTX_new();
  ~Context() { BN_CTX_free(v); }
  operator BN_CTX*() { return v; }
};

// AzerothCore leaves out leading zero bytes, an even count of them, and hashes even and odd bytes apart.
SessionKey interleave(const Word256& shared) {
  size_t start = 0;
  while (start < shared.size() && !shared[start]) ++start;
  start += start % 2;
  Bytes even, odd;
  for (size_t i = start; i < shared.size(); i += 2) {
    even.push_back(shared[i]);
    odd.push_back(shared[i + 1]);
  }
  Digest e = sha1({even}), o = sha1({odd});
  SessionKey key{};
  for (size_t i = 0; i < 20; ++i) {
    key[2 * i] = e[i];
    key[2 * i + 1] = o[i];
  }
  return key;
}

}  // namespace

const Word256& srp6_modulus() {
  static const Word256 modulus = [] {
    Big n;
    BN_hex2bn(&n.v, "894B645E89E1535BBDAD5B8B290650530801B18EBFBF5E8FAB3C82872A3E9BB7");
    return n.little();
  }();
  return modulus;
}

Srp6Server::Srp6Server(const std::string& account, const std::string& password) : account_(account) {
  Context ctx;
  Big N{ByteView(srp6_modulus())}, g, secret, verifier, exposed, limit;
  BN_set_word(g, 7);
  random_bytes(salt_.data(), salt_.size());
  BN_copy(limit, N);
  BN_sub_word(limit, 1);
  BN_rand_range(secret, limit);
  BN_add_word(secret, 1);
  Digest identity = sha1({view(account + ":" + password)});
  Big x{ByteView(sha1({salt_, identity}))};
  BN_mod_exp(verifier, g, x, N, ctx);
  BN_mod_exp(exposed, g, secret, N, ctx);
  verifier_ = verifier.little();
  BN_mul_word(verifier, 3);
  BN_mod_add(exposed, exposed, verifier, N, ctx);
  private_ = secret.little();
  public_ = exposed.little();
}

std::optional<Srp6Server::Accepted> Srp6Server::check(ByteView client_public, ByteView client_proof) const {
  Context ctx;
  Big N{ByteView(srp6_modulus())}, A{client_public}, verifier{ByteView(verifier_)}, secret{ByteView(private_)}, shared;
  if (BN_is_zero(A.v) || BN_cmp(A, N) >= 0) return {};
  Big u{ByteView(sha1({client_public, public_}))};
  BN_mod_exp(shared, verifier, u, N, ctx);
  BN_mod_mul(shared, shared, A, N, ctx);
  BN_mod_exp(shared, shared, secret, N, ctx);
  Accepted accepted{};
  accepted.key = interleave(shared.little());
  Digest group = sha1({srp6_modulus()});
  const uint8_t seven[] = {7};
  Digest generator = sha1({seven});
  for (size_t i = 0; i < group.size(); ++i) group[i] ^= generator[i];
  Digest user = sha1({view(account_)});
  Digest expected = sha1({group, user, salt_, client_public, public_, accepted.key});
  if (!same_bytes(expected, client_proof)) return {};
  accepted.proof = sha1({client_public, expected, accepted.key});
  return accepted;
}
