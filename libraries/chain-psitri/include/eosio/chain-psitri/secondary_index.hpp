#pragma once

#include <eosio/chain-psitri/iterator_cache.hpp>
#include <eosio/chain-psitri/key_codec.hpp>

#include <psitri/cursor.hpp>
#include <psitri/transaction.hpp>
#include <psitri/value_type.hpp>
#include <psitri/write_session.hpp>

#include <cassert>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace eosio::chain_psitri {

// `secondary_index<T>` mirrors `apply_context::generic_index<ObjectType>`
// for one secondary-key type. Each instance manages two psitri trees:
//
//   by_secondary:  key = (code|scope|table|sec|primary)  value = payer(8)
//   by_primary:    key = (code|scope|table|primary)      value = sec(K) | payer(8)
//
// The two trees are kept consistent on every store/update/remove. They
// give us:
//
//   * `by_secondary`-ordered iteration for `find/lower/upper/next/prev_secondary`
//   * primary-ordered iteration for `find/lower/upper/next/prev_primary`
//   * `find_primary` returns the secondary value out-parameter via the
//     by_primary tree's value bytes (no scan of the by_secondary tree).
//
// Each instance holds its own iterator_cache, matching chainbase's
// per-generic_index handle space.
template <typename T, typename Traits = secondary_traits<T>>
class secondary_index
{
 public:
   using value_type = T;
   static constexpr std::size_t SEC_BYTES = Traits::bytes;
   static constexpr std::size_t REVERSE_VAL_BYTES = SEC_BYTES + 8;  // sec | payer

   // Wires an instance to two tree_handles owned by the parent transaction.
   // Pass-by-value of optional<tree_handle> works because tree_handle is
   // movable. Caller is responsible for opening the trees in ascending
   // root-index order during begin().
   secondary_index() = default;

   void reset(psitri::tree_handle by_sec, psitri::tree_handle by_pri)
   {
      _by_sec.emplace(std::move(by_sec));
      _by_pri.emplace(std::move(by_pri));
      _cache = secondary_iterator_cache<T>{};
   }

   void clear()
   {
      _by_sec.reset();
      _by_pri.reset();
      _cache = secondary_iterator_cache<T>{};
   }

   // ── Mutations ──────────────────────────────────────────────────

   int store(std::uint64_t code,
             std::uint64_t scope,
             std::uint64_t table,
             std::uint64_t payer,
             std::uint64_t primary,
             const T&      sec)
   {
      assert(_by_sec && _by_pri);
      const auto tk = table_key::encode(code, scope, table);
      // by_secondary key
      const auto sec_key = secondary_key<T, Traits>::encode(code, scope, table, sec, primary);
      // by_primary key
      const auto pri_key = primary_key::encode(code, scope, table, primary);

      _by_sec->upsert(psitri::key_view{sec_key.as_view()},
                      psitri::value_view{pack_payer(payer)});
      _by_pri->upsert(psitri::key_view{pri_key.as_view()},
                      psitri::value_view{pack_reverse_value(sec, payer)});

      _cache.cache_table(tk);
      return _cache.add(secondary_row_ref<T>{tk, primary, payer, sec});
   }

   void remove(int iterator)
   {
      assert(_by_sec && _by_pri);
      const auto& row = _cache.get(iterator);
      const auto  sec_key = secondary_key<T, Traits>::encode(
          load_be64(row.tab.bytes.data()),
          load_be64(row.tab.bytes.data() + 8),
          load_be64(row.tab.bytes.data() + 16),
          row.secondary,
          row.primary);
      const auto pri_key = primary_key::encode_from(row.tab, row.primary);

      _by_sec->remove(psitri::key_view{sec_key.as_view()});
      _by_pri->remove(psitri::key_view{pri_key.as_view()});
      _cache.remove(iterator);
   }

   void update(int iterator, std::uint64_t payer, const T& sec)
   {
      assert(_by_sec && _by_pri);
      auto       row = _cache.get(iterator);  // copy
      if (payer == 0)
         payer = row.payer;

      // If secondary value is unchanged, only the by_primary value needs
      // a payer rewrite — the by_secondary key still uses the same sec.
      const bool sec_changed = !sec_equal(row.secondary, sec);

      const std::uint64_t code  = load_be64(row.tab.bytes.data());
      const std::uint64_t scope = load_be64(row.tab.bytes.data() + 8);
      const std::uint64_t table = load_be64(row.tab.bytes.data() + 16);

      if (sec_changed)
      {
         // Remove the old by_secondary entry, insert the new one.
         const auto old_sec_key =
             secondary_key<T, Traits>::encode(code, scope, table, row.secondary, row.primary);
         _by_sec->remove(psitri::key_view{old_sec_key.as_view()});
      }
      const auto new_sec_key =
          secondary_key<T, Traits>::encode(code, scope, table, sec, row.primary);
      _by_sec->upsert(psitri::key_view{new_sec_key.as_view()},
                      psitri::value_view{pack_payer(payer)});

      const auto pri_key = primary_key::encode_from(row.tab, row.primary);
      _by_pri->upsert(psitri::key_view{pri_key.as_view()},
                      psitri::value_view{pack_reverse_value(sec, payer)});

      row.payer     = payer;
      row.secondary = sec;
      _cache.add(row);
   }

   // ── by_secondary view ──────────────────────────────────────────

   int find_secondary(std::uint64_t code,
                      std::uint64_t scope,
                      std::uint64_t table,
                      const T&      sec,
                      std::uint64_t& primary_out)
   {
      assert(_by_sec);
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      const int  end_itr = _cache.cache_table(tk);
      // Probe by lower_bound on (code, scope, table, sec, 0). The first
      // matching key has primary >= 0; verify the (sec) prefix matches.
      const auto probe_key =
          secondary_key<T, Traits>::encode(code, scope, table, sec, 0);
      auto cur = _by_sec->lower_bound(psitri::key_view{probe_key.as_view()});
      if (cur.is_end())
         return end_itr;
      const auto k = cur.key();
      if (!key_starts_with_table(k, tk))
         return end_itr;
      // Verify the sec-value portion of the key matches our query (so we
      // actually landed on a row with this secondary, not the next one).
      if (std::memcmp(k.data() + TABLE_PREFIX_BYTES, probe_key.bytes.data() + TABLE_PREFIX_BYTES,
                      SEC_BYTES) != 0)
         return end_itr;

      const auto found_pri = decode_primary_from_sec_key(k);
      const auto payer     = unpack_payer(read_value(cur));
      primary_out          = found_pri;
      return _cache.add(secondary_row_ref<T>{tk, found_pri, payer, sec});
   }

   int lowerbound_secondary(std::uint64_t code,
                            std::uint64_t scope,
                            std::uint64_t table,
                            T&            sec /* in/out */,
                            std::uint64_t& primary_out)
   {
      assert(_by_sec);
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      const int  end_itr = _cache.cache_table(tk);
      const auto probe_key =
          secondary_key<T, Traits>::encode(code, scope, table, sec, 0);
      auto cur = _by_sec->lower_bound(psitri::key_view{probe_key.as_view()});
      if (cur.is_end())
         return end_itr;
      const auto k = cur.key();
      if (!key_starts_with_table(k, tk))
         return end_itr;
      const auto found_sec = decode_sec_from_sec_key(k);
      const auto found_pri = decode_primary_from_sec_key(k);
      const auto payer     = unpack_payer(read_value(cur));
      sec                  = found_sec;
      primary_out          = found_pri;
      return _cache.add(secondary_row_ref<T>{tk, found_pri, payer, found_sec});
   }

   int upperbound_secondary(std::uint64_t code,
                            std::uint64_t scope,
                            std::uint64_t table,
                            T&            sec /* in/out */,
                            std::uint64_t& primary_out)
   {
      assert(_by_sec);
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      const int  end_itr = _cache.cache_table(tk);
      // upper_bound on (sec, MAX_PRIMARY) returns first key > all (sec, *).
      const auto probe_key = secondary_key<T, Traits>::encode(
          code, scope, table, sec, std::uint64_t(0xFFFFFFFFFFFFFFFFULL));
      auto cur = _by_sec->upper_bound(psitri::key_view{probe_key.as_view()});
      if (cur.is_end())
         return end_itr;
      const auto k = cur.key();
      if (!key_starts_with_table(k, tk))
         return end_itr;
      const auto found_sec = decode_sec_from_sec_key(k);
      const auto found_pri = decode_primary_from_sec_key(k);
      const auto payer     = unpack_payer(read_value(cur));
      sec                  = found_sec;
      primary_out          = found_pri;
      return _cache.add(secondary_row_ref<T>{tk, found_pri, payer, found_sec});
   }

   int end_secondary(std::uint64_t code, std::uint64_t scope, std::uint64_t table)
   {
      assert(_by_sec);
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      return _cache.cache_table(tk);
   }

   int next_secondary(int iterator, std::uint64_t& primary_out)
   {
      assert(_by_sec);
      if (iterator < -1)
         return -1;
      const auto& row = _cache.get(iterator);
      const std::uint64_t code  = load_be64(row.tab.bytes.data());
      const std::uint64_t scope = load_be64(row.tab.bytes.data() + 8);
      const std::uint64_t table = load_be64(row.tab.bytes.data() + 16);
      const auto cur_key =
          secondary_key<T, Traits>::encode(code, scope, table, row.secondary, row.primary);
      auto cur = _by_sec->upper_bound(psitri::key_view{cur_key.as_view()});
      if (cur.is_end())
         return _cache.get_end_iterator_by_table(row.tab);
      const auto k = cur.key();
      if (!key_starts_with_table(k, row.tab))
         return _cache.get_end_iterator_by_table(row.tab);

      const auto found_sec = decode_sec_from_sec_key(k);
      const auto found_pri = decode_primary_from_sec_key(k);
      const auto payer     = unpack_payer(read_value(cur));
      primary_out          = found_pri;
      return _cache.add(secondary_row_ref<T>{row.tab, found_pri, payer, found_sec});
   }

   int previous_secondary(int iterator, std::uint64_t& primary_out)
   {
      assert(_by_sec);
      if (iterator < -1)
      {
         // End-iterator → walk forward to find the last row in this table.
         // Same forward-iteration strategy as primary previous_i64-from-end,
         // since psitri's reverse-iteration from the upper_bound is_end
         // state doesn't reliably land on the last key.
         const table_key* tab = _cache.find_table_by_end_iterator(iterator);
         if (!tab)
            return -1;
         auto cur = _by_sec->lower_bound(psitri::key_view{tab->as_view()});
         if (cur.is_end() || !key_starts_with_table(cur.key(), *tab))
            return -1;
         secondary_row_ref<T> last;
         last.tab = *tab;
         capture_row(cur, last);
         while (true)
         {
            if (!cur.next())
               break;
            if (!key_starts_with_table(cur.key(), *tab))
               break;
            capture_row(cur, last);
         }
         primary_out = last.primary;
         return _cache.add(last);
      }
      const auto& row = _cache.get(iterator);
      const std::uint64_t code  = load_be64(row.tab.bytes.data());
      const std::uint64_t scope = load_be64(row.tab.bytes.data() + 8);
      const std::uint64_t table = load_be64(row.tab.bytes.data() + 16);
      const auto cur_key =
          secondary_key<T, Traits>::encode(code, scope, table, row.secondary, row.primary);
      auto cur = _by_sec->lower_bound(psitri::key_view{cur_key.as_view()});
      if (!cur.prev())
         return -1;
      if (!key_starts_with_table(cur.key(), row.tab))
         return -1;
      const auto k = cur.key();
      const auto found_sec = decode_sec_from_sec_key(k);
      const auto found_pri = decode_primary_from_sec_key(k);
      const auto payer     = unpack_payer(read_value(cur));
      primary_out          = found_pri;
      return _cache.add(secondary_row_ref<T>{row.tab, found_pri, payer, found_sec});
   }

   // ── by_primary view ────────────────────────────────────────────

   int find_primary(std::uint64_t code,
                    std::uint64_t scope,
                    std::uint64_t table,
                    T&            sec_out,
                    std::uint64_t primary)
   {
      assert(_by_pri);
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      const int  end_itr = _cache.cache_table(tk);
      const auto pk      = primary_key::encode(code, scope, table, primary);
      auto       opt     = _by_pri->template get<std::string>(psitri::key_view{pk.as_view()});
      if (!opt)
         return end_itr;
      const auto stored = std::string_view{*opt};
      const T    sec    = unpack_reverse_sec(stored);
      const auto payer  = unpack_reverse_payer(stored);
      sec_out           = sec;
      return _cache.add(secondary_row_ref<T>{tk, primary, payer, sec});
   }

   int lowerbound_primary(std::uint64_t code,
                          std::uint64_t scope,
                          std::uint64_t table,
                          std::uint64_t primary)
   {
      assert(_by_pri);
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      const int  end_itr = _cache.cache_table(tk);
      const auto pk      = primary_key::encode(code, scope, table, primary);
      auto       cur     = _by_pri->lower_bound(psitri::key_view{pk.as_view()});
      if (cur.is_end() || !key_starts_with_table(cur.key(), tk))
         return end_itr;
      secondary_row_ref<T> row;
      row.tab = tk;
      capture_pri_row(cur, row);
      return _cache.add(row);
   }

   int upperbound_primary(std::uint64_t code,
                          std::uint64_t scope,
                          std::uint64_t table,
                          std::uint64_t primary)
   {
      assert(_by_pri);
      const auto tk = table_key::encode(code, scope, table);
      if (!table_exists(tk))
         return -1;
      const int  end_itr = _cache.cache_table(tk);
      const auto pk      = primary_key::encode(code, scope, table, primary);
      auto       cur     = _by_pri->upper_bound(psitri::key_view{pk.as_view()});
      if (cur.is_end() || !key_starts_with_table(cur.key(), tk))
         return end_itr;
      secondary_row_ref<T> row;
      row.tab = tk;
      capture_pri_row(cur, row);
      return _cache.add(row);
   }

   int next_primary(int iterator, std::uint64_t& primary_out)
   {
      assert(_by_pri);
      if (iterator < -1)
         return -1;
      const auto& cur_row = _cache.get(iterator);
      const auto  pk      = primary_key::encode_from(cur_row.tab, cur_row.primary);
      auto        cur     = _by_pri->upper_bound(psitri::key_view{pk.as_view()});
      if (cur.is_end() || !key_starts_with_table(cur.key(), cur_row.tab))
         return _cache.get_end_iterator_by_table(cur_row.tab);
      secondary_row_ref<T> row;
      row.tab = cur_row.tab;
      capture_pri_row(cur, row);
      primary_out = row.primary;
      return _cache.add(row);
   }

   int previous_primary(int iterator, std::uint64_t& primary_out)
   {
      assert(_by_pri);
      if (iterator < -1)
      {
         const table_key* tab = _cache.find_table_by_end_iterator(iterator);
         if (!tab)
            return -1;
         auto cur = _by_pri->lower_bound(psitri::key_view{tab->as_view()});
         if (cur.is_end() || !key_starts_with_table(cur.key(), *tab))
            return -1;
         secondary_row_ref<T> last;
         last.tab = *tab;
         capture_pri_row(cur, last);
         while (true)
         {
            if (!cur.next())
               break;
            if (!key_starts_with_table(cur.key(), *tab))
               break;
            capture_pri_row(cur, last);
         }
         primary_out = last.primary;
         return _cache.add(last);
      }
      const auto& cur_row = _cache.get(iterator);
      const auto  pk      = primary_key::encode_from(cur_row.tab, cur_row.primary);
      auto        cur     = _by_pri->lower_bound(psitri::key_view{pk.as_view()});
      if (!cur.prev())
         return -1;
      if (!key_starts_with_table(cur.key(), cur_row.tab))
         return -1;
      secondary_row_ref<T> row;
      row.tab = cur_row.tab;
      capture_pri_row(cur, row);
      primary_out = row.primary;
      return _cache.add(row);
   }

   // ── Inspection ─────────────────────────────────────────────────

   void get(int iterator, std::uint64_t& primary_out, T& sec_out) const
   {
      const auto& row = _cache.get(iterator);
      primary_out     = row.primary;
      sec_out         = row.secondary;
   }

   const secondary_row_ref<T>& peek_row(int iterator) const { return _cache.get(iterator); }

   // Canonical state digest over (key | payer) of the by_secondary tree.
   // Mirroring this algorithm in `reference_db` lets us assert digest
   // equality. The by_primary tree is implied by the by_secondary one
   // (same data, different ordering) so we hash only one view.
   std::uint64_t state_digest() const
   {
      assert(_by_sec);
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

      auto cur = _by_sec->lower_bound(psitri::key_view{});
      while (!cur.is_end())
      {
         const auto k = cur.key();
         mix(reinterpret_cast<const std::uint8_t*>(k.data()), k.size());
         const auto v = read_value(cur);
         mix(reinterpret_cast<const std::uint8_t*>(v.data()), v.size());
         if (!cur.next())
            break;
      }
      return h;
   }

 private:
   static std::string pack_payer(std::uint64_t payer)
   {
      std::string s(8, '\0');
      store_be64(reinterpret_cast<std::uint8_t*>(s.data()), payer);
      return s;
   }

   static std::uint64_t unpack_payer(std::string_view stored)
   {
      assert(stored.size() >= 8);
      return load_be64(reinterpret_cast<const std::uint8_t*>(stored.data()));
   }

   static std::string pack_reverse_value(const T& sec, std::uint64_t payer)
   {
      std::string s(REVERSE_VAL_BYTES, '\0');
      Traits::encode(reinterpret_cast<std::uint8_t*>(s.data()), sec);
      store_be64(reinterpret_cast<std::uint8_t*>(s.data()) + SEC_BYTES, payer);
      return s;
   }

   static T unpack_reverse_sec(std::string_view stored)
   {
      assert(stored.size() >= REVERSE_VAL_BYTES);
      return Traits::decode(reinterpret_cast<const std::uint8_t*>(stored.data()));
   }

   static std::uint64_t unpack_reverse_payer(std::string_view stored)
   {
      assert(stored.size() >= REVERSE_VAL_BYTES);
      return load_be64(reinterpret_cast<const std::uint8_t*>(stored.data()) + SEC_BYTES);
   }

   static bool key_starts_with_table(std::string_view key, const table_key& tk) noexcept
   {
      if (key.size() < TABLE_PREFIX_BYTES)
         return false;
      return std::memcmp(key.data(), tk.bytes.data(), TABLE_PREFIX_BYTES) == 0;
   }

   static T decode_sec_from_sec_key(std::string_view key)
   {
      assert(key.size() >= TABLE_PREFIX_BYTES + SEC_BYTES);
      return Traits::decode(reinterpret_cast<const std::uint8_t*>(key.data()) + TABLE_PREFIX_BYTES);
   }

   static std::uint64_t decode_primary_from_sec_key(std::string_view key)
   {
      assert(key.size() >= TABLE_PREFIX_BYTES + SEC_BYTES + 8);
      return load_be64(reinterpret_cast<const std::uint8_t*>(key.data()) +
                       TABLE_PREFIX_BYTES + SEC_BYTES);
   }

   void capture_row(const psitri::cursor& cur, secondary_row_ref<T>& out) const
   {
      const auto k = cur.key();
      out.primary  = decode_primary_from_sec_key(k);
      out.secondary = decode_sec_from_sec_key(k);
      const auto v  = read_value(cur);
      out.payer     = unpack_payer(v);
   }

   void capture_pri_row(const psitri::cursor& cur, secondary_row_ref<T>& out) const
   {
      const auto k = cur.key();
      // primary_key: 24-byte prefix + 8-byte primary
      assert(k.size() >= PRIMARY_KEY_BYTES);
      out.primary = load_be64(reinterpret_cast<const std::uint8_t*>(k.data()) +
                              TABLE_PREFIX_BYTES);
      const auto v   = read_value(cur);
      out.secondary  = unpack_reverse_sec(v);
      out.payer      = unpack_reverse_payer(v);
   }

   static std::string read_value(const psitri::cursor& cur)
   {
      auto opt = cur.template value<std::string>();
      assert(opt.has_value());
      return *opt;
   }

   bool table_exists(const table_key& tk) const
   {
      assert(_by_sec);
      auto cur = _by_sec->lower_bound(psitri::key_view{tk.as_view()});
      if (cur.is_end())
         return false;
      return key_starts_with_table(cur.key(), tk);
   }

   static bool sec_equal(const T& a, const T& b)
   {
      if constexpr (std::is_arithmetic_v<T>)
      {
         return a == b;
      }
      else if constexpr (std::is_same_v<T, std::array<__uint128_t, 2>>)
      {
         return a[0] == b[0] && a[1] == b[1];
      }
      else
      {
         return std::memcmp(&a, &b, sizeof(T)) == 0;
      }
   }

   std::optional<psitri::tree_handle> _by_sec;
   std::optional<psitri::tree_handle> _by_pri;
   secondary_iterator_cache<T>        _cache;
};

}  // namespace eosio::chain_psitri
