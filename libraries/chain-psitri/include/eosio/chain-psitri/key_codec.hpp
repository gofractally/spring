#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace eosio::chain_psitri {

// All keys are big-endian-encoded so that lexicographic byte comparison
// matches the numeric / chainbase-`std::less<>` ordering used by the
// `by_scope_primary` and `by_secondary` ordered_unique indices in
// `eosio::chain::contract_table_objects`.
//
// The 24-byte table prefix `code(8) | scope(8) | table(8)` lets us treat
// the entire contract database as a single ordered byte-keyed store while
// still detecting "iterator crossed out of its table" by checking whether
// the next key shares the prefix.

inline constexpr std::size_t TABLE_PREFIX_BYTES = 24;
inline constexpr std::size_t PRIMARY_KEY_BYTES  = 32;  // table prefix + primary

inline void store_be64(std::uint8_t* p, std::uint64_t v) noexcept
{
   p[0] = static_cast<std::uint8_t>(v >> 56);
   p[1] = static_cast<std::uint8_t>(v >> 48);
   p[2] = static_cast<std::uint8_t>(v >> 40);
   p[3] = static_cast<std::uint8_t>(v >> 32);
   p[4] = static_cast<std::uint8_t>(v >> 24);
   p[5] = static_cast<std::uint8_t>(v >> 16);
   p[6] = static_cast<std::uint8_t>(v >> 8);
   p[7] = static_cast<std::uint8_t>(v);
}

inline std::uint64_t load_be64(const std::uint8_t* p) noexcept
{
   return (static_cast<std::uint64_t>(p[0]) << 56) | (static_cast<std::uint64_t>(p[1]) << 48) |
          (static_cast<std::uint64_t>(p[2]) << 40) | (static_cast<std::uint64_t>(p[3]) << 32) |
          (static_cast<std::uint64_t>(p[4]) << 24) | (static_cast<std::uint64_t>(p[5]) << 16) |
          (static_cast<std::uint64_t>(p[6]) << 8) | static_cast<std::uint64_t>(p[7]);
}

// 24-byte (code, scope, table) prefix. Used both as a stand-alone key
// (table-metadata tree) and as a prefix-match probe for boundary detection
// in db_next_i64 / db_previous_i64.
struct table_key
{
   std::array<std::uint8_t, TABLE_PREFIX_BYTES> bytes;

   static table_key encode(std::uint64_t code, std::uint64_t scope, std::uint64_t table) noexcept
   {
      table_key tk;
      store_be64(tk.bytes.data(), code);
      store_be64(tk.bytes.data() + 8, scope);
      store_be64(tk.bytes.data() + 16, table);
      return tk;
   }

   void decode(std::uint64_t& code, std::uint64_t& scope, std::uint64_t& table) const noexcept
   {
      code  = load_be64(bytes.data());
      scope = load_be64(bytes.data() + 8);
      table = load_be64(bytes.data() + 16);
   }

   std::string_view as_view() const noexcept
   {
      return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
   }

   bool operator==(const table_key& o) const noexcept
   {
      return std::memcmp(bytes.data(), o.bytes.data(), TABLE_PREFIX_BYTES) == 0;
   }
   bool operator<(const table_key& o) const noexcept
   {
      return std::memcmp(bytes.data(), o.bytes.data(), TABLE_PREFIX_BYTES) < 0;
   }
};

// 32-byte primary key: table prefix + big-endian primary uint64.
struct primary_key
{
   std::array<std::uint8_t, PRIMARY_KEY_BYTES> bytes;

   static primary_key encode(std::uint64_t code,
                             std::uint64_t scope,
                             std::uint64_t table,
                             std::uint64_t primary) noexcept
   {
      primary_key pk;
      store_be64(pk.bytes.data(), code);
      store_be64(pk.bytes.data() + 8, scope);
      store_be64(pk.bytes.data() + 16, table);
      store_be64(pk.bytes.data() + 24, primary);
      return pk;
   }

   // Build a primary_key from an already-encoded table_key + primary.
   // Avoids re-decoding/re-encoding the (code, scope, table) triple.
   static primary_key encode_from(const table_key& tk, std::uint64_t primary) noexcept
   {
      primary_key pk;
      std::memcpy(pk.bytes.data(), tk.bytes.data(), TABLE_PREFIX_BYTES);
      store_be64(pk.bytes.data() + TABLE_PREFIX_BYTES, primary);
      return pk;
   }

   // Build the maximum primary_key for a table. Useful for `previous_i64`
   // from an end iterator: upper_bound(this key) lands strictly past the
   // table's last row, so prev() lands on the last row.
   static primary_key encode_max_in(const table_key& tk) noexcept
   {
      primary_key pk;
      std::memcpy(pk.bytes.data(), tk.bytes.data(), TABLE_PREFIX_BYTES);
      std::memset(pk.bytes.data() + TABLE_PREFIX_BYTES, 0xff, 8);
      return pk;
   }

   void decode(std::uint64_t& code,
               std::uint64_t& scope,
               std::uint64_t& table,
               std::uint64_t& primary) const noexcept
   {
      code    = load_be64(bytes.data());
      scope   = load_be64(bytes.data() + 8);
      table   = load_be64(bytes.data() + 16);
      primary = load_be64(bytes.data() + 24);
   }

   table_key prefix() const noexcept
   {
      table_key tk;
      std::memcpy(tk.bytes.data(), bytes.data(), TABLE_PREFIX_BYTES);
      return tk;
   }

   std::string_view as_view() const noexcept
   {
      return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
   }

   bool operator==(const primary_key& o) const noexcept
   {
      return std::memcmp(bytes.data(), o.bytes.data(), PRIMARY_KEY_BYTES) == 0;
   }
   bool operator<(const primary_key& o) const noexcept
   {
      return std::memcmp(bytes.data(), o.bytes.data(), PRIMARY_KEY_BYTES) < 0;
   }
};

// ---------------------------------------------------------------------
// Secondary-key value encoding.
//
// Each secondary index is stored in its own psitri tree so that ordering
// is governed purely by byte-comparison of the encoded key. The encoded
// bytes must therefore preserve the chainbase ordering for that type.
//
//   uint64_t        — big-endian, 8 bytes
//   __uint128_t     — big-endian, 16 bytes (high u64 first, then low)
//   std::array<__uint128_t, 2> (key256_t) — 32 bytes (a[0] high, a[0] low,
//                     a[1] high, a[1] low), all big-endian
//   double / float128 — sortable bit-mangle: positive values keep magnitude
//                     ordering, negative values invert all bits so signed
//                     ordering matches unsigned-byte compare.
//                     This matches the standard "lex-orderable IEEE float"
//                     trick. NaNs are placed at the high end deterministically.
// ---------------------------------------------------------------------

inline constexpr std::size_t SEC_BYTES_U64    = 8;
inline constexpr std::size_t SEC_BYTES_U128   = 16;
inline constexpr std::size_t SEC_BYTES_U256   = 32;
inline constexpr std::size_t SEC_BYTES_F64    = 8;
inline constexpr std::size_t SEC_BYTES_F128   = 16;

template <typename T>
struct secondary_traits;

template <>
struct secondary_traits<std::uint64_t>
{
   static constexpr std::size_t bytes = SEC_BYTES_U64;
   static void                  encode(std::uint8_t* p, std::uint64_t v) noexcept
   {
      store_be64(p, v);
   }
   static std::uint64_t decode(const std::uint8_t* p) noexcept { return load_be64(p); }
};

#if defined(__SIZEOF_INT128__)
template <>
struct secondary_traits<__uint128_t>
{
   static constexpr std::size_t bytes = SEC_BYTES_U128;
   static void                  encode(std::uint8_t* p, __uint128_t v) noexcept
   {
      store_be64(p, static_cast<std::uint64_t>(v >> 64));
      store_be64(p + 8, static_cast<std::uint64_t>(v));
   }
   static __uint128_t decode(const std::uint8_t* p) noexcept
   {
      return (static_cast<__uint128_t>(load_be64(p)) << 64) | load_be64(p + 8);
   }
};

template <>
struct secondary_traits<std::array<__uint128_t, 2>>
{
   static constexpr std::size_t bytes = SEC_BYTES_U256;
   static void                  encode(std::uint8_t* p, const std::array<__uint128_t, 2>& v) noexcept
   {
      // chainbase composite_key on `std::array<uint128, 2>` orders by
      // (v[0], v[1]) — index 0 is the most significant word in the
      // ordering, so encode it first.
      secondary_traits<__uint128_t>::encode(p, v[0]);
      secondary_traits<__uint128_t>::encode(p + 16, v[1]);
   }
   static std::array<__uint128_t, 2> decode(const std::uint8_t* p) noexcept
   {
      return {secondary_traits<__uint128_t>::decode(p),
              secondary_traits<__uint128_t>::decode(p + 16)};
   }
};
#endif

// IEEE 754 binary64 → sortable big-endian uint64.
//
// If the sign bit is set (negative), invert all bits.
// If the sign bit is clear (non-negative), invert just the sign bit.
//
// The result, treated as a big-endian uint64, has the property that
// unsigned byte-compare matches the IEEE total ordering on non-NaN
// values; NaN payloads sort at the high end deterministically by their
// bit pattern. softfloat's `f64_lt` returns false on any NaN comparison,
// so we never index NaN values in practice — but the encoding stays
// deterministic if one slips through.
inline std::uint64_t encode_double_sortable(double d) noexcept
{
   std::uint64_t bits;
   std::memcpy(&bits, &d, sizeof(bits));
   const std::uint64_t sign_only = std::uint64_t{1} << 63;
   const std::uint64_t mask = (bits & sign_only) ? ~std::uint64_t{0} : sign_only;
   return bits ^ mask;
}

inline double decode_double_sortable(std::uint64_t enc) noexcept
{
   const std::uint64_t sign_only = std::uint64_t{1} << 63;
   // After encoding, the top bit indicates "was non-negative" (1) or
   // "was negative" (0). Invert the same mask we applied.
   const std::uint64_t mask   = (enc & sign_only) ? sign_only : ~std::uint64_t{0};
   const std::uint64_t bits   = enc ^ mask;
   double              result;
   std::memcpy(&result, &bits, sizeof(result));
   return result;
}

template <>
struct secondary_traits<double>
{
   static constexpr std::size_t bytes = SEC_BYTES_F64;
   static void                  encode(std::uint8_t* p, double v) noexcept
   {
      store_be64(p, encode_double_sortable(v));
   }
   static double decode(const std::uint8_t* p) noexcept
   {
      return decode_double_sortable(load_be64(p));
   }
};

// 128-bit IEEE binary128 (long double via softfloat float128_t). Value
// is two uint64s in (high, low) order. Apply the lex-mangle to the high
// word, leave the low word as-is (it's an unsigned tail).
//
// We don't depend on softfloat headers here — callers pass the bits as a
// `std::array<uint64_t, 2>` with [0]=high, [1]=low (matching softfloat's
// in-memory layout on a little-endian host).
inline std::array<std::uint64_t, 2>
encode_float128_sortable(std::array<std::uint64_t, 2> raw) noexcept
{
   const std::uint64_t sign_only = std::uint64_t{1} << 63;
   if (raw[0] & sign_only)
   {
      raw[0] = ~raw[0];
      raw[1] = ~raw[1];
   }
   else
   {
      raw[0] ^= sign_only;
   }
   return raw;
}

inline std::array<std::uint64_t, 2>
decode_float128_sortable(std::array<std::uint64_t, 2> enc) noexcept
{
   const std::uint64_t sign_only = std::uint64_t{1} << 63;
   if (enc[0] & sign_only)
   {
      enc[0] ^= sign_only;
   }
   else
   {
      enc[0] = ~enc[0];
      enc[1] = ~enc[1];
   }
   return enc;
}

// Generic fixed-size raw-bytes float128 secondary trait. `T` is expected
// to be a 16-byte POD whose first 8 bytes are the IEEE binary128 high
// word (sign+exponent+top mantissa) and the second 8 bytes are the low
// word — i.e. softfloat's `float128_t { uint64_t v[2]; }` layout where
// `v[0]` is low and `v[1]` is high. The trait reads the raw bits and
// applies the sortable mangle.
template <typename T>
struct float128_secondary_traits
{
   static_assert(sizeof(T) == 16, "expected 16-byte float128 type");
   static constexpr std::size_t bytes = SEC_BYTES_F128;
   static void                  encode(std::uint8_t* p, const T& v) noexcept
   {
      std::array<std::uint64_t, 2> raw;
      std::memcpy(&raw, &v, sizeof(raw));
      // softfloat float128_t::v = {low, high}; convert to {high, low} for
      // our encoder, then mangle.
      std::swap(raw[0], raw[1]);
      const auto enc = encode_float128_sortable(raw);
      store_be64(p, enc[0]);
      store_be64(p + 8, enc[1]);
   }
   static T decode(const std::uint8_t* p) noexcept
   {
      std::array<std::uint64_t, 2> enc{load_be64(p), load_be64(p + 8)};
      const auto                   raw = decode_float128_sortable(enc);
      // Convert {high, low} back to softfloat {low, high}.
      std::array<std::uint64_t, 2> out{raw[1], raw[0]};
      T                            result;
      std::memcpy(&result, &out, sizeof(result));
      return result;
   }
};

// ---------------------------------------------------------------------
// secondary_key<T>: variable-size composite of (table_prefix, encoded
// secondary value, primary). Layout:
//
//   bytes [0..24)     — table prefix
//   bytes [24..24+S)  — encoded secondary value (S = secondary_traits<T>::bytes)
//   bytes [24+S..32+S) — big-endian primary uint64
//
// Total length: 32 + S.
// ---------------------------------------------------------------------

template <typename T, typename Traits = secondary_traits<T>>
struct secondary_key
{
   static constexpr std::size_t              total_bytes = TABLE_PREFIX_BYTES + Traits::bytes + 8;
   std::array<std::uint8_t, total_bytes>     bytes;

   static secondary_key encode(std::uint64_t code,
                               std::uint64_t scope,
                               std::uint64_t table,
                               const T&      sec,
                               std::uint64_t primary) noexcept
   {
      secondary_key sk;
      store_be64(sk.bytes.data(), code);
      store_be64(sk.bytes.data() + 8, scope);
      store_be64(sk.bytes.data() + 16, table);
      Traits::encode(sk.bytes.data() + TABLE_PREFIX_BYTES, sec);
      store_be64(sk.bytes.data() + TABLE_PREFIX_BYTES + Traits::bytes, primary);
      return sk;
   }

   void decode(std::uint64_t& code,
               std::uint64_t& scope,
               std::uint64_t& table,
               T&             sec,
               std::uint64_t& primary) const noexcept
   {
      code    = load_be64(bytes.data());
      scope   = load_be64(bytes.data() + 8);
      table   = load_be64(bytes.data() + 16);
      sec     = Traits::decode(bytes.data() + TABLE_PREFIX_BYTES);
      primary = load_be64(bytes.data() + TABLE_PREFIX_BYTES + Traits::bytes);
   }

   table_key prefix() const noexcept
   {
      table_key tk;
      std::memcpy(tk.bytes.data(), bytes.data(), TABLE_PREFIX_BYTES);
      return tk;
   }

   std::string_view as_view() const noexcept
   {
      return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
   }

   bool operator==(const secondary_key& o) const noexcept
   {
      return std::memcmp(bytes.data(), o.bytes.data(), total_bytes) == 0;
   }
   bool operator<(const secondary_key& o) const noexcept
   {
      return std::memcmp(bytes.data(), o.bytes.data(), total_bytes) < 0;
   }
};

// ---------------------------------------------------------------------
// reverse_secondary_key: lookup of a row's secondary value given its
// primary key. Stored in a sibling tree under the same table_prefix.
// Layout: table_prefix(24) + primary(8) = 32 bytes. Same shape as a
// primary_key but lives in a different psitri tree.
// ---------------------------------------------------------------------

using reverse_secondary_key = primary_key;

}  // namespace eosio::chain_psitri
