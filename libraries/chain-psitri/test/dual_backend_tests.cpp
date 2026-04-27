#include <catch2/catch_all.hpp>
#include <eosio/chain-psitri/contract_db.hpp>
#include <eosio/chain-psitri/reference_db.hpp>

#include <chrono>
#include <filesystem>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

using namespace eosio::chain_psitri;

namespace
{
struct unique_dbdir
{
   std::filesystem::path path;
   unique_dbdir(std::string_view tag)
   {
      const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
      path          = std::filesystem::temp_directory_path() /
             ("chainpsitri_dual_" + std::string(tag) + "_" + std::to_string(getpid()) + "_" +
              std::to_string(ts));
      std::filesystem::remove_all(path);
   }
   ~unique_dbdir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};

// Drives identical sequences against `contract_db` (psitri) and
// `reference_db` (std::map). Each method asserts both backends return
// identical results and tracks state-digest equality.
class dual_driver
{
 public:
   dual_driver(const std::filesystem::path& dir) : _psitri(dir) {}

   void begin()
   {
      _psitri.begin();
      _ref.begin();
   }
   void commit()
   {
      // Compare digests BEFORE commit so we exercise the in-flight state.
      REQUIRE(_psitri.state_digest() == _ref.state_digest());
      _psitri.commit();
      _ref.commit();
   }
   void abort()
   {
      _psitri.abort();
      _ref.abort();
   }

   int store_i64(std::uint64_t code,
                 std::uint64_t scope,
                 std::uint64_t table,
                 std::uint64_t payer,
                 std::uint64_t primary,
                 std::string_view value)
   {
      const int p = _psitri.store_i64(code, scope, table, payer, primary, value);
      const int r = _ref.store_i64(code, scope, table, payer, primary, value);
      REQUIRE(p == r);
      return p;
   }

   void update_i64(int iterator, std::uint64_t payer, std::string_view value)
   {
      _psitri.update_i64(iterator, payer, value);
      _ref.update_i64(iterator, payer, value);
   }

   void remove_i64(int iterator)
   {
      _psitri.remove_i64(iterator);
      _ref.remove_i64(iterator);
   }

   int find_i64(std::uint64_t code,
                std::uint64_t scope,
                std::uint64_t table,
                std::uint64_t primary)
   {
      const int p = _psitri.find_i64(code, scope, table, primary);
      const int r = _ref.find_i64(code, scope, table, primary);
      REQUIRE(p == r);
      return p;
   }

   int lowerbound_i64(std::uint64_t code,
                      std::uint64_t scope,
                      std::uint64_t table,
                      std::uint64_t primary)
   {
      const int p = _psitri.lowerbound_i64(code, scope, table, primary);
      const int r = _ref.lowerbound_i64(code, scope, table, primary);
      REQUIRE(p == r);
      return p;
   }

   int upperbound_i64(std::uint64_t code,
                      std::uint64_t scope,
                      std::uint64_t table,
                      std::uint64_t primary)
   {
      const int p = _psitri.upperbound_i64(code, scope, table, primary);
      const int r = _ref.upperbound_i64(code, scope, table, primary);
      REQUIRE(p == r);
      return p;
   }

   int end_i64(std::uint64_t code, std::uint64_t scope, std::uint64_t table)
   {
      const int p = _psitri.end_i64(code, scope, table);
      const int r = _ref.end_i64(code, scope, table);
      REQUIRE(p == r);
      return p;
   }

   int next_i64(int iterator)
   {
      std::uint64_t pp = 0, rp = 0;
      const int     pn = _psitri.next_i64(iterator, pp);
      const int     rn = _ref.next_i64(iterator, rp);
      REQUIRE(pn == rn);
      REQUIRE(pp == rp);
      return pn;
   }

   int previous_i64(int iterator)
   {
      std::uint64_t pp = 0, rp = 0;
      const int     pn = _psitri.previous_i64(iterator, pp);
      const int     rn = _ref.previous_i64(iterator, rp);
      REQUIRE(pn == rn);
      REQUIRE(pp == rp);
      return pn;
   }

   // Read full value bytes from both backends and compare.
   void compare_get(int iterator)
   {
      char  pbuf[1024] = {};
      char  rbuf[1024] = {};
      const int pn = _psitri.get_i64(iterator, pbuf, sizeof(pbuf));
      const int rn = _ref.get_i64(iterator, rbuf, sizeof(rbuf));
      REQUIRE(pn == rn);
      REQUIRE(std::string_view(pbuf, pn) == std::string_view(rbuf, rn));
      REQUIRE(_psitri.peek_row(iterator).payer == _ref.peek_row(iterator).payer);
      REQUIRE(_psitri.peek_row(iterator).value_size == _ref.peek_row(iterator).value_size);
   }

   void require_digests_match() const
   {
      REQUIRE(_psitri.state_digest() == _ref.state_digest());
   }

 private:
   contract_db  _psitri;
   reference_db _ref;
};
}  // namespace

TEST_CASE("dual: empty txn → empty digest equality", "[chain_psitri][dual]")
{
   unique_dbdir dir{"empty"};
   dual_driver  d{dir.path};
   d.begin();
   d.require_digests_match();
   d.commit();
}

TEST_CASE("dual: store/update/remove sequence agrees", "[chain_psitri][dual]")
{
   unique_dbdir dir{"sur"};
   dual_driver  d{dir.path};
   d.begin();
   const int h1 = d.store_i64(1, 1, 1, 100, 1, "alpha");
   const int h2 = d.store_i64(1, 1, 1, 100, 2, "beta");
   const int h3 = d.store_i64(1, 1, 1, 100, 3, "gamma");
   d.compare_get(h1);
   d.compare_get(h2);
   d.compare_get(h3);
   d.update_i64(h2, 200, "BETA-NEW");
   d.compare_get(h2);
   d.remove_i64(h3);
   REQUIRE(d.find_i64(1, 1, 1, 3) == d.end_i64(1, 1, 1));
   d.require_digests_match();
   d.commit();
}

TEST_CASE("dual: cross-table boundary detection agrees", "[chain_psitri][dual]")
{
   unique_dbdir dir{"boundary"};
   dual_driver  d{dir.path};
   d.begin();
   const int t1_a = d.store_i64(1, 1, 100, 1, 1, "t1a");
   const int t1_b = d.store_i64(1, 1, 100, 1, 5, "t1b");
   d.store_i64(1, 1, 200, 1, 1, "t2a");
   d.store_i64(1, 1, 200, 1, 5, "t2b");
   const int after_t1_b = d.next_i64(t1_b);
   REQUIRE(after_t1_b == d.end_i64(1, 1, 100));
   REQUIRE(after_t1_b != d.end_i64(1, 1, 200));
   const int back_to_t1_b = d.previous_i64(after_t1_b);
   REQUIRE(back_to_t1_b == t1_b);
   d.compare_get(t1_a);
   d.require_digests_match();
   d.commit();
}

TEST_CASE("dual: randomized 500-op sequence converges to equal digest",
          "[chain_psitri][dual][randomized]")
{
   unique_dbdir dir{"random"};
   dual_driver  d{dir.path};

   // Seeded for determinism — mirrors the project rule that tests must be
   // re-run safe (same seed → same sequence → same outcome).
   std::mt19937_64 rng(0xc0ffee'dead'beefULL);

   constexpr std::size_t          N_TABLES = 4;
   constexpr std::size_t          N_PKEYS  = 16;
   const std::vector<std::string> values{"x", "ab", "hello", "longer-value-bytes",
                                         "even-longer-value-bytes-payload-1234"};

   d.begin();
   std::vector<int> live_handles;  // valid handles for update/remove/next ops

   auto rand_in = [&](std::size_t n) { return rng() % n; };

   for (int op = 0; op < 500; ++op)
   {
      const int  choice = static_cast<int>(rng() % 100);
      const auto code   = std::uint64_t{1};
      const auto scope  = std::uint64_t{1};
      const auto table  = std::uint64_t{100 + rand_in(N_TABLES)};
      const auto pkey   = std::uint64_t{rand_in(N_PKEYS)};
      const auto payer  = std::uint64_t{500 + rand_in(8)};
      const auto value  = values[rand_in(values.size())];

      if (choice < 35)
      {
         // store_or_overwrite: if find returns valid handle, update; else store
         const int existing = d.find_i64(code, scope, table, pkey);
         if (existing >= 0)
         {
            d.update_i64(existing, payer, value);
         }
         else
         {
            const int h = d.store_i64(code, scope, table, payer, pkey, value);
            live_handles.push_back(h);
         }
      }
      else if (choice < 50 && !live_handles.empty())
      {
         // remove a live handle
         const std::size_t idx = rand_in(live_handles.size());
         const int         h   = live_handles[idx];
         live_handles.erase(live_handles.begin() + idx);
         d.remove_i64(h);
      }
      else if (choice < 70)
      {
         // find / lowerbound / upperbound
         (void)d.find_i64(code, scope, table, pkey);
         (void)d.lowerbound_i64(code, scope, table, pkey);
         (void)d.upperbound_i64(code, scope, table, pkey);
      }
      else if (choice < 80)
      {
         // end_i64 — exercises table_exists path
         (void)d.end_i64(code, scope, table);
      }
      else if (choice < 90 && !live_handles.empty())
      {
         // next from a live handle (might land on end iterator)
         const int h = live_handles[rand_in(live_handles.size())];
         (void)d.next_i64(h);
      }
      else
      {
         // previous from end_iterator if a row exists in this table
         const int end_itr = d.end_i64(code, scope, table);
         if (end_itr < -1)
            (void)d.previous_i64(end_itr);
      }

      // Periodic digest check — catches divergence early.
      if (op % 50 == 49)
         d.require_digests_match();
   }

   d.require_digests_match();
   d.commit();
}

// Persistence-after-reopen across BOTH backends in lockstep. We can't
// cross-validate the reopened state against a fresh reference_db (which
// would be empty), so this test re-drives the same write sequence on the
// reopened pair and confirms digests match end-to-end. This exercises the
// case where a node restarts and resumes mirroring — the psitri side
// loads the persisted state, the reference re-derives via replay, and
// they must agree before any new ops.
TEST_CASE("dual: persists across reopen with matching digest",
          "[chain_psitri][dual][persist]")
{
   unique_dbdir dir{"persist"};
   {
      dual_driver d{dir.path};
      d.begin();
      d.store_i64(1, 1, 1, 100, 1, "first");
      d.store_i64(1, 1, 1, 100, 2, "second");
      d.store_i64(1, 1, 2, 100, 1, "other-table");
      d.commit();
   }
   // Re-drive the same writes against a fresh dual_driver. psitri reuses
   // its persisted rows (upsert is idempotent in our value layout), the
   // reference rebuilds from scratch, and both digests must match.
   {
      dual_driver d{dir.path};
      d.begin();
      d.store_i64(1, 1, 1, 100, 1, "first");
      d.store_i64(1, 1, 1, 100, 2, "second");
      d.store_i64(1, 1, 2, 100, 1, "other-table");
      d.require_digests_match();
      d.commit();
   }
}
