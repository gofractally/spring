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

void begin(handle& h)                { h.db().begin(); }
void commit(handle& h)               { h.db().commit(); }
void abort(handle& h)                { h.db().abort(); }
bool in_transaction(const handle& h) { return h.db().in_transaction(); }
void begin_sub(handle& h)            { h.db().begin_sub(); }
void commit_sub(handle& h)           { h.db().commit_sub(); }
void abort_sub(handle& h)            { h.db().abort_sub(); }
std::size_t sub_depth(const handle& h) { return h.db().sub_depth(); }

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

bool shadow_update_i64(handle&          h,
                       std::uint64_t    code,
                       std::uint64_t    scope,
                       std::uint64_t    table,
                       std::uint64_t    payer,
                       std::uint64_t    primary,
                       std::string_view value)
{
   const int found = h.db().find_i64(code, scope, table, primary);
   if (found < 0 || found == h.db().end_i64(code, scope, table))
      return false;  // row absent — chainbase shouldn't be updating it
   h.db().update_i64(found, payer, value);
   return true;
}

bool shadow_compare_row(const handle&     h,
                        std::uint64_t     code,
                        std::uint64_t     scope,
                        std::uint64_t     table,
                        std::uint64_t     primary,
                        std::uint64_t     expected_payer,
                        std::string_view  expected_value)
{
   // expected_value is the bytes chainbase returned via db_get_i64
   // (typically min(buffer_size, row.size)). It may be a PREFIX of the
   // full row, not the entire row — for example when a contract reads
   // only the first 5 bytes of a 10-byte row. We therefore compare a
   // prefix of psitri's stored value against expected_value, and don't
   // require row.value_size == expected_value.size().
   auto& mh = const_cast<handle&>(h);
   const int found = mh.db().find_i64(code, scope, table, primary);
   if (found < 0 || found == mh.db().end_i64(code, scope, table))
      return false;
   const auto& row = mh.db().peek_row(found);
   if (row.payer != expected_payer)
      return false;
   if (row.value_size < expected_value.size())
      return false;  // psitri row shorter than what chainbase returned — bug
   // Read up to expected_value.size() bytes from psitri.
   std::vector<char> buf(expected_value.size());
   const int n = mh.db().get_i64(found, buf.data(), buf.size());
   if (static_cast<std::size_t>(n) < expected_value.size())
      return false;
   return std::memcmp(buf.data(), expected_value.data(), expected_value.size()) == 0;
}

void shadow_inspect_row(const handle& h,
                        std::uint64_t code,
                        std::uint64_t scope,
                        std::uint64_t table,
                        std::uint64_t primary,
                        bool&         present,
                        std::uint64_t& payer_out,
                        std::string&   value_out)
{
   auto&     mh    = const_cast<handle&>(h);
   const int found = mh.db().find_i64(code, scope, table, primary);
   const int end   = mh.db().end_i64(code, scope, table);
   if (found < 0 || found == end) {
      present = false;
      payer_out = 0;
      value_out.clear();
      return;
   }
   const auto& row = mh.db().peek_row(found);
   present = true;
   payer_out = row.payer;
   value_out.resize(row.value_size);
   if (row.value_size > 0) {
      const int n = mh.db().get_i64(found, value_out.data(), row.value_size);
      if (n < 0) value_out.clear();
   }
}

bool shadow_compare_presence(const handle& h,
                             std::uint64_t code,
                             std::uint64_t scope,
                             std::uint64_t table,
                             std::uint64_t primary,
                             bool          expected_present)
{
   auto&     mh    = const_cast<handle&>(h);
   const int found = mh.db().find_i64(code, scope, table, primary);
   const int end   = mh.db().end_i64(code, scope, table);
   const bool psitri_present = (found >= 0 && found != end);
   return psitri_present == expected_present;
}

// ── Secondary i64 ──────────────────────────────────────────────

void shadow_idx64_store(handle& h,
                        std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                        std::uint64_t payer, std::uint64_t primary, std::uint64_t secondary)
{
   h.db().idx64().store(code, scope, table, payer, primary, secondary);
}

bool shadow_idx64_update(handle& h,
                         std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                         std::uint64_t payer, std::uint64_t primary, std::uint64_t secondary)
{
   std::uint64_t existing_sec = 0;
   const int found = h.db().idx64().find_primary(code, scope, table, existing_sec, primary);
   if (found < 0 || found == h.db().idx64().end_secondary(code, scope, table))
      return false;
   h.db().idx64().update(found, payer, secondary);
   return true;
}

bool shadow_idx64_remove(handle& h,
                         std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                         std::uint64_t primary)
{
   std::uint64_t sec = 0;
   const int found = h.db().idx64().find_primary(code, scope, table, sec, primary);
   if (found < 0 || found == h.db().idx64().end_secondary(code, scope, table))
      return false;
   h.db().idx64().remove(found);
   return true;
}

bool shadow_compare_idx64_find_secondary(const handle& h,
                                          std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                                          std::uint64_t secondary,
                                          bool expected_present, std::uint64_t expected_primary)
{
   auto& mh = const_cast<handle&>(h);
   std::uint64_t pri_out = 0;
   const int handle_id = mh.db().idx64().find_secondary(code, scope, table, secondary, pri_out);
   const bool psitri_present = (handle_id >= 0 && handle_id != mh.db().idx64().end_secondary(code, scope, table));
   if (psitri_present != expected_present)
      return false;
   if (psitri_present && pri_out != expected_primary)
      return false;
   return true;
}

bool shadow_compare_idx64_find_primary(const handle& h,
                                       std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                                       std::uint64_t primary,
                                       bool expected_present, std::uint64_t expected_secondary)
{
   auto& mh = const_cast<handle&>(h);
   std::uint64_t sec_out = 0;
   const int handle_id = mh.db().idx64().find_primary(code, scope, table, sec_out, primary);
   const bool psitri_present = (handle_id >= 0 && handle_id != mh.db().idx64().end_secondary(code, scope, table));
   if (psitri_present != expected_present)
      return false;
   if (psitri_present && sec_out != expected_secondary)
      return false;
   return true;
}

// ── idx128 / idx256 / idx_double / idx_long_double ──────────────
//
// Each follows the same pattern as idx64 above. Templated helpers
// keep the per-type stamping mechanical.

namespace {

template <typename Idx, typename SecValue>
void store_impl(Idx& idx, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                std::uint64_t payer, std::uint64_t primary, const SecValue& sec)
{
   idx.store(code, scope, table, payer, primary, sec);
}

template <typename Idx, typename SecValue>
bool update_impl(Idx& idx, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                 std::uint64_t payer, std::uint64_t primary, const SecValue& sec)
{
   SecValue tmp{};
   const int found = idx.find_primary(code, scope, table, tmp, primary);
   if (found < 0 || found == idx.end_secondary(code, scope, table))
      return false;
   idx.update(found, payer, sec);
   return true;
}

template <typename Idx, typename SecValue>
bool remove_impl(Idx& idx, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                 std::uint64_t primary)
{
   SecValue tmp{};
   const int found = idx.find_primary(code, scope, table, tmp, primary);
   if (found < 0 || found == idx.end_secondary(code, scope, table))
      return false;
   idx.remove(found);
   return true;
}

}  // namespace

#if defined(__SIZEOF_INT128__)
void shadow_idx128_store(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                         std::uint64_t payer, std::uint64_t primary, const void* sec_16)
{
   __uint128_t sec; std::memcpy(&sec, sec_16, 16);
   store_impl(h.db().idx128(), code, scope, table, payer, primary, sec);
}
bool shadow_idx128_update(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                          std::uint64_t payer, std::uint64_t primary, const void* sec_16)
{
   __uint128_t sec; std::memcpy(&sec, sec_16, 16);
   return update_impl(h.db().idx128(), code, scope, table, payer, primary, sec);
}
bool shadow_idx128_remove(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                          std::uint64_t primary)
{
   return remove_impl<decltype(h.db().idx128()), __uint128_t>(
       h.db().idx128(), code, scope, table, primary);
}

void shadow_idx256_store(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                         std::uint64_t payer, std::uint64_t primary, const void* sec_32)
{
   std::array<__uint128_t, 2> sec; std::memcpy(&sec, sec_32, 32);
   store_impl(h.db().idx256(), code, scope, table, payer, primary, sec);
}
bool shadow_idx256_update(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                          std::uint64_t payer, std::uint64_t primary, const void* sec_32)
{
   std::array<__uint128_t, 2> sec; std::memcpy(&sec, sec_32, 32);
   return update_impl(h.db().idx256(), code, scope, table, payer, primary, sec);
}
bool shadow_idx256_remove(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                          std::uint64_t primary)
{
   return remove_impl<decltype(h.db().idx256()), std::array<__uint128_t, 2>>(
       h.db().idx256(), code, scope, table, primary);
}
#else
// Stubs for platforms without __uint128_t — no shadow, chainbase only.
void shadow_idx128_store(handle&, std::uint64_t, std::uint64_t, std::uint64_t,
                         std::uint64_t, std::uint64_t, const void*) {}
bool shadow_idx128_update(handle&, std::uint64_t, std::uint64_t, std::uint64_t,
                          std::uint64_t, std::uint64_t, const void*) { return true; }
bool shadow_idx128_remove(handle&, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t) { return true; }
void shadow_idx256_store(handle&, std::uint64_t, std::uint64_t, std::uint64_t,
                         std::uint64_t, std::uint64_t, const void*) {}
bool shadow_idx256_update(handle&, std::uint64_t, std::uint64_t, std::uint64_t,
                          std::uint64_t, std::uint64_t, const void*) { return true; }
bool shadow_idx256_remove(handle&, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t) { return true; }
#endif

void shadow_idx_double_store(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                             std::uint64_t payer, std::uint64_t primary, const void* sec_8)
{
   double sec; std::memcpy(&sec, sec_8, 8);
   store_impl(h.db().idx_double(), code, scope, table, payer, primary, sec);
}
bool shadow_idx_double_update(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                              std::uint64_t payer, std::uint64_t primary, const void* sec_8)
{
   double sec; std::memcpy(&sec, sec_8, 8);
   return update_impl(h.db().idx_double(), code, scope, table, payer, primary, sec);
}
bool shadow_idx_double_remove(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                              std::uint64_t primary)
{
   return remove_impl<decltype(h.db().idx_double()), double>(
       h.db().idx_double(), code, scope, table, primary);
}

void shadow_idx_ldouble_store(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                              std::uint64_t payer, std::uint64_t primary, const void* sec_16)
{
   chain_psitri::contract_db::softfloat_f128 sec; std::memcpy(&sec, sec_16, 16);
   store_impl(h.db().idx_long_double(), code, scope, table, payer, primary, sec);
}
bool shadow_idx_ldouble_update(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                               std::uint64_t payer, std::uint64_t primary, const void* sec_16)
{
   chain_psitri::contract_db::softfloat_f128 sec; std::memcpy(&sec, sec_16, 16);
   return update_impl(h.db().idx_long_double(), code, scope, table, payer, primary, sec);
}
bool shadow_idx_ldouble_remove(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                               std::uint64_t primary)
{
   return remove_impl<decltype(h.db().idx_long_double()),
                      chain_psitri::contract_db::softfloat_f128>(
       h.db().idx_long_double(), code, scope, table, primary);
}

// ── Position-validation helpers ────────────────────────────────

namespace {

template <typename Idx, typename SecValue, typename Eq>
bool compare_at_impl(Idx& idx,
                     std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                     std::uint64_t primary,
                     std::uint64_t expected_payer,
                     const SecValue& expected_sec,
                     Eq&& eq)
{
   SecValue sec_out{};
   const int found = idx.find_primary(code, scope, table, sec_out, primary);
   if (found < 0 || found == idx.end_secondary(code, scope, table))
      return false;  // psitri doesn't have this row
   const auto& row = idx.peek_row(found);
   if (row.payer != expected_payer)
      return false;
   return eq(sec_out, expected_sec);
}

}  // namespace

bool shadow_compare_idx64_at(const handle& h,
                             std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                             std::uint64_t primary,
                             std::uint64_t expected_payer, std::uint64_t expected_secondary)
{
   auto& mh = const_cast<handle&>(h);
   return compare_at_impl(mh.db().idx64(), code, scope, table, primary,
                          expected_payer, expected_secondary,
                          [](std::uint64_t a, std::uint64_t b) { return a == b; });
}

bool shadow_compare_idx128_at(const handle& h,
                              std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                              std::uint64_t primary, std::uint64_t expected_payer,
                              const void* expected_sec_16)
{
#if defined(__SIZEOF_INT128__)
   auto& mh = const_cast<handle&>(h);
   __uint128_t exp; std::memcpy(&exp, expected_sec_16, 16);
   return compare_at_impl(mh.db().idx128(), code, scope, table, primary,
                          expected_payer, exp,
                          [](__uint128_t a, __uint128_t b) { return a == b; });
#else
   (void)h; (void)code; (void)scope; (void)table; (void)primary;
   (void)expected_payer; (void)expected_sec_16;
   return true;
#endif
}

bool shadow_compare_idx256_at(const handle& h,
                              std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                              std::uint64_t primary, std::uint64_t expected_payer,
                              const void* expected_sec_32)
{
#if defined(__SIZEOF_INT128__)
   auto& mh = const_cast<handle&>(h);
   std::array<__uint128_t, 2> exp; std::memcpy(&exp, expected_sec_32, 32);
   return compare_at_impl(mh.db().idx256(), code, scope, table, primary,
                          expected_payer, exp,
                          [](const std::array<__uint128_t, 2>& a, const std::array<__uint128_t, 2>& b) {
                             return a[0] == b[0] && a[1] == b[1];
                          });
#else
   (void)h; (void)code; (void)scope; (void)table; (void)primary;
   (void)expected_payer; (void)expected_sec_32;
   return true;
#endif
}

bool shadow_compare_idx_double_at(const handle& h,
                                  std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                                  std::uint64_t primary, std::uint64_t expected_payer,
                                  const void* expected_sec_8)
{
   auto& mh = const_cast<handle&>(h);
   double exp; std::memcpy(&exp, expected_sec_8, 8);
   return compare_at_impl(mh.db().idx_double(), code, scope, table, primary,
                          expected_payer, exp,
                          [](double a, double b) {
                             // Bit-equal compare so -0/+0 and NaN payloads
                             // don't get conflated with float-equality rules.
                             std::uint64_t ab, bb;
                             std::memcpy(&ab, &a, 8);
                             std::memcpy(&bb, &b, 8);
                             return ab == bb;
                          });
}

bool shadow_compare_idx_ldouble_at(const handle& h,
                                   std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                                   std::uint64_t primary, std::uint64_t expected_payer,
                                   const void* expected_sec_16)
{
   auto& mh = const_cast<handle&>(h);
   chain_psitri::contract_db::softfloat_f128 exp;
   std::memcpy(&exp, expected_sec_16, 16);
   return compare_at_impl(mh.db().idx_long_double(), code, scope, table, primary,
                          expected_payer, exp,
                          [](const chain_psitri::contract_db::softfloat_f128& a,
                             const chain_psitri::contract_db::softfloat_f128& b) {
                             return a.v[0] == b.v[0] && a.v[1] == b.v[1];
                          });
}

}  // namespace eosio::chain::psitri_glue
