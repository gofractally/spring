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

}  // namespace eosio::chain::psitri_glue
