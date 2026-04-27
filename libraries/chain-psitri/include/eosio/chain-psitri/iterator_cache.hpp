#pragma once

#include <eosio/chain-psitri/key_codec.hpp>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace eosio::chain_psitri {

// Iterator-handle ABI for WASM contracts (mirrors apply_context::iterator_cache):
//
//   -1                         — invalid (table not yet created)
//   -2, -3, -4, ...            — end iterator for table at index 0, 1, 2, ...
//   0, 1, 2, ...               — valid row references
//
// `index_to_end_iterator(i)` ↔ `-(i + 2)`; `end_iterator_to_index(ei)` ↔ `-ei - 2`.
// Identical encoding so WASM contract code that round-trips iterator values
// through host calls behaves the same on both backends.

inline constexpr std::size_t end_iterator_to_index(int ei) noexcept
{
   return static_cast<std::size_t>(-ei - 2);
}
inline constexpr int index_to_end_iterator(std::size_t i) noexcept
{
   return -(static_cast<int>(i) + 2);
}

// Identity of a primary-table row in psitri-land. The (table_key, primary)
// pair uniquely identifies the row and matches the lookup key in the
// primary-kv tree.
struct primary_row_ref
{
   table_key     tab;          // (code, scope, table) prefix
   std::uint64_t primary = 0;  // primary key
   std::uint64_t payer   = 0;  // RAM-billing payer
   std::size_t   value_size = 0;  // cached for db_get_i64(buf=null) size queries

   // Identity used for object-to-iterator deduplication. Two refs to the
   // same row return the same iterator handle on add().
   struct identity
   {
      table_key     tab;
      std::uint64_t primary;
      bool          operator==(const identity& o) const noexcept
      {
         return primary == o.primary && tab == o.tab;
      }
      bool operator<(const identity& o) const noexcept
      {
         if (tab < o.tab)
            return true;
         if (o.tab < tab)
            return false;
         return primary < o.primary;
      }
   };
   identity id() const noexcept { return {tab, primary}; }
};

// Identity of a secondary-index row. The (table, secondary, primary) triple
// is the lookup key in the per-type secondary-key tree; (table, primary)
// identifies the row across the by_secondary view (same primary may map to
// only one secondary value per index).
template <typename SecondaryT>
struct secondary_row_ref
{
   table_key     tab;
   std::uint64_t primary = 0;
   std::uint64_t payer   = 0;
   SecondaryT    secondary{};

   struct identity
   {
      table_key     tab;
      std::uint64_t primary;
      bool          operator==(const identity& o) const noexcept
      {
         return primary == o.primary && tab == o.tab;
      }
      bool operator<(const identity& o) const noexcept
      {
         if (tab < o.tab)
            return true;
         if (o.tab < tab)
            return false;
         return primary < o.primary;
      }
   };
   identity id() const noexcept { return {tab, primary}; }
};

// ---------------------------------------------------------------------
// Generic iterator_cache, parameterised on a row-reference type that
// must expose `tab`, `primary`, and an `id()` accessor returning a type
// usable as a std::map key.
//
// Mirrors apply_context::iterator_cache<T>:
//   - cache_table → returns end iterator (-2, -3, ...)
//   - add → returns >= 0; idempotent on row identity
//   - get(i) → reference to cached row ref
//   - remove(i) → invalidates the slot (but keeps the index alive so
//     other live handles are stable, matching chainbase semantics)
//   - find_table_by_end_iterator → decodes -ei back to a table_key
// ---------------------------------------------------------------------

template <typename Row>
class iterator_cache
{
 public:
   using identity = typename Row::identity;

   iterator_cache()
   {
      _end_iterator_to_table.reserve(8);
      _iterator_to_object.reserve(32);
   }

   // Returns an end iterator (negative, < -1) for the given table.
   int cache_table(const table_key& tk)
   {
      auto itr = _table_cache.find(tk);
      if (itr != _table_cache.end())
         return itr->second;

      const int ei = index_to_end_iterator(_end_iterator_to_table.size());
      _end_iterator_to_table.push_back(tk);
      _table_cache.emplace(tk, ei);
      return ei;
   }

   int get_end_iterator_by_table(const table_key& tk) const
   {
      auto itr = _table_cache.find(tk);
      assert(itr != _table_cache.end() && "table not in iterator_cache");
      return itr->second;
   }

   // Returns nullptr if not a valid end iterator for any cached table.
   const table_key* find_table_by_end_iterator(int ei) const
   {
      if (ei >= -1)
         return nullptr;
      const std::size_t idx = end_iterator_to_index(ei);
      if (idx >= _end_iterator_to_table.size())
         return nullptr;
      return &_end_iterator_to_table[idx];
   }

   // Add a row. Idempotent on row identity: subsequent adds of the same
   // (table, primary) return the existing iterator handle. Returns >= 0.
   int add(const Row& row)
   {
      auto itr = _object_to_iterator.find(row.id());
      if (itr != _object_to_iterator.end())
      {
         // Refresh the cached row data — payer / value_size may have
         // changed since the prior add (e.g. db_update_i64).
         _iterator_to_object[itr->second] = row;
         return itr->second;
      }
      const int handle = static_cast<int>(_iterator_to_object.size());
      _iterator_to_object.emplace_back(row);
      _object_to_iterator[row.id()] = handle;
      return handle;
   }

   const Row& get(int iterator) const
   {
      assert(iterator != -1 && "invalid iterator");
      assert(iterator >= 0 && "dereference of end iterator");
      assert(static_cast<std::size_t>(iterator) < _iterator_to_object.size() &&
             "iterator out of range");
      const auto& slot = _iterator_to_object[iterator];
      assert(slot.has_value() && "dereference of removed row");
      return *slot;
   }

   void remove(int iterator)
   {
      assert(iterator != -1 && "invalid iterator");
      assert(iterator >= 0 && "cannot remove end iterators");
      assert(static_cast<std::size_t>(iterator) < _iterator_to_object.size() &&
             "iterator out of range");
      auto& slot = _iterator_to_object[iterator];
      if (!slot.has_value())
         return;
      _object_to_iterator.erase(slot->id());
      slot.reset();
   }

   // Test helpers / introspection.
   std::size_t live_count() const noexcept
   {
      std::size_t n = 0;
      for (const auto& s : _iterator_to_object)
         if (s.has_value())
            ++n;
      return n;
   }
   std::size_t handle_capacity() const noexcept { return _iterator_to_object.size(); }
   std::size_t table_count() const noexcept { return _end_iterator_to_table.size(); }

 private:
   std::map<table_key, int>        _table_cache;
   std::vector<table_key>          _end_iterator_to_table;
   std::vector<std::optional<Row>> _iterator_to_object;
   std::map<identity, int>         _object_to_iterator;
};

using primary_iterator_cache = iterator_cache<primary_row_ref>;

template <typename SecondaryT>
using secondary_iterator_cache = iterator_cache<secondary_row_ref<SecondaryT>>;

}  // namespace eosio::chain_psitri
