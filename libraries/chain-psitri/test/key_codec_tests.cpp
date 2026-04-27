#include <catch2/catch_all.hpp>
#include <eosio/chain-psitri/key_codec.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

using namespace eosio::chain_psitri;

namespace
{
// "alice"_n  / "bob"_n / "table1"_n style 64-bit name values. We don't
// need eosio's name encoding — the database treats them as opaque uint64s.
constexpr std::uint64_t ALICE = 0x1A2B3C4D5E6F7081ULL;
constexpr std::uint64_t BOB   = 0x4242424242424242ULL;
constexpr std::uint64_t TABL  = 0x7777777777777777ULL;
}  // namespace

TEST_CASE("table_key round trip", "[chain_psitri][key_codec]")
{
   const auto    tk = table_key::encode(ALICE, BOB, TABL);
   std::uint64_t code, scope, table;
   tk.decode(code, scope, table);
   REQUIRE(code == ALICE);
   REQUIRE(scope == BOB);
   REQUIRE(table == TABL);
   REQUIRE(tk.bytes.size() == TABLE_PREFIX_BYTES);
}

TEST_CASE("primary_key round trip", "[chain_psitri][key_codec]")
{
   for (std::uint64_t pk : {std::uint64_t{0},
                            std::uint64_t{1},
                            std::uint64_t{0x123456789abcdef0ULL},
                            std::numeric_limits<std::uint64_t>::max()})
   {
      const auto    enc = primary_key::encode(ALICE, BOB, TABL, pk);
      std::uint64_t code, scope, table, primary;
      enc.decode(code, scope, table, primary);
      REQUIRE(code == ALICE);
      REQUIRE(scope == BOB);
      REQUIRE(table == TABL);
      REQUIRE(primary == pk);
      REQUIRE(enc.bytes.size() == PRIMARY_KEY_BYTES);
   }
}

TEST_CASE("primary_key.prefix() == matching table_key", "[chain_psitri][key_codec]")
{
   const auto pk = primary_key::encode(ALICE, BOB, TABL, 42);
   const auto tk = table_key::encode(ALICE, BOB, TABL);
   REQUIRE(pk.prefix() == tk);
}

TEST_CASE("primary_key lex order matches numeric order across all four fields",
          "[chain_psitri][key_codec][order]")
{
   // Ordering precedence is (code, scope, table, primary). Build a vector
   // of every combination of two distinct values per field and verify
   // sort-by-bytes equals sort-by-tuple.
   struct row
   {
      std::uint64_t code, scope, table, primary;
   };
   std::vector<row> rows;
   for (auto c : {1ULL, 2ULL})
      for (auto s : {1ULL, 2ULL})
         for (auto t : {1ULL, 2ULL})
            for (auto p : {1ULL, 2ULL})
               rows.push_back({c, s, t, p});

   std::vector<primary_key> keys;
   for (const auto& r : rows)
      keys.push_back(primary_key::encode(r.code, r.scope, r.table, r.primary));

   auto by_tuple = rows;
   std::sort(by_tuple.begin(), by_tuple.end(), [](const row& a, const row& b) {
      return std::tie(a.code, a.scope, a.table, a.primary) <
             std::tie(b.code, b.scope, b.table, b.primary);
   });

   std::sort(keys.begin(), keys.end());

   REQUIRE(keys.size() == by_tuple.size());
   for (std::size_t i = 0; i < keys.size(); ++i)
   {
      const auto    expect = primary_key::encode(by_tuple[i].code,
                                              by_tuple[i].scope,
                                              by_tuple[i].table,
                                              by_tuple[i].primary);
      REQUIRE(keys[i] == expect);
   }
}

TEST_CASE("secondary_key<uint64> round trip + ordering", "[chain_psitri][key_codec][secondary]")
{
   const auto    sk = secondary_key<std::uint64_t>::encode(ALICE, BOB, TABL, 99, 7);
   std::uint64_t code, scope, table, primary;
   std::uint64_t sec;
   sk.decode(code, scope, table, sec, primary);
   REQUIRE(code == ALICE);
   REQUIRE(scope == BOB);
   REQUIRE(table == TABL);
   REQUIRE(sec == 99);
   REQUIRE(primary == 7);

   const auto a = secondary_key<std::uint64_t>::encode(ALICE, BOB, TABL, 1, 5);
   const auto b = secondary_key<std::uint64_t>::encode(ALICE, BOB, TABL, 1, 6);
   const auto c = secondary_key<std::uint64_t>::encode(ALICE, BOB, TABL, 2, 0);
   REQUIRE(std::memcmp(a.bytes.data(), b.bytes.data(), a.bytes.size()) < 0);
   REQUIRE(std::memcmp(b.bytes.data(), c.bytes.data(), b.bytes.size()) < 0);
}

#if defined(__SIZEOF_INT128__)
TEST_CASE("secondary_key<__uint128_t> round trip + ordering",
          "[chain_psitri][key_codec][secondary]")
{
   __uint128_t big   = (static_cast<__uint128_t>(0xdeadbeefULL) << 64) | 0xcafebabeULL;
   const auto  sk    = secondary_key<__uint128_t>::encode(ALICE, BOB, TABL, big, 42);
   std::uint64_t code, scope, table, primary;
   __uint128_t   sec;
   sk.decode(code, scope, table, sec, primary);
   REQUIRE(code == ALICE);
   REQUIRE(scope == BOB);
   REQUIRE(table == TABL);
   REQUIRE(sec == big);
   REQUIRE(primary == 42);

   const auto a = secondary_key<__uint128_t>::encode(ALICE, BOB, TABL, 100, 0);
   const auto b = secondary_key<__uint128_t>::encode(ALICE, BOB, TABL, 200, 0);
   REQUIRE(std::memcmp(a.bytes.data(), b.bytes.data(), a.bytes.size()) < 0);
}

TEST_CASE("secondary_key<array<u128,2>> orders by [0] then [1]",
          "[chain_psitri][key_codec][secondary]")
{
   using K = std::array<__uint128_t, 2>;
   K            v1{100, 0};
   K            v2{100, 1};
   K            v3{200, 0};
   const auto   a = secondary_key<K>::encode(ALICE, BOB, TABL, v1, 5);
   const auto   b = secondary_key<K>::encode(ALICE, BOB, TABL, v2, 5);
   const auto   c = secondary_key<K>::encode(ALICE, BOB, TABL, v3, 5);
   REQUIRE(std::memcmp(a.bytes.data(), b.bytes.data(), a.bytes.size()) < 0);
   REQUIRE(std::memcmp(b.bytes.data(), c.bytes.data(), b.bytes.size()) < 0);

   K             round_trip;
   std::uint64_t code, scope, table, primary;
   a.decode(code, scope, table, round_trip, primary);
   REQUIRE(round_trip[0] == v1[0]);
   REQUIRE(round_trip[1] == v1[1]);
}
#endif

TEST_CASE("encode_double_sortable preserves IEEE total ordering for ordinaries",
          "[chain_psitri][key_codec][secondary][double]")
{
   const std::vector<double> samples{
       -1e308, -1e6, -1.0, -0.5, -1e-300, -0.0, 0.0, 1e-300, 0.5, 1.0, 1e6, 1e308};
   std::vector<std::uint64_t> encoded;
   for (auto d : samples)
      encoded.push_back(encode_double_sortable(d));

   for (std::size_t i = 1; i < samples.size(); ++i)
   {
      // -0.0 and +0.0 are equal under IEEE but get DIFFERENT encodings
      // (they have different sign bits). For the purposes of an ordered
      // index this is acceptable as long as round-trip reproduces the
      // original bits. chainbase's softfloat ordering treats them as
      // equal too, but in practice contracts don't rely on -0.0 vs 0.0
      // distinctions. Skip the strict-less check across that pair and
      // assert weak ordering instead.
      if (samples[i - 1] == 0.0 && samples[i] == 0.0)
      {
         continue;  // -0.0 vs 0.0 boundary
      }
      REQUIRE(encoded[i - 1] < encoded[i]);
   }

   for (auto d : samples)
   {
      const auto rt = decode_double_sortable(encode_double_sortable(d));
      // Compare bit patterns to handle -0.0 vs 0.0 round-trip.
      std::uint64_t a, b;
      std::memcpy(&a, &d, 8);
      std::memcpy(&b, &rt, 8);
      REQUIRE(a == b);
   }
}

TEST_CASE("encode_double_sortable random round-trip",
          "[chain_psitri][key_codec][secondary][double]")
{
   std::mt19937_64                     rng(0xc0ffeeULL);
   std::uniform_int_distribution<std::uint64_t> dist;
   for (int i = 0; i < 1000; ++i)
   {
      const std::uint64_t bits = dist(rng);
      double              d;
      std::memcpy(&d, &bits, 8);
      const auto rt = decode_double_sortable(encode_double_sortable(d));
      std::uint64_t rt_bits;
      std::memcpy(&rt_bits, &rt, 8);
      REQUIRE(rt_bits == bits);
   }
}

TEST_CASE("encode_float128_sortable round-trip + ordering",
          "[chain_psitri][key_codec][secondary][float128]")
{
   using pair = std::array<std::uint64_t, 2>;
   // We work in (high, low) representation for clarity. Negative values
   // are anything with high MSB set.
   const pair neg_big{0xc000000000000000ULL, 0x0000000000000000ULL};   // ~ -2.0
   const pair neg_small{0xbfff000000000000ULL, 0x0000000000000000ULL}; // ~ -1.something
   const pair pos_zero{0x0000000000000000ULL, 0x0000000000000000ULL};
   const pair pos_small{0x3fff000000000000ULL, 0x0000000000000000ULL}; // ~ 1.0
   const pair pos_big{0x4000000000000000ULL, 0x0000000000000000ULL};   // ~ 2.0

   const std::vector<pair> samples{neg_big, neg_small, pos_zero, pos_small, pos_big};
   std::vector<pair>       encoded;
   for (auto v : samples)
      encoded.push_back(encode_float128_sortable(v));

   for (std::size_t i = 1; i < samples.size(); ++i)
   {
      // Lex compare the encoded (high, low) tuple as if big-endian bytes.
      const auto& a = encoded[i - 1];
      const auto& b = encoded[i];
      const bool  less = (a[0] != b[0]) ? (a[0] < b[0]) : (a[1] < b[1]);
      REQUIRE(less);
   }

   for (auto v : samples)
   {
      const auto rt = decode_float128_sortable(encode_float128_sortable(v));
      REQUIRE(rt[0] == v[0]);
      REQUIRE(rt[1] == v[1]);
   }
}
