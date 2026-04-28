#pragma once

#include <eosio/chain-psitri/iterator_cache.hpp>
#include <eosio/chain-psitri/key_codec.hpp>
#include <eosio/chain-psitri/secondary_index.hpp>

#include <psitri/cursor.hpp>
#include <psitri/database.hpp>
#include <psitri/database_impl.hpp>
#include <psitri/read_session_impl.hpp>
#include <psitri/transaction.hpp>
#include <psitri/value_type.hpp>
#include <psitri/write_session.hpp>
#include <psitri/write_session_impl.hpp>

#include <cassert>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eosio::chain_psitri {

// Root-index assignment in the underlying psitri database.
//
// Phase 1.3 only uses PRIMARY_KV. Secondary indexes land in 1.3b.
inline constexpr std::uint32_t ROOT_PRIMARY_KV         = 0;
inline constexpr std::uint32_t ROOT_SECONDARY_I64      = 1;
inline constexpr std::uint32_t ROOT_SECONDARY_I128     = 2;
inline constexpr std::uint32_t ROOT_SECONDARY_I256     = 3;
inline constexpr std::uint32_t ROOT_SECONDARY_DOUBLE   = 4;
inline constexpr std::uint32_t ROOT_SECONDARY_LDOUBLE  = 5;
inline constexpr std::uint32_t ROOT_REVERSE_I64        = 6;
inline constexpr std::uint32_t ROOT_REVERSE_I128       = 7;
inline constexpr std::uint32_t ROOT_REVERSE_I256       = 8;
inline constexpr std::uint32_t ROOT_REVERSE_DOUBLE     = 9;
inline constexpr std::uint32_t ROOT_REVERSE_LDOUBLE    = 10;

// Stored-value layout in the primary KV tree:
//   bytes [0..8)  — big-endian payer (uint64)
//   bytes [8..N)  — raw row value bytes as written by db_store_i64
inline constexpr std::size_t PRIMARY_PAYER_BYTES = 8;

inline std::string pack_primary_value(std::uint64_t payer, std::string_view value)
{
   std::string out;
   out.resize(PRIMARY_PAYER_BYTES + value.size());
   store_be64(reinterpret_cast<std::uint8_t*>(out.data()), payer);
   if (!value.empty())
      std::memcpy(out.data() + PRIMARY_PAYER_BYTES, value.data(), value.size());
   return out;
}

inline std::uint64_t unpack_primary_payer(std::string_view stored) noexcept
{
   assert(stored.size() >= PRIMARY_PAYER_BYTES);
   return load_be64(reinterpret_cast<const std::uint8_t*>(stored.data()));
}

inline std::string_view unpack_primary_value_bytes(std::string_view stored) noexcept
{
   assert(stored.size() >= PRIMARY_PAYER_BYTES);
   return stored.substr(PRIMARY_PAYER_BYTES);
}

// `contract_db` mirrors the surface of `apply_context`'s db_* host functions.
//
// Phase 1.3 covers the 8 primary i64 operations; secondary types arrive in
// 1.3b. Methods follow chainbase semantics exactly so the dual-backend
// dispatcher in Phase 1.4 can call both side-by-side and assert the int
// handles + side effects agree.
//
// Lifecycle: create with a database path, then `begin()` before each
// undo-scope, do db_* ops, then `commit()` or `abort()`. Tests treat one
// begin/commit cycle as a single block / action; Phase 1.4 will map this
// onto chainbase's `start_undo_session(true)` semantics.
class contract_db
{
 public:
   using database_t       = psitri::basic_database<>;
   using write_session_t  = psitri::basic_write_session<>;
   using transaction_t    = psitri::transaction;

   explicit contract_db(std::filesystem::path dir,
                        psitri::open_mode     mode = psitri::open_mode::create_or_open)
       : _db(database_t::open(std::move(dir), mode)),
         _ws(_db->start_write_session())
   {
   }

   explicit contract_db(std::shared_ptr<database_t> db)
       : _db(std::move(db)),
         _ws(_db->start_write_session())
   {
   }

   ~contract_db() {
      // psitri's basic_database destructor runs BEFORE its `_allocator`
      // member is destroyed. Other members (notably `_dead_versions`)
      // are destroyed first; background threads owned by the allocator
      // can still be running and may invoke a callback that touches
      // `_dead_versions` mid-destruction → mutex EINVAL on a half-
      // destroyed object. We work around the order-of-destruction bug
      // here by closing the active transaction (drains pending
      // releases through the session) and explicitly stopping the
      // allocator's background threads before letting the database
      // shared_ptr go.
      try {
         if (_tx.has_value())
            _tx->abort();
         _idx64.clear();
#if defined(__SIZEOF_INT128__)
         _idx128.clear();
         _idx256.clear();
#endif
         _idx_double.clear();
         _idx_long_double.clear();
         _ws.reset();
         if (_db && _db.use_count() == 1) {
            _db->underlying_allocator().stop_background_threads();
         }
      } catch (...) {
         // Destructor must not throw.
      }
   }

   contract_db(const contract_db&)            = delete;
   contract_db& operator=(const contract_db&) = delete;
   contract_db(contract_db&&)                 = delete;
   contract_db& operator=(contract_db&&)      = delete;

   // ── Lifecycle ───────────────────────────────────────────────────

   void begin()
   {
      assert(!_tx.has_value() && "begin() called with active transaction");
      _tx.emplace(_ws->start_transaction(ROOT_PRIMARY_KV, psitri::tx_mode::expect_success));
      // psitri requires roots opened in ascending index order; do them
      // all up front so subsequent operations can hit any secondary tree.
      _idx64.reset(_tx->open_root(ROOT_SECONDARY_I64),
                   _tx->open_root(ROOT_SECONDARY_I128));
#if defined(__SIZEOF_INT128__)
      _idx128.reset(_tx->open_root(ROOT_SECONDARY_I256),
                    _tx->open_root(ROOT_SECONDARY_DOUBLE));
      _idx256.reset(_tx->open_root(ROOT_SECONDARY_LDOUBLE),
                    _tx->open_root(ROOT_REVERSE_I64));
#endif
      _idx_double.reset(_tx->open_root(ROOT_REVERSE_I128),
                        _tx->open_root(ROOT_REVERSE_I256));
      _idx_long_double.reset(_tx->open_root(ROOT_REVERSE_DOUBLE),
                             _tx->open_root(ROOT_REVERSE_LDOUBLE));
      _primary_cache = primary_iterator_cache{};
   }

   void commit()
   {
      assert(_tx.has_value() && "commit() with no active transaction");
      _idx64.clear();
#if defined(__SIZEOF_INT128__)
      _idx128.clear();
      _idx256.clear();
#endif
      _idx_double.clear();
      _idx_long_double.clear();
      _tx->commit();
      _tx.reset();
      _primary_cache = primary_iterator_cache{};
   }

   void abort()
   {
      if (_tx.has_value())
      {
         _idx64.clear();
#if defined(__SIZEOF_INT128__)
         _idx128.clear();
         _idx256.clear();
#endif
         _idx_double.clear();
         _idx_long_double.clear();
         _tx->abort();
         _tx.reset();
      }
      _primary_cache = primary_iterator_cache{};
   }

   bool in_transaction() const noexcept { return _tx.has_value(); }

   // ── Nested sub-transactions (LIFO) ─────────────────────────────
   //
   // Mirrors chainbase's undo-session nesting. Each `begin_sub` pushes a
   // psitri sub_transaction onto a stack; `commit_sub` / `abort_sub`
   // pop the top. Order matters: undo sessions are LIFO in chainbase
   // (block wraps trx wraps action), and sub_transactions are LIFO in
   // psitri.
   //
   // Sub-transactions inherit the outer transaction's `expect_success`
   // mode, so abort relies on dead-version GC rather than buffered
   // rollback. That's still correct — aborted writes become dead and the
   // compactor reclaims them — just not as cheap as buffered abort. If
   // a future workload makes abort cost dominate, refactor to single-
   // root + subtree layout so the outer transaction can run in
   // `expect_failure`.

   void begin_sub()
   {
      assert(_tx.has_value() && "begin_sub() with no outer transaction");
      _sub_stack.emplace_back(_tx->sub_transaction());
   }

   void commit_sub()
   {
      assert(!_sub_stack.empty() && "commit_sub() with empty sub-transaction stack");
      _sub_stack.back().commit();
      _sub_stack.pop_back();
   }

   void abort_sub()
   {
      assert(!_sub_stack.empty() && "abort_sub() with empty sub-transaction stack");
      _sub_stack.back().abort();
      _sub_stack.pop_back();
   }

   std::size_t sub_depth() const noexcept { return _sub_stack.size(); }

   database_t&      database() noexcept { return *_db; }
   write_session_t& write_session() noexcept { return *_ws; }

   // ── Primary i64 (db_*_i64) ──────────────────────────────────────
   //
   // Semantics mirror apply_context::db_*_i64. Iterator handles are
   // - `-1` (table doesn't exist) for find/lowerbound/upperbound/end
   //   when no row matches the requested table
   // - `< -1` end iterator for the table (per-table)
   // - `>= 0` valid row handle

   int store_i64(std::uint64_t code,
                 std::uint64_t scope,
                 std::uint64_t table,
                 std::uint64_t payer,
                 std::uint64_t primary,
                 std::string_view value)
   {
      assert(_tx.has_value());
      const auto         tk = table_key::encode(code, scope, table);
      const auto         pk = primary_key::encode(code, scope, table, primary);
      const std::string  packed = pack_primary_value(payer, value);
      _tx->upsert(psitri::key_view{pk.as_view()}, psitri::value_view{packed});

      _primary_cache.cache_table(tk);
      return _primary_cache.add(primary_row_ref{tk, primary, payer, value.size()});
   }

   void update_i64(int iterator, std::uint64_t payer, std::string_view value)
   {
      assert(_tx.has_value());
      auto       row = _primary_cache.get(iterator);  // copy
      if (payer == 0)
         payer = row.payer;
      const auto pk     = primary_key::encode_from(row.tab, row.primary);
      const auto packed = pack_primary_value(payer, value);
      _tx->upsert(psitri::key_view{pk.as_view()}, psitri::value_view{packed});

      row.payer      = payer;
      row.value_size = value.size();
      _primary_cache.add(row);  // refreshes cached payer / size
   }

   void remove_i64(int iterator)
   {
      assert(_tx.has_value());
      const auto& row = _primary_cache.get(iterator);
      const auto  pk  = primary_key::encode_from(row.tab, row.primary);
      _tx->remove(psitri::key_view{pk.as_view()});
      _primary_cache.remove(iterator);
   }

   // Returns the value size if buffer_size==0; otherwise copies up to
   // buffer_size bytes and returns the number of bytes copied. Matches
   // apply_context::db_get_i64 semantics.
   int get_i64(int iterator, char* buffer, std::size_t buffer_size) const
   {
      assert(_tx.has_value());
      const auto& row = _primary_cache.get(iterator);
      // `value_size` was cached at insert/update; for db_get_i64(buf=null)
      // chainbase returns this size. For an actual data copy we fetch the
      // canonical bytes from the tree to make sure we observe any
      // intra-action mutations.
      if (buffer_size == 0)
         return static_cast<int>(row.value_size);

      const auto pk = primary_key::encode_from(row.tab, row.primary);
      auto       opt = _tx->get<std::string>(psitri::key_view{pk.as_view()});
      assert(opt.has_value() && "row missing during db_get_i64");
      const auto stored = std::string_view{*opt};
      const auto bytes  = unpack_primary_value_bytes(stored);
      const auto copy   = std::min<std::size_t>(buffer_size, bytes.size());
      if (copy > 0)
         std::memcpy(buffer, bytes.data(), copy);
      return static_cast<int>(copy);
   }

   int next_i64(int iterator, std::uint64_t& primary_out)
   {
      assert(_tx.has_value());
      if (iterator < -1)
         return -1;  // already past end
      const auto& row = _primary_cache.get(iterator);
      const auto  pk  = primary_key::encode_from(row.tab, row.primary);
      auto        cur = _tx->upper_bound(psitri::key_view{pk.as_view()});
      if (cur.is_end())
         return _primary_cache.get_end_iterator_by_table(row.tab);
      const auto  next_view = cur.key();
      if (!key_starts_with_table(next_view, row.tab))
         return _primary_cache.get_end_iterator_by_table(row.tab);

      primary_row_ref next_row;
      next_row.tab        = row.tab;
      next_row.primary    = decode_primary_from_key(next_view);
      const auto stored   = read_value_at_cursor(cur);
      next_row.payer      = unpack_primary_payer(stored);
      next_row.value_size = unpack_primary_value_bytes(stored).size();
      primary_out         = next_row.primary;
      return _primary_cache.add(next_row);
   }

   int previous_i64(int iterator, std::uint64_t& primary_out)
   {
      assert(_tx.has_value());
      // End-iterator → walk forward through the table from its first row,
      // tracking the last seen row. Linear in table size; acceptable for
      // Phase 1, can be optimized once we have a benchmarked workload.
      //
      // We iterate forward instead of seek_last+prev because psitri's
      // cursor reverse-iteration via `prev()` from a cursor that's at the
      // is_end state set by `upper_bound` doesn't reliably land on the
      // tree's last key (it goes to rend). Forward iteration is correct
      // and simpler.
      if (iterator < -1)
      {
         const table_key* tab = _primary_cache.find_table_by_end_iterator(iterator);
         if (!tab)
            return -1;
         auto cur = _tx->lower_bound(psitri::key_view{tab->as_view()});
         if (cur.is_end() || !key_starts_with_table(cur.key(), *tab))
            return -1;  // empty table

         primary_row_ref last;
         last.tab           = *tab;
         {
            const auto k       = cur.key();
            last.primary       = decode_primary_from_key(k);
            const auto stored  = read_value_at_cursor(cur);
            last.payer         = unpack_primary_payer(stored);
            last.value_size    = unpack_primary_value_bytes(stored).size();
         }
         while (true)
         {
            // psitri's cursor::next() returns true on successful move,
            // false on hit-end (despite the doc comment saying is_end()).
            if (!cur.next())
               break;
            if (!key_starts_with_table(cur.key(), *tab))
               break;
            const auto k       = cur.key();
            last.primary       = decode_primary_from_key(k);
            const auto stored  = read_value_at_cursor(cur);
            last.payer         = unpack_primary_payer(stored);
            last.value_size    = unpack_primary_value_bytes(stored).size();
         }
         primary_out = last.primary;
         return _primary_cache.add(last);
      }

      const auto& row = _primary_cache.get(iterator);
      const auto  pk  = primary_key::encode_from(row.tab, row.primary);
      auto        cur = _tx->lower_bound(psitri::key_view{pk.as_view()});
      // psitri's cursor::prev() returns true when it lands on a previous
      // key (despite the doc comment saying "is_rend()"). False means we
      // walked off the start.
      if (!cur.prev())
         return -1;  // before-begin
      const auto prev_view = cur.key();
      if (!key_starts_with_table(prev_view, row.tab))
         return -1;

      primary_row_ref prev_row;
      prev_row.tab        = row.tab;
      prev_row.primary    = decode_primary_from_key(prev_view);
      const auto stored   = read_value_at_cursor(cur);
      prev_row.payer      = unpack_primary_payer(stored);
      prev_row.value_size = unpack_primary_value_bytes(stored).size();
      primary_out         = prev_row.primary;
      return _primary_cache.add(prev_row);
   }

   int find_i64(std::uint64_t code,
                std::uint64_t scope,
                std::uint64_t table,
                std::uint64_t primary)
   {
      assert(_tx.has_value());
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      const int  end_itr = _primary_cache.cache_table(tk);
      const auto pk      = primary_key::encode(code, scope, table, primary);
      auto       opt     = _tx->get<std::string>(psitri::key_view{pk.as_view()});
      if (!opt)
         return end_itr;
      const auto stored = std::string_view{*opt};
      return _primary_cache.add(primary_row_ref{
          tk, primary, unpack_primary_payer(stored),
          unpack_primary_value_bytes(stored).size()});
   }

   int lowerbound_i64(std::uint64_t code,
                      std::uint64_t scope,
                      std::uint64_t table,
                      std::uint64_t primary)
   {
      assert(_tx.has_value());
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      const int  end_itr = _primary_cache.cache_table(tk);
      const auto pk      = primary_key::encode(code, scope, table, primary);
      auto       cur     = _tx->lower_bound(psitri::key_view{pk.as_view()});
      if (cur.is_end())
         return end_itr;
      const auto found = cur.key();
      if (!key_starts_with_table(found, tk))
         return end_itr;
      const auto stored = read_value_at_cursor(cur);
      return _primary_cache.add(primary_row_ref{
          tk, decode_primary_from_key(found),
          unpack_primary_payer(stored),
          unpack_primary_value_bytes(stored).size()});
   }

   int upperbound_i64(std::uint64_t code,
                      std::uint64_t scope,
                      std::uint64_t table,
                      std::uint64_t primary)
   {
      assert(_tx.has_value());
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      const int  end_itr = _primary_cache.cache_table(tk);
      const auto pk      = primary_key::encode(code, scope, table, primary);
      auto       cur     = _tx->upper_bound(psitri::key_view{pk.as_view()});
      if (cur.is_end())
         return end_itr;
      const auto found = cur.key();
      if (!key_starts_with_table(found, tk))
         return end_itr;
      const auto stored = read_value_at_cursor(cur);
      return _primary_cache.add(primary_row_ref{
          tk, decode_primary_from_key(found),
          unpack_primary_payer(stored),
          unpack_primary_value_bytes(stored).size()});
   }

   int end_i64(std::uint64_t code, std::uint64_t scope, std::uint64_t table)
   {
      assert(_tx.has_value());
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      return _primary_cache.cache_table(tk);
   }

   // Test introspection: returns the cached row (or asserts).
   const primary_row_ref& peek_row(int iterator) const { return _primary_cache.get(iterator); }

   // Canonical state digest over all primary rows, iterated in
   // big-endian-key sort order. Mixes (key | payer | value_size | value)
   // through an FNV-1a accumulator. Same algorithm as `reference_db`'s
   // digest — two backends in sync produce equal digests.
   std::uint64_t state_digest() const
   {
      assert(_tx.has_value());
      constexpr std::uint64_t fnv_offset = 0xcbf29ce484222325ULL;
      constexpr std::uint64_t fnv_prime  = 0x100000001b3ULL;
      std::uint64_t           h          = fnv_offset;
      auto                    mix        = [&](const std::uint8_t* p, std::size_t n) {
         for (std::size_t i = 0; i < n; ++i)
         {
            h ^= p[i];
            h *= fnv_prime;
         }
      };

      auto cur = _tx->lower_bound(psitri::key_view{});
      while (!cur.is_end())
      {
         const auto k = cur.key();
         mix(reinterpret_cast<const std::uint8_t*>(k.data()), k.size());

         const auto stored = read_value_at_cursor(cur);
         const auto payer  = unpack_primary_payer(stored);
         std::uint8_t pb[8];
         store_be64(pb, payer);
         mix(pb, 8);

         const auto   val   = unpack_primary_value_bytes(stored);
         std::uint8_t vs[4] = {static_cast<std::uint8_t>(val.size() >> 24),
                               static_cast<std::uint8_t>(val.size() >> 16),
                               static_cast<std::uint8_t>(val.size() >> 8),
                               static_cast<std::uint8_t>(val.size())};
         mix(vs, 4);
         mix(reinterpret_cast<const std::uint8_t*>(val.data()), val.size());

         if (!cur.next())
            break;
      }
      return h;
   }

 private:
   // Read the raw stored value bytes at the cursor's current position.
   static std::string read_value_at_cursor(const psitri::cursor& cur)
   {
      auto opt = cur.value<std::string>();
      assert(opt.has_value());
      return *opt;
   }

   static bool key_starts_with_table(std::string_view key, const table_key& tk) noexcept
   {
      if (key.size() < TABLE_PREFIX_BYTES)
         return false;
      return std::memcmp(key.data(), tk.bytes.data(), TABLE_PREFIX_BYTES) == 0;
   }

   static std::uint64_t decode_primary_from_key(std::string_view key) noexcept
   {
      assert(key.size() >= PRIMARY_KEY_BYTES);
      return load_be64(reinterpret_cast<const std::uint8_t*>(key.data()) + TABLE_PREFIX_BYTES);
   }

   bool table_exists(const table_key& tk) const
   {
      auto cur = _tx->lower_bound(psitri::key_view{tk.as_view()});
      if (cur.is_end())
         return false;
      return key_starts_with_table(cur.key(), tk);
   }

   std::shared_ptr<database_t>             _db;
   std::shared_ptr<write_session_t>        _ws;
   std::optional<transaction_t>            _tx;
   std::vector<psitri::transaction_frame_ref> _sub_stack;
   primary_iterator_cache                  _primary_cache;

 public:
   // 16-byte POD mirroring softfloat's `float128_t { uint64_t v[2]; }`
   // memory layout. We avoid pulling softfloat into chain_psitri by
   // operating on the raw bits and using `float128_secondary_traits<T>`
   // for the lex-sortable encoding.
   struct softfloat_f128
   {
      std::uint64_t v[2];
   };

   // Secondary indexes — public for parity with `apply_context`'s
   // `idx64`, `idx128`, `idx256`, `idx_double`, `idx_long_double`. Each
   // is a `secondary_index<T>` instantiation; identical 15-method
   // surface, type-specific key encoding via `secondary_traits<T>`.
   secondary_index<std::uint64_t>                                _idx64;
#if defined(__SIZEOF_INT128__)
   secondary_index<__uint128_t>                                  _idx128;
   secondary_index<std::array<__uint128_t, 2>>                   _idx256;
#endif
   secondary_index<double>                                       _idx_double;
   secondary_index<softfloat_f128, float128_secondary_traits<softfloat_f128>>
                                                                 _idx_long_double;

   secondary_index<std::uint64_t>&             idx64() { return _idx64; }
#if defined(__SIZEOF_INT128__)
   secondary_index<__uint128_t>&               idx128() { return _idx128; }
   secondary_index<std::array<__uint128_t, 2>>& idx256() { return _idx256; }
#endif
   secondary_index<double>&                    idx_double() { return _idx_double; }
   auto&                                       idx_long_double() { return _idx_long_double; }
};

}  // namespace eosio::chain_psitri
