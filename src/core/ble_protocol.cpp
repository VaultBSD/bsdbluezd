/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/ble_protocol.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bsdbluezd::ble {

  namespace {

    // --- FIPS-197 AES-128 ---
    constexpr std::array<std::uint8_t, 256> kAesSbox = {
        0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82,
        0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26,
        0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15, 0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96,
        0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
        0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb,
        0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf, 0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f,
        0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff,
        0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
        0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32,
        0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d,
        0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08, 0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6,
        0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
        0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e,
        0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf, 0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
        0xb0, 0x54, 0xbb, 0x16,
    };

    constexpr std::array<std::uint8_t, 11> kRcon = {
        0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36,
    };

    [[nodiscard]] std::uint8_t gfMul2(std::uint8_t x) noexcept {
      const auto shifted = static_cast<std::uint8_t>(static_cast<unsigned>(x) << 1U);
      return ((x & 0x80U) != 0U) ? static_cast<std::uint8_t>(shifted ^ 0x1BU) : shifted;
    }

    [[nodiscard]] std::array<std::uint8_t, 16>
    xor16(std::span<const std::uint8_t, 16> a, std::span<const std::uint8_t, 16> b) noexcept {
      std::array<std::uint8_t, 16> out{};
      for (std::size_t i = 0U; i < 16U; ++i) {
        out[i] = static_cast<std::uint8_t>(a[i] ^ b[i]);
      }
      return out;
    }

    void reverseCopy(std::span<const std::uint8_t> src, std::span<std::uint8_t> dst) noexcept {
      const std::size_t n = std::min(src.size(), dst.size());
      for (std::size_t i = 0U; i < n; ++i) {
        dst[i] = src[n - 1U - i];
      }
    }

    [[nodiscard]] std::array<std::uint8_t, 16> reverse16(std::span<const std::uint8_t, 16> in) noexcept {
      std::array<std::uint8_t, 16> out{};
      reverseCopy(in, out);
      return out;
    }

    [[nodiscard]] std::array<std::uint8_t, 16> shiftLeft1Bit(std::span<const std::uint8_t, 16> in) noexcept {
      std::array<std::uint8_t, 16> out{};
      std::uint8_t overflow = 0U;
      for (std::size_t idx = 16U; idx > 0U; --idx) {
        const std::size_t i = idx - 1U;
        out[i] = static_cast<std::uint8_t>((static_cast<unsigned>(in[i]) << 1U) | overflow);
        overflow = ((in[i] & 0x80U) != 0U) ? 1U : 0U;
      }
      return out;
    }

    // --- NIST P-256 Field & Curve Arithmetic (8 x uint32_t little-endian limbs) ---
    using Fe = std::array<std::uint32_t, 8>;

    // p = 2^256 - 2^224 + 2^192 + 2^96 - 1
    constexpr Fe kP256P = {
        0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000001U, 0xFFFFFFFFU,
    };
    // b = 5AC635D8 AA3A93E7 B3EBBD55 769886BC 651D06B0 CC53B0F6 3BCE3C3E 27D2604B
    constexpr Fe kP256B = {
        0x27D2604BU, 0x3BCE3C3EU, 0xCC53B0F6U, 0x651D06B0U, 0x769886BCU, 0xB3EBBD55U, 0xAA3A93E7U, 0x5AC635D8U,
    };
    // Gx = 6B17D1F2 E12C4247 F8BCE6E5 63A440F2 77037D81 2DEB33A0 F4A13945 D898C296
    constexpr Fe kP256Gx = {
        0xD898C296U, 0xF4A13945U, 0x2DEB33A0U, 0x77037D81U, 0x63A440F2U, 0xF8BCE6E5U, 0xE12C4247U, 0x6B17D1F2U,
    };
    // Gy = 4FE342E2 FE1A7F9B 8EE7EB4A 7C0F9E16 2BCE3357 6B315ECE CBB64068 37BF51F5
    constexpr Fe kP256Gy = {
        0x37BF51F5U, 0xCBB64068U, 0x6B315ECEU, 0x2BCE3357U, 0x7C0F9E16U, 0x8EE7EB4AU, 0xFE1A7F9BU, 0x4FE342E2U,
    };
    // R^2 mod p (Montgomery R = 2^256)
    constexpr Fe kP256R2 = {
        0x00000003U, 0x00000000U, 0xFFFFFFFFU, 0xFFFFFFFBU, 0xFFFFFFFEU, 0xFFFFFFFFU, 0xFFFFFFFDU, 0x00000004U,
    };

    [[nodiscard]] bool feIsZero(const Fe& a) noexcept {
      return std::ranges::all_of(a, [](std::uint32_t w) noexcept { return w == 0U; });
    }

    [[nodiscard]] int feCmp(const Fe& a, const Fe& b) noexcept {
      for (std::size_t idx = 8U; idx > 0U; --idx) {
        const std::size_t i = idx - 1U;
        if (a[i] < b[i]) {
          return -1;
        }
        if (a[i] > b[i]) {
          return 1;
        }
      }
      return 0;
    }

    [[nodiscard]] Fe feAddRaw(const Fe& a, const Fe& b, std::uint32_t& carryOut) noexcept {
      Fe out{};
      std::uint64_t carry = 0U;
      for (std::size_t i = 0U; i < 8U; ++i) {
        const std::uint64_t sum = static_cast<std::uint64_t>(a[i]) + b[i] + carry;
        out[i] = static_cast<std::uint32_t>(sum & 0xFFFFFFFFU);
        carry = sum >> 32U;
      }
      carryOut = static_cast<std::uint32_t>(carry);
      return out;
    }

    [[nodiscard]] Fe feSubRaw(const Fe& a, const Fe& b, std::uint32_t& borrowOut) noexcept {
      Fe out{};
      std::int64_t borrow = 0;
      for (std::size_t i = 0U; i < 8U; ++i) {
        const std::int64_t diff = static_cast<std::int64_t>(a[i]) - static_cast<std::int64_t>(b[i]) - borrow;
        if (diff < 0) {
          out[i] = static_cast<std::uint32_t>(diff + static_cast<std::int64_t>(1ULL << 32U));
          borrow = 1;
        } else {
          out[i] = static_cast<std::uint32_t>(diff);
          borrow = 0;
        }
      }
      borrowOut = static_cast<std::uint32_t>(borrow);
      return out;
    }

    [[nodiscard]] Fe feAdd(const Fe& a, const Fe& b) noexcept {
      std::uint32_t carry = 0U;
      Fe s = feAddRaw(a, b, carry);
      if (carry != 0U || feCmp(s, kP256P) >= 0) {
        std::uint32_t dummy = 0U;
        s = feSubRaw(s, kP256P, dummy);
      }
      return s;
    }

    [[nodiscard]] Fe feSub(const Fe& a, const Fe& b) noexcept {
      std::uint32_t borrow = 0U;
      Fe d = feSubRaw(a, b, borrow);
      if (borrow != 0U) {
        std::uint32_t dummy = 0U;
        d = feAddRaw(d, kP256P, dummy);
      }
      return d;
    }

    // CIOS Montgomery multiplication mod kP256P (note p[0] = 0xFFFFFFFF, so (-p^-1 mod 2^32) == 1).
    [[nodiscard]] Fe feMontMul(const Fe& a, const Fe& b) noexcept {
      std::array<std::uint32_t, 10> t{};
      for (std::size_t i = 0U; i < 8U; ++i) {
        std::uint64_t carry = 0U;
        for (std::size_t j = 0U; j < 8U; ++j) {
          const std::uint64_t prod = (static_cast<std::uint64_t>(a[j]) * b[i]) + t[j] + carry;
          t[j] = static_cast<std::uint32_t>(prod & 0xFFFFFFFFU);
          carry = prod >> 32U;
        }
        const std::uint64_t top = static_cast<std::uint64_t>(t[8]) + carry;
        t[8] = static_cast<std::uint32_t>(top & 0xFFFFFFFFU);
        t[9] = static_cast<std::uint32_t>(top >> 32U);

        // m = t[0] * p' mod 2^32, where p' = -p^-1 mod 2^32 = 1.
        const std::uint32_t m = t[0];
        std::uint64_t redCarry =
            (static_cast<std::uint64_t>(t[0]) + (static_cast<std::uint64_t>(m) * kP256P[0])) >> 32U;
        for (std::size_t j = 1U; j < 8U; ++j) {
          const std::uint64_t red =
              static_cast<std::uint64_t>(t[j]) + (static_cast<std::uint64_t>(m) * kP256P[j]) + redCarry;
          t[j - 1U] = static_cast<std::uint32_t>(red & 0xFFFFFFFFU);
          redCarry = red >> 32U;
        }
        const std::uint64_t s8 = static_cast<std::uint64_t>(t[8]) + redCarry;
        t[7] = static_cast<std::uint32_t>(s8 & 0xFFFFFFFFU);
        t[8] = static_cast<std::uint32_t>(static_cast<std::uint64_t>(t[9]) + (s8 >> 32U));
        t[9] = 0U;
      }

      Fe res{};
      for (std::size_t i = 0U; i < 8U; ++i) {
        res[i] = t[i];
      }
      if (t[8] != 0U || feCmp(res, kP256P) >= 0) {
        std::uint32_t dummy = 0U;
        res = feSubRaw(res, kP256P, dummy);
      }
      return res;
    }

    [[nodiscard]] Fe feToMont(const Fe& a) noexcept { return feMontMul(a, kP256R2); }

    [[nodiscard]] Fe feFromMont(const Fe& a) noexcept {
      static constexpr Fe kOne = {1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
      return feMontMul(a, kOne);
    }

    [[nodiscard]] Fe feMontInv(const Fe& aMont) noexcept {
      // Computes a^(p-2) mod p in Montgomery domain.
      // p - 2 = FFFFFFFF 00000001 00000000 00000000 00000000 FFFFFFFF FFFFFFFF FFFFFFFD
      static constexpr Fe kPMinus2 = {
          0xFFFFFFFDU, 0xFFFFFFFFU, 0xFFFFFFFFU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000001U, 0xFFFFFFFFU,
      };
      Fe res = feToMont(Fe{1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U});
      Fe base = aMont;
      for (std::size_t limb = 0U; limb < 8U; ++limb) {
        for (std::uint32_t bit = 0U; bit < 32U; ++bit) {
          if (((kPMinus2[limb] >> bit) & 1U) != 0U) {
            res = feMontMul(res, base);
          }
          base = feMontMul(base, base);
        }
      }
      return res;
    }

    [[nodiscard]] Fe bytesBeToFe(std::span<const std::uint8_t, 32> be) noexcept {
      Fe out{};
      for (std::size_t i = 0U; i < 8U; ++i) {
        const std::size_t off = (7U - i) * 4U;
        out[i] = (static_cast<std::uint32_t>(be[off]) << 24U)
            | (static_cast<std::uint32_t>(be[off + 1U]) << 16U)
            | (static_cast<std::uint32_t>(be[off + 2U]) << 8U)
            | static_cast<std::uint32_t>(be[off + 3U]);
      }
      return out;
    }

    [[nodiscard]] std::array<std::uint8_t, 32> feToBytesBe(const Fe& f) noexcept {
      std::array<std::uint8_t, 32> out{};
      for (std::size_t i = 0U; i < 8U; ++i) {
        const std::size_t off = (7U - i) * 4U;
        out[off] = static_cast<std::uint8_t>((f[i] >> 24U) & 0xFFU);
        out[off + 1U] = static_cast<std::uint8_t>((f[i] >> 16U) & 0xFFU);
        out[off + 2U] = static_cast<std::uint8_t>((f[i] >> 8U) & 0xFFU);
        out[off + 3U] = static_cast<std::uint8_t>(f[i] & 0xFFU);
      }
      return out;
    }

    struct JacobianPoint {
      Fe x{};
      Fe y{};
      Fe z{};
      bool infinity = true;
    };

    [[nodiscard]] JacobianPoint jacDouble(const JacobianPoint& p) noexcept {
      if (p.infinity || feIsZero(p.y)) {
        return JacobianPoint{};
      }
      const Fe zz = feMontMul(p.z, p.z);
      const Fe m1 = feSub(p.x, zz);
      const Fe m2 = feAdd(p.x, zz);
      const Fe p2 = feMontMul(m1, m2);
      const Fe m = feAdd(p2, feAdd(p2, p2)); // 3*(x^2 - z^4) since a = -3

      const Fe y2 = feMontMul(p.y, p.y);
      const Fe xY2 = feMontMul(p.x, y2);
      const Fe s = feAdd(feAdd(xY2, xY2), feAdd(xY2, xY2)); // 4*x*y^2

      const Fe mSq = feMontMul(m, m);
      const Fe x3 = feSub(mSq, feAdd(s, s));

      const Fe y4 = feMontMul(y2, y2);
      const Fe y4_2 = feAdd(y4, y4);
      const Fe y4_4 = feAdd(y4_2, y4_2);
      const Fe y4_8 = feAdd(y4_4, y4_4);
      const Fe y3 = feSub(feMontMul(m, feSub(s, x3)), y4_8);

      const Fe yz = feMontMul(p.y, p.z);
      const Fe z3 = feAdd(yz, yz);

      return JacobianPoint{.x = x3, .y = y3, .z = z3, .infinity = false};
    }

    [[nodiscard]] JacobianPoint jacAdd(const JacobianPoint& p, const JacobianPoint& q) noexcept {
      if (p.infinity) {
        return q;
      }
      if (q.infinity) {
        return p;
      }
      const Fe z1Sq = feMontMul(p.z, p.z);
      const Fe z2Sq = feMontMul(q.z, q.z);
      const Fe u1 = feMontMul(p.x, z2Sq);
      const Fe u2 = feMontMul(q.x, z1Sq);
      const Fe z1Cu = feMontMul(z1Sq, p.z);
      const Fe z2Cu = feMontMul(z2Sq, q.z);
      const Fe s1 = feMontMul(p.y, z2Cu);
      const Fe s2 = feMontMul(q.y, z1Cu);

      if (u1 == u2) {
        if (s1 == s2) {
          return jacDouble(p);
        }
        return JacobianPoint{};
      }

      const Fe h = feSub(u2, u1);
      const Fe r = feSub(s2, s1);
      const Fe hSq = feMontMul(h, h);
      const Fe hCu = feMontMul(hSq, h);
      const Fe u1H2 = feMontMul(u1, hSq);

      const Fe x3 = feSub(feSub(feMontMul(r, r), hCu), feAdd(u1H2, u1H2));
      const Fe y3 = feSub(feMontMul(r, feSub(u1H2, x3)), feMontMul(s1, hCu));
      const Fe z3 = feMontMul(feMontMul(p.z, q.z), h);
      return JacobianPoint{.x = x3, .y = y3, .z = z3, .infinity = false};
    }

    [[nodiscard]] std::optional<std::pair<Fe, Fe>>
    scalarMulP256(const Fe& scalar, const Fe& affineX, const Fe& affineY) noexcept {
      if (feIsZero(scalar)) {
        return std::nullopt;
      }
      const JacobianPoint base{
          .x = feToMont(affineX),
          .y = feToMont(affineY),
          .z = feToMont(Fe{1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U}),
          .infinity = false,
      };
      JacobianPoint acc{};
      for (std::size_t idx = 256U; idx > 0U; --idx) {
        const std::size_t bitIdx = idx - 1U;
        acc = jacDouble(acc);
        const std::size_t limb = bitIdx / 32U;
        const auto bit = static_cast<std::uint32_t>(bitIdx % 32U);
        if (((scalar[limb] >> bit) & 1U) != 0U) {
          acc = jacAdd(acc, base);
        }
      }
      if (acc.infinity || feIsZero(acc.z)) {
        return std::nullopt;
      }
      const Fe zInv = feMontInv(acc.z);
      const Fe zInv2 = feMontMul(zInv, zInv);
      const Fe zInv3 = feMontMul(zInv2, zInv);
      return std::pair<Fe, Fe>{
          feFromMont(feMontMul(acc.x, zInv2)),
          feFromMont(feMontMul(acc.y, zInv3)),
      };
    }

    [[nodiscard]] std::uint16_t readU16Le(std::span<const std::uint8_t> d, std::size_t off) noexcept {
      return static_cast<std::uint16_t>(static_cast<unsigned>(d[off]) | (static_cast<unsigned>(d[off + 1U]) << 8U));
    }

    void appendU16Le(std::vector<std::uint8_t>& out, std::uint16_t v) {
      out.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(v) & 0xFFU));
      out.push_back(static_cast<std::uint8_t>((static_cast<unsigned>(v) >> 8U) & 0xFFU));
    }

    [[nodiscard]] std::uint8_t addrTypeByte(AddressType t) noexcept {
      return (t == AddressType::Random) ? 0x01U : 0x00U;
    }

    [[nodiscard]] std::string formatHexBytesLower(std::span<const std::uint8_t> bytes) {
      static constexpr std::array<char, 16> kHex = {'0', '1', '2', '3', '4', '5', '6', '7',
                                                    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
      std::string out;
      out.reserve(bytes.size() * 2U);
      for (const std::uint8_t b : bytes) {
        out.push_back(kHex[(static_cast<unsigned>(b) >> 4U) & 0x0FU]);
        out.push_back(kHex[static_cast<unsigned>(b) & 0x0FU]);
      }
      return out;
    }

    [[nodiscard]] std::pair<std::uint16_t, std::string> parseAttUuid(std::span<const std::uint8_t> raw) {
      if (raw.size() == 2U) {
        const std::uint16_t u16 = readU16Le(raw, 0U);
        const std::array<std::uint8_t, 2> be = {
            static_cast<std::uint8_t>(static_cast<unsigned>(u16) >> 8U),
            static_cast<std::uint8_t>(static_cast<unsigned>(u16) & 0xFFU),
        };
        const auto norm = normalizeUuid(formatHexBytesLower(be));
        return {u16, norm.value_or("")};
      }
      if (raw.size() == 16U) {
        std::array<std::uint8_t, 16> be{};
        reverseCopy(raw, be);
        const std::string hex = formatHexBytesLower(be);
        std::string full = hex.substr(0, 8)
            + "-"
            + hex.substr(8, 4)
            + "-"
            + hex.substr(12, 4)
            + "-"
            + hex.substr(16, 4)
            + "-"
            + hex.substr(20, 12);
        std::uint16_t u16 = 0U;
        if (full.starts_with("0000") && full.ends_with("-0000-1000-8000-00805f9b34fb")) {
          u16 = static_cast<std::uint16_t>((static_cast<unsigned>(be[2]) << 8U) | be[3]);
        }
        return {u16, std::move(full)};
      }
      return {0U, {}};
    }

    void
    makeAuthReqAndIo(std::uint8_t ioCap, std::uint8_t oob, std::uint8_t authReq, std::array<std::uint8_t, 3>& out) {
      // f6 IOcap parameter: MSB = authReq, mid = oob, LSB = ioCap
      out[0] = authReq;
      out[1] = oob;
      out[2] = ioCap;
    }

  } // namespace

  std::array<std::uint8_t, 16>
  aes128EncryptBlock(std::span<const std::uint8_t, 16> key, std::span<const std::uint8_t, 16> block) noexcept {
    std::array<std::uint8_t, 176> roundKeys{};
    std::copy_n(key.begin(), 16U, roundKeys.begin());
    for (std::size_t i = 4U; i < 44U; ++i) {
      std::array<std::uint8_t, 4> temp = {
          roundKeys[((i - 1U) * 4U) + 0U],
          roundKeys[((i - 1U) * 4U) + 1U],
          roundKeys[((i - 1U) * 4U) + 2U],
          roundKeys[((i - 1U) * 4U) + 3U],
      };
      if ((i % 4U) == 0U) {
        const std::uint8_t t0 = temp[0];
        temp[0] = static_cast<std::uint8_t>(kAesSbox[temp[1]] ^ kRcon[i / 4U]);
        temp[1] = kAesSbox[temp[2]];
        temp[2] = kAesSbox[temp[3]];
        temp[3] = kAesSbox[t0];
      }
      for (std::size_t j = 0U; j < 4U; ++j) {
        roundKeys[(i * 4U) + j] = static_cast<std::uint8_t>(roundKeys[((i - 4U) * 4U) + j] ^ temp[j]);
      }
    }

    std::array<std::uint8_t, 16> state{};
    for (std::size_t i = 0U; i < 16U; ++i) {
      state[i] = static_cast<std::uint8_t>(block[i] ^ roundKeys[i]);
    }

    for (std::size_t round = 1U; round <= 10U; ++round) {
      for (std::uint8_t& b : state) {
        b = kAesSbox[b];
      }
      // ShiftRows (column-major layout)
      std::swap(state[1], state[5]);
      std::swap(state[5], state[9]);
      std::swap(state[9], state[13]);

      std::swap(state[2], state[10]);
      std::swap(state[6], state[14]);

      std::swap(state[15], state[11]);
      std::swap(state[11], state[7]);
      std::swap(state[7], state[3]);

      if (round < 10U) {
        for (std::size_t col = 0U; col < 4U; ++col) {
          const std::size_t c = col * 4U;
          const std::uint8_t a0 = state[c];
          const std::uint8_t a1 = state[c + 1U];
          const std::uint8_t a2 = state[c + 2U];
          const std::uint8_t a3 = state[c + 3U];
          const unsigned u0 = a0;
          const unsigned u1 = a1;
          const unsigned u2 = a2;
          const unsigned u3 = a3;
          const unsigned t = u0 ^ u1 ^ u2 ^ u3;
          state[c + 0U] = static_cast<std::uint8_t>(u0 ^ t ^ gfMul2(static_cast<std::uint8_t>(u0 ^ u1)));
          state[c + 1U] = static_cast<std::uint8_t>(u1 ^ t ^ gfMul2(static_cast<std::uint8_t>(u1 ^ u2)));
          state[c + 2U] = static_cast<std::uint8_t>(u2 ^ t ^ gfMul2(static_cast<std::uint8_t>(u2 ^ u3)));
          state[c + 3U] = static_cast<std::uint8_t>(u3 ^ t ^ gfMul2(static_cast<std::uint8_t>(u3 ^ u0)));
        }
      }

      const std::size_t rkOff = round * 16U;
      for (std::size_t i = 0U; i < 16U; ++i) {
        state[i] = static_cast<std::uint8_t>(state[i] ^ roundKeys[rkOff + i]);
      }
    }
    return state;
  }

  std::array<std::uint8_t, 16>
  aesCmac(std::span<const std::uint8_t, 16> key, std::span<const std::uint8_t> message) noexcept {
    static constexpr std::array<std::uint8_t, 16> kZero{};
    const auto l = aes128EncryptBlock(key, kZero);

    auto mulRb = [](const std::array<std::uint8_t, 16>& in) noexcept {
      auto res = shiftLeft1Bit(in);
      if ((in[0] & 0x80U) != 0U) {
        res[15] = static_cast<std::uint8_t>(res[15] ^ 0x87U);
      }
      return res;
    };

    const auto k1 = mulRb(l);
    const auto k2 = mulRb(k1);

    std::size_t nBlocks = (message.size() + 15U) / 16U;
    bool completeLast = true;
    if (nBlocks == 0U) {
      nBlocks = 1U;
      completeLast = false;
    } else if ((message.size() % 16U) != 0U) {
      completeLast = false;
    }

    std::array<std::uint8_t, 16> lastBlock{};
    const std::size_t lastOff = (nBlocks - 1U) * 16U;
    if (completeLast) {
      for (std::size_t i = 0U; i < 16U; ++i) {
        lastBlock[i] = static_cast<std::uint8_t>(message[lastOff + i] ^ k1[i]);
      }
    } else {
      const std::size_t rem = message.size() - lastOff;
      std::copy_n(message.data() + lastOff, rem, lastBlock.begin());
      lastBlock[rem] = 0x80U;
      lastBlock = xor16(lastBlock, k2);
    }

    std::array<std::uint8_t, 16> x{};
    for (std::size_t b = 0U; b + 1U < nBlocks; ++b) {
      std::array<std::uint8_t, 16> blk{};
      std::copy_n(message.data() + (b * 16U), 16U, blk.begin());
      x = aes128EncryptBlock(key, xor16(x, blk));
    }
    return aes128EncryptBlock(key, xor16(x, lastBlock));
  }

  std::array<std::uint8_t, 3>
  smpAh(std::span<const std::uint8_t, 16> irkBe, std::span<const std::uint8_t, 3> prandBe) noexcept {
    std::array<std::uint8_t, 16> r{};
    r[13] = prandBe[0];
    r[14] = prandBe[1];
    r[15] = prandBe[2];
    const auto enc = aes128EncryptBlock(irkBe, r);
    return {enc[13], enc[14], enc[15]};
  }

  bool resolveRpa(const BdAddr& rpa, std::span<const std::uint8_t, 16> irkLe) noexcept {
    if ((rpa.bytes[0] & 0xC0U) != 0x40U) {
      return false;
    }
    const auto irkBe = reverse16(irkLe);
    const std::array<std::uint8_t, 3> prand = {rpa.bytes[0], rpa.bytes[1], rpa.bytes[2]};
    const auto h = smpAh(irkBe, prand);
    return h[0] == rpa.bytes[3] && h[1] == rpa.bytes[4] && h[2] == rpa.bytes[5];
  }

  std::array<std::uint8_t, 16> smpC1(
      std::span<const std::uint8_t, 16> tkBe, std::span<const std::uint8_t, 16> randBe,
      std::span<const std::uint8_t, 7> preqWire, std::span<const std::uint8_t, 7> presWire, std::uint8_t iat,
      const BdAddr& ia, std::uint8_t rat, const BdAddr& ra
  ) noexcept {
    std::array<std::uint8_t, 16> p1{};
    reverseCopy(presWire, std::span<std::uint8_t, 7>(p1.data(), 7U));
    reverseCopy(preqWire, std::span<std::uint8_t, 7>(p1.data() + 7U, 7U));
    p1[14] = rat;
    p1[15] = iat;

    std::array<std::uint8_t, 16> p2{};
    std::copy_n(ia.bytes.begin(), 6U, p2.data() + 4U);
    std::copy_n(ra.bytes.begin(), 6U, p2.data() + 10U);

    const auto step1 = aes128EncryptBlock(tkBe, xor16(randBe, p1));
    return aes128EncryptBlock(tkBe, xor16(step1, p2));
  }

  std::array<std::uint8_t, 16> smpS1(
      std::span<const std::uint8_t, 16> tkBe, std::span<const std::uint8_t, 16> r1Be,
      std::span<const std::uint8_t, 16> r2Be
  ) noexcept {
    // r' = r1[64 bits LSB] || r2[64 bits LSB] -> in BE: r'[0..7]=r1[8..15], r'[8..15]=r2[8..15]
    std::array<std::uint8_t, 16> rp{};
    std::copy_n(r1Be.data() + 8U, 8U, rp.data());
    std::copy_n(r2Be.data() + 8U, 8U, rp.data() + 8U);
    return aes128EncryptBlock(tkBe, rp);
  }

  std::optional<P256KeyPair> deriveP256PublicKey(std::span<const std::uint8_t, 32> privateKeyBe) noexcept {
    const Fe priv = bytesBeToFe(privateKeyBe);
    const auto pt = scalarMulP256(priv, kP256Gx, kP256Gy);
    if (!pt.has_value()) {
      return std::nullopt;
    }
    P256KeyPair kp;
    std::copy_n(privateKeyBe.begin(), 32U, kp.privateKey.begin());
    kp.publicX = feToBytesBe(pt->first);
    kp.publicY = feToBytesBe(pt->second);
    return kp;
  }

  P256KeyPair generateP256KeyPair(std::span<const std::uint8_t, 32> entropy) {
    std::array<std::uint8_t, 32> candidate{};
    std::copy_n(entropy.begin(), 32U, candidate.begin());
    for (std::uint32_t attempt = 0U; attempt < 16U; ++attempt) {
      candidate[31] = static_cast<std::uint8_t>(candidate[31] ^ static_cast<std::uint8_t>(attempt + 1U));
      candidate[0] &= 0x7FU; // Keep strictly below curve order n (~0xFFFFFFFF00000000...)
      if (auto kp = deriveP256PublicKey(candidate); kp.has_value()) {
        return *kp;
      }
    }
    std::array<std::uint8_t, 32> fallback{};
    fallback[31] = 1U;
    return *deriveP256PublicKey(fallback);
  }

  bool isValidP256PublicKey(
      std::span<const std::uint8_t, 32> publicXBe, std::span<const std::uint8_t, 32> publicYBe
  ) noexcept {
    const Fe x = bytesBeToFe(publicXBe);
    const Fe y = bytesBeToFe(publicYBe);
    if (feCmp(x, kP256P) >= 0 || feCmp(y, kP256P) >= 0 || (feIsZero(x) && feIsZero(y))) {
      return false;
    }
    const Fe xm = feToMont(x);
    const Fe ym = feToMont(y);
    const Fe bm = feToMont(kP256B);

    const Fe lhs = feMontMul(ym, ym);
    const Fe x2 = feMontMul(xm, xm);
    const Fe x3 = feMontMul(x2, xm);
    const Fe threeX = feAdd(xm, feAdd(xm, xm));
    const Fe rhs = feAdd(feSub(x3, threeX), bm);
    return lhs == rhs;
  }

  std::optional<std::array<std::uint8_t, 32>> computeP256DhKey(
      std::span<const std::uint8_t, 32> privateKeyBe, std::span<const std::uint8_t, 32> peerPublicXBe,
      std::span<const std::uint8_t, 32> peerPublicYBe
  ) noexcept {
    if (!isValidP256PublicKey(peerPublicXBe, peerPublicYBe)) {
      return std::nullopt;
    }
    const Fe priv = bytesBeToFe(privateKeyBe);
    const Fe px = bytesBeToFe(peerPublicXBe);
    const Fe py = bytesBeToFe(peerPublicYBe);
    const auto res = scalarMulP256(priv, px, py);
    if (!res.has_value()) {
      return std::nullopt;
    }
    return feToBytesBe(res->first);
  }

  std::array<std::uint8_t, 16> smpF4(
      std::span<const std::uint8_t, 32> uBe, std::span<const std::uint8_t, 32> vBe,
      std::span<const std::uint8_t, 16> xBe, std::uint8_t z
  ) noexcept {
    std::array<std::uint8_t, 65> msg{};
    std::copy_n(uBe.begin(), 32U, msg.data());
    std::copy_n(vBe.begin(), 32U, msg.data() + 32U);
    msg[64] = z;
    return aesCmac(xBe, msg);
  }

  F5Result smpF5(
      std::span<const std::uint8_t, 32> wBe, std::span<const std::uint8_t, 16> n1Be,
      std::span<const std::uint8_t, 16> n2Be, std::uint8_t a1Type, const BdAddr& a1, std::uint8_t a2Type,
      const BdAddr& a2
  ) noexcept {
    static constexpr std::array<std::uint8_t, 16> kSalt = {
        0x6C, 0x88, 0x83, 0x91, 0xAA, 0xF5, 0xA5, 0x38, 0x60, 0x37, 0x0B, 0xDB, 0x5A, 0x60, 0x83, 0xBE,
    };
    const auto t = aesCmac(kSalt, wBe);

    std::array<std::uint8_t, 53> msg{};
    msg[0] = 0x00U;
    msg[1] = 0x62U;
    msg[2] = 0x74U;
    msg[3] = 0x6CU;
    msg[4] = 0x65U;
    std::copy_n(n1Be.begin(), 16U, msg.data() + 5U);
    std::copy_n(n2Be.begin(), 16U, msg.data() + 21U);
    msg[37] = a1Type;
    std::copy_n(a1.bytes.begin(), 6U, msg.data() + 38U);
    msg[44] = a2Type;
    std::copy_n(a2.bytes.begin(), 6U, msg.data() + 45U);
    msg[51] = 0x01U;
    msg[52] = 0x00U;

    F5Result out;
    out.macKeyBe = aesCmac(t, msg);
    msg[0] = 0x01U;
    out.ltkBe = aesCmac(t, msg);
    return out;
  }

  std::array<std::uint8_t, 16> smpF6(
      std::span<const std::uint8_t, 16> wBe, std::span<const std::uint8_t, 16> n1Be,
      std::span<const std::uint8_t, 16> n2Be, std::span<const std::uint8_t, 16> rBe,
      std::span<const std::uint8_t, 3> ioCapBe, std::uint8_t a1Type, const BdAddr& a1, std::uint8_t a2Type,
      const BdAddr& a2
  ) noexcept {
    std::array<std::uint8_t, 65> msg{};
    std::copy_n(n1Be.begin(), 16U, msg.data());
    std::copy_n(n2Be.begin(), 16U, msg.data() + 16U);
    std::copy_n(rBe.begin(), 16U, msg.data() + 32U);
    std::copy_n(ioCapBe.begin(), 3U, msg.data() + 48U);
    msg[51] = a1Type;
    std::copy_n(a1.bytes.begin(), 6U, msg.data() + 52U);
    msg[58] = a2Type;
    std::copy_n(a2.bytes.begin(), 6U, msg.data() + 59U);
    return aesCmac(wBe, msg);
  }

  std::uint32_t smpG2(
      std::span<const std::uint8_t, 32> uBe, std::span<const std::uint8_t, 32> vBe,
      std::span<const std::uint8_t, 16> xBe, std::span<const std::uint8_t, 16> yBe
  ) noexcept {
    std::array<std::uint8_t, 80> msg{};
    std::copy_n(uBe.begin(), 32U, msg.data());
    std::copy_n(vBe.begin(), 32U, msg.data() + 32U);
    std::copy_n(yBe.begin(), 16U, msg.data() + 64U);
    const auto mac = aesCmac(xBe, msg);
    const std::uint32_t v = (static_cast<std::uint32_t>(mac[12]) << 24U)
        | (static_cast<std::uint32_t>(mac[13]) << 16U)
        | (static_cast<std::uint32_t>(mac[14]) << 8U)
        | static_cast<std::uint32_t>(mac[15]);
    return v % 1000000U;
  }

  namespace {

    [[nodiscard]] std::array<std::uint8_t, 16> deriveInitialNonce(std::span<const std::uint8_t, 32> entropy) noexcept {
      std::array<std::uint8_t, 16> seedKey{};
      std::copy_n(entropy.data(), 16U, seedKey.begin());
      std::array<std::uint8_t, 16> seedBlock{};
      std::copy_n(entropy.data() + 16U, 16U, seedBlock.begin());
      return aes128EncryptBlock(seedKey, seedBlock);
    }

    [[nodiscard]] std::uint32_t derivePasskeyFromNonce(std::span<const std::uint8_t, 16> naBe) noexcept {
      return ((static_cast<std::uint32_t>(naBe[0]) << 16U)
              | (static_cast<std::uint32_t>(naBe[1]) << 8U)
              | static_cast<std::uint32_t>(naBe[2]))
          % 1000000U;
    }

  } // namespace

  SmpInitiatorSession::SmpInitiatorSession(SmpConfig config)
      : m_config(config), m_naBe(deriveInitialNonce(m_config.entropy)), m_passkey(derivePasskeyFromNonce(m_naBe)) {}

  void SmpInitiatorSession::emitPdu(std::vector<std::uint8_t> pdu) {
    m_actions.emplace_back(SmpActionSendPdu{.pdu = std::move(pdu)});
  }

  void SmpInitiatorSession::failWith(std::uint8_t reason, bool sendPdu) {
    if (m_finished) {
      return;
    }
    if (sendPdu) {
      emitPdu({0x05U, reason});
    }
    m_state = State::Finished;
    m_finished = true;
    m_actions.emplace_back(SmpActionPairingFailed{.reason = reason});
  }

  bool SmpInitiatorSession::isWaitingForUser() const noexcept {
    return m_state == State::WaitUserInputForPhase2 || m_state == State::WaitUserNumericConfirm;
  }

  std::vector<SmpAction> SmpInitiatorSession::takeActions() {
    auto out = std::move(m_actions);
    m_actions.clear();
    return out;
  }

  std::uint8_t SmpInitiatorSession::currentPasskeyBitR() const noexcept {
    if (m_method != Method::PasskeyDisplay && m_method != Method::PasskeyInput) {
      return 0x00U;
    }
    const std::uint32_t bit = (m_passkey >> m_passkeyRound) & 1U;
    return static_cast<std::uint8_t>(0x80U | bit);
  }

  void SmpInitiatorSession::startPairing() {
    if (m_state != State::Idle && m_state != State::WaitPairingRsp) {
      return;
    }
    const auto authReq = static_cast<std::uint8_t>(
        0x01U | (m_config.mitm ? 0x04U : 0x00U) | (m_config.secureConnections ? 0x08U : 0x00U)
    );
    m_preq = {0x01U, m_config.ioCapability, 0x00U, authReq, 16U, 0x02U, 0x03U};
    emitPdu(std::vector<std::uint8_t>(m_preq.begin(), m_preq.end()));
    m_state = State::WaitPairingRsp;
  }

  void SmpInitiatorSession::sendPairingConfirmForRound() {
    std::array<std::uint8_t, 16> confirmBe{};
    if (m_lesc) {
      // Phase 2 Passkey Entry round i random mixed with round index
      if (m_passkeyRound > 0U) {
        m_naBe[15] = static_cast<std::uint8_t>(m_naBe[15] ^ m_passkeyRound);
      }
      confirmBe = smpF4(m_localEc.publicX, m_peerPkXBe, m_naBe, currentPasskeyBitR());
    } else {
      confirmBe = smpC1(
          m_tkBe, m_naBe, m_preq, m_pres, addrTypeByte(m_config.localAddressType), m_config.localAddress,
          addrTypeByte(m_config.peerAddressType), m_config.peerAddress
      );
    }
    const auto cWire = reverse16(confirmBe);
    std::vector<std::uint8_t> pdu(17U);
    pdu[0] = 0x03U;
    std::copy_n(cWire.begin(), 16U, pdu.data() + 1U);
    emitPdu(std::move(pdu));
    m_state = State::WaitPeerConfirm;
  }

  void SmpInitiatorSession::startPhase2AfterIo() {
    if (m_lesc) {
      if (m_method == Method::PasskeyDisplay || m_method == Method::PasskeyInput) {
        m_passkeyRound = 0U;
        sendPairingConfirmForRound();
      } else {
        // JustWorks / NumericComparison: wait for Responder's Cb confirm.
        m_state = State::WaitPeerConfirm;
      }
      return;
    }
    sendPairingConfirmForRound();
  }

  void SmpInitiatorSession::provideConfirmation(bool accepted) {
    if (!accepted) {
      failWith(0x0CU); // Numeric Comparison Failed
      return;
    }
    if (m_state == State::WaitUserNumericConfirm) {
      finishLescCheck();
    }
  }

  void SmpInitiatorSession::providePasskey(std::optional<std::uint32_t> passkey) {
    if (!passkey.has_value() || *passkey > 999999U) {
      failWith(0x04U); // Passkey Entry Failed
      return;
    }
    m_passkey = *passkey;
    if (!m_lesc) {
      m_tkBe.fill(0U);
      m_tkBe[12] = static_cast<std::uint8_t>((*passkey >> 24U) & 0xFFU);
      m_tkBe[13] = static_cast<std::uint8_t>((*passkey >> 16U) & 0xFFU);
      m_tkBe[14] = static_cast<std::uint8_t>((*passkey >> 8U) & 0xFFU);
      m_tkBe[15] = static_cast<std::uint8_t>(*passkey & 0xFFU);
    }
    m_haveUserInput = true;
    if (m_state == State::WaitUserInputForPhase2) {
      startPhase2AfterIo();
    }
  }

  void SmpInitiatorSession::finishLescCheck() {
    const auto dh = computeP256DhKey(m_localEc.privateKey, m_peerPkXBe, m_peerPkYBe);
    if (!dh.has_value()) {
      failWith(0x0BU); // DHKey Check Failed
      return;
    }
    m_dhKeyBe = *dh;
    const auto f5 = smpF5(
        m_dhKeyBe, m_naBe, m_nbBe, addrTypeByte(m_config.localAddressType), m_config.localAddress,
        addrTypeByte(m_config.peerAddressType), m_config.peerAddress
    );
    m_macKeyBe = f5.macKeyBe;
    m_keys.lesc = true;
    m_keys.authenticated = m_authenticated;
    m_keys.hasLtk = true;
    m_keys.keySize = m_keySize;
    m_keys.ediv = 0U;
    m_keys.rand = 0U;
    m_keys.ltk = reverse16(f5.ltkBe);

    std::array<std::uint8_t, 16> raBe{};
    std::array<std::uint8_t, 16> rbBe{};
    if (m_method == Method::PasskeyDisplay || m_method == Method::PasskeyInput) {
      raBe[12] = static_cast<std::uint8_t>((m_passkey >> 24U) & 0xFFU);
      raBe[13] = static_cast<std::uint8_t>((m_passkey >> 16U) & 0xFFU);
      raBe[14] = static_cast<std::uint8_t>((m_passkey >> 8U) & 0xFFU);
      raBe[15] = static_cast<std::uint8_t>(m_passkey & 0xFFU);
      rbBe = raBe;
    }

    std::array<std::uint8_t, 3> ioCapA{};
    std::array<std::uint8_t, 3> ioCapB{};
    makeAuthReqAndIo(m_preq[1], m_preq[2], m_preq[3], ioCapA);
    makeAuthReqAndIo(m_pres[1], m_pres[2], m_pres[3], ioCapB);

    m_eaBe = smpF6(
        m_macKeyBe, m_naBe, m_nbBe, rbBe, ioCapA, addrTypeByte(m_config.localAddressType), m_config.localAddress,
        addrTypeByte(m_config.peerAddressType), m_config.peerAddress
    );
    m_ebBe = smpF6(
        m_macKeyBe, m_nbBe, m_naBe, raBe, ioCapB, addrTypeByte(m_config.peerAddressType), m_config.peerAddress,
        addrTypeByte(m_config.localAddressType), m_config.localAddress
    );

    const auto eaWire = reverse16(m_eaBe);
    std::vector<std::uint8_t> pdu(17U);
    pdu[0] = 0x0DU;
    std::copy_n(eaWire.begin(), 16U, pdu.data() + 1U);
    emitPdu(std::move(pdu));
    m_state = State::WaitPeerDhKeyCheck;
  }

  void SmpInitiatorSession::distributeLocalKeysAndFinish() {
    if ((m_initKeyDist & 0x02U) != 0U) { // Identity Info (IRK + Identity Addr)
      std::vector<std::uint8_t> idInfo(17U);
      idInfo[0] = 0x08U;
      std::copy_n(m_config.localIrk.begin(), 16U, idInfo.data() + 1U);
      emitPdu(std::move(idInfo));

      std::vector<std::uint8_t> idAddr(8U);
      idAddr[0] = 0x09U;
      idAddr[1] = addrTypeByte(m_config.localAddressType);
      const auto le = m_config.localAddress.toLittleEndian();
      std::copy_n(le.begin(), 6U, idAddr.data() + 2U);
      emitPdu(std::move(idAddr));
    }
    m_state = State::Finished;
    m_finished = true;
    m_actions.emplace_back(SmpActionPairingSucceeded{.keys = m_keys});
  }

  void SmpInitiatorSession::onEncryptionEnabled() {
    if (m_state != State::WaitEncryption) {
      return;
    }
    const std::uint8_t expectedPeerMask =
        m_lesc ? static_cast<std::uint8_t>(m_peerKeyDist & 0x02U) : static_cast<std::uint8_t>(m_peerKeyDist & 0x03U);
    m_expectedDistMask = expectedPeerMask;
    if (m_expectedDistMask == 0U) {
      distributeLocalKeysAndFinish();
      return;
    }
    m_state = State::WaitKeyDist;
  }

  void SmpInitiatorSession::onPdu(std::span<const std::uint8_t> pdu) {
    if (m_finished || pdu.empty()) {
      return;
    }
    const std::uint8_t code = pdu[0];
    if (code == 0x05U) { // Pairing Failed
      failWith(pdu.size() >= 2U ? pdu[1] : 0x08U, false);
      return;
    }
    if (code == 0x0BU) { // Security Request
      if (m_state == State::Idle) {
        startPairing();
      }
      return;
    }

    switch (code) {
    case 0x02U: { // Pairing Response
      if (m_state != State::WaitPairingRsp || pdu.size() < 7U) {
        failWith(0x0AU);
        return;
      }
      std::copy_n(pdu.begin(), 7U, m_pres.begin());
      const std::uint8_t maxKey = std::min(m_preq[4], m_pres[4]);
      if (maxKey < 7U || maxKey > 16U) {
        failWith(0x06U); // Encryption Key Size
        return;
      }
      m_keySize = maxKey;
      m_lesc = ((m_preq[3] & 0x08U) != 0U) && ((m_pres[3] & 0x08U) != 0U);
      m_initKeyDist = static_cast<std::uint8_t>(m_preq[5] & m_pres[5]);
      m_peerKeyDist = static_cast<std::uint8_t>(m_preq[6] & m_pres[6]);

      const std::uint8_t iIo = m_preq[1];
      const std::uint8_t rIo = m_pres[1];
      const bool mitm = ((m_preq[3] & 0x04U) != 0U) || ((m_pres[3] & 0x04U) != 0U);
      m_method = Method::JustWorks;
      m_authenticated = false;
      if (mitm && iIo != 0x03U && rIo != 0x03U) {
        m_authenticated = true;
        if (m_lesc && (iIo == 0x01U || iIo == 0x04U) && (rIo == 0x01U || rIo == 0x04U)) {
          m_method = Method::NumericComparison;
        } else if (iIo == 0x02U || (iIo == 0x04U && (rIo == 0x00U || rIo == 0x01U))) {
          m_method = Method::PasskeyInput;
        } else if (rIo == 0x02U || (rIo == 0x04U && (iIo == 0x00U || iIo == 0x01U))) {
          m_method = Method::PasskeyDisplay;
        } else {
          m_authenticated = false;
        }
      }

      if (m_lesc) {
        m_localEc = generateP256KeyPair(m_config.entropy);
        std::vector<std::uint8_t> pkPdu(65U);
        pkPdu[0] = 0x0CU;
        reverseCopy(m_localEc.publicX, std::span<std::uint8_t, 32>(pkPdu.data() + 1U, 32U));
        reverseCopy(m_localEc.publicY, std::span<std::uint8_t, 32>(pkPdu.data() + 33U, 32U));
        emitPdu(std::move(pkPdu));
        m_state = State::WaitPublicKey;
        return;
      }

      if (m_method == Method::PasskeyDisplay) {
        providePasskey(m_passkey);
        m_actions.emplace_back(SmpActionDisplayPasskey{.passkey = m_passkey});
        startPhase2AfterIo();
      } else if (m_method == Method::PasskeyInput) {
        m_state = State::WaitUserInputForPhase2;
        m_actions.emplace_back(SmpActionAskPasskey{});
      } else {
        m_tkBe.fill(0U);
        startPhase2AfterIo();
      }
      return;
    }

    case 0x0CU: { // Pairing Public Key (LESC)
      if (m_state != State::WaitPublicKey || pdu.size() < 65U) {
        failWith(0x0AU);
        return;
      }
      reverseCopy(pdu.subspan(1U, 32U), m_peerPkXBe);
      reverseCopy(pdu.subspan(33U, 32U), m_peerPkYBe);
      if (!isValidP256PublicKey(m_peerPkXBe, m_peerPkYBe)) {
        failWith(0x08U);
        return;
      }
      if (m_method == Method::PasskeyDisplay) {
        m_haveUserInput = true;
        m_actions.emplace_back(SmpActionDisplayPasskey{.passkey = m_passkey});
        startPhase2AfterIo();
      } else if (m_method == Method::PasskeyInput) {
        m_state = State::WaitUserInputForPhase2;
        m_actions.emplace_back(SmpActionAskPasskey{});
      } else {
        startPhase2AfterIo();
      }
      return;
    }

    case 0x03U: { // Pairing Confirm
      if (m_state != State::WaitPeerConfirm || pdu.size() < 17U) {
        failWith(0x0AU);
        return;
      }
      reverseCopy(pdu.subspan(1U, 16U), m_peerConfirmBe);
      const auto naWire = reverse16(m_naBe);
      std::vector<std::uint8_t> randPdu(17U);
      randPdu[0] = 0x04U;
      std::copy_n(naWire.begin(), 16U, randPdu.data() + 1U);
      emitPdu(std::move(randPdu));
      m_state = State::WaitPeerRandom;
      return;
    }

    case 0x04U: { // Pairing Random
      if (m_state != State::WaitPeerRandom || pdu.size() < 17U) {
        failWith(0x0AU);
        return;
      }
      reverseCopy(pdu.subspan(1U, 16U), m_nbBe);
      if (!m_lesc) {
        const auto expected = smpC1(
            m_tkBe, m_nbBe, m_preq, m_pres, addrTypeByte(m_config.localAddressType), m_config.localAddress,
            addrTypeByte(m_config.peerAddressType), m_config.peerAddress
        );
        if (expected != m_peerConfirmBe) {
          failWith(0x04U);
          return;
        }
        m_keys.lesc = false;
        m_keys.authenticated = m_authenticated;
        m_keys.keySize = m_keySize;
        std::array<std::uint8_t, 16> stkBe = smpS1(m_tkBe, m_nbBe, m_naBe);
        for (std::size_t i = 0U; i < 16U && i < (16U - m_keySize); ++i) {
          stkBe[i] = 0U;
        }
        m_state = State::WaitEncryption;
        m_actions.emplace_back(
            SmpActionEnableEncryption{
                .key = reverse16(stkBe),
                .randomNumber = 0U,
                .ediv = 0U,
            }
        );
        return;
      }

      const std::uint8_t z = currentPasskeyBitR();
      const auto expectedCb = smpF4(m_peerPkXBe, m_localEc.publicX, m_nbBe, z);
      if (expectedCb != m_peerConfirmBe) {
        failWith(0x04U);
        return;
      }
      if ((m_method == Method::PasskeyDisplay || m_method == Method::PasskeyInput) && m_passkeyRound < 19U) {
        ++m_passkeyRound;
        sendPairingConfirmForRound();
        return;
      }
      if (m_method == Method::NumericComparison) {
        const std::uint32_t code6 = smpG2(m_localEc.publicX, m_peerPkXBe, m_naBe, m_nbBe);
        m_state = State::WaitUserNumericConfirm;
        m_actions.emplace_back(SmpActionAskConfirmation{.passkey = code6});
        return;
      }
      finishLescCheck();
      return;
    }

    case 0x0DU: { // Pairing DHKey Check (Eb from Responder)
      if (m_state != State::WaitPeerDhKeyCheck || pdu.size() < 17U) {
        failWith(0x0AU);
        return;
      }
      std::array<std::uint8_t, 16> peerEb{};
      reverseCopy(pdu.subspan(1U, 16U), peerEb);
      if (peerEb != m_ebBe) {
        failWith(0x0BU);
        return;
      }
      m_state = State::WaitEncryption;
      m_actions.emplace_back(
          SmpActionEnableEncryption{
              .key = m_keys.ltk,
              .randomNumber = 0U,
              .ediv = 0U,
          }
      );
      return;
    }

    case 0x06U: { // Encryption Information (Legacy LTK)
      if (m_state != State::WaitKeyDist || pdu.size() < 17U) {
        return;
      }
      m_keys.hasLtk = true;
      std::copy_n(pdu.data() + 1U, 16U, m_keys.ltk.begin());
      for (std::size_t i = m_keySize; i < 16U; ++i) {
        m_keys.ltk[i] = 0U;
      }
      return;
    }

    case 0x07U: { // Central Identification (Legacy EDIV + Rand)
      if (m_state != State::WaitKeyDist || pdu.size() < 11U) {
        return;
      }
      m_keys.ediv = readU16Le(pdu, 1U);
      std::uint64_t r = 0U;
      for (std::size_t i = 0U; i < 8U; ++i) {
        r |= static_cast<std::uint64_t>(pdu[3U + i]) << (i * 8U);
      }
      m_keys.rand = r;
      m_expectedDistMask &= static_cast<std::uint8_t>(~0x01U);
      if (m_expectedDistMask == 0U) {
        distributeLocalKeysAndFinish();
      }
      return;
    }

    case 0x08U: { // Identity Information (IRK)
      if (m_state != State::WaitKeyDist || pdu.size() < 17U) {
        return;
      }
      m_keys.hasIrk = true;
      std::copy_n(pdu.data() + 1U, 16U, m_keys.irk.begin());
      return;
    }

    case 0x09U: { // Identity Address Information
      if (m_state != State::WaitKeyDist || pdu.size() < 8U) {
        return;
      }
      m_keys.identityAddressType = (pdu[1] != 0U) ? AddressType::Random : AddressType::Public;
      std::array<std::uint8_t, 6> le{};
      std::copy_n(pdu.data() + 2U, 6U, le.begin());
      m_keys.identityAddress = BdAddr::fromLittleEndian(le);
      m_expectedDistMask &= static_cast<std::uint8_t>(~0x02U);
      if ((m_expectedDistMask & 0x01U) == 0U) {
        distributeLocalKeysAndFinish();
      }
      return;
    }

    default:
      break;
    }
  }

  // --- ATT / GATT HOGP Client ---
  std::vector<GattAction> GattHogpClient::takeActions() {
    auto out = std::move(m_actions);
    m_actions.clear();
    return out;
  }

  void GattHogpClient::sendAtt(std::vector<std::uint8_t> pdu) {
    m_lastSentAtt = pdu;
    m_actions.emplace_back(GattActionSendAtt{.pdu = std::move(pdu)});
  }

  void GattHogpClient::start() {
    m_state = State::WaitMtu;
    m_mtu = 23U;
    std::vector<std::uint8_t> mtuReq = {0x02U, 0xF7U, 0x00U}; // Exchange MTU Request (247)
    sendAtt(std::move(mtuReq));
  }

  void GattHogpClient::onEncryptionEnabled() {
    if (m_state != State::WaitEncryption || m_lastSentAtt.empty()) {
      return;
    }
    m_state = m_stateBeforeEncryption;
    sendAtt(m_lastSentAtt);
  }

  void GattHogpClient::advanceAfterServices() {
    m_serviceDiscoverIdx = 0U;
    discoverNextServiceChars();
  }

  void GattHogpClient::discoverNextServiceChars() {
    while (m_serviceDiscoverIdx < m_services.size()) {
      const auto& svc = m_services[m_serviceDiscoverIdx];
      const bool interesting =
          (svc.uuid16 == 0x1800U || svc.uuid16 == 0x180AU || svc.uuid16 == 0x180FU || svc.uuid16 == 0x1812U);
      if (interesting && svc.startHandle <= svc.endHandle) {
        m_nextStartHandle = svc.startHandle;
        m_currentEndHandle = svc.endHandle;
        m_state = State::WaitSecondaryChars;
        std::vector<std::uint8_t> req = {0x08U}; // ATT_READ_BY_TYPE_REQ
        appendU16Le(req, m_nextStartHandle);
        appendU16Le(req, m_currentEndHandle);
        appendU16Le(req, 0x2803U); // GATT Characteristic Declaration
        sendAtt(std::move(req));
        return;
      }
      ++m_serviceDiscoverIdx;
    }
    advanceAfterChars();
  }

  void GattHogpClient::advanceAfterChars() {
    // Emit service UUID list right away and queue reads (Name, Appearance, PnP, Battery, Report Map).
    GattActionMetadataUpdated meta;
    for (const auto& s : m_services) {
      if (!s.uuidStr.empty()) {
        meta.serviceUuids.push_back(s.uuidStr);
      }
    }
    m_actions.emplace_back(std::move(meta));

    m_readQueue.clear();
    for (std::size_t i = 0U; i < m_chars.size(); ++i) {
      const auto& c = m_chars[i];
      if (c.uuid16 == 0x2A00U && m_nameHandle == 0U) {
        m_nameHandle = c.valueHandle;
        m_readQueue.push_back(m_nameHandle);
      } else if (c.uuid16 == 0x2A01U && m_appearanceHandle == 0U) {
        m_appearanceHandle = c.valueHandle;
        m_readQueue.push_back(m_appearanceHandle);
      } else if (c.uuid16 == 0x2A50U && m_pnpIdHandle == 0U) {
        m_pnpIdHandle = c.valueHandle;
        m_readQueue.push_back(m_pnpIdHandle);
      } else if (c.uuid16 == 0x2A19U && m_batteryHandle == 0U) {
        m_batteryHandle = c.valueHandle;
        m_readQueue.push_back(m_batteryHandle);
        if (c.valueHandle < c.endHandle) {
          m_reportCharIndices.push_back(i);
        }
      } else if (c.uuid16 == 0x2A4BU && m_reportMapHandle == 0U) {
        m_reportMapHandle = c.valueHandle;
        m_readQueue.push_back(m_reportMapHandle);
      } else if (c.uuid16 == 0x2A4EU && m_protocolModeHandle == 0U) {
        m_protocolModeHandle = c.valueHandle;
      } else if (
          (c.uuid16 == 0x2A4DU || c.uuid16 == 0x2A22U || c.uuid16 == 0x2A33U) && (c.properties & 0x30U) != 0U
      ) { // Notify or Indicate HID Report (standard 0x2A4D or Boot Keyboard/Mouse 0x2A22/0x2A33)
        m_reportCharIndices.push_back(i);
      }
    }
    m_readQueuePos = 0U;
    queueNextRead();
  }

  void GattHogpClient::queueNextRead() {
    if (m_readQueuePos < m_readQueue.size()) {
      m_activeReadHandle = m_readQueue[m_readQueuePos];
      m_readAccum.clear();
      m_state = State::WaitReadValue;
      std::vector<std::uint8_t> req = {0x0AU}; // ATT_READ_REQ
      appendU16Le(req, m_activeReadHandle);
      sendAtt(std::move(req));
      return;
    }
    m_charOpIdx = 0U;
    startNextFindDesc();
  }

  void GattHogpClient::processCompletedReadValue() {
    if (m_activeReadHandle == m_nameHandle) {
      GattActionMetadataUpdated meta;
      meta.name = std::string(reinterpret_cast<const char*>(m_readAccum.data()), m_readAccum.size());
      m_actions.emplace_back(std::move(meta));
    } else if (m_activeReadHandle == m_appearanceHandle && m_readAccum.size() >= 2U) {
      GattActionMetadataUpdated meta;
      meta.appearance = readU16Le(m_readAccum, 0U);
      m_actions.emplace_back(std::move(meta));
    } else if (m_activeReadHandle == m_pnpIdHandle && m_readAccum.size() >= 7U) {
      GattActionMetadataUpdated meta;
      meta.vendorIdSource = m_readAccum[0];
      meta.vendorId = readU16Le(m_readAccum, 1U);
      meta.productId = readU16Le(m_readAccum, 3U);
      meta.productVersion = readU16Le(m_readAccum, 5U);
      m_actions.emplace_back(std::move(meta));
    } else if (m_activeReadHandle == m_batteryHandle && !m_readAccum.empty()) {
      m_actions.emplace_back(GattActionBatteryLevel{.level = std::min<std::uint8_t>(m_readAccum[0], 100U)});
    } else if (m_activeReadHandle == m_reportMapHandle) {
      m_actions.emplace_back(GattActionReportMapReady{.reportMap = m_readAccum});
    }
  }

  void GattHogpClient::startNextFindDesc() {
    while (m_charOpIdx < m_reportCharIndices.size()) {
      const auto& c = m_chars[m_reportCharIndices[m_charOpIdx]];
      const auto descStart = static_cast<std::uint16_t>(c.valueHandle + 1U);
      if (descStart <= c.endHandle) {
        m_nextStartHandle = descStart;
        m_currentEndHandle = c.endHandle;
        m_state = State::WaitFindDesc;
        std::vector<std::uint8_t> req = {0x04U}; // ATT_FIND_INFO_REQ
        appendU16Le(req, m_nextStartHandle);
        appendU16Le(req, m_currentEndHandle);
        sendAtt(std::move(req));
        return;
      }
      ++m_charOpIdx;
    }
    m_charOpIdx = 0U;
    startNextReadReportRef();
  }

  void GattHogpClient::startNextReadReportRef() {
    while (m_charOpIdx < m_reportCharIndices.size()) {
      const auto& c = m_chars[m_reportCharIndices[m_charOpIdx]];
      if (c.uuid16 == 0x2A4DU && c.reportRefHandle != 0U) {
        m_state = State::WaitReadReportRef;
        std::vector<std::uint8_t> req = {0x0AU}; // ATT_READ_REQ
        appendU16Le(req, c.reportRefHandle);
        sendAtt(std::move(req));
        return;
      }
      ++m_charOpIdx;
    }

    // Collect CCCDs for HID Reports and Battery. When Report Mode (0x2A4E) is switched on and at least one
    // 0x2A4D Input Report CCCD is present, prefer 0x2A4D over Boot Mouse/Keyboard characteristics (0x2A22/0x2A33)
    // since physical HOGP peripherals stop sending Boot reports in Report Mode.
    bool hasReportModeInput = false;
    if (m_protocolModeHandle != 0U) {
      for (const std::size_t idx : m_reportCharIndices) {
        const auto& c = m_chars[idx];
        if (c.uuid16 == 0x2A4DU && c.cccdHandle != 0U && (c.reportType == 0U || c.reportType == 1U)) {
          hasReportModeInput = true;
          break;
        }
      }
    }
    m_cccdQueue.clear();
    for (const std::size_t idx : m_reportCharIndices) {
      const auto& c = m_chars[idx];
      if (c.cccdHandle == 0U) {
        continue;
      }
      if (c.uuid16 == 0x2A19U
          || (c.uuid16 == 0x2A4DU && (c.reportType == 0U || c.reportType == 1U))
          || ((c.uuid16 == 0x2A22U || c.uuid16 == 0x2A33U) && !hasReportModeInput)) {
        m_cccdQueue.push_back(c.cccdHandle);
      }
    }

    if (m_protocolModeHandle != 0U) {
      m_state = State::WaitWriteProtocolMode;
      std::vector<std::uint8_t> req = {0x52U}; // Write Command (Protocol Mode = Report Mode 0x01)
      appendU16Le(req, m_protocolModeHandle);
      req.push_back(0x01U);
      sendAtt(std::move(req));
      // Write Without Response has no ATT reply; proceed immediately to CCCDs.
    }
    m_cccdQueuePos = 0U;
    startNextWriteCccd();
  }

  void GattHogpClient::startNextWriteCccd() {
    if (m_cccdQueuePos < m_cccdQueue.size()) {
      m_state = State::WaitWriteCccd;
      std::vector<std::uint8_t> req = {0x12U}; // ATT_WRITE_REQ
      appendU16Le(req, m_cccdQueue[m_cccdQueuePos]);
      req.push_back(0x01U); // Notifications enabled
      req.push_back(0x00U);
      sendAtt(std::move(req));
      return;
    }
    finishDiscovery();
  }

  void GattHogpClient::finishDiscovery() {
    m_state = State::Ready;
    m_actions.emplace_back(GattActionReady{});
  }

  void GattHogpClient::handleErrorResponse(std::span<const std::uint8_t> pdu) {
    if (pdu.size() < 5U) {
      return;
    }
    const std::uint8_t errCode = pdu[4];
    if (errCode == 0x05U || errCode == 0x08U || errCode == 0x0CU || errCode == 0x0FU) {
      // Insufficient Authentication / Authorization / Key Size / Encryption
      m_stateBeforeEncryption = m_state;
      m_state = State::WaitEncryption;
      m_actions.emplace_back(GattActionNeedEncryption{});
      return;
    }
    if (m_state == State::WaitMtu) {
      m_state = State::WaitPrimaryServices;
      std::vector<std::uint8_t> req = {0x10U};
      appendU16Le(req, 0x0001U);
      appendU16Le(req, 0xFFFFU);
      appendU16Le(req, 0x2800U);
      sendAtt(std::move(req));
      return;
    }
    if (m_state == State::WaitPrimaryServices) {
      advanceAfterServices();
      return;
    }
    if (m_state == State::WaitSecondaryChars) {
      ++m_serviceDiscoverIdx;
      discoverNextServiceChars();
      return;
    }
    if (m_state == State::WaitReadValue) {
      if (!m_readAccum.empty()) {
        processCompletedReadValue();
      }
      ++m_readQueuePos;
      queueNextRead();
      return;
    }
    if (m_state == State::WaitFindDesc) {
      ++m_charOpIdx;
      startNextFindDesc();
      return;
    }
    if (m_state == State::WaitReadReportRef) {
      ++m_charOpIdx;
      startNextReadReportRef();
      return;
    }
    if (m_state == State::WaitWriteCccd) {
      ++m_cccdQueuePos;
      startNextWriteCccd();
    }
  }

  std::optional<std::vector<std::uint8_t>>
  buildAttServerReply(std::span<const std::uint8_t> pdu, std::uint16_t localMtu) {
    if (pdu.empty()) {
      return std::nullopt;
    }
    const std::uint8_t op = pdu[0];
    if (op == 0x02U && pdu.size() >= 3U) { // ATT_EXCHANGE_MTU_REQ
      const std::uint16_t effMtu = std::max<std::uint16_t>(23U, std::min<std::uint16_t>(localMtu, 247U));
      return std::vector<std::uint8_t>{
          0x03U,
          static_cast<std::uint8_t>(static_cast<unsigned>(effMtu) & 0xFFU),
          static_cast<std::uint8_t>((static_cast<unsigned>(effMtu) >> 8U) & 0xFFU),
      };
    }
    if ((op == 0x04U || op == 0x06U || op == 0x08U || op == 0x10U) && pdu.size() >= 3U) {
      // Find Info / Find By Type Value / Read By Type / Read By Group Type -> Attribute Not Found (0x0A)
      return std::vector<std::uint8_t>{0x01U, op, pdu[1], pdu[2], 0x0AU};
    }
    if (op == 0x0AU || op == 0x0CU || op == 0x0EU || op == 0x12U || op == 0x16U || op == 0x18U) {
      const std::uint8_t hLo = pdu.size() >= 3U ? pdu[1] : 0x00U;
      const std::uint8_t hHi = pdu.size() >= 3U ? pdu[2] : 0x00U;
      // Request Not Supported (0x06)
      return std::vector<std::uint8_t>{0x01U, op, hLo, hHi, 0x06U};
    }
    return std::nullopt;
  }

  void GattHogpClient::onPdu(std::span<const std::uint8_t> pdu) {
    if (pdu.empty() || m_state == State::Failed) {
      return;
    }
    const std::uint8_t op = pdu[0];

    if (auto srvReply = buildAttServerReply(pdu, 247U); srvReply.has_value()) {
      if (op == 0x02U && pdu.size() >= 3U) {
        m_mtu = std::max<std::uint16_t>(23U, std::min<std::uint16_t>(readU16Le(pdu, 1U), 247U));
      }
      m_actions.emplace_back(GattActionSendAtt{.pdu = std::move(*srvReply)});
      return;
    }

    if (op == 0x1BU || op == 0x1DU) { // Handle Value Notification / Indication
      if (op == 0x1DU) {
        m_actions.emplace_back(GattActionSendAtt{.pdu = {0x1EU}}); // ATT_HANDLE_VALUE_CFM
      }
      if (pdu.size() < 3U) {
        return;
      }
      const std::uint16_t handle = readU16Le(pdu, 1U);
      const auto value = pdu.subspan(3U);
      if (handle == m_batteryHandle && !value.empty()) {
        m_actions.emplace_back(GattActionBatteryLevel{.level = std::min<std::uint8_t>(value[0], 100U)});
        return;
      }
      for (const std::size_t idx : m_reportCharIndices) {
        const auto& c = m_chars[idx];
        if (c.valueHandle == handle) {
          m_actions.emplace_back(
              GattActionInputReport{
                  .reportId = c.reportId,
                  .payload = std::vector<std::uint8_t>(value.begin(), value.end()),
              }
          );
          return;
        }
      }
      return;
    }

    if (op == 0x01U) {
      handleErrorResponse(pdu);
      return;
    }

    switch (op) {
    case 0x03U: { // Exchange MTU Response
      if (m_state != State::WaitMtu || pdu.size() < 3U) {
        return;
      }
      m_mtu = std::max<std::uint16_t>(23U, std::min<std::uint16_t>(readU16Le(pdu, 1U), 247U));
      m_state = State::WaitPrimaryServices;
      std::vector<std::uint8_t> req = {0x10U}; // ATT_READ_BY_GROUP_TYPE_REQ
      appendU16Le(req, 0x0001U);
      appendU16Le(req, 0xFFFFU);
      appendU16Le(req, 0x2800U);
      sendAtt(std::move(req));
      return;
    }

    case 0x11U: { // Read By Group Type Response
      if (m_state != State::WaitPrimaryServices || pdu.size() < 2U) {
        return;
      }
      const std::size_t entryLen = pdu[1];
      if (entryLen < 6U || (pdu.size() - 2U) < entryLen) {
        advanceAfterServices();
        return;
      }
      std::uint16_t lastEnd = 0U;
      for (std::size_t off = 2U; off + entryLen <= pdu.size(); off += entryLen) {
        const std::uint16_t sHandle = readU16Le(pdu, off);
        const std::uint16_t eHandle = readU16Le(pdu, off + 2U);
        const auto [u16, uStr] = parseAttUuid(pdu.subspan(off + 4U, entryLen - 4U));
        m_services.push_back(
            ServiceRange{
                .uuid16 = u16,
                .uuidStr = uStr,
                .startHandle = sHandle,
                .endHandle = eHandle,
            }
        );
        lastEnd = eHandle;
      }
      if (lastEnd < 0xFFFFU) {
        std::vector<std::uint8_t> req = {0x10U};
        appendU16Le(req, static_cast<std::uint16_t>(lastEnd + 1U));
        appendU16Le(req, 0xFFFFU);
        appendU16Le(req, 0x2800U);
        sendAtt(std::move(req));
      } else {
        advanceAfterServices();
      }
      return;
    }

    case 0x09U: { // Read By Type Response (Characteristic declarations)
      if (m_state != State::WaitSecondaryChars || pdu.size() < 2U) {
        return;
      }
      const std::size_t entryLen = pdu[1];
      if (entryLen < 7U || (pdu.size() - 2U) < entryLen) {
        ++m_serviceDiscoverIdx;
        discoverNextServiceChars();
        return;
      }
      std::uint16_t lastDecl = 0U;
      const std::size_t serviceEnd = m_currentEndHandle;
      const std::size_t firstNewIdx = m_chars.size();
      for (std::size_t off = 2U; off + entryLen <= pdu.size(); off += entryLen) {
        const std::uint16_t declH = readU16Le(pdu, off);
        const std::uint8_t props = pdu[off + 2U];
        const std::uint16_t valH = readU16Le(pdu, off + 3U);
        const auto [u16, uStr] = parseAttUuid(pdu.subspan(off + 5U, entryLen - 5U));
        (void)uStr;
        if (!m_chars.empty() && m_chars.back().endHandle == serviceEnd && declH > m_chars.back().valueHandle) {
          m_chars.back().endHandle = static_cast<std::uint16_t>(declH - 1U);
        }
        m_chars.push_back(
            CharInfo{
                .declHandle = declH,
                .valueHandle = valH,
                .endHandle = static_cast<std::uint16_t>(serviceEnd),
                .properties = props,
                .uuid16 = u16,
            }
        );
        lastDecl = declH;
      }
      (void)firstNewIdx;
      if (lastDecl < m_currentEndHandle) {
        std::vector<std::uint8_t> req = {0x08U};
        appendU16Le(req, static_cast<std::uint16_t>(lastDecl + 1U));
        appendU16Le(req, m_currentEndHandle);
        appendU16Le(req, 0x2803U);
        sendAtt(std::move(req));
      } else {
        ++m_serviceDiscoverIdx;
        discoverNextServiceChars();
      }
      return;
    }

    case 0x0BU: { // Read Response
      if (m_state == State::WaitReadReportRef) {
        if (m_charOpIdx < m_reportCharIndices.size() && pdu.size() >= 3U) {
          auto& c = m_chars[m_reportCharIndices[m_charOpIdx]];
          c.reportId = pdu[1];
          c.reportType = pdu[2];
        }
        ++m_charOpIdx;
        startNextReadReportRef();
        return;
      }
      if (m_state != State::WaitReadValue) {
        return;
      }
      const auto part = pdu.subspan(1U);
      m_readAccum.insert(m_readAccum.end(), part.begin(), part.end());
      if (m_activeReadHandle == m_reportMapHandle
          && part.size() >= static_cast<std::size_t>(m_mtu - 1U)
          && m_readAccum.size() < 4096U) {
        std::vector<std::uint8_t> req = {0x0CU}; // ATT_READ_BLOB_REQ
        appendU16Le(req, m_activeReadHandle);
        appendU16Le(req, static_cast<std::uint16_t>(m_readAccum.size()));
        sendAtt(std::move(req));
        return;
      }
      processCompletedReadValue();
      ++m_readQueuePos;
      queueNextRead();
      return;
    }

    case 0x0DU: { // Read Blob Response
      if (m_state != State::WaitReadValue) {
        return;
      }
      const auto part = pdu.subspan(1U);
      m_readAccum.insert(m_readAccum.end(), part.begin(), part.end());
      if (part.size() >= static_cast<std::size_t>(m_mtu - 1U) && m_readAccum.size() < 4096U) {
        std::vector<std::uint8_t> req = {0x0CU};
        appendU16Le(req, m_activeReadHandle);
        appendU16Le(req, static_cast<std::uint16_t>(m_readAccum.size()));
        sendAtt(std::move(req));
        return;
      }
      processCompletedReadValue();
      ++m_readQueuePos;
      queueNextRead();
      return;
    }

    case 0x05U: { // Find Information Response
      if (m_state != State::WaitFindDesc || pdu.size() < 2U || m_charOpIdx >= m_reportCharIndices.size()) {
        return;
      }
      const std::uint8_t fmt = pdu[1];
      std::size_t step = 0U;
      if (fmt == 0x01U) {
        step = 4U;
      } else if (fmt == 0x02U) {
        step = 18U;
      }
      if (step == 0U || pdu.size() < 2U + step) {
        ++m_charOpIdx;
        startNextFindDesc();
        return;
      }
      auto& c = m_chars[m_reportCharIndices[m_charOpIdx]];
      std::uint16_t lastH = 0U;
      for (std::size_t off = 2U; off + step <= pdu.size(); off += step) {
        const std::uint16_t h = readU16Le(pdu, off);
        const auto [u16, uStr] = parseAttUuid(pdu.subspan(off + 2U, step - 2U));
        (void)uStr;
        if (u16 == 0x2902U && c.cccdHandle == 0U) {
          c.cccdHandle = h;
        } else if (u16 == 0x2908U && c.reportRefHandle == 0U) {
          c.reportRefHandle = h;
        }
        lastH = h;
      }
      if (lastH != 0U && lastH < m_currentEndHandle) {
        std::vector<std::uint8_t> req = {0x04U};
        appendU16Le(req, static_cast<std::uint16_t>(lastH + 1U));
        appendU16Le(req, m_currentEndHandle);
        sendAtt(std::move(req));
      } else {
        ++m_charOpIdx;
        startNextFindDesc();
      }
      return;
    }

    case 0x13U: { // Write Response (CCCD)
      if (m_state != State::WaitWriteCccd) {
        return;
      }
      ++m_cccdQueuePos;
      startNextWriteCccd();
      return;
    }

    default:
      break;
    }
  }

} // namespace bsdbluezd::ble
