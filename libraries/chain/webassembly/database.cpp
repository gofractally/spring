#include <eosio/chain/webassembly/interface.hpp>
#include <eosio/chain/apply_context.hpp>

namespace eosio { namespace chain { namespace webassembly {
   /**
    * interface for primary index
    *
    * When EOSIO_USE_PSITRI is defined, each WASM intrinsic mirrors writes
    * to chain_psitri after the chainbase op completes, and asserts read
    * results agree. chainbase remains canonical — its return value is what
    * we hand back to the contract.
    */
   int32_t interface::db_store_i64( uint64_t scope, uint64_t table, uint64_t payer, uint64_t id, legacy_span<const char> buffer ) {
      const int32_t r = context.db_store_i64( name(scope), name(table), account_name(payer), id, buffer.data(), buffer.size() );
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_db_store_i64(context.get_receiver(), name(scope), name(table),
                                               account_name(payer), id, buffer.data(), buffer.size());
#endif
      return r;
   }
   void interface::db_update_i64( int32_t itr, uint64_t payer, legacy_span<const char> buffer ) {
#if defined(EOSIO_USE_PSITRI)
      // Shadow update reads the row's current identity before chainbase
      // applies the change — itr is still valid.
      context.psitri_shadow_after_db_update_i64( itr, account_name(payer), buffer.data(), buffer.size() );
#endif
      context.db_update_i64( itr, account_name(payer), buffer.data(), buffer.size() );
   }
   void interface::db_remove_i64( int32_t itr ) {
#if defined(EOSIO_USE_PSITRI)
      // Must shadow BEFORE chainbase removes — otherwise we lose the
      // row's identity (keyval_cache.get(itr) becomes invalid).
      context.psitri_shadow_before_db_remove_i64(itr);
#endif
      context.db_remove_i64( itr );
   }
   int32_t interface::db_get_i64( int32_t itr, legacy_span<char> buffer ) {
      const int32_t n = context.db_get_i64( itr, buffer.data(), buffer.size() );
#if defined(EOSIO_USE_PSITRI)
      // Only validate the buffer contents when chainbase actually wrote
      // them. db_get_i64 with buffer_size=0 is a size-only query — it
      // returns the row's value size without touching the buffer, so
      // reading the buffer here would be reading WASM-side garbage.
      if (buffer.size() > 0) {
         context.psitri_shadow_validate_db_get_i64(itr, buffer.data(), n);
      }
#endif
      return n;
   }
   int32_t interface::db_next_i64( int32_t itr, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.db_next_i64(itr, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_kv_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_previous_i64( int32_t itr, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.db_previous_i64(itr, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_kv_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_find_i64( uint64_t code, uint64_t scope, uint64_t table, uint64_t id ) {
      const int32_t r = context.db_find_i64( name(code), name(scope), name(table), id );
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_db_find_i64(name(code), name(scope), name(table), id, r);
#endif
      return r;
   }
   int32_t interface::db_lowerbound_i64( uint64_t code, uint64_t scope, uint64_t table, uint64_t id ) {
      const int32_t r = context.db_lowerbound_i64( name(code), name(scope), name(table), id );
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_table_exists(name(code), name(scope), name(table), r);
#endif
      return r;
   }
   int32_t interface::db_upperbound_i64( uint64_t code, uint64_t scope, uint64_t table, uint64_t id ) {
      const int32_t r = context.db_upperbound_i64( name(code), name(scope), name(table), id );
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_table_exists(name(code), name(scope), name(table), r);
#endif
      return r;
   }
   int32_t interface::db_end_i64( uint64_t code, uint64_t scope, uint64_t table ) {
      const int32_t r = context.db_end_i64( name(code), name(scope), name(table) );
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_table_exists(name(code), name(scope), name(table), r);
#endif
      return r;
   }

   /**
    * interface for uint64_t secondary
    */
   int32_t interface::db_idx64_store( uint64_t scope, uint64_t table, uint64_t payer, uint64_t id, legacy_ptr<const uint64_t> secondary ) {
      const int32_t r = context.idx64.store( scope, table, account_name(payer), id, *secondary );
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_idx64_store(r);
#endif
      return r;
   }
   void interface::db_idx64_update( int32_t iterator, uint64_t payer, legacy_ptr<const uint64_t> secondary ) {
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_idx64_update(iterator, account_name(payer), *secondary);
#endif
      context.idx64.update( iterator, account_name(payer), *secondary );
   }
   void interface::db_idx64_remove( int32_t iterator ) {
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_before_idx64_remove(iterator);
#endif
      context.idx64.remove( iterator );
   }
   int32_t interface::db_idx64_find_secondary( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<const uint64_t> secondary, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx64.find_secondary(code, scope, table, *secondary, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx64_find_secondary(name(code), name(scope), name(table), *secondary, r, *primary);
#endif
      return r;
   }
   int32_t interface::db_idx64_find_primary( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<uint64_t> secondary, uint64_t primary ) {
      const int32_t r = context.idx64.find_primary(code, scope, table, *secondary, primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx64_find_primary(name(code), name(scope), name(table), primary, r, *secondary);
#endif
      return r;
   }
   int32_t interface::db_idx64_lowerbound( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<uint64_t> secondary, legacy_ptr<uint64_t> primary ) {
      const int32_t ret = context.idx64.lowerbound_secondary(code, scope, table, *secondary, *primary);
      (void)legacy_ptr<uint64_t>(std::move(secondary));
      (void)legacy_ptr<uint64_t>(std::move(primary));
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx64_at_iterator(ret);
#endif
      return ret;
   }
   int32_t interface::db_idx64_upperbound( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<uint64_t> secondary, legacy_ptr<uint64_t> primary ) {
      const int32_t ret = context.idx64.upperbound_secondary(code, scope, table, *secondary, *primary);
      (void)legacy_ptr<uint64_t>(std::move(secondary));
      (void)legacy_ptr<uint64_t>(std::move(primary));
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx64_at_iterator(ret);
#endif
      return ret;
   }
   int32_t interface::db_idx64_end( uint64_t code, uint64_t scope, uint64_t table ) {
      return context.idx64.end_secondary(code, scope, table);
   }
   int32_t interface::db_idx64_next( int32_t iterator, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx64.next_secondary(iterator, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx64_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx64_previous( int32_t iterator, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx64.previous_secondary(iterator, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx64_at_iterator(r);
#endif
      return r;
   }


   /**
    * interface for uint128_t secondary
    */
   int32_t interface::db_idx128_store( uint64_t scope, uint64_t table, uint64_t payer, uint64_t id, legacy_ptr<const uint128_t> secondary ) {
      const int32_t r = context.idx128.store( scope, table, account_name(payer), id, *secondary );
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_idx128_store(r);
#endif
      return r;
   }
   void interface::db_idx128_update( int32_t iterator, uint64_t payer, legacy_ptr<const uint128_t> secondary ) {
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_idx128_update(iterator, account_name(payer), &(*secondary));
#endif
      return context.idx128.update( iterator, account_name(payer), *secondary );
   }
   void interface::db_idx128_remove( int32_t iterator ) {
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_before_idx128_remove(iterator);
#endif
      return context.idx128.remove( iterator );
   }
   int32_t interface::db_idx128_find_secondary( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<const uint128_t> secondary, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx128.find_secondary(code, scope, table, *secondary, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx128_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx128_find_primary( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<uint128_t> secondary, uint64_t primary ) {
      const int32_t r = context.idx128.find_primary(code, scope, table, *secondary, primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx128_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx128_lowerbound( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<uint128_t> secondary, legacy_ptr<uint64_t> primary ) {
      int32_t result = context.idx128.lowerbound_secondary(code, scope, table, *secondary, *primary);
      (void)legacy_ptr<uint128_t>(std::move(secondary));
      (void)legacy_ptr<uint64_t>(std::move(primary));
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx128_at_iterator(result);
#endif
      return result;
   }
   int32_t interface::db_idx128_upperbound( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<uint128_t> secondary, legacy_ptr<uint64_t> primary ) {
      int32_t result = context.idx128.upperbound_secondary(code, scope, table, *secondary, *primary);
      (void)legacy_ptr<uint128_t>(std::move(secondary));
      (void)legacy_ptr<uint64_t>(std::move(primary));
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx128_at_iterator(result);
#endif
      return result;
   }
   int32_t interface::db_idx128_end( uint64_t code, uint64_t scope, uint64_t table ) {
      return context.idx128.end_secondary(code, scope, table);
   }
   int32_t interface::db_idx128_next( int32_t iterator, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx128.next_secondary(iterator, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx128_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx128_previous( int32_t iterator, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx128.previous_secondary(iterator, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx128_at_iterator(r);
#endif
      return r;
   }

   /**
    * interface for 256-bit interger secondary
    */
   inline static constexpr uint32_t idx256_array_size = 2;
   int32_t interface::db_idx256_store( uint64_t scope, uint64_t table, uint64_t payer, uint64_t id, legacy_span<const uint128_t> data ) {
      EOS_ASSERT( data.size() == idx256_array_size,
                    db_api_exception,
                    "invalid size of secondary key array for idx256: given ${given} bytes but expected ${expected} bytes",
                    ("given",data.size())("expected", idx256_array_size) );
      const int32_t r = context.idx256.store(scope, table, account_name(payer), id, data.data());
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_idx256_store(r);
#endif
      return r;
   }
   void interface::db_idx256_update( int32_t iterator, uint64_t payer, legacy_span<const uint128_t> data ) {
      EOS_ASSERT( data.size() == idx256_array_size,
                    db_api_exception,
                    "invalid size of secondary key array for idx256: given ${given} bytes but expected ${expected} bytes",
                    ("given",data.size())("expected", idx256_array_size) );
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_idx256_update(iterator, account_name(payer), data.data());
#endif
      return context.idx256.update(iterator, account_name(payer), data.data());
   }
   void interface::db_idx256_remove( int32_t iterator ) {
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_before_idx256_remove(iterator);
#endif
      return context.idx256.remove(iterator);
   }
   int32_t interface::db_idx256_find_secondary( uint64_t code, uint64_t scope, uint64_t table, legacy_span<const uint128_t> data, legacy_ptr<uint64_t> primary ) {
      EOS_ASSERT( data.size() == idx256_array_size,
                    db_api_exception,
                    "invalid size of secondary key array for idx256: given ${given} bytes but expected ${expected} bytes",
                    ("given",data.size())("expected", idx256_array_size) );
      const int32_t r = context.idx256.find_secondary(code, scope, table, data.data(), *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx256_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx256_find_primary( uint64_t code, uint64_t scope, uint64_t table, legacy_span<uint128_t> data, uint64_t primary ) {
      EOS_ASSERT( data.size() == idx256_array_size,
                    db_api_exception,
                    "invalid size of secondary key array for idx256: given ${given} bytes but expected ${expected} bytes",
                    ("given",data.size())("expected", idx256_array_size) );
      const int32_t r = context.idx256.find_primary(code, scope, table, data.data(), primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx256_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx256_lowerbound( uint64_t code, uint64_t scope, uint64_t table, legacy_span<uint128_t> data, legacy_ptr<uint64_t> primary ) {
      EOS_ASSERT( data.size() == idx256_array_size,
                    db_api_exception,
                    "invalid size of secondary key array for idx256: given ${given} bytes but expected ${expected} bytes",
                    ("given",data.size())("expected", idx256_array_size) );
      int32_t result = context.idx256.lowerbound_secondary(code, scope, table, data.data(), *primary);
      (void)legacy_span<uint128_t>(std::move(data));
      (void)legacy_ptr<uint64_t>(std::move(primary));
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx256_at_iterator(result);
#endif
      return result;
   }
   int32_t interface::db_idx256_upperbound( uint64_t code, uint64_t scope, uint64_t table, legacy_span<uint128_t> data, legacy_ptr<uint64_t> primary ) {
      EOS_ASSERT( data.size() == idx256_array_size,
                    db_api_exception,
                    "invalid size of secondary key array for idx256: given ${given} bytes but expected ${expected} bytes",
                    ("given",data.size())("expected", idx256_array_size) );
      int32_t result = context.idx256.upperbound_secondary(code, scope, table, data.data(), *primary);
      (void)legacy_span<uint128_t>(std::move(data));
      (void)legacy_ptr<uint64_t>(std::move(primary));
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx256_at_iterator(result);
#endif
      return result;
   }
   int32_t interface::db_idx256_end( uint64_t code, uint64_t scope, uint64_t table ) {
      return context.idx256.end_secondary(code, scope, table);
   }
   int32_t interface::db_idx256_next( int32_t iterator, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx256.next_secondary(iterator, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx256_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx256_previous( int32_t iterator, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx256.previous_secondary(iterator, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx256_at_iterator(r);
#endif
      return r;
   }

   /**
    * interface for double secondary
    */
   int32_t interface::db_idx_double_store( uint64_t scope, uint64_t table, uint64_t payer, uint64_t id, legacy_ptr<const float64_t> secondary ) {
      const int32_t r = context.idx_double.store( scope, table, account_name(payer), id, *secondary );
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_idx_double_store(r);
#endif
      return r;
   }
   void interface::db_idx_double_update( int32_t iterator, uint64_t payer, legacy_ptr<const float64_t> secondary ) {
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_idx_double_update(iterator, account_name(payer), &(*secondary));
#endif
      return context.idx_double.update( iterator, account_name(payer), *secondary );
   }
   void interface::db_idx_double_remove( int32_t iterator ) {
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_before_idx_double_remove(iterator);
#endif
      return context.idx_double.remove( iterator );
   }
   int32_t interface::db_idx_double_find_secondary( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<const float64_t> secondary, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx_double.find_secondary(code, scope, table, *secondary, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_double_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx_double_find_primary( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<float64_t> secondary, uint64_t primary ) {
      const int32_t r = context.idx_double.find_primary(code, scope, table, *secondary, primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_double_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx_double_lowerbound( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<float64_t> secondary, legacy_ptr<uint64_t> primary ) {
      int32_t result = context.idx_double.lowerbound_secondary(code, scope, table, *secondary, *primary);
      (void)legacy_ptr<float64_t>(std::move(secondary));
      (void)legacy_ptr<uint64_t>(std::move(primary));
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_double_at_iterator(result);
#endif
      return result;
   }
   int32_t interface::db_idx_double_upperbound( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<float64_t> secondary, legacy_ptr<uint64_t> primary ) {
      int32_t result = context.idx_double.upperbound_secondary(code, scope, table, *secondary, *primary);
      (void)legacy_ptr<float64_t>(std::move(secondary));
      (void)legacy_ptr<uint64_t>(std::move(primary));
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_double_at_iterator(result);
#endif
      return result;
   }
   int32_t interface::db_idx_double_end( uint64_t code, uint64_t scope, uint64_t table ) {
      return context.idx_double.end_secondary(code, scope, table);
   }
   int32_t interface::db_idx_double_next( int32_t iterator, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx_double.next_secondary(iterator, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_double_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx_double_previous( int32_t iterator, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx_double.previous_secondary(iterator, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_double_at_iterator(r);
#endif
      return r;
   }

   /**
    * interface for long double secondary
    */
   int32_t interface::db_idx_long_double_store( uint64_t scope, uint64_t table, uint64_t payer, uint64_t id, legacy_ptr<const float128_t> secondary ) {
      const int32_t r = context.idx_long_double.store( scope, table, account_name(payer), id, *secondary );
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_idx_ldouble_store(r);
#endif
      return r;
   }
   void interface::db_idx_long_double_update( int32_t iterator, uint64_t payer, legacy_ptr<const float128_t> secondary ) {
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_after_idx_ldouble_update(iterator, account_name(payer), &(*secondary));
#endif
      return context.idx_long_double.update( iterator, account_name(payer), *secondary );
   }
   void interface::db_idx_long_double_remove( int32_t iterator ) {
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_before_idx_ldouble_remove(iterator);
#endif
      return context.idx_long_double.remove( iterator );
   }
   int32_t interface::db_idx_long_double_find_secondary( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<const float128_t> secondary, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx_long_double.find_secondary(code, scope, table, *secondary, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_ldouble_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx_long_double_find_primary( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<float128_t> secondary, uint64_t primary ) {
      const int32_t r = context.idx_long_double.find_primary(code, scope, table, *secondary, primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_ldouble_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx_long_double_lowerbound( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<float128_t> secondary, legacy_ptr<uint64_t> primary ) {
      int32_t result = context.idx_long_double.lowerbound_secondary(code, scope, table, *secondary, *primary);
      (void)legacy_ptr<float128_t>(std::move(secondary));
      (void)legacy_ptr<uint64_t>(std::move(primary));
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_ldouble_at_iterator(result);
#endif
      return result;
   }
   int32_t interface::db_idx_long_double_upperbound( uint64_t code, uint64_t scope, uint64_t table, legacy_ptr<float128_t> secondary, legacy_ptr<uint64_t> primary ) {
      int32_t result = context.idx_long_double.upperbound_secondary(code, scope, table, *secondary, *primary);
      (void)legacy_ptr<float128_t>(std::move(secondary));
      (void)legacy_ptr<uint64_t>(std::move(primary));
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_ldouble_at_iterator(result);
#endif
      return result;
   }
   int32_t interface::db_idx_long_double_end( uint64_t code, uint64_t scope, uint64_t table ) {
      return context.idx_long_double.end_secondary(code, scope, table);
   }
   int32_t interface::db_idx_long_double_next( int32_t iterator, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx_long_double.next_secondary(iterator, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_ldouble_at_iterator(r);
#endif
      return r;
   }
   int32_t interface::db_idx_long_double_previous( int32_t iterator, legacy_ptr<uint64_t> primary ) {
      const int32_t r = context.idx_long_double.previous_secondary(iterator, *primary);
#if defined(EOSIO_USE_PSITRI)
      context.psitri_shadow_validate_idx_ldouble_at_iterator(r);
#endif
      return r;
   }
}}} // ns eosio::chain::webassembly
