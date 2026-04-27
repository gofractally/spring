#pragma once

#include <eosio/chain-psitri/iterator_cache.hpp>
#include <eosio/chain-psitri/key_codec.hpp>

#include <cassert>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eosio::chain_psitri {

// `reference_db` is an authoritative, semantically-correct-by-construction
// implementation of the same db_*_i64 surface that `contract_db` exposes.
// It is backed by `std::map<primary_key, (payer, value)>` + a `std::set` of
// live tables, with lifecycle rules taken directly from
// `apply_context::db_store_i64` / `db_remove_i64` (a table is created
// implicitly on the first store and destroyed when the last row is
// removed, matching chainbase's `find_or_create_table` /
// `remove_table(table_obj)` flow).
//
// Tests use `reference_db` as the side-by-side oracle for `contract_db`.
// Identical sequences of operations must produce identical iterator
// handles and identical return values; any divergence is a bug in
// `contract_db` (or, less likely, in this reference).
class reference_db
{
 public:
   // ── Lifecycle (matches contract_db API surface) ─────────────────
   //
   // The reference doesn't need MVCC — begin/commit/abort just snapshot
   // the in-memory map. abort() reverts to the snapshot.

   void begin()
   {
      assert(!_in_txn);
      _in_txn   = true;
      _snapshot = _rows;  // copy-on-write style; small for tests
      _snap_tables = _live_tables;
      _cache    = primary_iterator_cache{};
   }

   void commit()
   {
      assert(_in_txn);
      _in_txn = false;
      _snapshot.clear();
      _snap_tables.clear();
      _cache = primary_iterator_cache{};
   }

   void abort()
   {
      if (_in_txn)
      {
         _rows        = std::move(_snapshot);
         _live_tables = std::move(_snap_tables);
         _in_txn      = false;
         _snapshot.clear();
         _snap_tables.clear();
      }
      _cache = primary_iterator_cache{};
   }

   bool in_transaction() const noexcept { return _in_txn; }

   // ── Primary i64 ─────────────────────────────────────────────────

   int store_i64(std::uint64_t code,
                 std::uint64_t scope,
                 std::uint64_t table,
                 std::uint64_t payer,
                 std::uint64_t primary,
                 std::string_view value)
   {
      assert(_in_txn);
      const auto tk = table_key::encode(code, scope, table);
      const auto pk = primary_key::encode(code, scope, table, primary);
      _live_tables.insert(tk);
      _rows[pk] = stored_row{payer, std::string{value}};

      _cache.cache_table(tk);
      return _cache.add(primary_row_ref{tk, primary, payer, value.size()});
   }

   void update_i64(int iterator, std::uint64_t payer, std::string_view value)
   {
      assert(_in_txn);
      auto       row = _cache.get(iterator);
      if (payer == 0)
         payer = row.payer;
      const auto pk  = primary_key::encode_from(row.tab, row.primary);
      _rows[pk]      = stored_row{payer, std::string{value}};
      row.payer      = payer;
      row.value_size = value.size();
      _cache.add(row);
   }

   void remove_i64(int iterator)
   {
      assert(_in_txn);
      const auto& row = _cache.get(iterator);
      const auto  pk  = primary_key::encode_from(row.tab, row.primary);
      _rows.erase(pk);

      // Remove table entry if no rows remain in the table — matches
      // apply_context::db_remove_i64's `if (table_obj.count == 0)
      // remove_table(table_obj)` behavior.
      const table_key cached_tab = row.tab;
      _cache.remove(iterator);
      bool table_empty = true;
      auto it = _rows.lower_bound(primary_key::encode_from(cached_tab, 0));
      if (it != _rows.end())
      {
         table_key found_tab;
         std::memcpy(found_tab.bytes.data(), it->first.bytes.data(), TABLE_PREFIX_BYTES);
         if (found_tab == cached_tab)
            table_empty = false;
      }
      if (table_empty)
         _live_tables.erase(cached_tab);
   }

   int get_i64(int iterator, char* buffer, std::size_t buffer_size) const
   {
      assert(_in_txn);
      const auto& row = _cache.get(iterator);
      if (buffer_size == 0)
         return static_cast<int>(row.value_size);
      const auto  pk     = primary_key::encode_from(row.tab, row.primary);
      auto        it     = _rows.find(pk);
      assert(it != _rows.end());
      const auto& bytes  = it->second.value;
      const auto  copy_n = std::min(buffer_size, bytes.size());
      if (copy_n > 0)
         std::memcpy(buffer, bytes.data(), copy_n);
      return static_cast<int>(copy_n);
   }

   int next_i64(int iterator, std::uint64_t& primary_out)
   {
      assert(_in_txn);
      if (iterator < -1)
         return -1;
      const auto& row = _cache.get(iterator);
      const auto  pk  = primary_key::encode_from(row.tab, row.primary);
      auto        it  = _rows.upper_bound(pk);
      if (it == _rows.end() || !key_in_table(it->first, row.tab))
         return _cache.get_end_iterator_by_table(row.tab);

      primary_row_ref next_row;
      next_row.tab        = row.tab;
      next_row.primary    = decode_primary(it->first);
      next_row.payer      = it->second.payer;
      next_row.value_size = it->second.value.size();
      primary_out         = next_row.primary;
      return _cache.add(next_row);
   }

   int previous_i64(int iterator, std::uint64_t& primary_out)
   {
      assert(_in_txn);
      if (iterator < -1)
      {
         const table_key* tab = _cache.find_table_by_end_iterator(iterator);
         if (!tab)
            return -1;
         // walk the table's rows; std::map keeps them sorted, take the last.
         auto it = _rows.lower_bound(primary_key::encode_max_in(*tab));
         // it points at the first key >= max_in_table. Could be is_end or
         // first row of next table. We want the last row OF this table.
         if (it == _rows.begin())
         {
            // No rows at all <= max-of-table — table empty.
            return -1;
         }
         --it;
         if (!key_in_table(it->first, *tab))
            return -1;

         primary_row_ref prev_row;
         prev_row.tab        = *tab;
         prev_row.primary    = decode_primary(it->first);
         prev_row.payer      = it->second.payer;
         prev_row.value_size = it->second.value.size();
         primary_out         = prev_row.primary;
         return _cache.add(prev_row);
      }
      const auto& row = _cache.get(iterator);
      const auto  pk  = primary_key::encode_from(row.tab, row.primary);
      auto        it  = _rows.find(pk);
      assert(it != _rows.end());
      if (it == _rows.begin())
         return -1;
      --it;
      if (!key_in_table(it->first, row.tab))
         return -1;

      primary_row_ref prev_row;
      prev_row.tab        = row.tab;
      prev_row.primary    = decode_primary(it->first);
      prev_row.payer      = it->second.payer;
      prev_row.value_size = it->second.value.size();
      primary_out         = prev_row.primary;
      return _cache.add(prev_row);
   }

   int find_i64(std::uint64_t code,
                std::uint64_t scope,
                std::uint64_t table,
                std::uint64_t primary)
   {
      assert(_in_txn);
      const auto tk = table_key::encode(code, scope, table);
      if (!_live_tables.count(tk))
         return -1;
      const int  end_itr = _cache.cache_table(tk);
      const auto pk      = primary_key::encode(code, scope, table, primary);
      auto       it      = _rows.find(pk);
      if (it == _rows.end())
         return end_itr;
      return _cache.add(primary_row_ref{
          tk, primary, it->second.payer, it->second.value.size()});
   }

   int lowerbound_i64(std::uint64_t code,
                      std::uint64_t scope,
                      std::uint64_t table,
                      std::uint64_t primary)
   {
      assert(_in_txn);
      const auto tk = table_key::encode(code, scope, table);
      if (!_live_tables.count(tk))
         return -1;
      const int  end_itr = _cache.cache_table(tk);
      const auto pk      = primary_key::encode(code, scope, table, primary);
      auto       it      = _rows.lower_bound(pk);
      if (it == _rows.end() || !key_in_table(it->first, tk))
         return end_itr;
      return _cache.add(primary_row_ref{
          tk, decode_primary(it->first), it->second.payer, it->second.value.size()});
   }

   int upperbound_i64(std::uint64_t code,
                      std::uint64_t scope,
                      std::uint64_t table,
                      std::uint64_t primary)
   {
      assert(_in_txn);
      const auto tk = table_key::encode(code, scope, table);
      if (!_live_tables.count(tk))
         return -1;
      const int  end_itr = _cache.cache_table(tk);
      const auto pk      = primary_key::encode(code, scope, table, primary);
      auto       it      = _rows.upper_bound(pk);
      if (it == _rows.end() || !key_in_table(it->first, tk))
         return end_itr;
      return _cache.add(primary_row_ref{
          tk, decode_primary(it->first), it->second.payer, it->second.value.size()});
   }

   int end_i64(std::uint64_t code, std::uint64_t scope, std::uint64_t table)
   {
      assert(_in_txn);
      const auto tk = table_key::encode(code, scope, table);
      if (!_live_tables.count(tk))
         return -1;
      return _cache.cache_table(tk);
   }

   const primary_row_ref& peek_row(int iterator) const { return _cache.get(iterator); }

   // Canonical state digest for divergence detection. Iterates rows in
   // sorted order and accumulates a 64-bit FNV-1a hash over
   // (key | payer | value). Two reference_dbs (or a reference_db and a
   // matching contract_db) must produce equal digests to be in sync.
   std::uint64_t state_digest() const noexcept
   {
      constexpr std::uint64_t fnv_offset = 0xcbf29ce484222325ULL;
      constexpr std::uint64_t fnv_prime  = 0x100000001b3ULL;
      std::uint64_t           h          = fnv_offset;
      auto                    mix        = [&](const std::uint8_t* p, std::size_t n)
      {
         for (std::size_t i = 0; i < n; ++i)
         {
            h ^= p[i];
            h *= fnv_prime;
         }
      };
      for (const auto& [pk, row] : _rows)
      {
         mix(pk.bytes.data(), PRIMARY_KEY_BYTES);
         std::uint8_t pb[8];
         store_be64(pb, row.payer);
         mix(pb, 8);
         std::uint8_t vsize_be[4] = {static_cast<std::uint8_t>(row.value.size() >> 24),
                                     static_cast<std::uint8_t>(row.value.size() >> 16),
                                     static_cast<std::uint8_t>(row.value.size() >> 8),
                                     static_cast<std::uint8_t>(row.value.size())};
         mix(vsize_be, 4);
         mix(reinterpret_cast<const std::uint8_t*>(row.value.data()), row.value.size());
      }
      return h;
   }

 private:
   struct stored_row
   {
      std::uint64_t payer;
      std::string   value;
   };

   static bool key_in_table(const primary_key& pk, const table_key& tk) noexcept
   {
      return std::memcmp(pk.bytes.data(), tk.bytes.data(), TABLE_PREFIX_BYTES) == 0;
   }

   static std::uint64_t decode_primary(const primary_key& pk) noexcept
   {
      return load_be64(pk.bytes.data() + TABLE_PREFIX_BYTES);
   }

   bool                                  _in_txn = false;
   std::map<primary_key, stored_row>     _rows;
   std::map<primary_key, stored_row>     _snapshot;
   std::set<table_key>                   _live_tables;
   std::set<table_key>                   _snap_tables;
   primary_iterator_cache                _cache;
};

}  // namespace eosio::chain_psitri
