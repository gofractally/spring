#include <catch2/catch_all.hpp>
#include <eosio/chain-psitri/contract_db.hpp>

#include <chrono>
#include <filesystem>
#include <string>
#include <unistd.h>

using namespace eosio::chain_psitri;

namespace
{
constexpr std::uint64_t ALICE = 0x1111111111111111ULL;
constexpr std::uint64_t SCOPE = 0x2222222222222222ULL;
constexpr std::uint64_t T1    = 0x3333333333333333ULL;
constexpr std::uint64_t T2    = 0x4444444444444444ULL;
constexpr std::uint64_t PAYER = 0x5555555555555555ULL;

struct unique_dbdir
{
   std::filesystem::path path;
   unique_dbdir(std::string_view tag)
   {
      const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
      path          = std::filesystem::temp_directory_path() /
             ("chainpsitri_" + std::string(tag) + "_" + std::to_string(getpid()) + "_" +
              std::to_string(ts));
      std::filesystem::remove_all(path);
   }
   ~unique_dbdir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};
}  // namespace

TEST_CASE("contract_db: store + find round-trips primary row",
          "[chain_psitri][contract_db]")
{
   unique_dbdir dir{"store_find"};
   contract_db  cdb{dir.path};
   cdb.begin();

   const std::string value = "hello world";
   const int         h = cdb.store_i64(ALICE, SCOPE, T1, PAYER, /*primary=*/1, value);
   REQUIRE(h >= 0);

   const int found = cdb.find_i64(ALICE, SCOPE, T1, 1);
   REQUIRE(found == h);

   char buf[64] = {};
   const int n  = cdb.get_i64(found, buf, sizeof(buf));
   REQUIRE(n == static_cast<int>(value.size()));
   REQUIRE(std::string_view(buf, n) == value);

   // Size-only query
   REQUIRE(cdb.get_i64(found, nullptr, 0) == static_cast<int>(value.size()));

   cdb.commit();
}

TEST_CASE("contract_db: find on non-existent table returns -1",
          "[chain_psitri][contract_db]")
{
   unique_dbdir dir{"find_no_table"};
   contract_db  cdb{dir.path};
   cdb.begin();
   REQUIRE(cdb.find_i64(ALICE, SCOPE, T1, 1) == -1);
   REQUIRE(cdb.lowerbound_i64(ALICE, SCOPE, T1, 0) == -1);
   REQUIRE(cdb.upperbound_i64(ALICE, SCOPE, T1, 0) == -1);
   REQUIRE(cdb.end_i64(ALICE, SCOPE, T1) == -1);
   cdb.abort();
}

TEST_CASE("contract_db: find on missing primary in existing table returns end iterator",
          "[chain_psitri][contract_db]")
{
   unique_dbdir dir{"find_missing"};
   contract_db  cdb{dir.path};
   cdb.begin();
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 1, "a");
   const int end_itr = cdb.end_i64(ALICE, SCOPE, T1);
   REQUIRE(end_itr < -1);
   REQUIRE(cdb.find_i64(ALICE, SCOPE, T1, 99) == end_itr);
   cdb.commit();
}

TEST_CASE("contract_db: update_i64 changes value + payer",
          "[chain_psitri][contract_db]")
{
   unique_dbdir dir{"update"};
   contract_db  cdb{dir.path};
   cdb.begin();
   const int h = cdb.store_i64(ALICE, SCOPE, T1, PAYER, 1, "v1");
   cdb.update_i64(h, /*payer=*/0xAAAA, "v2-longer");
   const int found = cdb.find_i64(ALICE, SCOPE, T1, 1);
   REQUIRE(found == h);  // same identity → same handle

   char buf[64] = {};
   const int n  = cdb.get_i64(found, buf, sizeof(buf));
   REQUIRE(n == 9);
   REQUIRE(std::string_view(buf, n) == "v2-longer");
   REQUIRE(cdb.peek_row(found).payer == 0xAAAA);
   REQUIRE(cdb.peek_row(found).value_size == 9);
   cdb.commit();
}

TEST_CASE("contract_db: update_i64 with payer=0 keeps existing payer",
          "[chain_psitri][contract_db]")
{
   unique_dbdir dir{"update_keep_payer"};
   contract_db  cdb{dir.path};
   cdb.begin();
   const int h = cdb.store_i64(ALICE, SCOPE, T1, PAYER, 1, "v1");
   cdb.update_i64(h, /*payer=*/0, "v2");
   REQUIRE(cdb.peek_row(h).payer == PAYER);
   cdb.commit();
}

TEST_CASE("contract_db: remove_i64 invalidates handle, find returns end_itr",
          "[chain_psitri][contract_db]")
{
   unique_dbdir dir{"remove"};
   contract_db  cdb{dir.path};
   cdb.begin();
   const int h = cdb.store_i64(ALICE, SCOPE, T1, PAYER, 1, "x");
   cdb.remove_i64(h);
   // After removing the only row in a table, `table_exists` returns false
   // → find returns -1 (matching chainbase: remove_table on count==0).
   REQUIRE(cdb.find_i64(ALICE, SCOPE, T1, 1) == -1);
   cdb.commit();
}

TEST_CASE("contract_db: next/previous within a table",
          "[chain_psitri][contract_db][iter]")
{
   unique_dbdir dir{"next_prev"};
   contract_db  cdb{dir.path};
   cdb.begin();
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 1, "a");
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 5, "b");
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 9, "c");

   const int h1 = cdb.find_i64(ALICE, SCOPE, T1, 1);
   REQUIRE(h1 >= 0);

   std::uint64_t pk = 0;
   const int h5 = cdb.next_i64(h1, pk);
   REQUIRE(h5 >= 0);
   REQUIRE(pk == 5);

   const int h9 = cdb.next_i64(h5, pk);
   REQUIRE(h9 >= 0);
   REQUIRE(pk == 9);

   const int end = cdb.next_i64(h9, pk);
   REQUIRE(end < -1);
   REQUIRE(end == cdb.end_i64(ALICE, SCOPE, T1));

   const int p9 = cdb.previous_i64(end, pk);
   REQUIRE(p9 == h9);
   REQUIRE(pk == 9);

   const int p5 = cdb.previous_i64(p9, pk);
   REQUIRE(p5 == h5);
   REQUIRE(pk == 5);

   const int p1 = cdb.previous_i64(p5, pk);
   REQUIRE(p1 == h1);
   REQUIRE(pk == 1);

   const int rend = cdb.previous_i64(p1, pk);
   REQUIRE(rend == -1);

   cdb.commit();
}

TEST_CASE("contract_db: next stops at table boundary",
          "[chain_psitri][contract_db][iter]")
{
   unique_dbdir dir{"boundary"};
   contract_db  cdb{dir.path};
   cdb.begin();
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 1, "a");
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 2, "b");
   cdb.store_i64(ALICE, SCOPE, T2, PAYER, 1, "c");
   cdb.store_i64(ALICE, SCOPE, T2, PAYER, 2, "d");

   const int h1 = cdb.find_i64(ALICE, SCOPE, T1, 1);
   std::uint64_t pk = 0;
   const int h2 = cdb.next_i64(h1, pk);
   REQUIRE(h2 >= 0);
   REQUIRE(pk == 2);

   const int end1 = cdb.next_i64(h2, pk);
   REQUIRE(end1 == cdb.end_i64(ALICE, SCOPE, T1));
   REQUIRE(end1 != cdb.end_i64(ALICE, SCOPE, T2));

   cdb.commit();
}

TEST_CASE("contract_db: lower_bound / upper_bound semantics",
          "[chain_psitri][contract_db][iter]")
{
   unique_dbdir dir{"lb_ub"};
   contract_db  cdb{dir.path};
   cdb.begin();
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 10, "x");
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 20, "y");
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 30, "z");

   // lower_bound(key) returns first key >= key
   const int lb15 = cdb.lowerbound_i64(ALICE, SCOPE, T1, 15);
   REQUIRE(lb15 >= 0);
   REQUIRE(cdb.peek_row(lb15).primary == 20);

   const int lb20 = cdb.lowerbound_i64(ALICE, SCOPE, T1, 20);
   REQUIRE(cdb.peek_row(lb20).primary == 20);

   const int lb31 = cdb.lowerbound_i64(ALICE, SCOPE, T1, 31);
   REQUIRE(lb31 == cdb.end_i64(ALICE, SCOPE, T1));

   // upper_bound(key) returns first key > key
   const int ub20 = cdb.upperbound_i64(ALICE, SCOPE, T1, 20);
   REQUIRE(cdb.peek_row(ub20).primary == 30);

   const int ub30 = cdb.upperbound_i64(ALICE, SCOPE, T1, 30);
   REQUIRE(ub30 == cdb.end_i64(ALICE, SCOPE, T1));

   const int ub5 = cdb.upperbound_i64(ALICE, SCOPE, T1, 5);
   REQUIRE(cdb.peek_row(ub5).primary == 10);

   cdb.commit();
}

TEST_CASE("contract_db: previous_i64 from end iterator returns last row",
          "[chain_psitri][contract_db][iter]")
{
   unique_dbdir dir{"prev_from_end"};
   contract_db  cdb{dir.path};
   cdb.begin();
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 7, "p7");
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 13, "p13");

   const int     end = cdb.end_i64(ALICE, SCOPE, T1);
   std::uint64_t pk  = 0;
   const int     h13 = cdb.previous_i64(end, pk);
   REQUIRE(h13 >= 0);
   REQUIRE(pk == 13);

   cdb.commit();
}

TEST_CASE("contract_db: persists across commit + reopen",
          "[chain_psitri][contract_db][persistence]")
{
   unique_dbdir dir{"persist"};
   {
      contract_db cdb{dir.path};
      cdb.begin();
      cdb.store_i64(ALICE, SCOPE, T1, PAYER, 42, "answer");
      cdb.commit();
   }
   {
      contract_db cdb{dir.path};
      cdb.begin();
      const int h = cdb.find_i64(ALICE, SCOPE, T1, 42);
      REQUIRE(h >= 0);
      char buf[16] = {};
      const int n  = cdb.get_i64(h, buf, sizeof(buf));
      REQUIRE(n == 6);
      REQUIRE(std::string_view(buf, n) == "answer");
      REQUIRE(cdb.peek_row(h).payer == PAYER);
      cdb.abort();
   }
}

TEST_CASE("contract_db: abort discards uncommitted writes",
          "[chain_psitri][contract_db][abort]")
{
   unique_dbdir dir{"abort"};
   {
      contract_db cdb{dir.path};
      cdb.begin();
      cdb.store_i64(ALICE, SCOPE, T1, PAYER, 1, "ephemeral");
      cdb.abort();
   }
   {
      contract_db cdb{dir.path};
      cdb.begin();
      REQUIRE(cdb.find_i64(ALICE, SCOPE, T1, 1) == -1);
      cdb.abort();
   }
}

TEST_CASE("contract_db: abort_sub rolls back updates inside the sub",
          "[chain_psitri][contract_db][sub]")
{
   unique_dbdir dir{"sub_abort"};
   contract_db  cdb{dir.path};
   cdb.begin();

   // Pre-existing row at "v1"
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 1, "v1-original");

   // Block-level sub
   cdb.begin_sub();

   // Trx-level sub
   cdb.begin_sub();
   {
      const int h = cdb.find_i64(ALICE, SCOPE, T1, 1);
      REQUIRE(h >= 0);
      cdb.update_i64(h, 0xBBBB, "v2-modified-longer-than-original");
   }
   cdb.abort_sub();  // rolls back the trx-level update

   // After abort, the row should be back at "v1-original" with original payer
   {
      const int h = cdb.find_i64(ALICE, SCOPE, T1, 1);
      REQUIRE(h >= 0);

      char       buf[64] = {};
      const int  n       = cdb.get_i64(h, buf, sizeof(buf));
      INFO("post-abort value size: " << n);
      REQUIRE(n == 11);  // "v1-original" is 11 bytes
      REQUIRE(std::string_view(buf, n) == "v1-original");
      REQUIRE(cdb.peek_row(h).payer == PAYER);
   }

   cdb.commit_sub();  // close block-level sub
   cdb.commit();
}

TEST_CASE("contract_db: abort_sub rolls back inserts inside the sub",
          "[chain_psitri][contract_db][sub]")
{
   unique_dbdir dir{"sub_abort_insert"};
   contract_db  cdb{dir.path};
   cdb.begin();

   cdb.begin_sub();  // block-level
   cdb.begin_sub();  // trx-level
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 42, "ephemeral");
   cdb.abort_sub();  // rolls back the insert

   // The inserted row must NOT be visible after abort
   REQUIRE(cdb.find_i64(ALICE, SCOPE, T1, 42) == -1);

   cdb.commit_sub();
   cdb.commit();
}

TEST_CASE("contract_db: ram_tests-like multi-key update with abort",
          "[chain_psitri][contract_db][sub]")
{
   // Simulates ram_tests setentry with 10 keys updated per trx, where the
   // second trx aborts. Validates that all 10 keys roll back to their
   // pre-trx state, not just one.
   unique_dbdir dir{"ram_tests_pattern"};
   contract_db  cdb{dir.path};
   cdb.begin();

   // Step 1: setentry size=1780 for keys 1..10 (one trx in one block)
   const std::string v1780(1780, 0xf4);
   cdb.begin_sub();  // block-level
   cdb.begin_sub();  // trx-level
   for (uint64_t k = 1; k <= 10; ++k) {
      cdb.store_i64(ALICE, SCOPE, T1, PAYER, k, v1780);
   }
   cdb.commit_sub();
   cdb.commit_sub();

   // Step 2: setentry size=1790 (will abort)
   const std::string v1790(1790, 0xfe);
   cdb.begin_sub();  // block-level
   cdb.begin_sub();  // trx-level
   for (uint64_t k = 1; k <= 10; ++k) {
      const int h = cdb.find_i64(ALICE, SCOPE, T1, k);
      REQUIRE(h >= 0);
      cdb.update_i64(h, 0xCCCC, v1790);
   }
   cdb.abort_sub();   // trx aborts
   cdb.commit_sub();  // block (empty) commits

   // Step 3: verify all 10 rows are back at v1780 with original payer
   for (uint64_t k = 1; k <= 10; ++k) {
      const int h = cdb.find_i64(ALICE, SCOPE, T1, k);
      REQUIRE(h >= 0);
      char       buf[2048] = {};
      const int  n         = cdb.get_i64(h, buf, sizeof(buf));
      INFO("key=" << k << " size=" << n);
      REQUIRE(n == 1780);
      REQUIRE(static_cast<uint8_t>(buf[0]) == 0xf4);
      REQUIRE(static_cast<uint8_t>(buf[1779]) == 0xf4);
      REQUIRE(cdb.peek_row(h).payer == PAYER);
   }

   cdb.commit();
}

TEST_CASE("contract_db: small-value 10-key update with abort",
          "[chain_psitri][contract_db][sub]")
{
   // Same shape as ram_tests but with small values to isolate value_node
   // vs inline storage paths.
   unique_dbdir dir{"small_value_abort"};
   contract_db  cdb{dir.path};
   cdb.begin();

   const std::string v_a = "small-A";
   const std::string v_b = "small-B-different-length";

   cdb.begin_sub();
   cdb.begin_sub();
   for (uint64_t k = 1; k <= 10; ++k) {
      cdb.store_i64(ALICE, SCOPE, T1, PAYER, k, v_a);
   }
   cdb.commit_sub();
   cdb.commit_sub();

   cdb.begin_sub();
   cdb.begin_sub();
   for (uint64_t k = 1; k <= 10; ++k) {
      const int h = cdb.find_i64(ALICE, SCOPE, T1, k);
      REQUIRE(h >= 0);
      cdb.update_i64(h, 0xCCCC, v_b);
   }
   cdb.abort_sub();
   cdb.commit_sub();

   for (uint64_t k = 1; k <= 10; ++k) {
      const int h = cdb.find_i64(ALICE, SCOPE, T1, k);
      REQUIRE(h >= 0);
      char buf[64] = {};
      const int n = cdb.get_i64(h, buf, sizeof(buf));
      INFO("key=" << k << " bytes_read=" << n);
      REQUIRE(n == static_cast<int>(v_a.size()));
      REQUIRE(std::string_view(buf, n) == v_a);
      REQUIRE(cdb.peek_row(h).payer == PAYER);
   }

   cdb.commit();
}

TEST_CASE("contract_db: failed-trx pattern (commit, commit, fail, succeed)",
          "[chain_psitri][contract_db][sub]")
{
   // Mirrors the ram_tests pattern:
   //   block A: trx writes "v-small"
   //   block B: trx writes "v-bigger" -- ABORTED
   //   block C: trx writes "v-mid"
   // After block B's abort, block C must see "v-small", not "v-bigger".
   unique_dbdir dir{"failed_trx_pattern"};
   contract_db  cdb{dir.path};
   cdb.begin();

   // Block A
   cdb.begin_sub();  // block-level
   cdb.begin_sub();  // trx-level
   cdb.store_i64(ALICE, SCOPE, T1, PAYER, 1, "v-small");
   cdb.commit_sub();  // trx commits
   cdb.commit_sub();  // block commits

   // Block B: trx fails, block then commits empty
   cdb.begin_sub();  // block-level
   cdb.begin_sub();  // trx-level
   {
      const int h = cdb.find_i64(ALICE, SCOPE, T1, 1);
      REQUIRE(h >= 0);
      cdb.update_i64(h, 0xCCCC, "v-bigger-now-much-much-longer");
   }
   cdb.abort_sub();  // trx fails → abort
   cdb.commit_sub();  // block (now empty of changes) commits

   // Verify state is back to "v-small" before block C
   {
      const int h = cdb.find_i64(ALICE, SCOPE, T1, 1);
      REQUIRE(h >= 0);
      char buf[64] = {};
      const int n  = cdb.get_i64(h, buf, sizeof(buf));
      INFO("between blocks B and C, value bytes: " << n);
      REQUIRE(n == 7);
      REQUIRE(std::string_view(buf, n) == "v-small");
      REQUIRE(cdb.peek_row(h).payer == PAYER);
   }

   // Block C
   cdb.begin_sub();
   cdb.begin_sub();
   {
      const int h = cdb.find_i64(ALICE, SCOPE, T1, 1);
      REQUIRE(h >= 0);
      cdb.update_i64(h, 0xDDDD, "v-mid-sized");
   }
   cdb.commit_sub();
   cdb.commit_sub();

   // Final state: "v-mid-sized" with payer 0xDDDD
   {
      const int h = cdb.find_i64(ALICE, SCOPE, T1, 1);
      REQUIRE(h >= 0);
      char buf[64] = {};
      const int n  = cdb.get_i64(h, buf, sizeof(buf));
      REQUIRE(n == 11);
      REQUIRE(std::string_view(buf, n) == "v-mid-sized");
      REQUIRE(cdb.peek_row(h).payer == 0xDDDD);
   }

   cdb.commit();
}
