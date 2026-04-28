#pragma once

// PIMPL bridge between spring's chainbase-using TUs and chain_psitri.
// Spring uses SoftFloat's `struct float32_t/float64_t`; psitri's headers
// transitively include `<arm_neon.h>` which typedefs the same names as
// `float`/`double`. The two cannot coexist in one TU, so chain_psitri
// must live behind an opaque handle whose definition is only visible in
// `psitri_glue.cpp`.
//
// Usage from controller.cpp / transaction_context.cpp / apply_context.cpp:
//   - hold a `std::shared_ptr<eosio::chain::psitri_glue::handle>` (type-erased deleter)
//   - call free functions in this header for begin / commit / abort / shadow ops
//
// The actual `chain_psitri::contract_db` is wrapped in `psitri_glue::handle`
// and only `psitri_glue.cpp` sees its full type.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

namespace eosio::chain::psitri_glue {

class handle;  // opaque; defined in psitri_glue.cpp

// Construct a shadow contract_db at the given directory. Caller stores
// the returned shared_ptr; destruction releases the underlying psitri
// resources via a type-erased deleter so this header doesn't need the
// full type.
std::shared_ptr<handle> open(std::filesystem::path dir);

// Lifecycle hooks. Call sites mirror chainbase's undo session lifecycle:
//   - `begin` at the start of a block / trx / action that opens an undo session
//   - `commit` when chainbase squashes
//   - `abort` when chainbase undoes (or on destruction without squash)
void begin(handle& h);
void commit(handle& h);
void abort(handle& h);
bool in_transaction(const handle& h);

// Nested sub-transactions matching chainbase's undo-session nesting.
// LIFO discipline: every begin_sub must be paired with a commit_sub or
// abort_sub before the parent commit_sub / abort_sub fires.
void        begin_sub(handle& h);
void        commit_sub(handle& h);
void        abort_sub(handle& h);
std::size_t sub_depth(const handle& h);

// Shadow-mirror primary i64 operations. Each takes the chainbase-side
// result and asserts the chain_psitri side agrees. Returns true on
// match, false on divergence (caller logs / asserts).
//
// Phase 1 surface — only the 3 mutation ops + 1 read op are wired here;
// the rest land once these compile cleanly.
struct primary_row_view
{
   std::uint64_t code;
   std::uint64_t scope;
   std::uint64_t table;
   std::uint64_t payer;
   std::uint64_t primary;
   std::string_view value;
};

// Mirror a db_store_i64 to chain_psitri. Returns the chain_psitri-side
// iterator handle (caller may compare with chainbase's handle).
int shadow_store_i64(handle&                 h,
                     const primary_row_view& row);

// Mirror a db_remove_i64. Caller passes (code, scope, table, primary)
// since chain_psitri may not have the same iterator handle. Returns
// true if the row was found and removed; false if absent (divergence).
bool shadow_remove_i64(handle&       h,
                       std::uint64_t code,
                       std::uint64_t scope,
                       std::uint64_t table,
                       std::uint64_t primary);

// Mirror a db_update_i64. Locates the row by (code, scope, table,
// primary), updates value + payer to match chainbase. Returns true on
// found/updated, false if absent (divergence).
bool shadow_update_i64(handle&          h,
                       std::uint64_t    code,
                       std::uint64_t    scope,
                       std::uint64_t    table,
                       std::uint64_t    payer,
                       std::uint64_t    primary,
                       std::string_view value);

// Read-side comparison: looks up (code, scope, table, primary) in
// chain_psitri, compares its stored value bytes + payer with the
// expected (chainbase-canonical) values. Returns true on match;
// false on any mismatch (caller asserts).
//
// expected_value points to chainbase's value bytes; expected_size is
// the length. expected_payer is chainbase's payer for this row.
bool shadow_compare_row(const handle&     h,
                        std::uint64_t     code,
                        std::uint64_t     scope,
                        std::uint64_t     table,
                        std::uint64_t     primary,
                        std::uint64_t     expected_payer,
                        std::string_view  expected_value);

// Diagnostic: when shadow_compare_row returns false, this fills in
// what psitri sees so the caller can log it. `present` true → psitri
// has a row at (c,s,t,p); `payer_out` and `value_out` reflect that
// row. `present` false → psitri has no such row.
void shadow_inspect_row(const handle& h,
                        std::uint64_t code,
                        std::uint64_t scope,
                        std::uint64_t table,
                        std::uint64_t primary,
                        bool&         present,
                        std::uint64_t& payer_out,
                        std::string&   value_out);

// Verify that a row either exists or doesn't, matching chainbase's
// expectation. `expected_present` says what chainbase saw. Returns
// true if both backends agree.
bool shadow_compare_presence(const handle& h,
                             std::uint64_t code,
                             std::uint64_t scope,
                             std::uint64_t table,
                             std::uint64_t primary,
                             bool          expected_present);

// ── Secondary i64 (idx64) ──────────────────────────────────────
//
// Mirrors apply_context's `idx64.{store,update,remove,find_secondary,
// find_primary,lower_bound,upper_bound,end_secondary}`. Same shape as
// primary helpers — non-template here, dispatched into
// chain_psitri::secondary_index<uint64_t> in psitri_glue.cpp.

void shadow_idx64_store(handle& h,
                        std::uint64_t code,
                        std::uint64_t scope,
                        std::uint64_t table,
                        std::uint64_t payer,
                        std::uint64_t primary,
                        std::uint64_t secondary);

bool shadow_idx64_update(handle& h,
                         std::uint64_t code,
                         std::uint64_t scope,
                         std::uint64_t table,
                         std::uint64_t payer,
                         std::uint64_t primary,
                         std::uint64_t secondary);

bool shadow_idx64_remove(handle& h,
                         std::uint64_t code,
                         std::uint64_t scope,
                         std::uint64_t table,
                         std::uint64_t primary);

// Read comparisons. Each returns true iff chain_psitri agrees with
// chainbase's expectation. `expected_present` says whether chainbase
// found the row; `expected_primary` / `expected_secondary` are the
// chainbase-canonical out-parameters.
bool shadow_compare_idx64_find_secondary(const handle& h,
                                          std::uint64_t code,
                                          std::uint64_t scope,
                                          std::uint64_t table,
                                          std::uint64_t secondary,
                                          bool          expected_present,
                                          std::uint64_t expected_primary);

bool shadow_compare_idx64_find_primary(const handle& h,
                                       std::uint64_t code,
                                       std::uint64_t scope,
                                       std::uint64_t table,
                                       std::uint64_t primary,
                                       bool          expected_present,
                                       std::uint64_t expected_secondary);

// ── Other secondary types (write-mirror only, for now) ─────────
//
// Each takes a raw 16/32/8/16 byte secondary blob whose layout matches
// the corresponding chain_psitri::secondary_index<T> instantiation:
//   idx128       — 16 bytes (__uint128_t in host byte order)
//   idx256       — 32 bytes (std::array<__uint128_t,2>, host byte order)
//   idx_double   — 8 bytes  (raw IEEE 754 binary64 bits)
//   idx_long_double — 16 bytes (softfloat float128_t::v[2] layout)
//
// Read comparisons (find_secondary / find_primary equivalents) are not
// yet wired — identical structure to idx64, will be added when the
// workload demands it.

void shadow_idx128_store    (handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                             std::uint64_t payer, std::uint64_t primary, const void* sec_16);
bool shadow_idx128_update   (handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                             std::uint64_t payer, std::uint64_t primary, const void* sec_16);
bool shadow_idx128_remove   (handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                             std::uint64_t primary);

void shadow_idx256_store    (handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                             std::uint64_t payer, std::uint64_t primary, const void* sec_32);
bool shadow_idx256_update   (handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                             std::uint64_t payer, std::uint64_t primary, const void* sec_32);
bool shadow_idx256_remove   (handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                             std::uint64_t primary);

void shadow_idx_double_store (handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                              std::uint64_t payer, std::uint64_t primary, const void* sec_8);
bool shadow_idx_double_update(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                              std::uint64_t payer, std::uint64_t primary, const void* sec_8);
bool shadow_idx_double_remove(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                              std::uint64_t primary);

void shadow_idx_ldouble_store (handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                               std::uint64_t payer, std::uint64_t primary, const void* sec_16);
bool shadow_idx_ldouble_update(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                               std::uint64_t payer, std::uint64_t primary, const void* sec_16);
bool shadow_idx_ldouble_remove(handle& h, std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                               std::uint64_t primary);

// ── Position-validation helpers ────────────────────────────────
//
// Each takes the chainbase-canonical row identity at the iterator's
// current position and verifies chain_psitri has the same row with
// the same payer + secondary value. Used for read intrinsics that
// return a positive iterator handle (find_*, lower/upper bound,
// next/previous): callers extract identity from chainbase and pass
// it here for psitri agreement.

bool shadow_compare_idx64_at(const handle& h,
                             std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                             std::uint64_t primary,
                             std::uint64_t expected_payer,
                             std::uint64_t expected_secondary);

bool shadow_compare_idx128_at(const handle& h,
                              std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                              std::uint64_t primary,
                              std::uint64_t expected_payer,
                              const void*   expected_sec_16);

bool shadow_compare_idx256_at(const handle& h,
                              std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                              std::uint64_t primary,
                              std::uint64_t expected_payer,
                              const void*   expected_sec_32);

bool shadow_compare_idx_double_at(const handle& h,
                                  std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                                  std::uint64_t primary,
                                  std::uint64_t expected_payer,
                                  const void*   expected_sec_8);

bool shadow_compare_idx_ldouble_at(const handle& h,
                                   std::uint64_t code, std::uint64_t scope, std::uint64_t table,
                                   std::uint64_t primary,
                                   std::uint64_t expected_payer,
                                   const void*   expected_sec_16);

}  // namespace eosio::chain::psitri_glue
