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
