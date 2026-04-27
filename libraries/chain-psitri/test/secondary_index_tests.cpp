#include <catch2/catch_all.hpp>
#include <eosio/chain-psitri/contract_db.hpp>

#include <chrono>
#include <filesystem>
#include <string>
#include <unistd.h>

using namespace eosio::chain_psitri;

namespace
{
constexpr std::uint64_t CODE  = 0x1111111111111111ULL;
constexpr std::uint64_t SCOPE = 0x2222222222222222ULL;
constexpr std::uint64_t TABLE = 0x3333333333333333ULL;
constexpr std::uint64_t PAYER = 0x4444444444444444ULL;

struct unique_dbdir
{
   std::filesystem::path path;
   unique_dbdir(std::string_view tag)
   {
      const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
      path          = std::filesystem::temp_directory_path() /
             ("chainpsitri_idx_" + std::string(tag) + "_" + std::to_string(getpid()) + "_" +
              std::to_string(ts));
      std::filesystem::remove_all(path);
   }
   ~unique_dbdir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};
}  // namespace

TEST_CASE("idx64: store + find_secondary round-trip",
          "[chain_psitri][idx64]")
{
   unique_dbdir dir{"store_find"};
   contract_db  cdb{dir.path};
   cdb.begin();

   const int h = cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, /*primary=*/1, /*sec=*/100);
   REQUIRE(h >= 0);

   std::uint64_t pri_out = 0;
   const int     h_found = cdb.idx64().find_secondary(CODE, SCOPE, TABLE, /*sec=*/100, pri_out);
   REQUIRE(h_found == h);
   REQUIRE(pri_out == 1);
   REQUIRE(cdb.idx64().peek_row(h_found).primary == 1);
   REQUIRE(cdb.idx64().peek_row(h_found).secondary == 100);
   REQUIRE(cdb.idx64().peek_row(h_found).payer == PAYER);

   cdb.commit();
}

TEST_CASE("idx64: find_primary returns secondary value",
          "[chain_psitri][idx64]")
{
   unique_dbdir dir{"find_primary"};
   contract_db  cdb{dir.path};
   cdb.begin();
   cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, /*primary=*/42, /*sec=*/777);

   std::uint64_t sec_out = 0;
   const int     h       = cdb.idx64().find_primary(CODE, SCOPE, TABLE, sec_out, /*primary=*/42);
   REQUIRE(h >= 0);
   REQUIRE(sec_out == 777);
   REQUIRE(cdb.idx64().peek_row(h).primary == 42);
   REQUIRE(cdb.idx64().peek_row(h).secondary == 777);

   cdb.commit();
}

TEST_CASE("idx64: secondary order distinct from primary order",
          "[chain_psitri][idx64]")
{
   unique_dbdir dir{"sec_order"};
   contract_db  cdb{dir.path};
   cdb.begin();

   // Insert in primary order 1, 2, 3 with secondaries 30, 10, 20.
   cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, 1, 30);
   cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, 2, 10);
   cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, 3, 20);

   // by_secondary order should be primary 2 (sec=10) → primary 3 (sec=20) → primary 1 (sec=30).
   std::uint64_t sec   = 0;
   std::uint64_t pri   = 0;
   const int     h_lo  = cdb.idx64().lowerbound_secondary(CODE, SCOPE, TABLE, sec, pri);
   REQUIRE(h_lo >= 0);
   REQUIRE(sec == 10);
   REQUIRE(pri == 2);

   const int h_next = cdb.idx64().next_secondary(h_lo, pri);
   REQUIRE(h_next >= 0);
   REQUIRE(pri == 3);
   REQUIRE(cdb.idx64().peek_row(h_next).secondary == 20);

   const int h_last = cdb.idx64().next_secondary(h_next, pri);
   REQUIRE(h_last >= 0);
   REQUIRE(pri == 1);
   REQUIRE(cdb.idx64().peek_row(h_last).secondary == 30);

   const int end_itr = cdb.idx64().next_secondary(h_last, pri);
   REQUIRE(end_itr == cdb.idx64().end_secondary(CODE, SCOPE, TABLE));
   REQUIRE(end_itr < -1);

   // by_primary should give 1, 2, 3.
   const int h_pri_lo = cdb.idx64().lowerbound_primary(CODE, SCOPE, TABLE, 0);
   REQUIRE(h_pri_lo >= 0);
   REQUIRE(cdb.idx64().peek_row(h_pri_lo).primary == 1);

   const int h_pri_2 = cdb.idx64().next_primary(h_pri_lo, pri);
   REQUIRE(h_pri_2 >= 0);
   REQUIRE(pri == 2);

   const int h_pri_3 = cdb.idx64().next_primary(h_pri_2, pri);
   REQUIRE(h_pri_3 >= 0);
   REQUIRE(pri == 3);

   cdb.commit();
}

TEST_CASE("idx64: update changes secondary value + ordering",
          "[chain_psitri][idx64]")
{
   unique_dbdir dir{"update"};
   contract_db  cdb{dir.path};
   cdb.begin();
   const int h1 = cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, 1, 100);
   const int h2 = cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, 2, 200);

   // Re-key primary 1 from sec=100 → sec=300; new ordering: 2 (200) → 1 (300).
   cdb.idx64().update(h1, /*payer=*/0, /*new sec=*/300);

   std::uint64_t sec = 0, pri = 0;
   const int     h_lo = cdb.idx64().lowerbound_secondary(CODE, SCOPE, TABLE, sec, pri);
   REQUIRE(h_lo == h2);
   REQUIRE(sec == 200);
   REQUIRE(pri == 2);

   // find by old sec value 100 should return end iterator (gone).
   std::uint64_t pri_out = 0;
   const int     h_old   = cdb.idx64().find_secondary(CODE, SCOPE, TABLE, 100, pri_out);
   REQUIRE(h_old == cdb.idx64().end_secondary(CODE, SCOPE, TABLE));

   // find by new sec value 300 returns h1.
   const int h_new = cdb.idx64().find_secondary(CODE, SCOPE, TABLE, 300, pri_out);
   REQUIRE(h_new == h1);
   REQUIRE(pri_out == 1);

   cdb.commit();
}

TEST_CASE("idx64: remove erases both views, table cleared on last row",
          "[chain_psitri][idx64]")
{
   unique_dbdir dir{"remove"};
   contract_db  cdb{dir.path};
   cdb.begin();
   const int h1 = cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, 1, 100);
   const int h2 = cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, 2, 200);

   cdb.idx64().remove(h1);
   std::uint64_t sec_out = 0;
   REQUIRE(cdb.idx64().find_primary(CODE, SCOPE, TABLE, sec_out, 1) ==
           cdb.idx64().end_secondary(CODE, SCOPE, TABLE));

   cdb.idx64().remove(h2);
   // After removing all rows, the table is empty — find_secondary returns -1
   // (table doesn't exist), matching primary kv semantics.
   REQUIRE(cdb.idx64().find_secondary(CODE, SCOPE, TABLE, 100, sec_out) == -1);
   REQUIRE(cdb.idx64().end_secondary(CODE, SCOPE, TABLE) == -1);

   cdb.commit();
}

TEST_CASE("idx64: persists across reopen",
          "[chain_psitri][idx64][persist]")
{
   unique_dbdir dir{"persist"};
   {
      contract_db cdb{dir.path};
      cdb.begin();
      cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, 7, 700);
      cdb.idx64().store(CODE, SCOPE, TABLE, PAYER, 13, 1300);
      cdb.commit();
   }
   {
      contract_db cdb{dir.path};
      cdb.begin();
      std::uint64_t sec_out = 0;
      const int     h7 = cdb.idx64().find_primary(CODE, SCOPE, TABLE, sec_out, 7);
      REQUIRE(h7 >= 0);
      REQUIRE(sec_out == 700);
      cdb.commit();
   }
}

#if defined(__SIZEOF_INT128__)

TEST_CASE("idx128: store + find_primary round-trip preserves all 128 bits",
          "[chain_psitri][idx128]")
{
   unique_dbdir dir{"idx128_store_find"};
   contract_db  cdb{dir.path};
   cdb.begin();

   // Pick a value whose top and bottom 64 bits are both nontrivial
   // — exercises both halves of the big-endian encoding.
   const __uint128_t sec = (static_cast<__uint128_t>(0xdeadbeefcafebabeULL) << 64)
                         | 0xfeedface12345678ULL;

   const int h = cdb.idx128().store(CODE, SCOPE, TABLE, PAYER, /*pri=*/42, sec);
   REQUIRE(h >= 0);

   __uint128_t sec_out = 0;
   const int   found   = cdb.idx128().find_primary(CODE, SCOPE, TABLE, sec_out, 42);
   REQUIRE(found >= 0);
   REQUIRE(sec_out == sec);

   cdb.commit();
}

TEST_CASE("idx128: secondary order matches numeric uint128 order",
          "[chain_psitri][idx128]")
{
   unique_dbdir dir{"idx128_order"};
   contract_db  cdb{dir.path};
   cdb.begin();

   // Insert in primary order 1, 2, 3 with secondaries spanning the
   // full 128-bit range (small, mid-high, very high) to verify big-endian
   // ordering across the full 16-byte encoded key.
   const __uint128_t small_v = 1;
   const __uint128_t mid_v   = static_cast<__uint128_t>(1) << 80;
   const __uint128_t big_v   = (static_cast<__uint128_t>(1) << 127) | 0xff;
   cdb.idx128().store(CODE, SCOPE, TABLE, PAYER, 1, mid_v);
   cdb.idx128().store(CODE, SCOPE, TABLE, PAYER, 2, big_v);
   cdb.idx128().store(CODE, SCOPE, TABLE, PAYER, 3, small_v);

   __uint128_t   sec  = 0;
   std::uint64_t pri  = 0;
   const int     h_lo = cdb.idx128().lowerbound_secondary(CODE, SCOPE, TABLE, sec, pri);
   REQUIRE(h_lo >= 0);
   REQUIRE(pri == 3);  // primary 3 had the smallest secondary
   REQUIRE(sec == small_v);

   const int h_mid = cdb.idx128().next_secondary(h_lo, pri);
   REQUIRE(h_mid >= 0);
   REQUIRE(pri == 1);
   REQUIRE(cdb.idx128().peek_row(h_mid).secondary == mid_v);

   const int h_big = cdb.idx128().next_secondary(h_mid, pri);
   REQUIRE(h_big >= 0);
   REQUIRE(pri == 2);
   REQUIRE(cdb.idx128().peek_row(h_big).secondary == big_v);

   cdb.commit();
}

TEST_CASE("idx256: store + find_primary preserves both 128-bit halves",
          "[chain_psitri][idx256]")
{
   unique_dbdir dir{"idx256_store_find"};
   contract_db  cdb{dir.path};
   cdb.begin();

   const std::array<__uint128_t, 2> sec = {
       (static_cast<__uint128_t>(0x1122334455667788ULL) << 64) | 0x99aabbccddeeff00ULL,
       (static_cast<__uint128_t>(0x0f0e0d0c0b0a0908ULL) << 64) | 0x0706050403020100ULL,
   };

   cdb.idx256().store(CODE, SCOPE, TABLE, PAYER, /*pri=*/1, sec);

   std::array<__uint128_t, 2> sec_out{};
   const int found = cdb.idx256().find_primary(CODE, SCOPE, TABLE, sec_out, 1);
   REQUIRE(found >= 0);
   REQUIRE(sec_out[0] == sec[0]);
   REQUIRE(sec_out[1] == sec[1]);

   cdb.commit();
}

TEST_CASE("idx256: ordering is by [0] then [1]",
          "[chain_psitri][idx256]")
{
   unique_dbdir dir{"idx256_order"};
   contract_db  cdb{dir.path};
   cdb.begin();

   // Same [0] half, different [1] halves → sorts by [1].
   const std::array<__uint128_t, 2> a = {100, 50};
   const std::array<__uint128_t, 2> b = {100, 10};
   const std::array<__uint128_t, 2> c = {200, 5};
   cdb.idx256().store(CODE, SCOPE, TABLE, PAYER, 1, a);
   cdb.idx256().store(CODE, SCOPE, TABLE, PAYER, 2, b);
   cdb.idx256().store(CODE, SCOPE, TABLE, PAYER, 3, c);

   std::array<__uint128_t, 2> sec{};
   std::uint64_t              pri = 0;
   const int                  h0  = cdb.idx256().lowerbound_secondary(CODE, SCOPE, TABLE, sec, pri);
   REQUIRE(h0 >= 0);
   REQUIRE(pri == 2);  // {100, 10} smallest by lex
   const int h1 = cdb.idx256().next_secondary(h0, pri);
   REQUIRE(pri == 1);  // {100, 50}
   const int h2 = cdb.idx256().next_secondary(h1, pri);
   REQUIRE(pri == 3);  // {200, 5}
   (void)h2;

   cdb.commit();
}

#endif  // __SIZEOF_INT128__

TEST_CASE("idx_double: positive and negative zeros handled",
          "[chain_psitri][idx_double]")
{
   unique_dbdir dir{"idx_double_zeros"};
   contract_db  cdb{dir.path};
   cdb.begin();

   const double pos_zero = +0.0;
   const double neg_zero = -0.0;
   cdb.idx_double().store(CODE, SCOPE, TABLE, PAYER, 1, pos_zero);
   cdb.idx_double().store(CODE, SCOPE, TABLE, PAYER, 2, neg_zero);

   double sec_out = 0;
   const int h1 = cdb.idx_double().find_primary(CODE, SCOPE, TABLE, sec_out, 1);
   REQUIRE(h1 >= 0);
   {
      std::uint64_t bits;
      std::memcpy(&bits, &sec_out, 8);
      REQUIRE(bits == 0);
   }
   const int h2 = cdb.idx_double().find_primary(CODE, SCOPE, TABLE, sec_out, 2);
   REQUIRE(h2 >= 0);
   {
      std::uint64_t bits;
      std::memcpy(&bits, &sec_out, 8);
      REQUIRE(bits == (1ULL << 63));  // sign bit set
   }
   cdb.commit();
}

TEST_CASE("idx_double: orders negative < positive numbers correctly",
          "[chain_psitri][idx_double]")
{
   unique_dbdir dir{"idx_double_order"};
   contract_db  cdb{dir.path};
   cdb.begin();

   cdb.idx_double().store(CODE, SCOPE, TABLE, PAYER, 1, 1.0);
   cdb.idx_double().store(CODE, SCOPE, TABLE, PAYER, 2, -2.5);
   cdb.idx_double().store(CODE, SCOPE, TABLE, PAYER, 3, 0.5);
   cdb.idx_double().store(CODE, SCOPE, TABLE, PAYER, 4, -100.0);

   double        sec = -1e9;  // start before all values
   std::uint64_t pri = 0;
   const int     h0  = cdb.idx_double().lowerbound_secondary(CODE, SCOPE, TABLE, sec, pri);
   REQUIRE(h0 >= 0);
   REQUIRE(pri == 4);  // -100.0 smallest
   const int h1 = cdb.idx_double().next_secondary(h0, pri);
   REQUIRE(pri == 2);  // -2.5
   const int h2 = cdb.idx_double().next_secondary(h1, pri);
   REQUIRE(pri == 3);  // 0.5
   const int h3 = cdb.idx_double().next_secondary(h2, pri);
   REQUIRE(pri == 1);  // 1.0
   (void)h3;

   cdb.commit();
}

TEST_CASE("idx_long_double: round-trip preserves both 64-bit words",
          "[chain_psitri][idx_long_double]")
{
   unique_dbdir dir{"idx_ldouble_round"};
   contract_db  cdb{dir.path};
   cdb.begin();

   // softfloat float128 layout: v[0] = low, v[1] = high.
   contract_db::softfloat_f128 sec;
   sec.v[0] = 0x0123456789abcdefULL;  // low
   sec.v[1] = 0xfedcba9876543210ULL;  // high

   cdb.idx_long_double().store(CODE, SCOPE, TABLE, PAYER, 1, sec);

   contract_db::softfloat_f128 sec_out{};
   const int found = cdb.idx_long_double().find_primary(CODE, SCOPE, TABLE, sec_out, 1);
   REQUIRE(found >= 0);
   REQUIRE(sec_out.v[0] == sec.v[0]);
   REQUIRE(sec_out.v[1] == sec.v[1]);

   cdb.commit();
}

TEST_CASE("primary kv: empty value (zero-byte) round-trips",
          "[chain_psitri][contract_db][edge]")
{
   // Some EOS contracts (e.g. row-existence flags) store empty values.
   // Verify our primary value layout (8 bytes payer + 0 bytes value)
   // round-trips correctly.
   unique_dbdir dir{"empty_value"};
   contract_db  cdb{dir.path};
   cdb.begin();

   const int h = cdb.store_i64(CODE, SCOPE, TABLE, PAYER, /*pri=*/1, std::string_view{});
   REQUIRE(h >= 0);

   char buf[16] = {};
   const int n  = cdb.get_i64(h, buf, sizeof(buf));
   REQUIRE(n == 0);
   REQUIRE(cdb.peek_row(h).value_size == 0);
   REQUIRE(cdb.peek_row(h).payer == PAYER);

   cdb.commit();
}

TEST_CASE("primary kv: large value (1 MB) round-trips",
          "[chain_psitri][contract_db][edge]")
{
   // EOS contracts can store values up to a few MB. Verify a 1 MB
   // value survives the encode + write + read path. Smaller than the
   // hardcap but big enough to exercise the multi-leaf split path
   // in psitri's leaf node.
   unique_dbdir dir{"large_value"};
   contract_db  cdb{dir.path};
   cdb.begin();

   constexpr std::size_t big_size = 1 * 1024 * 1024;  // 1 MB
   std::string           payload(big_size, '\0');
   for (std::size_t i = 0; i < big_size; ++i)
      payload[i] = static_cast<char>(i & 0xff);

   const int h = cdb.store_i64(CODE, SCOPE, TABLE, PAYER, 1, payload);
   REQUIRE(h >= 0);

   std::vector<char> buf(big_size + 32, '\0');
   const int         n = cdb.get_i64(h, buf.data(), buf.size());
   REQUIRE(static_cast<std::size_t>(n) == big_size);
   REQUIRE(std::memcmp(buf.data(), payload.data(), big_size) == 0);

   cdb.commit();
}
