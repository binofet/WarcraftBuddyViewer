#include "login.h"

#include "log.h"

namespace {
enum : uint8_t { kChallenge = 0, kProof = 1, kAgain = 2, kAgainProof = 3, kRealms = 16 };
}

Bytes realm_list(const std::string& address, const std::string& name) {
  Writer body;
  body.u32(0).u16(1);                // One realm.
  body.u8(0).u8(0).u8(0);            // Its type, not locked, no flags.
  body.cstr(name).cstr(address);
  body.f32(0).u8(1).u8(1).u8(1);     // Population, one character there, language, number.
  body.u8(0x10).u8(0);
  Writer w;
  w.u8(kRealms).u16(static_cast<uint16_t>(body.data().size())).bytes(body);
  return w.data();
}

std::string Login::feed(ByteView data, Bytes& out) {
  in_.insert(in_.end(), data.begin(), data.end());
  for (;;) {
    Reader r{in_};
    bool more = false;
    std::string why = step(r, out, more);
    if (!why.empty()) return why;
    if (more) return {};
    in_.erase(in_.begin(), in_.end() - static_cast<ptrdiff_t>(r.remaining()));
  }
}

std::string Login::step(Reader& r, Bytes& out, bool& more) {
  auto reply = [&](std::initializer_list<uint8_t> bytes) { out.insert(out.end(), bytes); };
  auto all = [&](size_t size) { return !(more = r.remaining() < size); };
  switch (stage_) {
    case Hello: {
      if (!all(4)) return {};
      uint8_t command = r.u8();
      r.u8();
      uint16_t size = r.u16();
      if (command != kChallenge && command != kAgain) return "unexpected login request";
      if (!all(size)) return {};
      Reader body{r.take(size)};
      ByteView game = body.take(7);
      uint16_t build = body.u16();
      body.skip(20);  // Platform, system, language, time zone, address.
      ByteView account = body.take(body.u8());
      const uint8_t wow[] = {'W', 'o', 'W', 0, 3, 3, 5};
      if (!body.done() || !same_bytes(game, wow) || build != kBuild || !same_bytes(account, view(kAccount)))
        return "only the synthetic observer and build 12340 are accepted";
      Writer w;
      if (command == kAgain) {
        if (!server_.key) {
          reply({kAgain, 0x04});
          return "observer must log in before reconnecting";
        }
        random_bytes(challenge_.data(), challenge_.size());
        w.u8(kAgain).u8(0).bytes(challenge_).zeros(16);
        stage_ = Again;
      } else {
        srp_.emplace(kAccount, server_.password);
        w.u8(kChallenge).u8(0).u8(0).bytes(srp_->public_key());
        w.u8(1).u8(7).u8(32).bytes(srp6_modulus()).bytes(srp_->salt());
        w.zeros(16 + 1);  // The version challenge, no further questions.
        stage_ = Proof;
      }
      out.insert(out.end(), w.data().begin(), w.data().end());
      return {};
    }
    case Proof: {
      if (!all(75)) return {};
      uint8_t command = r.u8();
      ByteView client_public = r.take(32), client_proof = r.take(20);
      r.skip(20 + 2);
      auto accepted = command == kProof ? srp_->check(client_public, client_proof) : std::nullopt;
      if (!accepted) {
        reply({kProof, 0x05});
        return "incorrect one-run observer password";
      }
      server_.key = accepted->key;
      note("step: password right");
      Writer w;
      w.u8(kProof).u8(0).bytes(accepted->proof).zeros(10);
      out.insert(out.end(), w.data().begin(), w.data().end());
      stage_ = Realms;
      return {};
    }
    case Again: {
      if (!all(58)) return {};
      uint8_t command = r.u8();
      ByteView client_data = r.take(16), client_proof = r.take(20);
      r.skip(20 + 1);
      Digest expected = sha1({view(kAccount), client_data, challenge_, *server_.key});
      if (command != kAgainProof || !same_bytes(client_proof, expected)) {
        reply({kAgainProof, 0x04});
        return "invalid observer reconnect proof";
      }
      reply({kAgainProof, 0, 0, 0});
      stage_ = Realms;
      return {};
    }
    case Realms: {
      if (!all(5)) return {};
      if (r.u8() != kRealms) return "unexpected realm list request";
      r.skip(4);
      note("step: asked for the realms");
      Bytes list = realm_list(server_.realm_address, server_.realm_name);
      out.insert(out.end(), list.begin(), list.end());
      return {};
    }
  }
  return {};
}
