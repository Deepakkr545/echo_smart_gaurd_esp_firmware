#pragma once
// A slow, plain version of the few BearSSL functions that esg_oscore.h uses, so
// that the protocol can be tested on a PC. The devices use the real library.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
namespace fakecrypto {
using Bytes = std::vector<uint8_t>;
inline uint32_t ror(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }
inline Bytes sha256(Bytes m) {
  static const uint32_t k[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
  uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
  const uint64_t bits = uint64_t(m.size()) * 8;
  m.push_back(0x80);
  while (m.size() % 64 != 56) m.push_back(0);
  for (int i = 7; i >= 0; --i) m.push_back(uint8_t(bits >> (8 * i)));
  for (size_t at = 0; at < m.size(); at += 64) {
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; ++i) w[i] = uint32_t(m[at+4*i]) << 24 | uint32_t(m[at+4*i+1]) << 16 | uint32_t(m[at+4*i+2]) << 8 | m[at+4*i+3];
    for (int i = 16; i < 64; ++i) w[i] = w[i-16] + w[i-7] + (ror(w[i-15],7) ^ ror(w[i-15],18) ^ (w[i-15] >> 3)) + (ror(w[i-2],17) ^ ror(w[i-2],19) ^ (w[i-2] >> 10));
    memcpy(v, h, sizeof(v));
    for (int i = 0; i < 64; ++i) {
      const uint32_t a = v[7] + (ror(v[4],6) ^ ror(v[4],11) ^ ror(v[4],25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
      const uint32_t b = (ror(v[0],2) ^ ror(v[0],13) ^ ror(v[0],22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
      for (int j = 7; j; --j) v[j] = v[j-1];
      v[4] += a; v[0] = a + b;
    }
    for (int i = 0; i < 8; ++i) h[i] += v[i];
  }
  Bytes out;
  for (uint32_t x : h) for (int i = 3; i >= 0; --i) out.push_back(uint8_t(x >> (8 * i)));
  return out;
}
inline Bytes hmac(Bytes key, const Bytes &data) {
  if (key.size() > 64) key = sha256(key);
  key.resize(64);
  Bytes in, out;
  for (uint8_t b : key) { in.push_back(b ^ 0x36); out.push_back(b ^ 0x5c); }
  in.insert(in.end(), data.begin(), data.end());
  const Bytes d = sha256(in);
  out.insert(out.end(), d.begin(), d.end());
  return sha256(out);
}
inline uint8_t mul(uint8_t a, uint8_t b) { uint8_t r = 0; for (; b; b >>= 1) { if (b & 1) r ^= a; a = uint8_t((a << 1) ^ (a & 0x80 ? 0x1b : 0)); } return r; }
inline uint8_t sbox(uint8_t x) {
  uint8_t inverse = 0;
  for (int i = 1; x && i < 256; ++i) if (mul(x, uint8_t(i)) == 1) { inverse = uint8_t(i); break; }
  uint8_t r = inverse;
  for (int i = 1; i < 5; ++i) r ^= uint8_t((inverse << i) | (inverse >> (8 - i)));
  return r ^ 0x63;
}
struct Aes {
  uint8_t k[176]; const uint8_t *s;
  void init(const uint8_t *key) {
    static uint8_t table[256];
    if (!table[0]) for (int i = 0; i < 256; ++i) table[i] = sbox(uint8_t(i));
    s = table;
    memcpy(k, key, 16);
    uint8_t round = 1;
    for (int i = 16; i < 176; i += 4) {
      uint8_t t[4]; memcpy(t, k + i - 4, 4);
      if (i % 16 == 0) { const uint8_t f = t[0]; t[0] = s[t[1]] ^ round; t[1] = s[t[2]]; t[2] = s[t[3]]; t[3] = s[f]; round = mul(round, 2); }
      for (int j = 0; j < 4; ++j) k[i+j] = k[i+j-16] ^ t[j];
    }
  }
  void block(uint8_t *b) const {
    for (int i = 0; i < 16; ++i) b[i] ^= k[i];
    for (int r = 1; r <= 10; ++r) {
      uint8_t t[16];
      for (int i = 0; i < 16; ++i) t[i] = s[b[(i + 4 * (i % 4)) % 16]];
      for (int c = 0; c < 16; c += 4) for (int i = 0; i < 4; ++i)
        b[c+i] = r == 10 ? t[c+i] : uint8_t(mul(t[c+i],2) ^ mul(t[c+(i+1)%4],3) ^ t[c+(i+2)%4] ^ t[c+(i+3)%4]);
      for (int i = 0; i < 16; ++i) b[i] ^= k[16*r+i];
    }
  }
};
} // namespace fakecrypto

struct br_hash_class {};
inline const br_hash_class br_sha256_vtable;
struct br_hmac_key_context { fakecrypto::Bytes key; };
struct br_hmac_context { fakecrypto::Bytes key, data; };
inline void br_hmac_key_init(br_hmac_key_context *c, const br_hash_class *, const void *k, size_t n) { const auto *p = static_cast<const uint8_t *>(k); c->key.assign(p, p + n); }
inline void br_hmac_init(br_hmac_context *c, const br_hmac_key_context *k, size_t) { c->key = k->key; c->data.clear(); }
inline void br_hmac_update(br_hmac_context *c, const void *d, size_t n) { const auto *p = static_cast<const uint8_t *>(d); c->data.insert(c->data.end(), p, p + n); }
inline size_t br_hmac_out(const br_hmac_context *c, void *out) { const auto d = fakecrypto::hmac(c->key, c->data); memcpy(out, d.data(), 32); return 32; }
struct br_sha256_context { fakecrypto::Bytes data; };
inline void br_sha256_init(br_sha256_context *c) { c->data.clear(); }
inline void br_sha256_update(br_sha256_context *c, const void *d, size_t n) { const auto *p = static_cast<const uint8_t *>(d); c->data.insert(c->data.end(), p, p + n); }
inline void br_sha256_out(const br_sha256_context *c, void *out) { memcpy(out, fakecrypto::sha256(c->data).data(), 32); }
inline const uint8_t br_no_salt = 0;
#define BR_HKDF_NO_SALT (&br_no_salt)
struct br_hkdf_context { fakecrypto::Bytes salt, input, prk; };
inline void br_hkdf_init(br_hkdf_context *c, const br_hash_class *, const void *s, size_t n) { const auto *p = static_cast<const uint8_t *>(s); c->salt.assign(p, p + n); c->input.clear(); }
inline void br_hkdf_inject(br_hkdf_context *c, const void *d, size_t n) { const auto *p = static_cast<const uint8_t *>(d); c->input.insert(c->input.end(), p, p + n); }
inline void br_hkdf_flip(br_hkdf_context *c) { c->prk = fakecrypto::hmac(c->salt, c->input); }
inline size_t br_hkdf_produce(br_hkdf_context *c, const void *info, size_t n, void *out, size_t size) { // at most one block
  const auto *p = static_cast<const uint8_t *>(info);
  fakecrypto::Bytes t(p, p + n); t.push_back(1);
  memcpy(out, fakecrypto::hmac(c->prk, t).data(), size); return size;
}
struct br_block_ctrcbc_class {};
struct br_aes_small_ctrcbc_keys { const br_block_ctrcbc_class *vtable; fakecrypto::Aes aes; };
inline void br_aes_small_ctrcbc_init(br_aes_small_ctrcbc_keys *c, const void *k, size_t) { c->vtable = nullptr; c->aes.init(static_cast<const uint8_t *>(k)); }
struct br_ccm_context { const fakecrypto::Aes *aes; uint8_t nonce[13], tag[16]; size_t tagSize; fakecrypto::Bytes aad; };
inline void br_ccm_init(br_ccm_context *c, const br_block_ctrcbc_class **b) { c->aes = &reinterpret_cast<br_aes_small_ctrcbc_keys *>(b)->aes; c->aad.clear(); }
inline int br_ccm_reset(br_ccm_context *c, const void *n, size_t size, uint64_t, uint64_t, size_t tag) { if (size != 13) return 0; memcpy(c->nonce, n, 13); c->tagSize = tag; return 1; }
inline void br_ccm_aad_inject(br_ccm_context *c, const void *d, size_t n) { const auto *p = static_cast<const uint8_t *>(d); c->aad.insert(c->aad.end(), p, p + n); }
inline void br_ccm_flip(br_ccm_context *) {}
inline void br_ccm_run(br_ccm_context *c, int encrypt, void *data, size_t n) {
  auto *d = static_cast<uint8_t *>(data);
  auto stream = [&](size_t i, uint8_t *b) { b[0] = 1; memcpy(b + 1, c->nonce, 13); b[14] = uint8_t(i >> 8); b[15] = uint8_t(i); c->aes->block(b); };
  auto apply = [&]() { for (size_t i = 0; i < n; i += 16) { uint8_t b[16]; stream(i / 16 + 1, b); for (size_t j = 0; j < 16 && i + j < n; ++j) d[i+j] ^= b[j]; } };
  if (!encrypt) apply();
  uint8_t x[16]; // first block: flags, nonce, length
  x[0] = uint8_t(0x41 | ((c->tagSize - 2) / 2) << 3); memcpy(x + 1, c->nonce, 13); x[14] = uint8_t(n >> 8); x[15] = uint8_t(n);
  c->aes->block(x);
  fakecrypto::Bytes m{uint8_t(c->aad.size() >> 8), uint8_t(c->aad.size())};
  m.insert(m.end(), c->aad.begin(), c->aad.end()); while (m.size() % 16) m.push_back(0);
  m.insert(m.end(), d, d + n); while (m.size() % 16) m.push_back(0);
  for (size_t i = 0; i < m.size(); i += 16) { for (int j = 0; j < 16; ++j) x[j] ^= m[i+j]; c->aes->block(x); }
  uint8_t b[16]; stream(0, b);
  for (int i = 0; i < 16; ++i) c->tag[i] = x[i] ^ b[i];
  if (encrypt) apply();
}
inline size_t br_ccm_get_tag(br_ccm_context *c, void *t) { memcpy(t, c->tag, c->tagSize); return c->tagSize; }
inline uint32_t br_ccm_check_tag(br_ccm_context *c, const void *t) { return memcmp(t, c->tag, c->tagSize) == 0; }
