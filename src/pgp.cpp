// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - signature check of the drive database
// Copyright (c) 2026 Markus Debus
//
// "Never write your own crypto" is about secrets. Here is none: a public key, a public file and a
// question with the answer yes or no. The same code runs on both systems, and needs no library.
#include "pgp.h"
#include "dbkey.h"
#include <algorithm>
#include <cstring>

namespace nbl {

// ---------------------------------------------------------------------------
// SHA-256 and SHA-512 (FIPS 180-4): the same machine in two sizes. The constants of SHA-256 are the
// upper halves of the first 64 of SHA-512

static const uint64_t K[80] = {
  0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull, 0x3956c25bf348b538ull, 0x59f111f1b605d019ull, 0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull,
  0xd807aa98a3030242ull, 0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull, 0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull, 0xc19bf174cf692694ull,
  0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull, 0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull, 0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
  0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull, 0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull, 0x06ca6351e003826full, 0x142929670a0e6e70ull,
  0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull, 0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull,
  0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull, 0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull, 0xd192e819d6ef5218ull, 0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
  0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull, 0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull, 0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull,
  0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull, 0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull,
  0xca273eceea26619cull, 0xd186b8c721c0c207ull, 0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull, 0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
  0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull, 0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull, 0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull
};

template <class W> struct Sha2 {
  static constexpr unsigned BITS = sizeof(W) * 8, BLOCK = sizeof(W) * 16, ROUNDS = BITS == 32 ? 64 : 80;
  W h[8];

  static W ror(W x, unsigned n) { return (W)((x >> n) | (x << (BITS - n))); }
  void block(const uint8_t * p)
  {
    static const unsigned R32[] = { 7, 18, 3, 17, 19, 10, 6, 11, 25, 2, 13, 22 }, R64[] = { 1, 8, 7, 19, 61, 6, 14, 18, 41, 28, 34, 39 };
    const unsigned * r = BITS == 32 ? R32 : R64;
    W w[80];
    for (unsigned i = 0; i < 16; i++) { w[i] = 0; for (unsigned j = 0; j < sizeof(W); j++) w[i] = (W)(w[i] << 8 | p[i * sizeof(W) + j]); }
    for (unsigned i = 16; i < ROUNDS; i++)
      w[i] = (W)(w[i - 16] + (ror(w[i - 15], r[0]) ^ ror(w[i - 15], r[1]) ^ (w[i - 15] >> r[2])) + w[i - 7] + (ror(w[i - 2], r[3]) ^ ror(w[i - 2], r[4]) ^ (w[i - 2] >> r[5])));
    W v[8];
    memcpy(v, h, sizeof(v));
    for (unsigned i = 0; i < ROUNDS; i++) {
      const W k = BITS == 32 ? (W)(K[i] >> 32) : (W)K[i];
      const W a = (W)(v[7] + (ror(v[4], r[6]) ^ ror(v[4], r[7]) ^ ror(v[4], r[8])) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k + w[i]);
      const W b = (W)((ror(v[0], r[9]) ^ ror(v[0], r[10]) ^ ror(v[0], r[11])) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2])));
      for (int j = 7; j > 0; j--) v[j] = v[j - 1];
      v[4] = (W)(v[4] + a);
      v[0] = (W)(a + b);
    }
    for (int i = 0; i < 8; i++) h[i] = (W)(h[i] + v[i]);
  }
  std::vector<uint8_t> all(const std::string & data)
  {
    const uint8_t * p = (const uint8_t *)data.data();
    size_t n = data.size();
    for (; n >= BLOCK; n -= BLOCK, p += BLOCK) block(p);
    std::vector<uint8_t> t(p, p + n);
    t.push_back(0x80);
    while (t.size() % BLOCK != BLOCK - 8) t.push_back(0);        // the upper half of the long length of SHA-512 is zero as well
    if (BITS == 64 && n >= BLOCK - 16) while (t.size() < 2 * BLOCK - 8) t.push_back(0);
    for (int i = 7; i >= 0; i--) t.push_back((uint8_t)((uint64_t)data.size() * 8 >> (i * 8)));
    for (size_t i = 0; i < t.size(); i += BLOCK) block(&t[i]);
    std::vector<uint8_t> r;
    for (W x : h) for (int i = (int)sizeof(W) - 1; i >= 0; i--) r.push_back((uint8_t)(x >> (i * 8)));
    return r;
  }
};

std::vector<uint8_t> sha2(bool sha512, const std::string & data)
{
  if (sha512) {
    Sha2<uint64_t> s = { { 0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull, 0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull } };
    return s.all(data);
  }
  Sha2<uint32_t> s = { { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 } };
  return s.all(data);
}

// ---------------------------------------------------------------------------
// RSA: signature ^ 65537 mod N. Numbers are 128 digits of 32 bits, the lowest first

static const size_t DIGITS = sizeof(DRIVEDB_KEY_N) / 4;
struct Big { uint32_t d[DIGITS]; };

static Big from_bytes(const uint8_t * p)
{
  Big r;
  for (size_t i = 0; i < DIGITS; i++) { const uint8_t * q = p + sizeof(DRIVEDB_KEY_N) - 4 - 4 * i; r.d[i] = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3]; }
  return r;
}
static bool less(const Big & a, const Big & b)
{
  for (size_t i = DIGITS; i--;) if (a.d[i] != b.d[i]) return a.d[i] < b.d[i];
  return false;
}
static void subtract(Big & a, const Big & b)
{
  uint64_t c = 0;
  for (size_t i = 0; i < DIGITS; i++) { const uint64_t x = (uint64_t)a.d[i] - b.d[i] - c; a.d[i] = (uint32_t)x; c = x >> 63; }
}

// a * b / 2^4096 mod n (Montgomery)
static Big mont(const Big & a, const Big & b, const Big & n, uint32_t inv)
{
  uint32_t t[DIGITS + 2] = {};
  for (size_t i = 0; i < DIGITS; i++) {
    uint64_t c = 0;
    for (size_t j = 0; j < DIGITS; j++) { c += (uint64_t)a.d[j] * b.d[i] + t[j]; t[j] = (uint32_t)c; c >>= 32; }
    c += t[DIGITS]; t[DIGITS] = (uint32_t)c; t[DIGITS + 1] = (uint32_t)(c >> 32);
    const uint32_t m = t[0] * inv;
    c = ((uint64_t)m * n.d[0] + t[0]) >> 32;
    for (size_t j = 1; j < DIGITS; j++) { c += (uint64_t)m * n.d[j] + t[j]; t[j - 1] = (uint32_t)c; c >>= 32; }
    c += t[DIGITS]; t[DIGITS - 1] = (uint32_t)c;
    t[DIGITS] = t[DIGITS + 1] + (uint32_t)(c >> 32);
  }
  Big r;
  memcpy(r.d, t, sizeof(r.d));
  if (t[DIGITS] || !less(r, n)) subtract(r, n);
  return r;
}

static bool rsa_ok(bool sha512, const std::vector<uint8_t> & digest, const std::vector<uint8_t> & sig)
{
  const Big n = from_bytes(DRIVEDB_KEY_N), s = from_bytes(sig.data());
  if (!less(s, n)) return false;
  uint32_t inv = 1;                                    // -1 / n mod 2^32, by Newton
  for (int i = 0; i < 5; i++) inv *= 2 - n.d[0] * inv;
  inv = 0 - inv;
  Big r = {};                                          // 2^8192 mod n, by doubling 1 often enough
  r.d[0] = 1;
  for (size_t i = 0; i < 2 * 32 * DIGITS; i++) {
    uint32_t c = 0;
    for (auto & x : r.d) { const uint32_t y = x >> 31; x = x << 1 | c; c = y; }
    if (c || !less(r, n)) subtract(r, n);
  }
  const Big m = mont(s, r, n, inv);
  Big x = m;
  for (int i = 0; i < 16; i++) x = mont(x, x, n, inv);
  x = mont(x, m, n, inv);
  Big one = {};
  one.d[0] = 1;
  x = mont(x, one, n, inv);

  // PKCS #1: 00 01 FF ... FF 00, which hash it is, the hash. Everything has to fit, not just the end
  static const uint8_t ID[] = { 0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20 };
  std::vector<uint8_t> id(ID, ID + sizeof(ID));
  if (sha512) { id[1] = 0x51; id[14] = 0x03; id[18] = 0x40; }
  std::vector<uint8_t> want = { 0x00, 0x01 };
  want.resize(sizeof(DRIVEDB_KEY_N) - 1 - id.size() - digest.size(), 0xff);
  want.push_back(0x00);
  want.insert(want.end(), id.begin(), id.end());
  want.insert(want.end(), digest.begin(), digest.end());
  const Big w = from_bytes(want.data());
  return !memcmp(w.d, x.d, sizeof(w.d));
}

// ---------------------------------------------------------------------------
// OpenPGP (RFC 9580)

static std::vector<uint8_t> dearmor(const std::string & asc)
{
  std::vector<uint8_t> r;
  size_t p = asc.find("-----BEGIN PGP SIGNATURE-----");
  if (p == std::string::npos) return r;
  p = std::min(asc.find("\n\n", p), asc.find("\n\r\n", p));      // the headers end with an empty line
  if (p == std::string::npos) return r;
  uint32_t acc = 0;
  int bits = 0;
  for (; p < asc.size(); p++) {
    const char c = asc[p];
    const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
    if (v < 0) {
      if (c == '\n' || c == '\r') continue;
      break;                                           // '=': padding or checksum; '-': the end
    }
    acc = acc << 6 | (uint32_t)v;
    if ((bits += 6) >= 8) r.push_back((uint8_t)(acc >> (bits -= 8)));
  }
  return r;
}

bool drivedb_signature_ok(const std::string & data, const std::string & asc)
{
  const std::vector<uint8_t> p = dearmor(asc);
  if (p.size() < 16) return false;
  // Packet header: signature with a length of two bytes, in the old or the new format
  size_t len;
  if (p[0] == 0x89) len = (size_t)p[1] << 8 | p[2];
  else if (p[0] == 0xC2 && p[1] >= 192 && p[1] < 224) len = ((size_t)(p[1] - 192) << 8) + p[2] + 192;
  else return false;
  if (len < 12 || 3 + len > p.size()) return false;
  const uint8_t * s = p.data() + 3;
  // Version 4, signature of binary data, RSA, SHA-256 or SHA-512
  if (s[0] != 4 || s[1] != 0 || s[2] != 1 || (s[3] != 8 && s[3] != 10)) return false;
  const bool sha512 = s[3] == 10;
  const size_t hashed = 6 + ((size_t)s[4] << 8 | s[5]);
  if (hashed + 2 > len) return false;
  size_t i = hashed + 2 + ((size_t)s[hashed] << 8 | s[hashed + 1]);      // the part that is not hashed says nothing we could trust
  if (i + 4 > len) return false;
  const size_t n = (((size_t)s[i + 2] << 8 | s[i + 3]) + 7) / 8;
  i += 4;
  if (!n || n > sizeof(DRIVEDB_KEY_N) || i + n > len) return false;
  std::vector<uint8_t> sig(sizeof(DRIVEDB_KEY_N) - n, 0);                // OpenPGP drops leading zeros
  sig.insert(sig.end(), s + i, s + i + n);
  std::string x = data;
  x.append((const char *)s, hashed);
  for (int b : { 4, 0xff, (int)(hashed >> 24) & 0xff, (int)(hashed >> 16) & 0xff, (int)(hashed >> 8) & 0xff, (int)hashed & 0xff }) x += (char)b;
  return rsa_ok(sha512, sha2(sha512, x), sig);
}

} // namespace nbl
