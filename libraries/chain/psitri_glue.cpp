// This translation unit owns all chain_psitri usage. It deliberately
// avoids spring's chainbase / softfloat / fc headers because psitri
// transitively pulls in <arm_neon.h>, which conflicts with SoftFloat's
// `struct float32_t/float64_t`. The PIMPL bridge in `psitri_glue.hpp`
// keeps that conflict out of the rest of spring.

#include <eosio/chain/psitri_glue.hpp>

#include <eosio/chain-psitri/contract_db.hpp>

namespace eosio::chain::psitri_glue {

class handle
{
 public:
   explicit handle(std::filesystem::path dir) : _db(std::move(dir)) {}
   chain_psitri::contract_db& db() noexcept { return _db; }
   const chain_psitri::contract_db& db() const noexcept { return _db; }

 private:
   chain_psitri::contract_db _db;
};

std::shared_ptr<handle> open(std::filesystem::path dir)
{
   return std::make_shared<handle>(std::move(dir));
}

void begin(handle& h)         { h.db().begin(); }
void commit(handle& h)        { h.db().commit(); }
void abort(handle& h)         { h.db().abort(); }
bool in_transaction(const handle& h) { return h.db().in_transaction(); }

int shadow_store_i64(handle& h, const primary_row_view& row)
{
   return h.db().store_i64(row.code, row.scope, row.table, row.payer, row.primary, row.value);
}

bool shadow_remove_i64(handle&       h,
                       std::uint64_t code,
                       std::uint64_t scope,
                       std::uint64_t table,
                       std::uint64_t primary)
{
   const int found = h.db().find_i64(code, scope, table, primary);
   if (found < 0)
      return false;  // table doesn't exist (divergence)
   if (found == h.db().end_i64(code, scope, table))
      return false;  // row missing (divergence)
   h.db().remove_i64(found);
   return true;
}

}  // namespace eosio::chain::psitri_glue
