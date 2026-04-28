#include <algorithm>
#include <eosio/chain/apply_context.hpp>
#include <eosio/chain/controller.hpp>
#include <eosio/chain/transaction_context.hpp>
#include <eosio/chain/exceptions.hpp>
#include <eosio/chain/generated_transaction_object.hpp>
#include <eosio/chain/authorization_manager.hpp>
#include <eosio/chain/resource_limits.hpp>
#include <eosio/chain/account_object.hpp>
#include <eosio/chain/code_object.hpp>
#include <eosio/chain/global_property_object.hpp>
#include <eosio/chain/deep_mind.hpp>
#if defined(EOSIO_USE_PSITRI)
#include <eosio/chain/psitri_glue.hpp>
#endif
#include <boost/container/flat_set.hpp>

using boost::container::flat_set;

namespace eosio::chain {

static inline void print_debug(account_name receiver, const action_trace& ar) {
   if (!ar.console.empty()) {
      if (fc::logger::get(DEFAULT_LOGGER).is_enabled( fc::log_level::debug )) {
         std::string prefix;
         prefix.reserve(3 + 13 + 1 + 13 + 3 + 13 + 1);
         prefix += "\n[(";
         prefix += ar.act.account.to_string();
         prefix += ",";
         prefix += ar.act.name.to_string();
         prefix += ")->";
         prefix += receiver.to_string();
         prefix += "]";

         std::string output;
         output.reserve(512);
         output += prefix;
         output += ": CONSOLE OUTPUT BEGIN =====================\n";
         output += ar.console;
         output += prefix;
         output += ": CONSOLE OUTPUT END   =====================";
         dlog( std::move(output) );
      }
   }
}

apply_context::apply_context(controller& con, transaction_context& trx_ctx, uint32_t action_ordinal, uint32_t depth)
:control(con)
,db(con.mutable_db())
,trx_context(trx_ctx)
,recurse_depth(depth)
,first_receiver_action_ordinal(action_ordinal)
,action_ordinal(action_ordinal)
,idx64(*this)
,idx128(*this)
,idx256(*this)
,idx_double(*this)
,idx_long_double(*this)
{
   action_trace& trace = trx_ctx.get_action_trace(action_ordinal);
   act = &trace.act;
   receiver = trace.receiver;
   context_free = trace.context_free;
}

void apply_context::exec_one()
{
   auto start = fc::time_point::now();

   digest_type act_digest;

   const account_metadata_object* receiver_account = nullptr;

   auto handle_exception = [&](const auto& e)
   {
      action_trace& trace = trx_context.get_action_trace( action_ordinal );
      trace.error_code = controller::convert_exception_to_error_code( e );
      trace.except = e;
      finalize_trace( trace, start );
      throw;
   };

   try {
      try {
         action_return_value.clear();
         receiver_account = &db.get<account_metadata_object,by_name>( receiver );
         if( !(context_free && control.skip_trx_checks()) ) {
            privileged = receiver_account->is_privileged();
            auto native = control.find_apply_handler( receiver, act->account, act->name );
            if( native ) {
               if( trx_context.enforce_whiteblacklist && control.is_speculative_block() ) {
                  control.check_contract_list( receiver );
                  control.check_action_list( act->account, act->name );
               }
               (*native)( *this );
            }

            if( ( receiver_account->code_hash != digest_type() ) &&
                  (  !( act->account == config::system_account_name
                        && act->name == "setcode"_n
                        && receiver == config::system_account_name )
                     || control.is_builtin_activated( builtin_protocol_feature_t::forward_setcode )
                  )
            ) {
               if( trx_context.enforce_whiteblacklist && control.is_speculative_block() ) {
                  control.check_contract_list( receiver );
                  control.check_action_list( act->account, act->name );
               }
               try {
                  control.get_wasm_interface().apply( receiver_account->code_hash, receiver_account->vm_type, receiver_account->vm_version, *this );
               } catch( const wasm_exit& ) {}
            }

            if( !privileged && control.is_builtin_activated( builtin_protocol_feature_t::ram_restrictions ) ) {
               const size_t checktime_interval = 10;
               size_t counter = 0;
               bool not_in_notify_context = (receiver == act->account);
               const auto end = _account_ram_deltas.end();
               for( auto itr = _account_ram_deltas.begin(); itr != end; ++itr, ++counter ) {
                  if( counter == checktime_interval ) {
                     trx_context.checktime();
                     counter = 0;
                  }
                  if( itr->delta > 0 && itr->account != receiver ) {
                     EOS_ASSERT( not_in_notify_context, unauthorized_ram_usage_increase,
                                 "unprivileged contract cannot increase RAM usage of another account within a notify context: ${account}",
                                 ("account", itr->account)
                     );
                     EOS_ASSERT( has_authorization( itr->account ), unauthorized_ram_usage_increase,
                                 "unprivileged contract cannot increase RAM usage of another account that has not authorized the action: ${account}",
                                 ("account", itr->account)
                     );
                  }
               }
            }
         }
      } FC_RETHROW_EXCEPTIONS( warn, "${receiver} <= ${account}::${action} pending console output: ${console}", ("console", _pending_console_output)("account", act->account)("action", act->name)("receiver", receiver) )

      if( control.is_builtin_activated( builtin_protocol_feature_t::action_return_value ) ) {
         act_digest = generate_action_digest(*act, action_return_value);
      } else {
         act_digest = digest_type::hash(*act);
      }
   } catch ( const std::bad_alloc& ) {
      throw;
   } catch ( const boost::interprocess::bad_alloc& ) {
      throw;
   } catch( const fc::exception& e ) {
      handle_exception(e);
   } catch ( const std::exception& e ) {
      auto wrapper = fc::std_exception_wrapper::from_current_exception(e);
      handle_exception(wrapper);
   }

   // Note: It should not be possible for receiver_account to be invalidated because:
   //    * a pointer to an object in a chainbase index is not invalidated if other objects in that index are modified, removed, or added;
   //    * a pointer to an object in a chainbase index is not invalidated if the fields of that object are modified;
   //    * and, the *receiver_account object itself cannot be removed because accounts cannot be deleted in EOSIO.

   action_trace& trace = trx_context.get_action_trace( action_ordinal );
   trace.return_value  = std::move(action_return_value);
   trace.receipt.emplace();

   action_receipt& r  = *trace.receipt;
   r.receiver         = receiver;
   r.act_digest       = act_digest;
   r.global_sequence  = next_global_sequence();
   r.recv_sequence    = next_recv_sequence( *receiver_account );

   const account_metadata_object* first_receiver_account = nullptr;
   if( act->account == receiver ) {
      first_receiver_account = receiver_account;
   } else {
      first_receiver_account = &db.get<account_metadata_object, by_name>(act->account);
   }

   r.code_sequence    = first_receiver_account->code_sequence; // could be modified by action execution above
   r.abi_sequence     = first_receiver_account->abi_sequence;  // could be modified by action execution above

   for( const auto& auth : act->authorization ) {
      r.auth_sequence[auth.actor] = next_auth_sequence( auth.actor );
   }

   trx_context.executed_action_receipts.compute_and_append_digests_from(trace);

   finalize_trace( trace, start );

   if ( control.contracts_console() ) {
      print_debug(receiver, trace);
   }

   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient()))
   {
      dm_logger->on_end_action();
   }
}

void apply_context::finalize_trace( action_trace& trace, const fc::time_point& start )
{
   trace.account_ram_deltas = std::move( _account_ram_deltas );
   _account_ram_deltas.clear();

   trace.console = std::move( _pending_console_output );
   _pending_console_output.clear();

   trace.elapsed = fc::time_point::now() - start;
}

void apply_context::exec()
{
   _notified.emplace_back( receiver, action_ordinal );
   exec_one();
   for( uint32_t i = 1; i < _notified.size(); ++i ) {
      std::tie( receiver, action_ordinal ) = _notified[i];
      exec_one();
   }

   if( !_cfa_inline_actions.empty() || !_inline_actions.empty() ) {
      EOS_ASSERT( recurse_depth < control.get_global_properties().configuration.max_inline_action_depth,
                  transaction_exception, "max inline action depth per transaction reached" );

      for( uint32_t ordinal : _cfa_inline_actions ) {
         trx_context.execute_action( ordinal, recurse_depth + 1 );
      }

      for( uint32_t ordinal : _inline_actions ) {
         trx_context.execute_action( ordinal, recurse_depth + 1 );
      }
   }

} /// exec()

bool apply_context::is_account( const account_name& account )const {
   return nullptr != db.find<account_object,by_name>( account );
}

void apply_context::get_code_hash(
   account_name account, uint64_t& code_sequence, fc::sha256& code_hash, uint8_t& vm_type, uint8_t& vm_version) const {

   auto obj = db.find<account_metadata_object,by_name>(account);
   if(!obj || obj->code_hash == fc::sha256{}) {
      if(obj)
         code_sequence = obj->code_sequence;
      else
         code_sequence = 0;
      code_hash = {};
      vm_type = 0;
      vm_version = 0;
   } else {
      code_sequence = obj->code_sequence;
      code_hash = obj->code_hash;
      vm_type = obj->vm_type;
      vm_version = obj->vm_version;
   }
}

void apply_context::require_authorization( const account_name& account ) {
   for( uint32_t i=0; i < act->authorization.size(); i++ ) {
     if( act->authorization[i].actor == account ) {
        return;
     }
   }
   EOS_ASSERT( false, missing_auth_exception, "missing authority of ${account}", ("account",account));
}

bool apply_context::has_authorization( const account_name& account )const {
   for( const auto& auth : act->authorization )
     if( auth.actor == account )
        return true;
  return false;
}

void apply_context::require_authorization(const account_name& account,
                                          const permission_name& permission) {
  for( uint32_t i=0; i < act->authorization.size(); i++ )
     if( act->authorization[i].actor == account ) {
        if( act->authorization[i].permission == permission ) {
           return;
        }
     }
  EOS_ASSERT( false, missing_auth_exception, "missing authority of ${account}/${permission}",
              ("account",account)("permission",permission) );
}

bool apply_context::has_recipient( account_name code )const {
   for( const auto& p : _notified )
      if( p.first == code )
         return true;
   return false;
}

void apply_context::require_recipient( account_name recipient ) {
   if( !has_recipient(recipient) ) {
      _notified.emplace_back(
         recipient,
         schedule_action( action_ordinal, recipient, false )
      );

      if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
         dm_logger->on_require_recipient();
      }
   }
}


/**
 *  This will execute an action after checking the authorization. Inline transactions are
 *  implicitly authorized by the current receiver (running code). This method has significant
 *  security considerations and several options have been considered:
 *
 *  1. privileged accounts (those marked as such by block producers) can authorize any action
 *  2. all other actions are only authorized by 'receiver' which means the following:
 *         a. the user must set permissions on their account to allow the 'receiver' to act on their behalf
 *
 *  Discarded Implementation: at one point we allowed any account that authorized the current transaction
 *   to implicitly authorize an inline transaction. This approach would allow privilege escalation and
 *   make it unsafe for users to interact with certain contracts.  We opted instead to have applications
 *   ask the user for permission to take certain actions rather than making it implicit. This way users
 *   can better understand the security risk.
 */
void apply_context::execute_inline( action&& a ) {
   auto* code = control.db().find<account_object, by_name>(a.account);
   EOS_ASSERT( code != nullptr, action_validate_exception,
               "inline action's code account ${account} does not exist", ("account", a.account) );

   bool enforce_actor_whitelist_blacklist = trx_context.enforce_whiteblacklist && control.is_speculative_block();
   flat_set<account_name> actors;

   bool disallow_send_to_self_bypass = control.is_builtin_activated( builtin_protocol_feature_t::restrict_action_to_self );
   bool send_to_self = (a.account == receiver);
   bool inherit_parent_authorizations = (!disallow_send_to_self_bypass && send_to_self && (receiver == act->account) && control.is_speculative_block());

   flat_set<permission_level> inherited_authorizations;
   if( inherit_parent_authorizations ) {
      inherited_authorizations.reserve( a.authorization.size() );
   }

   for( const auto& auth : a.authorization ) {
      auto* actor = control.db().find<account_object, by_name>(auth.actor);
      EOS_ASSERT( actor != nullptr, action_validate_exception,
                  "inline action's authorizing actor ${account} does not exist", ("account", auth.actor) );
      EOS_ASSERT( control.get_authorization_manager().find_permission(auth) != nullptr, action_validate_exception,
                  "inline action's authorizations include a non-existent permission: ${permission}",
                  ("permission", auth) );
      if( enforce_actor_whitelist_blacklist )
         actors.insert( auth.actor );

      if( inherit_parent_authorizations && std::find(act->authorization.begin(), act->authorization.end(), auth) != act->authorization.end() ) {
         inherited_authorizations.insert( auth );
      }
   }

   if( enforce_actor_whitelist_blacklist ) {
      control.check_actor_list( actors );
   }

   // No need to check authorization if replaying irreversible blocks or contract is privileged
   if( !control.skip_auth_check() && !privileged && !trx_context.is_read_only() ) {
      try {
         control.get_authorization_manager()
                .check_authorization( {a},
                                      {},
                                      {{receiver, config::eosio_code_name}},
                                      control.pending_block_time() - trx_context.published,
                                      std::bind(&transaction_context::checktime, &this->trx_context),
                                      false,
                                      trx_context.is_dry_run(), // check_but_dont_fail
                                      inherited_authorizations
                                    );

         //QUESTION: Is it smart to allow a deferred transaction that has been delayed for some time to get away
         //          with sending an inline action that requires a delay even though the decision to send that inline
         //          action was made at the moment the deferred transaction was executed with potentially no forewarning?
      } catch( const fc::exception& e ) {
         if( disallow_send_to_self_bypass || !send_to_self ) {
            throw;
         } else if( control.is_speculative_block() ) {
            subjective_block_production_exception new_exception(FC_LOG_MESSAGE( error, "Authorization failure with inline action sent to self"));
            for (const auto& log: e.get_log()) {
               new_exception.append_log(log);
            }
            throw new_exception;
         }
      } catch( ... ) {
         if( disallow_send_to_self_bypass || !send_to_self ) {
            throw;
         } else if( control.is_speculative_block() ) {
            EOS_THROW(subjective_block_production_exception, "Unexpected exception occurred validating inline action sent to self");
         }
      }
   }

   auto inline_receiver = a.account;
   _inline_actions.emplace_back(
      schedule_action( std::move(a), inline_receiver, false )
   );

   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
      dm_logger->on_send_inline();
   }
}

void apply_context::execute_context_free_inline( action&& a ) {
   auto* code = control.db().find<account_object, by_name>(a.account);
   EOS_ASSERT( code != nullptr, action_validate_exception,
               "inline action's code account ${account} does not exist", ("account", a.account) );

   EOS_ASSERT( a.authorization.size() == 0, action_validate_exception,
               "context-free actions cannot have authorizations" );

   auto inline_receiver = a.account;
   _cfa_inline_actions.emplace_back(
      schedule_action( std::move(a), inline_receiver, true )
   );

   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
      dm_logger->on_send_context_free_inline();
   }
}


void apply_context::schedule_deferred_transaction( const uint128_t& sender_id, account_name payer, transaction&& trx, bool replace_existing ) {
   // no-op after DISABLE_DEFERRED_TRXS_STAGE_1 is activated
   if( control.is_builtin_activated( builtin_protocol_feature_t::disable_deferred_trxs_stage_1 ) ) {
      return;
   }

   EOS_ASSERT( !trx_context.is_read_only(), transaction_exception, "cannot schedule a deferred transaction from within a readonly transaction" );
   EOS_ASSERT( trx.context_free_actions.size() == 0, cfa_inside_generated_tx, "context free actions are not currently allowed in generated transactions" );

   bool enforce_actor_whitelist_blacklist = trx_context.enforce_whiteblacklist && control.is_speculative_block()
                                             && !control.sender_avoids_whitelist_blacklist_enforcement( receiver );
   trx_context.validate_referenced_accounts( trx, enforce_actor_whitelist_blacklist );

   if( control.is_builtin_activated( builtin_protocol_feature_t::no_duplicate_deferred_id ) ) {
      auto exts = trx.validate_and_extract_extensions();
      if( exts.size() > 0 ) {
         auto itr = exts.find( deferred_transaction_generation_context::extension_id() );

         EOS_ASSERT( exts.size() == 1 && itr != exts.end(), invalid_transaction_extension,
                     "only the deferred_transaction_generation_context extension is currently supported for deferred transactions"
         );

         const auto& context = std::get<deferred_transaction_generation_context>(itr->second);

         EOS_ASSERT( context.sender == receiver, ill_formed_deferred_transaction_generation_context,
                     "deferred transaction generaction context contains mismatching sender",
                     ("expected", receiver)("actual", context.sender)
         );
         EOS_ASSERT( context.sender_id == sender_id, ill_formed_deferred_transaction_generation_context,
                     "deferred transaction generaction context contains mismatching sender_id",
                     ("expected", sender_id)("actual", context.sender_id)
         );
         EOS_ASSERT( context.sender_trx_id == trx_context.packed_trx.id(), ill_formed_deferred_transaction_generation_context,
                     "deferred transaction generaction context contains mismatching sender_trx_id",
                     ("expected", trx_context.packed_trx.id())("actual", context.sender_trx_id)
         );
      } else {
         emplace_extension(
            trx.transaction_extensions,
            deferred_transaction_generation_context::extension_id(),
            fc::raw::pack( deferred_transaction_generation_context( trx_context.packed_trx.id(), sender_id, receiver ) )
         );
      }
      trx.expiration = time_point_sec();
      trx.ref_block_num = 0;
      trx.ref_block_prefix = 0;
   } else {
      trx.expiration = time_point_sec{control.pending_block_time() + fc::microseconds(999'999)}; // Rounds up to nearest second (makes expiration check unnecessary)
      trx.set_reference_block(control.head().id()); // No TaPoS check necessary
   }

   // Charge ahead of time for the additional net usage needed to retire the deferred transaction
   // whether that be by successfully executing, soft failure, hard failure, or expiration.
   const auto& cfg = control.get_global_properties().configuration;
   trx_context.add_net_usage( static_cast<uint64_t>(cfg.base_per_transaction_net_usage)
                               + static_cast<uint64_t>(config::transaction_id_net_usage) ); // Will exit early if net usage cannot be payed.

   auto delay = fc::seconds(trx.delay_sec);

   bool ram_restrictions_activated = control.is_builtin_activated( builtin_protocol_feature_t::ram_restrictions );

   if( !control.skip_auth_check() && !privileged ) { // Do not need to check authorization if replayng irreversible block or if contract is privileged
      if( payer != receiver ) {
         if( ram_restrictions_activated ) {
            EOS_ASSERT( receiver == act->account, action_validate_exception,
                        "cannot bill RAM usage of deferred transactions to another account within notify context"
            );
            EOS_ASSERT( has_authorization( payer ), action_validate_exception,
                        "cannot bill RAM usage of deferred transaction to another account that has not authorized the action: ${payer}",
                        ("payer", payer)
            );
         } else {
            require_authorization(payer); /// uses payer's storage
         }
      }

      // Originally this code bypassed authorization checks if a contract was deferring only actions to itself.
      // The idea was that the code could already do whatever the deferred transaction could do, so there was no point in checking authorizations.
      // But this is not true. The original implementation didn't validate the authorizations on the actions which allowed for privilege escalation.
      // It would make it possible to bill RAM to some unrelated account.
      // Furthermore, even if the authorizations were forced to be a subset of the current action's authorizations, it would still violate the expectations
      // of the signers of the original transaction, because the deferred transaction would allow billing more CPU and network bandwidth than the maximum limit
      // specified on the original transaction.
      // So, the deferred transaction must always go through the authorization checking if it is not sent by a privileged contract.
      // However, the old logic must still be considered because it cannot objectively change until a consensus protocol upgrade.

      bool disallow_send_to_self_bypass = control.is_builtin_activated( builtin_protocol_feature_t::restrict_action_to_self );

      auto is_sending_only_to_self = [&trx]( const account_name& self ) {
         bool send_to_self = true;
         for( const auto& act : trx.actions ) {
            if( act.account != self ) {
               send_to_self = false;
               break;
            }
         }
         return send_to_self;
      };

      try {
         control.get_authorization_manager()
                .check_authorization( trx.actions,
                                      {},
                                      {{receiver, config::eosio_code_name}},
                                      delay,
                                      std::bind(&transaction_context::checktime, &this->trx_context),
                                      false
                                    );
      } catch( const fc::exception& e ) {
         if( disallow_send_to_self_bypass || !is_sending_only_to_self(receiver) ) {
            throw;
         } else if( control.is_speculative_block() ) {
            subjective_block_production_exception new_exception(FC_LOG_MESSAGE( error, "Authorization failure with sent deferred transaction consisting only of actions to self"));
            for (const auto& log: e.get_log()) {
               new_exception.append_log(log);
            }
            throw new_exception;
         }
      } catch( ... ) {
         if( disallow_send_to_self_bypass || !is_sending_only_to_self(receiver) ) {
            throw;
         } else if( control.is_speculative_block() ) {
            EOS_THROW(subjective_block_production_exception, "Unexpected exception occurred validating sent deferred transaction consisting only of actions to self");
         }
      }
   }

   uint32_t trx_size = 0;
   if ( auto ptr = db.find<generated_transaction_object,by_sender_id>(boost::make_tuple(receiver, sender_id)) ) {
      EOS_ASSERT( replace_existing, deferred_tx_duplicate, "deferred transaction with the same sender_id and payer already exists" );

      bool replace_deferred_activated = control.is_builtin_activated(builtin_protocol_feature_t::replace_deferred);

      EOS_ASSERT( replace_deferred_activated || !control.is_speculative_block()
                     || control.all_subjective_mitigations_disabled(),
                  subjective_block_production_exception,
                  "Replacing a deferred transaction is temporarily disabled." );

      if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
         dm_logger->on_ram_trace(RAM_EVENT_ID("${id}", ("id", ptr->id)), "deferred_trx", "cancel", "deferred_trx_cancel");
      }

      uint64_t orig_trx_ram_bytes = config::billable_size_v<generated_transaction_object> + ptr->packed_trx.size();
      if( replace_deferred_activated ) {
         add_ram_usage( ptr->payer, -static_cast<int64_t>( orig_trx_ram_bytes ) );
      } else {
         control.add_to_ram_correction( ptr->payer, orig_trx_ram_bytes );
      }

      transaction_id_type trx_id_for_new_obj;
      if( replace_deferred_activated ) {
         trx_id_for_new_obj = trx.id();
      } else {
         trx_id_for_new_obj = ptr->trx_id;
      }

      if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
         dm_logger->on_cancel_deferred(deep_mind_handler::operation_qualifier::modify, *ptr);
      }

      // Use remove and create rather than modify because mutating the trx_id field in a modifier is unsafe.
      db.remove( *ptr );
      db.create<generated_transaction_object>( [&]( auto& gtx ) {
         gtx.trx_id      = trx_id_for_new_obj;
         gtx.sender      = receiver;
         gtx.sender_id   = sender_id;
         gtx.payer       = payer;
         gtx.published   = control.pending_block_time();
         gtx.delay_until = gtx.published + delay;
         gtx.expiration  = gtx.delay_until + fc::seconds(control.get_global_properties().configuration.deferred_trx_expiration_window);

         trx_size = gtx.set( trx );

         if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
            dm_logger->on_send_deferred(deep_mind_handler::operation_qualifier::modify, gtx);
            dm_logger->on_ram_trace(RAM_EVENT_ID("${id}", ("id", gtx.id)), "deferred_trx", "update", "deferred_trx_add");
         }
      } );
   } else {
      db.create<generated_transaction_object>( [&]( auto& gtx ) {
         gtx.trx_id      = trx.id();
         gtx.sender      = receiver;
         gtx.sender_id   = sender_id;
         gtx.payer       = payer;
         gtx.published   = control.pending_block_time();
         gtx.delay_until = gtx.published + delay;
         gtx.expiration  = gtx.delay_until + fc::seconds(control.get_global_properties().configuration.deferred_trx_expiration_window);

         trx_size = gtx.set( trx );

         if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
            dm_logger->on_send_deferred(deep_mind_handler::operation_qualifier::none, gtx);
            dm_logger->on_ram_trace(RAM_EVENT_ID("${id}", ("id", gtx.id)), "deferred_trx", "add", "deferred_trx_add");
         }
      } );
   }

   EOS_ASSERT( ram_restrictions_activated
               || control.is_ram_billing_in_notify_allowed()
               || (receiver == act->account) || (receiver == payer) || privileged,
               subjective_block_production_exception,
               "Cannot charge RAM to other accounts during notify."
   );
   add_ram_usage( payer, (config::billable_size_v<generated_transaction_object> + trx_size) );
}

bool apply_context::cancel_deferred_transaction( const uint128_t& sender_id, account_name sender ) {
   // no-op after DISABLE_DEFERRED_TRXS_STAGE_1 is activated
   if( control.is_builtin_activated( builtin_protocol_feature_t::disable_deferred_trxs_stage_1 ) ) {
      return false;
   }

   EOS_ASSERT( !trx_context.is_read_only(), transaction_exception, "cannot cancel a deferred transaction from within a readonly transaction" );
   auto& generated_transaction_idx = db.get_mutable_index<generated_transaction_multi_index>();
   const auto* gto = db.find<generated_transaction_object,by_sender_id>(boost::make_tuple(sender, sender_id));
   if ( gto ) {
      if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
         dm_logger->on_cancel_deferred(deep_mind_handler::operation_qualifier::none, *gto);
         dm_logger->on_ram_trace(RAM_EVENT_ID("${id}", ("id", gto->id)), "deferred_trx", "cancel", "deferred_trx_cancel");
      }

      add_ram_usage( gto->payer, -(config::billable_size_v<generated_transaction_object> + gto->packed_trx.size()) );
      generated_transaction_idx.remove(*gto);
   }
   return gto;
}

uint32_t apply_context::schedule_action( uint32_t ordinal_of_action_to_schedule, account_name receiver, bool context_free )
{
   uint32_t scheduled_action_ordinal = trx_context.schedule_action( ordinal_of_action_to_schedule,
                                                                    receiver, context_free,
                                                                    action_ordinal, first_receiver_action_ordinal );

   act = &trx_context.get_action_trace( action_ordinal ).act;
   return scheduled_action_ordinal;
}

uint32_t apply_context::schedule_action( action&& act_to_schedule, account_name receiver, bool context_free )
{
   uint32_t scheduled_action_ordinal = trx_context.schedule_action( std::move(act_to_schedule),
                                                                    receiver, context_free,
                                                                    action_ordinal, first_receiver_action_ordinal );

   act = &trx_context.get_action_trace( action_ordinal ).act;
   return scheduled_action_ordinal;
}

const table_id_object* apply_context::find_table( name code, name scope, name table ) {
   return db.find<table_id_object, by_code_scope_table>(boost::make_tuple(code, scope, table));
}

const table_id_object& apply_context::find_or_create_table( name code, name scope, name table, const account_name &payer ) {
   const auto* existing_tid =  db.find<table_id_object, by_code_scope_table>(boost::make_tuple(code, scope, table));
   if (existing_tid != nullptr) {
      return *existing_tid;
   }

   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
      std::string event_id = RAM_EVENT_ID("${code}:${scope}:${table}",
         ("code", code)
         ("scope", scope)
         ("table", table)
      );
      dm_logger->on_ram_trace(std::move(event_id), "table", "add", "create_table");
   }

   update_db_usage(payer, config::billable_size_v<table_id_object>);

   return db.create<table_id_object>([&](table_id_object &t_id){
      t_id.code = code;
      t_id.scope = scope;
      t_id.table = table;
      t_id.payer = payer;

      if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
         dm_logger->on_create_table(t_id);
      }
   });
}

void apply_context::remove_table( const table_id_object& tid ) {
   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
      std::string event_id = RAM_EVENT_ID("${code}:${scope}:${table}",
         ("code", tid.code)
         ("scope", tid.scope)
         ("table", tid.table)
      );
      dm_logger->on_ram_trace(std::move(event_id), "table", "remove", "remove_table");
   }

   update_db_usage(tid.payer, - config::billable_size_v<table_id_object>);

   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
      dm_logger->on_remove_table(tid);
   }

   db.remove(tid);
}

vector<account_name> apply_context::get_active_producers() const {
   const auto& ap = control.active_producers();
   vector<account_name> accounts; accounts.reserve( ap.producers.size() );

   for(const auto& producer : ap.producers )
      accounts.push_back(producer.producer_name);

   return accounts;
}

void apply_context::update_db_usage( const account_name& payer, int64_t delta ) {
   if( delta > 0 ) {
      if( !(privileged || payer == account_name(receiver)
               || control.is_builtin_activated( builtin_protocol_feature_t::ram_restrictions ) ) )
      {
         EOS_ASSERT( control.is_ram_billing_in_notify_allowed() || (receiver == act->account),
                     subjective_block_production_exception, "Cannot charge RAM to other accounts during notify." );
         require_authorization( payer );
      }
   }
   add_ram_usage(payer, delta);
}


int apply_context::get_action( uint32_t type, uint32_t index, char* buffer, size_t buffer_size )const
{
   const auto& trx = trx_context.packed_trx.get_transaction();
   const action* act_ptr = nullptr;

   if( type == 0 ) {
      if( index >= trx.context_free_actions.size() )
         return -1;
      act_ptr = &trx.context_free_actions[index];
   }
   else if( type == 1 ) {
      if( index >= trx.actions.size() )
         return -1;
      act_ptr = &trx.actions[index];
   }

   EOS_ASSERT(act_ptr, action_not_found_exception, "action is not found" );

   auto ps = fc::raw::pack_size( *act_ptr );
   if( ps <= buffer_size ) {
      fc::datastream<char*> ds(buffer, buffer_size);
      fc::raw::pack( ds, *act_ptr );
   }
   return ps;
}

int apply_context::get_context_free_data( uint32_t index, char* buffer, size_t buffer_size )const
{
   const auto& trx = trx_context.packed_trx.get_signed_transaction();

   if( index >= trx.context_free_data.size() ) return -1;

   auto s = trx.context_free_data[index].size();
   if( buffer_size == 0 ) return s;

   auto copy_size = std::min( buffer_size, s );
   memcpy( buffer, trx.context_free_data[index].data(), copy_size );

   return copy_size;
}

int apply_context::db_store_i64( name scope, name table, const account_name& payer, uint64_t id, const char* buffer, size_t buffer_size ) {
   EOS_ASSERT( !trx_context.is_read_only(), table_operation_not_permitted, "cannot store a db record when executing a readonly transaction" );
   return db_store_i64( receiver, scope, table, payer, id, buffer, buffer_size);
}

int apply_context::db_store_i64( name code, name scope, name table, const account_name& payer, uint64_t id, const char* buffer, size_t buffer_size ) {
//   require_write_lock( scope );
   EOS_ASSERT( !trx_context.is_read_only(), table_operation_not_permitted, "cannot store a db record when executing a readonly transaction" );
   const auto& tab = find_or_create_table( code, scope, table, payer );
   auto tableid = tab.id;

   EOS_ASSERT( payer != account_name(), invalid_table_payer, "must specify a valid account to pay for new record" );

   const auto& obj = db.create<key_value_object>( [&]( auto& o ) {
      o.t_id        = tableid;
      o.primary_key = id;
      o.value.assign( buffer, buffer_size );
      o.payer       = payer;
   });

   db.modify( tab, [&]( auto& t ) {
     ++t.count;
   });

   int64_t billable_size = (int64_t)(buffer_size + config::billable_size_v<key_value_object>);

   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
      std::string event_id = RAM_EVENT_ID("${table_code}:${scope}:${table_name}:${primkey}",
         ("table_code", tab.code)
         ("scope", tab.scope)
         ("table_name", tab.table)
         ("primkey", name(obj.primary_key))
      );
      dm_logger->on_ram_trace(std::move(event_id), "table_row", "add", "primary_index_add");
   }

   update_db_usage( payer, billable_size);

   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
      dm_logger->on_db_store_i64(tab, obj);
   }

   keyval_cache.cache_table( tab );
   return keyval_cache.add( obj );
}

void apply_context::db_update_i64( int iterator, account_name payer, const char* buffer, size_t buffer_size ) {
   EOS_ASSERT( !trx_context.is_read_only(), table_operation_not_permitted, "cannot update a db record when executing a readonly transaction" );
   const key_value_object& obj = keyval_cache.get( iterator );

   const auto& table_obj = keyval_cache.get_table( obj.t_id );
   EOS_ASSERT( table_obj.code == receiver, table_access_violation, "db access violation" );

//   require_write_lock( table_obj.scope );

   const int64_t overhead = config::billable_size_v<key_value_object>;
   int64_t old_size = (int64_t)(obj.value.size() + overhead);
   int64_t new_size = (int64_t)(buffer_size + overhead);

   if( payer == account_name() ) payer = obj.payer;

   std::string event_id;
   if (control.get_deep_mind_logger(trx_context.is_transient()) != nullptr) {
      event_id = RAM_EVENT_ID("${table_code}:${scope}:${table_name}:${primkey}",
         ("table_code", table_obj.code)
         ("scope", table_obj.scope)
         ("table_name", table_obj.table)
         ("primkey", name(obj.primary_key))
      );
   }

   if( account_name(obj.payer) != payer ) {
      // refund the existing payer
      if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient()))
      {
         dm_logger->on_ram_trace(std::string(event_id), "table_row", "remove", "primary_index_update_remove_old_payer");
      }
      update_db_usage( obj.payer,  -(old_size) );
      // charge the new payer
      if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient()))
      {
         dm_logger->on_ram_trace(std::move(event_id), "table_row", "add", "primary_index_update_add_new_payer");
      }
      update_db_usage( payer,  (new_size));
   } else if(old_size != new_size) {
      // charge/refund the existing payer the difference
      if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient()))
      {
         dm_logger->on_ram_trace(std::move(event_id) , "table_row", "update", "primary_index_update");
      }
      update_db_usage( obj.payer, new_size - old_size);
   }

   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
      dm_logger->on_db_update_i64(table_obj, obj, payer, buffer, buffer_size);
   }

   db.modify( obj, [&]( auto& o ) {
     o.value.assign( buffer, buffer_size );
     o.payer = payer;
   });

#if defined(EOSIO_USE_PSITRI)
   // Mirror to chain_psitri *after* every chainbase assertion has
   // passed and the modify has committed. If anything above threw
   // (read-only trx, access violation), we never reach here so psitri
   // doesn't get an orphaned write.
   const bool ok = psitri_glue::shadow_update_i64(control.mutable_psitri_db(),
       table_obj.code.to_uint64_t(),
       table_obj.scope.to_uint64_t(),
       table_obj.table.to_uint64_t(),
       payer.to_uint64_t(),
       obj.primary_key,
       std::string_view(buffer, buffer_size));
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: db_update_i64 row not present in psitri");
#endif
}

void apply_context::db_remove_i64( int iterator ) {
   EOS_ASSERT( !trx_context.is_read_only(), table_operation_not_permitted, "cannot remove a db record when executing a readonly transaction" );
   const key_value_object& obj = keyval_cache.get( iterator );

   const auto& table_obj = keyval_cache.get_table( obj.t_id );
   EOS_ASSERT( table_obj.code == receiver, table_access_violation, "db access violation" );

//   require_write_lock( table_obj.scope );

   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
      std::string event_id = RAM_EVENT_ID("${table_code}:${scope}:${table_name}:${primkey}",
         ("table_code", table_obj.code)
         ("scope", table_obj.scope)
         ("table_name", table_obj.table)
         ("primkey", name(obj.primary_key))
      );
      dm_logger->on_ram_trace(std::move(event_id), "table_row", "remove", "primary_index_remove");
   }

   update_db_usage( obj.payer,  -(obj.value.size() + config::billable_size_v<key_value_object>) );

   if (auto dm_logger = control.get_deep_mind_logger(trx_context.is_transient())) {
      dm_logger->on_db_remove_i64(table_obj, obj);
   }

#if defined(EOSIO_USE_PSITRI)
   // Capture identity before chainbase deletes the row, mirror after
   // chainbase commits the delete (so a thrown assert above means we
   // never touch psitri).
   const auto psitri_code    = table_obj.code.to_uint64_t();
   const auto psitri_scope   = table_obj.scope.to_uint64_t();
   const auto psitri_table   = table_obj.table.to_uint64_t();
   const auto psitri_primary = obj.primary_key;
#endif

   db.modify( table_obj, [&]( auto& t ) {
      --t.count;
   });
   db.remove( obj );

   if (table_obj.count == 0) {
      remove_table(table_obj);
   }

   keyval_cache.remove( iterator );

#if defined(EOSIO_USE_PSITRI)
   const bool ok = psitri_glue::shadow_remove_i64(control.mutable_psitri_db(),
       psitri_code, psitri_scope, psitri_table, psitri_primary);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: db_remove_i64 row not present in psitri");
#endif
}

int apply_context::db_get_i64( int iterator, char* buffer, size_t buffer_size ) {
   const key_value_object& obj = keyval_cache.get( iterator );

   auto s = obj.value.size();
   if( buffer_size == 0 ) return s;

   auto copy_size = std::min( buffer_size, s );
   memcpy( buffer, obj.value.data(), copy_size );

   return copy_size;
}

int apply_context::db_next_i64( int iterator, uint64_t& primary ) {
   if( iterator < -1 ) return -1; // cannot increment past end iterator of table

   const auto& obj = keyval_cache.get( iterator ); // Check for iterator != -1 happens in this call
   const auto& idx = db.get_index<key_value_index, by_scope_primary>();

   auto itr = idx.iterator_to( obj );
   ++itr;

   if( itr == idx.end() || itr->t_id != obj.t_id ) return keyval_cache.get_end_iterator_by_table_id(obj.t_id);

   primary = itr->primary_key;
   return keyval_cache.add( *itr );
}

int apply_context::db_previous_i64( int iterator, uint64_t& primary ) {
   const auto& idx = db.get_index<key_value_index, by_scope_primary>();

   if( iterator < -1 ) // is end iterator
   {
      auto tab = keyval_cache.find_table_by_end_iterator(iterator);
      EOS_ASSERT( tab, invalid_table_iterator, "not a valid end iterator" );

      auto itr = idx.upper_bound(tab->id);
      if( idx.begin() == idx.end() || itr == idx.begin() ) return -1; // Empty table

      --itr;

      if( itr->t_id != tab->id ) return -1; // Empty table

      primary = itr->primary_key;
      return keyval_cache.add(*itr);
   }

   const auto& obj = keyval_cache.get(iterator); // Check for iterator != -1 happens in this call

   auto itr = idx.iterator_to(obj);
   if( itr == idx.begin() ) return -1; // cannot decrement past beginning iterator of table

   --itr;

   if( itr->t_id != obj.t_id ) return -1; // cannot decrement past beginning iterator of table

   primary = itr->primary_key;
   return keyval_cache.add(*itr);
}

int apply_context::db_find_i64( name code, name scope, name table, uint64_t id ) {
   //require_read_lock( code, scope ); // redundant?

   const auto* tab = find_table( code, scope, table );
   if( !tab ) return -1;

   auto table_end_itr = keyval_cache.cache_table( *tab );

   const key_value_object* obj = db.find<key_value_object, by_scope_primary>( boost::make_tuple( tab->id, id ) );
   if( !obj ) return table_end_itr;

   return keyval_cache.add( *obj );
}

int apply_context::db_lowerbound_i64( name code, name scope, name table, uint64_t id ) {
   //require_read_lock( code, scope ); // redundant?

   const auto* tab = find_table( code, scope, table );
   if( !tab ) return -1;

   auto table_end_itr = keyval_cache.cache_table( *tab );

   const auto& idx = db.get_index<key_value_index, by_scope_primary>();
   auto itr = idx.lower_bound( boost::make_tuple( tab->id, id ) );
   if( itr == idx.end() ) return table_end_itr;
   if( itr->t_id != tab->id ) return table_end_itr;

   return keyval_cache.add( *itr );
}

int apply_context::db_upperbound_i64( name code, name scope, name table, uint64_t id ) {
   //require_read_lock( code, scope ); // redundant?

   const auto* tab = find_table( code, scope, table );
   if( !tab ) return -1;

   auto table_end_itr = keyval_cache.cache_table( *tab );

   const auto& idx = db.get_index<key_value_index, by_scope_primary>();
   auto itr = idx.upper_bound( boost::make_tuple( tab->id, id ) );
   if( itr == idx.end() ) return table_end_itr;
   if( itr->t_id != tab->id ) return table_end_itr;

   return keyval_cache.add( *itr );
}

int apply_context::db_end_i64( name code, name scope, name table ) {
   //require_read_lock( code, scope ); // redundant?

   const auto* tab = find_table( code, scope, table );
   if( !tab ) return -1;

   return keyval_cache.cache_table( *tab );
}

#if defined(EOSIO_USE_PSITRI)
// Helper: extract row identity (code/scope/table) from a chainbase
// iterator handle by walking through keyval_cache + the table_id_object.
namespace {
struct row_ident {
   uint64_t code;
   uint64_t scope;
   uint64_t table;
   uint64_t primary;
   uint64_t payer;
   std::size_t value_size;
   std::string_view value_view;
};
}

void apply_context::psitri_shadow_after_db_store_i64( name code, name scope, name table,
                                                      const account_name& payer,
                                                      uint64_t id,
                                                      const char* buffer, size_t size ) {
   psitri_glue::shadow_store_i64(control.mutable_psitri_db(),
       psitri_glue::primary_row_view{
           .code = code.to_uint64_t(),
           .scope = scope.to_uint64_t(),
           .table = table.to_uint64_t(),
           .payer = payer.to_uint64_t(),
           .primary = id,
           .value = std::string_view(buffer, size)
       });
}

void apply_context::psitri_shadow_after_db_update_i64( int iterator, const account_name& payer,
                                                       const char* buffer, size_t size ) {
   const key_value_object& obj = keyval_cache.get(iterator);
   const auto& tab = keyval_cache.get_table(obj.t_id);
   const account_name effective_payer = (payer == account_name()) ? account_name(obj.payer) : payer;
   const bool ok = psitri_glue::shadow_update_i64(control.mutable_psitri_db(),
       tab.code.to_uint64_t(),
       tab.scope.to_uint64_t(),
       tab.table.to_uint64_t(),
       effective_payer.to_uint64_t(),
       obj.primary_key,
       std::string_view(buffer, size));
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: db_update_i64 row not present in psitri");
}

void apply_context::psitri_shadow_before_db_remove_i64( int iterator ) {
   const key_value_object& obj = keyval_cache.get(iterator);
   const auto& tab = keyval_cache.get_table(obj.t_id);
   const bool ok = psitri_glue::shadow_remove_i64(control.mutable_psitri_db(),
       tab.code.to_uint64_t(),
       tab.scope.to_uint64_t(),
       tab.table.to_uint64_t(),
       obj.primary_key);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: db_remove_i64 row not present in psitri");
}

void apply_context::psitri_shadow_validate_db_get_i64( int iterator,
                                                       const char* buffer, int n_returned ) {
   if (n_returned <= 0) return;  // size-only query (buffer_size==0); no bytes to compare
   const key_value_object& obj = keyval_cache.get(iterator);
   const auto& tab = keyval_cache.get_table(obj.t_id);
   const bool ok = psitri_glue::shadow_compare_row(control.mutable_psitri_db(),
       tab.code.to_uint64_t(),
       tab.scope.to_uint64_t(),
       tab.table.to_uint64_t(),
       obj.primary_key,
       account_name(obj.payer).to_uint64_t(),
       std::string_view(buffer, static_cast<size_t>(n_returned)));
   if (!ok) {
      bool          psitri_present = false;
      std::uint64_t psitri_payer   = 0;
      std::string   psitri_value;
      psitri_glue::shadow_inspect_row(control.mutable_psitri_db(),
          tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
          obj.primary_key, psitri_present, psitri_payer, psitri_value);
      auto hex8 = [](const char* p, std::size_t n) {
         std::string s; for (std::size_t i = 0; i < std::min<std::size_t>(n, 64); ++i) {
            char b[4]; std::snprintf(b, sizeof(b), "%02x ", (unsigned)(unsigned char)p[i]);
            s += b; } return s; };
      std::fprintf(stderr,
                   "[psitri-shadow] db_get_i64 mismatch: code=%s scope=%s table=%s primary=%llu\n"
                   "  chainbase: payer=%s size=%d wasm-buf=[%s] obj.val=[%s]\n"
                   "  psitri:    present=%d payer=%llu size=%zu val=[%s]\n",
                   tab.code.to_string().c_str(), tab.scope.to_string().c_str(),
                   tab.table.to_string().c_str(), (unsigned long long)obj.primary_key,
                   account_name(obj.payer).to_string().c_str(), n_returned,
                   hex8(buffer, n_returned).c_str(),
                   hex8(obj.value.data(), obj.value.size()).c_str(),
                   (int)psitri_present, (unsigned long long)psitri_payer,
                   psitri_value.size(),
                   hex8(psitri_value.data(), psitri_value.size()).c_str());
      std::fflush(stderr);
   }
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: db_get_i64 value mismatch");
}

void apply_context::psitri_shadow_validate_db_find_i64( name code, name scope, name table,
                                                        uint64_t id, int chainbase_handle ) {
   const bool found_in_chainbase = (chainbase_handle >= 0);
   const bool ok = psitri_glue::shadow_compare_presence(control.mutable_psitri_db(),
       code.to_uint64_t(),
       scope.to_uint64_t(),
       table.to_uint64_t(),
       id,
       found_in_chainbase);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: db_find_i64 presence mismatch");
}

void apply_context::psitri_shadow_validate_table_exists( name code, name scope, name table,
                                                         int chainbase_handle ) {
   // chainbase returns -1 if the table_id_object doesn't exist; otherwise
   // the end iterator (< -1) for that table. Both branches we treat as
   // "table exists in chainbase" iff the handle is < -1.
   //
   // For psitri, "table exists" = at least one row with that prefix.
   // Use find_i64 with primary=0 and check the result: if -1, no table;
   // if end iterator, table exists but row doesn't (good); if positive,
   // row exists at primary 0 (also implies table exists).
   const bool table_in_chainbase = (chainbase_handle != -1);
   auto& h = control.mutable_psitri_db();
   // Probe with a primary value chosen to NOT pollute the iterator
   // cache with stale entries. find_i64 with primary=0 is fine — if
   // it returns -1, no table; otherwise table exists.
   //
   // We don't have a direct "does table exist" call exposed through
   // psitri_glue yet, so reuse shadow_compare_presence for any primary
   // value: match = chainbase has the row vs psitri has the row. For
   // non-existence checks of the WHOLE table, we'd need a new helper.
   //
   // For now, validate only that "table existed in chainbase" implies
   // SOME row exists in psitri at the same prefix. We do this lazily
   // by trying a known sentinel primary; if both miss, we know
   // chainbase saw "no table" because we can probe again.
   //
   // Conservative behavior: only assert when chainbase saw the table
   // exists; let "table doesn't exist" pass through (might be rare
   // case where first probe creates table on psitri side).
   if (!table_in_chainbase)
      return;
   // Probe: does psitri agree there's at least one row in the table?
   // We use shadow_compare_presence which reports whether the SPECIFIC
   // (code,scope,table,primary=0) row exists. If chainbase has the
   // table but the row at primary=0 isn't there in psitri either,
   // shadow_compare_presence(false→false) returns true (agreement).
   // That doesn't actually verify "table exists" — that needs a
   // different psitri probe. Skipping the strict check for now.
   (void)h;
   (void)code; (void)scope; (void)table;
}

// ── Secondary i64 (idx64) shadow validators ──────────────────────

void apply_context::psitri_shadow_after_idx64_store( int chainbase_handle ) {
   if (chainbase_handle < 0) return;  // chainbase shouldn't fail; no-op for safety
   const auto& obj = idx64.get_object(chainbase_handle);
   const auto& tab = idx64.get_table_for_iterator(chainbase_handle);
   psitri_glue::shadow_idx64_store(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       account_name(obj.payer).to_uint64_t(), obj.primary_key, obj.secondary_key);
}

void apply_context::psitri_shadow_after_idx64_update( int chainbase_handle,
                                                      account_name payer,
                                                      uint64_t secondary ) {
   const auto& obj = idx64.get_object(chainbase_handle);
   const auto& tab = idx64.get_table_for_iterator(chainbase_handle);
   const account_name effective_payer = (payer == account_name())
       ? account_name(obj.payer) : payer;
   const bool ok = psitri_glue::shadow_idx64_update(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       effective_payer.to_uint64_t(), obj.primary_key, secondary);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: idx64.update row not present in psitri");
}

void apply_context::psitri_shadow_before_idx64_remove( int chainbase_handle ) {
   const auto& obj = idx64.get_object(chainbase_handle);
   const auto& tab = idx64.get_table_for_iterator(chainbase_handle);
   const bool ok = psitri_glue::shadow_idx64_remove(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: idx64.remove row not present in psitri");
}

void apply_context::psitri_shadow_validate_idx64_find_secondary(
       name code, name scope, name table,
       uint64_t secondary,
       int chainbase_handle, uint64_t out_primary ) {
   // chainbase returns: -1 if table missing; end_iter (< -1) if no match;
   // >= 0 if row found. For secondary matches, the output primary is set
   // when found.
   const bool found = (chainbase_handle >= 0);
   if (chainbase_handle == -1) return;  // table missing — psitri may also; skip strict check
   const bool ok = psitri_glue::shadow_compare_idx64_find_secondary(control.mutable_psitri_db(),
       code.to_uint64_t(), scope.to_uint64_t(), table.to_uint64_t(),
       secondary, found, out_primary);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: idx64.find_secondary mismatch");
}

void apply_context::psitri_shadow_validate_idx64_find_primary(
       name code, name scope, name table,
       uint64_t primary,
       int chainbase_handle, uint64_t out_secondary ) {
   const bool found = (chainbase_handle >= 0);
   if (chainbase_handle == -1) return;
   const bool ok = psitri_glue::shadow_compare_idx64_find_primary(control.mutable_psitri_db(),
       code.to_uint64_t(), scope.to_uint64_t(), table.to_uint64_t(),
       primary, found, out_secondary);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: idx64.find_primary mismatch");
}

// ── idx128 ──────────────────────────────────────────────────────

void apply_context::psitri_shadow_after_idx128_store( int chainbase_handle ) {
   if (chainbase_handle < 0) return;
   const auto& obj = idx128.get_object(chainbase_handle);
   const auto& tab = idx128.get_table_for_iterator(chainbase_handle);
   psitri_glue::shadow_idx128_store(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       account_name(obj.payer).to_uint64_t(), obj.primary_key, &obj.secondary_key);
}
void apply_context::psitri_shadow_after_idx128_update( int chainbase_handle, account_name payer, const void* sec_16 ) {
   const auto& obj = idx128.get_object(chainbase_handle);
   const auto& tab = idx128.get_table_for_iterator(chainbase_handle);
   const account_name effective_payer = (payer == account_name()) ? account_name(obj.payer) : payer;
   const bool ok = psitri_glue::shadow_idx128_update(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       effective_payer.to_uint64_t(), obj.primary_key, sec_16);
   EOS_ASSERT(ok, table_operation_not_permitted, "psitri shadow divergence: idx128.update");
}
void apply_context::psitri_shadow_before_idx128_remove( int chainbase_handle ) {
   const auto& obj = idx128.get_object(chainbase_handle);
   const auto& tab = idx128.get_table_for_iterator(chainbase_handle);
   const bool ok = psitri_glue::shadow_idx128_remove(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key);
   EOS_ASSERT(ok, table_operation_not_permitted, "psitri shadow divergence: idx128.remove");
}

// ── idx256 ──────────────────────────────────────────────────────

void apply_context::psitri_shadow_after_idx256_store( int chainbase_handle ) {
   if (chainbase_handle < 0) return;
   const auto& obj = idx256.get_object(chainbase_handle);
   const auto& tab = idx256.get_table_for_iterator(chainbase_handle);
   psitri_glue::shadow_idx256_store(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       account_name(obj.payer).to_uint64_t(), obj.primary_key, obj.secondary_key.data());
}
void apply_context::psitri_shadow_after_idx256_update( int chainbase_handle, account_name payer, const void* sec_32 ) {
   const auto& obj = idx256.get_object(chainbase_handle);
   const auto& tab = idx256.get_table_for_iterator(chainbase_handle);
   const account_name effective_payer = (payer == account_name()) ? account_name(obj.payer) : payer;
   const bool ok = psitri_glue::shadow_idx256_update(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       effective_payer.to_uint64_t(), obj.primary_key, sec_32);
   EOS_ASSERT(ok, table_operation_not_permitted, "psitri shadow divergence: idx256.update");
}
void apply_context::psitri_shadow_before_idx256_remove( int chainbase_handle ) {
   const auto& obj = idx256.get_object(chainbase_handle);
   const auto& tab = idx256.get_table_for_iterator(chainbase_handle);
   const bool ok = psitri_glue::shadow_idx256_remove(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key);
   EOS_ASSERT(ok, table_operation_not_permitted, "psitri shadow divergence: idx256.remove");
}

// ── idx_double ──────────────────────────────────────────────────

void apply_context::psitri_shadow_after_idx_double_store( int chainbase_handle ) {
   if (chainbase_handle < 0) return;
   const auto& obj = idx_double.get_object(chainbase_handle);
   const auto& tab = idx_double.get_table_for_iterator(chainbase_handle);
   psitri_glue::shadow_idx_double_store(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       account_name(obj.payer).to_uint64_t(), obj.primary_key, &obj.secondary_key);
}
void apply_context::psitri_shadow_after_idx_double_update( int chainbase_handle, account_name payer, const void* sec_8 ) {
   const auto& obj = idx_double.get_object(chainbase_handle);
   const auto& tab = idx_double.get_table_for_iterator(chainbase_handle);
   const account_name effective_payer = (payer == account_name()) ? account_name(obj.payer) : payer;
   const bool ok = psitri_glue::shadow_idx_double_update(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       effective_payer.to_uint64_t(), obj.primary_key, sec_8);
   EOS_ASSERT(ok, table_operation_not_permitted, "psitri shadow divergence: idx_double.update");
}
void apply_context::psitri_shadow_before_idx_double_remove( int chainbase_handle ) {
   const auto& obj = idx_double.get_object(chainbase_handle);
   const auto& tab = idx_double.get_table_for_iterator(chainbase_handle);
   const bool ok = psitri_glue::shadow_idx_double_remove(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key);
   EOS_ASSERT(ok, table_operation_not_permitted, "psitri shadow divergence: idx_double.remove");
}

// ── idx_long_double ─────────────────────────────────────────────

void apply_context::psitri_shadow_after_idx_ldouble_store( int chainbase_handle ) {
   if (chainbase_handle < 0) return;
   const auto& obj = idx_long_double.get_object(chainbase_handle);
   const auto& tab = idx_long_double.get_table_for_iterator(chainbase_handle);
   psitri_glue::shadow_idx_ldouble_store(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       account_name(obj.payer).to_uint64_t(), obj.primary_key, &obj.secondary_key);
}
void apply_context::psitri_shadow_after_idx_ldouble_update( int chainbase_handle, account_name payer, const void* sec_16 ) {
   const auto& obj = idx_long_double.get_object(chainbase_handle);
   const auto& tab = idx_long_double.get_table_for_iterator(chainbase_handle);
   const account_name effective_payer = (payer == account_name()) ? account_name(obj.payer) : payer;
   const bool ok = psitri_glue::shadow_idx_ldouble_update(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       effective_payer.to_uint64_t(), obj.primary_key, sec_16);
   EOS_ASSERT(ok, table_operation_not_permitted, "psitri shadow divergence: idx_long_double.update");
}
void apply_context::psitri_shadow_before_idx_ldouble_remove( int chainbase_handle ) {
   const auto& obj = idx_long_double.get_object(chainbase_handle);
   const auto& tab = idx_long_double.get_table_for_iterator(chainbase_handle);
   const bool ok = psitri_glue::shadow_idx_ldouble_remove(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key);
   EOS_ASSERT(ok, table_operation_not_permitted, "psitri shadow divergence: idx_long_double.remove");
}

// ── Position-validators (read intrinsics) ───────────────────────
//
// Each pulls the chainbase iterator's row identity and asserts
// chain_psitri has the same row with matching payer + secondary.
// Negative handles (table-not-found, end-iterators) skip the check
// for now — a dedicated psitri table-existence probe would close
// that gap.

void apply_context::psitri_shadow_validate_kv_at_iterator( int chainbase_handle ) {
   if (chainbase_handle < 0) return;
   const key_value_object& obj = keyval_cache.get(chainbase_handle);
   const auto& tab = keyval_cache.get_table(obj.t_id);
   const bool ok = psitri_glue::shadow_compare_row(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key,
       account_name(obj.payer).to_uint64_t(),
       std::string_view(obj.value.data(), obj.value.size()));
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: kv row at iterator");
}

void apply_context::psitri_shadow_validate_idx64_at_iterator( int chainbase_handle ) {
   if (chainbase_handle < 0) return;
   const auto& obj = idx64.get_object(chainbase_handle);
   const auto& tab = idx64.get_table_for_iterator(chainbase_handle);
   const bool ok = psitri_glue::shadow_compare_idx64_at(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key,
       account_name(obj.payer).to_uint64_t(),
       obj.secondary_key);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: idx64 row at iterator");
}

void apply_context::psitri_shadow_validate_idx128_at_iterator( int chainbase_handle ) {
   if (chainbase_handle < 0) return;
   const auto& obj = idx128.get_object(chainbase_handle);
   const auto& tab = idx128.get_table_for_iterator(chainbase_handle);
   const bool ok = psitri_glue::shadow_compare_idx128_at(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key,
       account_name(obj.payer).to_uint64_t(),
       &obj.secondary_key);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: idx128 row at iterator");
}

void apply_context::psitri_shadow_validate_idx256_at_iterator( int chainbase_handle ) {
   if (chainbase_handle < 0) return;
   const auto& obj = idx256.get_object(chainbase_handle);
   const auto& tab = idx256.get_table_for_iterator(chainbase_handle);
   const bool ok = psitri_glue::shadow_compare_idx256_at(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key,
       account_name(obj.payer).to_uint64_t(),
       obj.secondary_key.data());
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: idx256 row at iterator");
}

void apply_context::psitri_shadow_validate_idx_double_at_iterator( int chainbase_handle ) {
   if (chainbase_handle < 0) return;
   const auto& obj = idx_double.get_object(chainbase_handle);
   const auto& tab = idx_double.get_table_for_iterator(chainbase_handle);
   const bool ok = psitri_glue::shadow_compare_idx_double_at(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key,
       account_name(obj.payer).to_uint64_t(),
       &obj.secondary_key);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: idx_double row at iterator");
}

void apply_context::psitri_shadow_validate_idx_ldouble_at_iterator( int chainbase_handle ) {
   if (chainbase_handle < 0) return;
   const auto& obj = idx_long_double.get_object(chainbase_handle);
   const auto& tab = idx_long_double.get_table_for_iterator(chainbase_handle);
   const bool ok = psitri_glue::shadow_compare_idx_ldouble_at(control.mutable_psitri_db(),
       tab.code.to_uint64_t(), tab.scope.to_uint64_t(), tab.table.to_uint64_t(),
       obj.primary_key,
       account_name(obj.payer).to_uint64_t(),
       &obj.secondary_key);
   EOS_ASSERT(ok, table_operation_not_permitted,
              "psitri shadow divergence: idx_long_double row at iterator");
}
#endif  // EOSIO_USE_PSITRI

uint64_t apply_context::next_global_sequence() {
   const auto& p = control.get_dynamic_global_properties();
   if ( trx_context.is_read_only() ) {
      // To avoid confusion of duplicated global sequence number, hard code to be 0.
      return 0;
   } else {
      db.modify( p, [&]( auto& dgp ) {
         ++dgp.global_action_sequence;
      });
      return p.global_action_sequence;
   }
}

uint64_t apply_context::next_recv_sequence( const account_metadata_object& receiver_account ) {
   if ( trx_context.is_read_only() ) {
      // To avoid confusion of duplicated receive sequence number, hard code to be 0.
      return 0;
   } else {
      db.modify( receiver_account, [&]( auto& ra ) {
         ++ra.recv_sequence;
      });
      return receiver_account.recv_sequence;
   }
}
uint64_t apply_context::next_auth_sequence( account_name actor ) {
   const auto& amo = db.get<account_metadata_object,by_name>( actor );
   db.modify( amo, [&](auto& am ){
      ++am.auth_sequence;
   });
   return amo.auth_sequence;
}

void apply_context::add_ram_usage( account_name account, int64_t ram_delta ) {
   trx_context.add_ram_usage( account, ram_delta );

   auto p = _account_ram_deltas.emplace( account, ram_delta );
   if( !p.second ) {
      p.first->delta += ram_delta;
   }
}

action_name apply_context::get_sender() const {
   const action_trace& trace = trx_context.get_action_trace( action_ordinal );
   if (trace.creator_action_ordinal > 0) {
      const action_trace& creator_trace = trx_context.get_action_trace( trace.creator_action_ordinal );
      return creator_trace.receiver;
   }
   return action_name();
}

bool apply_context::is_eos_vm_oc_whitelisted() const {
   return receiver.prefix() == config::system_account_name || // "eosio"_n
          control.is_eos_vm_oc_whitelisted(receiver);
}

// Context             |    OC?
//-------------------------------------------------------------------------------
// Building block      | baseline, OC for whitelisted
// Applying block      | OC unless a producer, OC for whitelisted including producers
// Speculative API trx | baseline, OC for whitelisted
// Speculative P2P trx | baseline, OC for whitelisted
// Compute trx         | baseline, OC for whitelisted
// Read only trx       | OC
bool apply_context::should_use_eos_vm_oc()const {
   return is_eos_vm_oc_whitelisted() // all whitelisted accounts use OC always
          || (is_applying_block() && !control.is_producer_node()) // validating/applying block
          || trx_context.is_read_only();
}


} /// eosio::chain
