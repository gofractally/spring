#include <catch2/catch_all.hpp>
#include <eosio/chain-psitri/iterator_cache.hpp>

using namespace eosio::chain_psitri;

namespace
{
constexpr std::uint64_t CODE_A = 0x1111111111111111ULL;
constexpr std::uint64_t CODE_B = 0x2222222222222222ULL;
constexpr std::uint64_t SCOPE  = 0x3333333333333333ULL;
constexpr std::uint64_t TABLE  = 0x4444444444444444ULL;

primary_row_ref make_row(std::uint64_t code,
                         std::uint64_t scope,
                         std::uint64_t table,
                         std::uint64_t primary,
                         std::uint64_t payer = 0,
                         std::size_t   vsize = 0)
{
   return primary_row_ref{table_key::encode(code, scope, table), primary, payer, vsize};
}
}  // namespace

TEST_CASE("iterator_cache: end iterator encoding round-trips", "[chain_psitri][itr_cache]")
{
   for (std::size_t i = 0; i < 32; ++i)
   {
      const int ei = index_to_end_iterator(i);
      REQUIRE(ei < -1);
      REQUIRE(end_iterator_to_index(ei) == i);
   }
}

TEST_CASE("iterator_cache: cache_table returns distinct end iterators",
          "[chain_psitri][itr_cache]")
{
   primary_iterator_cache ic;
   const auto             tk_a = table_key::encode(CODE_A, SCOPE, TABLE);
   const auto             tk_b = table_key::encode(CODE_B, SCOPE, TABLE);

   const int ei_a = ic.cache_table(tk_a);
   const int ei_b = ic.cache_table(tk_b);
   REQUIRE(ei_a < -1);
   REQUIRE(ei_b < -1);
   REQUIRE(ei_a != ei_b);

   // Idempotent — same table returns same end iterator
   REQUIRE(ic.cache_table(tk_a) == ei_a);
   REQUIRE(ic.cache_table(tk_b) == ei_b);

   // Lookup by table key
   REQUIRE(ic.get_end_iterator_by_table(tk_a) == ei_a);
   REQUIRE(ic.get_end_iterator_by_table(tk_b) == ei_b);

   // Decode end iterators back to table_key
   REQUIRE(ic.find_table_by_end_iterator(ei_a) != nullptr);
   REQUIRE(*ic.find_table_by_end_iterator(ei_a) == tk_a);
   REQUIRE(*ic.find_table_by_end_iterator(ei_b) == tk_b);
}

TEST_CASE("iterator_cache: invalid end-iterator decode returns nullptr",
          "[chain_psitri][itr_cache]")
{
   primary_iterator_cache ic;
   REQUIRE(ic.find_table_by_end_iterator(-1) == nullptr);   // -1 is "invalid", not end
   REQUIRE(ic.find_table_by_end_iterator(0) == nullptr);    // not negative
   REQUIRE(ic.find_table_by_end_iterator(-100) == nullptr); // out of range
}

TEST_CASE("iterator_cache: add returns ascending handles starting at 0",
          "[chain_psitri][itr_cache]")
{
   primary_iterator_cache ic;
   ic.cache_table(table_key::encode(CODE_A, SCOPE, TABLE));

   const auto r0 = make_row(CODE_A, SCOPE, TABLE, 1);
   const auto r1 = make_row(CODE_A, SCOPE, TABLE, 2);
   const auto r2 = make_row(CODE_A, SCOPE, TABLE, 3);

   REQUIRE(ic.add(r0) == 0);
   REQUIRE(ic.add(r1) == 1);
   REQUIRE(ic.add(r2) == 2);
   REQUIRE(ic.live_count() == 3);
}

TEST_CASE("iterator_cache: add is idempotent on identity, refreshes data",
          "[chain_psitri][itr_cache]")
{
   primary_iterator_cache ic;
   const int              h0 = ic.add(make_row(CODE_A, SCOPE, TABLE, 1, /*payer=*/100, /*size=*/10));
   const int h1 = ic.add(make_row(CODE_A, SCOPE, TABLE, 1, /*payer=*/200, /*size=*/20));
   REQUIRE(h0 == h1);
   REQUIRE(ic.live_count() == 1);
   const auto& got = ic.get(h0);
   REQUIRE(got.payer == 200);
   REQUIRE(got.value_size == 20);
}

TEST_CASE("iterator_cache: get returns the cached row data",
          "[chain_psitri][itr_cache]")
{
   primary_iterator_cache ic;
   const int              h = ic.add(make_row(CODE_A, SCOPE, TABLE, 42, /*payer=*/777, /*size=*/13));
   const auto&            r = ic.get(h);
   std::uint64_t          c, s, t;
   r.tab.decode(c, s, t);
   REQUIRE(c == CODE_A);
   REQUIRE(s == SCOPE);
   REQUIRE(t == TABLE);
   REQUIRE(r.primary == 42);
   REQUIRE(r.payer == 777);
   REQUIRE(r.value_size == 13);
}

TEST_CASE("iterator_cache: remove invalidates handle but doesn't shift others",
          "[chain_psitri][itr_cache]")
{
   primary_iterator_cache ic;
   const int              h0 = ic.add(make_row(CODE_A, SCOPE, TABLE, 1));
   const int              h1 = ic.add(make_row(CODE_A, SCOPE, TABLE, 2));
   const int              h2 = ic.add(make_row(CODE_A, SCOPE, TABLE, 3));

   ic.remove(h1);
   REQUIRE(ic.live_count() == 2);
   REQUIRE(ic.handle_capacity() == 3);  // slot kept

   // h0 and h2 still valid
   REQUIRE(ic.get(h0).primary == 1);
   REQUIRE(ic.get(h2).primary == 3);

   // After remove, the same row identity can be re-added — gets a new handle
   const int h_new = ic.add(make_row(CODE_A, SCOPE, TABLE, 2));
   REQUIRE(h_new != h1);
   REQUIRE(h_new == 3);  // next slot
   REQUIRE(ic.live_count() == 3);
}

TEST_CASE("iterator_cache: secondary cache is independent per type",
          "[chain_psitri][itr_cache][secondary]")
{
   secondary_iterator_cache<std::uint64_t> sc64;
   const auto                              tk = table_key::encode(CODE_A, SCOPE, TABLE);
   const int                               ei = sc64.cache_table(tk);
   REQUIRE(ei < -1);

   secondary_row_ref<std::uint64_t> r{tk, /*primary=*/5, /*payer=*/0, /*sec=*/0xdeadbeefULL};
   const int                        h = sc64.add(r);
   REQUIRE(h == 0);
   REQUIRE(sc64.get(h).secondary == 0xdeadbeefULL);
}
