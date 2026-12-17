#include <voter.reward/voter.reward.hpp>
#include <eosio/system.hpp>
#ifdef ENABLE_CONTRACT_VERSION
#include <contract_version.hpp>
#endif//ENABLE_CONTRACT_VERSION


namespace flon {

#ifdef ENABLE_CONTRACT_VERSION
DEFINE_VERSION_CONTRACT_CLASS("voter.reward", voter_reward)
#endif//ENABLE_CONTRACT_VERSION

using namespace eosio;

static constexpr name ACTIVE_PERM       = "active"_n;

static bool has_system_producer(name producer) {
   return eosio::internal_use_do_not_use::db_find_i64(
      SYSTEM_CONTRACT.value, SYSTEM_CONTRACT.value, "producers"_n.value, producer.value) >= 0;
}


struct flon_token {
      void transfer( const name&    from,
                     const name&    to,
                     const asset&   quantity,
                     const string&  memo );
      using transfer_action = eosio::action_wrapper<"transfer"_n, &flon_token::transfer>;
};

#define TRANSFER_OUT(token_contract, to, quantity, memo)                            \
   flon_token::transfer_action(token_contract, {{get_self(), ACTIVE_PERM}})         \
      .send(get_self(), to, quantity, memo);


namespace db {

    template<typename table, typename Lambda>
    inline void set(table &tbl,  typename table::const_iterator& itr, const eosio::name& emplaced_payer,
                    const eosio::name& modified_payer, Lambda&& setter )
   {
        if (itr == tbl.end()) {
            tbl.emplace(emplaced_payer, [&]( auto& p ) {
               setter(p, true);
            });
        } else {
            tbl.modify(itr, modified_payer, [&]( auto& p ) {
               setter(p, false);
            });
        }
    }

    template<typename table, typename Lambda>
    inline void set(table &tbl,  typename table::const_iterator& itr, const eosio::name& emplaced_payer,
                    Lambda&& setter )
    {
      set(tbl, itr, emplaced_payer, eosio::same_payer, setter);
    }

}// namespace db

inline static int128_t calc_rewards_per_vote(const int128_t& old_rewards_per_vote, const asset& rewards, int64_t votes) {
   ASSERT(rewards.amount >= 0 && votes >= 0);
   int128_t  new_rewards_per_vote = old_rewards_per_vote;
   if (rewards.amount > 0 && votes > 0) {
      new_rewards_per_vote = old_rewards_per_vote + rewards.amount * HIGH_PRECISION / votes;
      CHECK(new_rewards_per_vote >= old_rewards_per_vote, "calculated rewards_per_vote overflow")
   }
   return new_rewards_per_vote;
}

 asset voter_reward::calc_voter_rewards(int64_t votes, const int128_t& rewards_per_vote) const {
   ASSERT(votes >= 0 && rewards_per_vote >= 0);
   CHECK(votes * rewards_per_vote >= rewards_per_vote, "calculated rewards overflow");
   int128_t rewards = votes * rewards_per_vote / HIGH_PRECISION;
   CHECK(rewards >= 0 && rewards <= std::numeric_limits<int64_t>::max(), "calculated rewards overflow");
   return asset((int64_t)rewards, core_symbol());
}

void voter_reward::init( const symbol& core_symbol ) {
   require_auth(SYSTEM_CONTRACT);
   CHECK(!_gstate.total_rewards.symbol.is_valid(), "reward contract has already been initialized")
   _gstate.total_rewards = asset(0, core_symbol);
   _global.set(_gstate, get_self());
}

void voter_reward::regproducer( const name& producer ) {
   check_init();

   require_auth(SYSTEM_CONTRACT);
   require_auth(producer);

   check(is_account(producer), "producer account not found");

   auto now = eosio::current_time_point();

   auto prod_itr = _producer_tbl.find(producer.value);
   db::set(_producer_tbl, prod_itr, producer, producer, [&]( auto& p, bool is_new ) {
      if (is_new) {
         p.owner =  producer;
         p.total_rewards = asset(0, core_symbol());
         p.allocating_rewards = asset(0, core_symbol());
         p.allocated_rewards = asset(0, core_symbol());
      }
      p.is_registered = true;
      p.update_at = now;
   });
}

void voter_reward::addvote( const name& voter, int64_t votes, uint64_t activation_epoch ) {
   check_init();
   change_vote(voter, votes, true /* is_adding */, activation_epoch);
}


void voter_reward::subvote( const name& voter, const int64_t votes, uint64_t activation_epoch ) {
   check_init();
   change_vote(voter, votes, false /* is_adding */, activation_epoch);
}

void voter_reward::voteproducer( const name& voter, const std::vector<name>& producers,
                                 uint64_t activation_epoch ) {
   check_init();

   require_auth( SYSTEM_CONTRACT );
   require_auth( voter );

   for( size_t i = 1; i < producers.size(); ++i ) {
      check( producers[i - 1] < producers[i], "producer votes must be uniqued and sorted" );
   }

   materialize_pending(voter);
   auto voter_itr = _voter_tbl.find(voter.value);
   check(voter_itr != _voter_tbl.end(), "voter info not found");

   auto pending_itr = _pending_vote_tbl.find(voter.value);
   const int64_t target_votes = pending_itr == _pending_vote_tbl.end()
                                  ? voter_itr->votes : pending_itr->votes;
   queue_vote_change(voter, target_votes, producers, activation_epoch);
}

std::vector<voter_reward::vote_allocation> voter_reward::equal_allocations(
      const std::vector<name>& producers, int64_t votes) const {
   std::vector<vote_allocation> result;
   if (producers.empty()) return result;
   const int64_t weight = votes / static_cast<int64_t>(producers.size());
   result.reserve(producers.size());
   for (const auto& producer : producers) result.push_back({producer, weight});
   return result;
}

std::vector<voter_reward::vote_allocation> voter_reward::target_allocations(
      const name& voter, const std::vector<name>& producers, int64_t votes,
      bool pending) const {
   if (pending) {
      auto itr = _pending_allocations_tbl.find(voter.value);
      if (itr != _pending_allocations_tbl.end()) return itr->allocations;
   } else {
      auto itr = _voter_allocations_tbl.find(voter.value);
      if (itr != _voter_allocations_tbl.end()) return itr->allocations;
   }
   return equal_allocations(producers, votes);
}

int64_t voter_reward::allocation_weight(
      const std::vector<vote_allocation>& allocations, const name& producer) const {
   auto itr = std::lower_bound(allocations.begin(), allocations.end(), producer,
      [](const vote_allocation& item, const name& value) { return item.producer < value; });
   return itr != allocations.end() && itr->producer == producer ? itr->votes : 0;
}

void voter_reward::votealloc(const name& voter,
                             const std::vector<vote_allocation>& allocations,
                             uint64_t activation_epoch) {
   check_init();
   require_auth(SYSTEM_CONTRACT);
   require_auth(voter);
   int64_t total = 0;
   std::vector<name> producers;
   producers.reserve(allocations.size());
   for (size_t i = 0; i < allocations.size(); ++i) {
      CHECK(allocations[i].votes > 0, "producer vote allocation must be positive")
      if (i > 0) CHECK(allocations[i - 1].producer < allocations[i].producer,
                       "producer vote allocations must be unique and sorted")
      CHECK(total <= std::numeric_limits<int64_t>::max() - allocations[i].votes,
            "producer vote allocation overflow")
      total += allocations[i].votes;
      producers.push_back(allocations[i].producer);
   }

   materialize_pending(voter);
   auto voter_itr = _voter_tbl.find(voter.value);
   CHECK(voter_itr != _voter_tbl.end(), "voter info not found")
   auto pending_itr = _pending_vote_tbl.find(voter.value);
   const bool has_pending = pending_itr != _pending_vote_tbl.end();
   const int64_t target_votes = has_pending ? pending_itr->votes : voter_itr->votes;
   CHECK(total == target_votes,
         "sum of producer vote allocations must equal voter locked FLON")
   std::vector<name> old_producers;
   if (has_pending) old_producers = pending_itr->producers;
   else for (const auto& item : voter_itr->producers) old_producers.push_back(item.first);
   const auto old_allocations = target_allocations(voter, old_producers, target_votes,
                                                   has_pending);
   update_pending_totals(old_allocations, allocations);

   if (pending_itr == _pending_vote_tbl.end()) {
      _pending_vote_tbl.emplace(voter, [&](auto& row) {
         row.owner = voter;
         row.votes = target_votes;
         row.producers = producers;
         row.activation_epoch = activation_epoch;
      });
   } else {
      _pending_vote_tbl.modify(pending_itr, voter, [&](auto& row) {
         row.producers = producers;
         row.activation_epoch = activation_epoch;
      });
   }
   auto allocation_itr = _pending_allocations_tbl.find(voter.value);
   if (allocation_itr == _pending_allocations_tbl.end()) {
      _pending_allocations_tbl.emplace(voter, [&](auto& row) {
         row.owner = voter;
         row.allocations = allocations;
         row.activation_epoch = activation_epoch;
      });
   } else {
      _pending_allocations_tbl.modify(allocation_itr, voter, [&](auto& row) {
         row.allocations = allocations;
         row.activation_epoch = activation_epoch;
      });
   }
}

void voter_reward::claimrewards(const name& caller, const name& voter, uint16_t max_steps) {
   check_init();
   require_auth(caller);
   CHECK(max_steps > 0 && max_steps <= 30, "max_steps must be between 1 and 30")
   claim_rewards(voter, max_steps);
}

void voter_reward::sealepoch(uint64_t epoch_id, uint16_t max_steps) {
   check_init();
   require_auth(SYSTEM_CONTRACT);
   CHECK(max_steps > 0 && max_steps <= 30, "max_steps must be between 1 and 30")

   auto epoch_state_value = _epoch_state_tbl.exists() ? _epoch_state_tbl.get() : epoch_state{};
   CHECK(epoch_id == epoch_state_value.next_epoch_to_close,
         "reward epochs must be sealed sequentially")

   auto seal = _seal_state_tbl.exists() ? _seal_state_tbl.get() : seal_state{epoch_id, 1, name{}};
   CHECK(seal.epoch_id == epoch_id, "another reward epoch is being sealed")
   uint16_t processed = 0;

   if (seal.phase == 1) {
      epoch_index::table checkpoint(get_self(), epoch_id + 1);
      auto producer_itr = seal.cursor.value
         ? _producer_tbl.upper_bound(seal.cursor.value) : _producer_tbl.begin();
      while (producer_itr != _producer_tbl.end() && processed < max_steps) {
         auto checkpoint_itr = checkpoint.find(producer_itr->owner.value);
         if (checkpoint_itr == checkpoint.end()) {
            checkpoint.emplace(get_self(), [&](auto& row) {
               row.producer = producer_itr->owner;
               row.rewards_per_vote = producer_itr->rewards_per_vote;
               row.votes = producer_itr->votes;
            });
         } else if (!checkpoint_itr->votes.has_value()) {
            checkpoint.modify(checkpoint_itr, same_payer, [&](auto& row) {
               row.votes = producer_itr->votes;
            });
         }
         seal.cursor = producer_itr->owner;
         ++producer_itr;
         ++processed;
      }
      if (producer_itr == _producer_tbl.end()) {
         seal.phase = 2;
         seal.cursor = name{};
      }
   }

   if (seal.phase == 2 && processed < max_steps) {
      auto delta_itr = seal.cursor.value
         ? _producer_delta_tbl.upper_bound(seal.cursor.value) : _producer_delta_tbl.begin();
      while (delta_itr != _producer_delta_tbl.end() && processed < max_steps) {
         if (has_system_producer(delta_itr->producer)) {
            auto prod_itr = _producer_tbl.find(delta_itr->producer.value);
            CHECK(prod_itr != _producer_tbl.end(), "producer not found")
            _producer_tbl.modify(prod_itr, same_payer, [&](auto& producer) {
               producer.votes += delta_itr->votes_delta;
               CHECK(producer.votes >= 0, "producer votes can not be negative")
            });
         }
         delta_itr = _producer_delta_tbl.erase(delta_itr);
         ++processed;
      }
      if (delta_itr == _producer_delta_tbl.end()) {
         seal.phase = 3;
         seal.cursor = name{};
      }
   }

   // Materialize every voter whose queued change becomes effective at this
   // boundary.  Previously this was deferred until that voter submitted a
   // later action (for example claimrewards), leaving the voter row and exact
   // allocation table stale even though the aggregate producer deltas had
   // already been applied.  Keep the scan bounded by max_steps so Epoch
   // sealing remains safe to advance from onblock.
   if (seal.phase == 3 && processed < max_steps) {
      auto pending_itr = seal.cursor.value
         ? _pending_vote_tbl.upper_bound(seal.cursor.value) : _pending_vote_tbl.begin();
      while (pending_itr != _pending_vote_tbl.end() && processed < max_steps) {
         const name voter = pending_itr->owner;
         const uint64_t activation_epoch = pending_itr->activation_epoch;
         seal.cursor = voter;
         ++pending_itr;
         if (activation_epoch <= epoch_id) materialize_pending(voter);
         ++processed;
      }
      if (pending_itr == _pending_vote_tbl.end()) {
         epoch_state_value.next_epoch_to_close += 1;
         _epoch_state_tbl.set(epoch_state_value, get_self());
         if (_seal_state_tbl.exists()) _seal_state_tbl.remove();
         return;
      }
   }

   _seal_state_tbl.set(seal, get_self());
}

void voter_reward::claim_rewards( const name& voter, uint16_t max_steps ) {
   materialize_pending(voter);
   auto voter_itr = _voter_tbl.find(voter.value);
   check(voter_itr != _voter_tbl.end(), "voter info not found");

   const auto pending = _pending_vote_tbl.find(voter.value);
   asset payout(0, core_symbol());
   _voter_tbl.modify(voter_itr, same_payer, [&]( auto& v) {
      if (voter_itr->votes > 0) {
         std::vector<name> producer_names;
         for (const auto& item : v.producers) producer_names.push_back(item.first);
         const auto exact_weights = target_allocations(voter, producer_names, v.votes, false);
         uint16_t processed = 0;
         const auto now = current_time_point();
         for (auto& position : v.producers) {
            auto prod_itr = _producer_tbl.find(position.first.value);
            CHECK(prod_itr != _producer_tbl.end(), "producer not found")
            CHECK(prod_itr->rewards_per_vote >= position.second.last_rewards_per_vote,
                  "last_rewards_per_vote invalid")
            auto claim_index = prod_itr->rewards_per_vote;
            if (pending != _pending_vote_tbl.end()) {
               epoch_index::table checkpoint(get_self(), pending->activation_epoch);
               const auto boundary = checkpoint.find(position.first.value);
               if (boundary != checkpoint.end()) {
                  claim_index = std::max(position.second.last_rewards_per_vote,
                                         std::min(claim_index, boundary->rewards_per_vote));
               }
            }
            const int128_t delta = claim_index - position.second.last_rewards_per_vote;
            const int64_t weight = allocation_weight(exact_weights, position.first);
            if (delta == 0 || weight == 0) {
               position.second.last_rewards_per_vote = claim_index;
               continue;
            }
            if (processed >= max_steps) break;
            const asset reward = calc_voter_rewards(weight, delta);
            _producer_tbl.modify(prod_itr, same_payer, [&](auto& producer) {
               CHECK(producer.allocating_rewards >= reward,
                     "producer allocating rewards insufficient")
               producer.allocating_rewards -= reward;
               producer.allocated_rewards += reward;
               producer.update_at = now;
            });
            position.second.last_rewards_per_vote = claim_index;
            v.unclaimed_rewards += reward;
            ++processed;
         }
      }
      check(v.unclaimed_rewards.amount > 0, "all rewards claimed");
      payout = v.unclaimed_rewards;
      v.claimed_rewards += payout;
      v.unclaimed_rewards.amount = 0;
      v.update_at = current_time_point();
   });

   TRANSFER_OUT(CORE_TOKEN, voter, payout, "voted rewards");
}

void voter_reward::claimfor(const name& claimer, const name& voter) {
   check_init();
   require_auth(claimer);
   claim_rewards(voter, 30);
}

void voter_reward::ontransfer(    const name &from,
                                 const name &to,
                                 const asset &quantity,
                                 const string &memo)
{
   if (get_first_receiver() == CORE_TOKEN && quantity.symbol == core_symbol() && from != get_self() && to == get_self()) {
      _gstate.total_rewards += quantity;
      _global.set(_gstate, get_self());

      // Parse producer name from memo (for rewards from flon system contract)
      // Or use 'from' if memo is empty (for direct transfers from producers)
      name producer_name;
      if (!memo.empty()) {
         producer_name = name(memo);
      } else {
         producer_name = from;
      }

      auto prod_itr = _producer_tbl.find(producer_name.value);
      check(prod_itr != _producer_tbl.end(), "producer not found");
      check(prod_itr->is_registered, "producer not registered");
      _producer_tbl.modify(prod_itr, same_payer, [&]( auto& p ) {
         p.total_rewards         += quantity;
         p.allocating_rewards   += quantity;
         p.rewards_per_vote      = calc_rewards_per_vote(p.rewards_per_vote, quantity, p.votes);
         p.update_at = eosio::current_time_point();
      });
   }
}

void voter_reward::materialize_pending(const name& voter) {
   auto pending_itr = _pending_vote_tbl.find(voter.value);
   if (pending_itr == _pending_vote_tbl.end()) return;

   auto state = _epoch_state_tbl.exists() ? _epoch_state_tbl.get() : epoch_state{};
   if (pending_itr->activation_epoch > state.next_epoch_to_close) return;

   auto voter_itr = _voter_tbl.find(voter.value);
   CHECK(voter_itr != _voter_tbl.end(), "voter info not found")
   epoch_index::table checkpoint(get_self(), pending_itr->activation_epoch);

   std::vector<name> current_producers;
   for (const auto& item : voter_itr->producers) current_producers.push_back(item.first);
   const auto old_allocations = target_allocations(voter, current_producers,
                                                   voter_itr->votes, false);
   auto producers = pending_itr->producers;
   producers.erase(std::remove_if(producers.begin(), producers.end(), [](name producer) {
      return !has_system_producer(producer);
   }), producers.end());
   auto allocations = target_allocations(voter, pending_itr->producers, pending_itr->votes, true);
   allocations.erase(std::remove_if(allocations.begin(), allocations.end(), [](const auto& entry) {
      return !has_system_producer(entry.producer);
   }), allocations.end());
   _voter_tbl.modify(voter_itr, same_payer, [&](auto& v) {
      auto previous_positions = v.producers;

      const int64_t old_weight = v.producers.empty()
                                   ? 0 : v.votes / static_cast<int64_t>(v.producers.size());
      for (auto& old_position : v.producers) {
         auto checkpoint_itr = checkpoint.find(old_position.first.value);
         CHECK(checkpoint_itr != checkpoint.end(), "missing reward epoch checkpoint")
         const int128_t delta = std::max<int128_t>(
            0, checkpoint_itr->rewards_per_vote - old_position.second.last_rewards_per_vote);
         const int64_t position_weight = allocation_weight(old_allocations,
                                                           old_position.first);
         if (position_weight > 0 && delta > 0) {
            auto reward = calc_voter_rewards(position_weight, delta);
            auto prod_itr = _producer_tbl.find(old_position.first.value);
            CHECK(prod_itr != _producer_tbl.end(), "producer not found")
            _producer_tbl.modify(prod_itr, same_payer, [&](auto& p) {
               CHECK(p.allocating_rewards >= reward, "producer allocating rewards insufficient")
               p.allocating_rewards -= reward;
               p.allocated_rewards += reward;
            });
            v.unclaimed_rewards += reward;
         }
      }

      v.votes = pending_itr->votes;
      v.producers.clear();
      for (const auto& producer : producers) {
         auto checkpoint_itr = checkpoint.find(producer.value);
         CHECK(checkpoint_itr != checkpoint.end(), "missing reward epoch checkpoint")
         const auto previous = previous_positions.find(producer);
         v.producers[producer].last_rewards_per_vote = previous == previous_positions.end()
            ? checkpoint_itr->rewards_per_vote
            : std::max(checkpoint_itr->rewards_per_vote, previous->second.last_rewards_per_vote);
      }
      v.update_at = current_time_point();
   });
   auto pending_allocation_itr = _pending_allocations_tbl.find(voter.value);
   auto active_allocation_itr = _voter_allocations_tbl.find(voter.value);
   if (pending_allocation_itr != _pending_allocations_tbl.end() || producers != pending_itr->producers) {
      if (active_allocation_itr == _voter_allocations_tbl.end()) {
         _voter_allocations_tbl.emplace(pending_allocation_itr == _pending_allocations_tbl.end() ? get_self() : voter, [&](auto& row) {
            row.owner = voter;
            row.allocations = allocations;
         });
      } else {
         _voter_allocations_tbl.modify(active_allocation_itr, same_payer, [&](auto& row) {
            row.allocations = allocations;
         });
      }
      if (pending_allocation_itr != _pending_allocations_tbl.end()) _pending_allocations_tbl.erase(pending_allocation_itr);
   } else if (active_allocation_itr != _voter_allocations_tbl.end()) {
      _voter_allocations_tbl.erase(active_allocation_itr);
   }
   _pending_vote_tbl.erase(pending_itr);
}

void voter_reward::update_pending_totals(const std::vector<name>& old_producers, int64_t old_votes,
                                         const std::vector<name>& new_producers, int64_t new_votes) {
   const int64_t old_weight = old_producers.empty()
                                ? 0 : old_votes / static_cast<int64_t>(old_producers.size());
   const int64_t new_weight = new_producers.empty()
                                ? 0 : new_votes / static_cast<int64_t>(new_producers.size());

   auto old_itr = old_producers.begin();
   auto new_itr = new_producers.begin();
   while (old_itr != old_producers.end() || new_itr != new_producers.end()) {
      name producer;
      int64_t delta = 0;
      if (new_itr == new_producers.end() ||
          (old_itr != old_producers.end() && *old_itr < *new_itr)) {
         producer = *old_itr++;
         delta = -old_weight;
      } else if (old_itr == old_producers.end() || *new_itr < *old_itr) {
         producer = *new_itr++;
         delta = new_weight;
      } else {
         producer = *old_itr++;
         ++new_itr;
         delta = new_weight - old_weight;
      }

      auto prod_itr = _producer_tbl.find(producer.value);
      CHECK(prod_itr != _producer_tbl.end(), "producer not found")
      auto delta_itr = _producer_delta_tbl.find(producer.value);
      if (delta_itr == _producer_delta_tbl.end()) {
         _producer_delta_tbl.emplace(get_self(), [&](auto& row) {
            row.producer = producer;
            row.votes_delta = delta;
         });
      } else {
         _producer_delta_tbl.modify(delta_itr, same_payer, [&](auto& row) {
            row.votes_delta += delta;
         });
      }
   }
}

void voter_reward::update_pending_totals(
      const std::vector<vote_allocation>& old_allocations,
      const std::vector<vote_allocation>& new_allocations) {
   auto old_itr = old_allocations.begin();
   auto new_itr = new_allocations.begin();
   while (old_itr != old_allocations.end() || new_itr != new_allocations.end()) {
      name producer;
      int64_t delta = 0;
      if (new_itr == new_allocations.end() ||
          (old_itr != old_allocations.end() && old_itr->producer < new_itr->producer)) {
         producer = old_itr->producer;
         delta = -old_itr->votes;
         ++old_itr;
      } else if (old_itr == old_allocations.end() || new_itr->producer < old_itr->producer) {
         producer = new_itr->producer;
         delta = new_itr->votes;
         ++new_itr;
      } else {
         producer = old_itr->producer;
         delta = new_itr->votes - old_itr->votes;
         ++old_itr;
         ++new_itr;
      }
      auto prod_itr = _producer_tbl.find(producer.value);
      CHECK(prod_itr != _producer_tbl.end(), "producer not found")
      auto delta_itr = _producer_delta_tbl.find(producer.value);
      if (delta_itr == _producer_delta_tbl.end()) {
         _producer_delta_tbl.emplace(get_self(), [&](auto& row) {
            row.producer = producer;
            row.votes_delta = delta;
         });
      } else {
         _producer_delta_tbl.modify(delta_itr, same_payer, [&](auto& row) {
            row.votes_delta += delta;
         });
      }
   }
}

void voter_reward::queue_vote_change(const name& voter, int64_t votes,
                                     const std::vector<name>& producers,
                                     uint64_t activation_epoch) {
   auto state = _epoch_state_tbl.exists() ? _epoch_state_tbl.get() : epoch_state{};
   CHECK(votes >= 0, "voter's votes can not be negative")

   auto voter_itr = _voter_tbl.find(voter.value);
   CHECK(voter_itr != _voter_tbl.end(), "voter info not found")

   if (activation_epoch == 0) {
      const int64_t old_weight = voter_itr->producers.empty()
                                   ? 0 : voter_itr->votes / static_cast<int64_t>(voter_itr->producers.size());
      const int64_t new_weight = producers.empty()
                                   ? 0 : votes / static_cast<int64_t>(producers.size());
      _voter_tbl.modify(voter_itr, voter, [&](auto& v) {
         allocate_producer_rewards(v.producers, old_weight, -old_weight, voter,
                                   v.unclaimed_rewards);
         v.producers.clear();
         for (const auto& producer : producers) {
            voted_producer_map added;
            added[producer] = {};
            allocate_producer_rewards(added, 0, new_weight, voter, v.unclaimed_rewards);
            v.producers.emplace(*added.begin());
         }
         v.votes = votes;
         v.update_at = current_time_point();
      });
      return;
   }

   CHECK(activation_epoch == state.next_epoch_to_close + 1,
         "vote change must activate in the next reward epoch")

   auto pending_itr = _pending_vote_tbl.find(voter.value);

   std::vector<name> old_producers;
   int64_t old_votes = 0;
   const bool had_pending = pending_itr != _pending_vote_tbl.end();
   if (pending_itr != _pending_vote_tbl.end()) {
      old_producers = pending_itr->producers;
      old_votes = pending_itr->votes;
   } else {
      old_votes = voter_itr->votes;
      for (const auto& item : voter_itr->producers) old_producers.push_back(item.first);
   }
   const auto old_allocations = target_allocations(voter, old_producers, old_votes,
                                                   had_pending);
   const auto new_allocations = equal_allocations(producers, votes);
   update_pending_totals(old_allocations, new_allocations);
   auto pending_allocation_itr = _pending_allocations_tbl.find(voter.value);
   if (pending_allocation_itr != _pending_allocations_tbl.end()) {
      _pending_allocations_tbl.erase(pending_allocation_itr);
   }

   if (pending_itr == _pending_vote_tbl.end()) {
      _pending_vote_tbl.emplace(voter, [&](auto& row) {
         row.owner = voter;
         row.votes = votes;
         row.producers = producers;
         row.activation_epoch = activation_epoch;
      });
   } else {
      _pending_vote_tbl.modify(pending_itr, voter, [&](auto& row) {
         row.votes = votes;
         row.producers = producers;
         row.activation_epoch = activation_epoch;
      });
   }
}

void voter_reward::change_vote(const name& voter, int64_t votes, bool is_adding,
                               uint64_t activation_epoch) {
   require_auth( SYSTEM_CONTRACT );
   require_auth( voter );

   CHECK(votes > 0, "votes must be positive")

   materialize_pending(voter);
   auto voter_itr = _voter_tbl.find(voter.value);
   if (voter_itr == _voter_tbl.end()) {
      _voter_tbl.emplace(voter, [&](auto& v) {
         v.owner = voter;
         v.unclaimed_rewards = asset(0, core_symbol());
         v.claimed_rewards = asset(0, core_symbol());
      });
      voter_itr = _voter_tbl.find(voter.value);
   }

   auto pending_itr = _pending_vote_tbl.find(voter.value);
   const int64_t base_votes = pending_itr == _pending_vote_tbl.end()
                                ? voter_itr->votes : pending_itr->votes;
   std::vector<name> target_producers;
   if (pending_itr != _pending_vote_tbl.end()) {
      target_producers = pending_itr->producers;
   } else {
      for (const auto& item : voter_itr->producers) target_producers.push_back(item.first);
   }

   const int64_t target_votes = is_adding ? base_votes + votes : base_votes - votes;
   CHECK(target_votes >= 0, "voter's votes insufficent")
   queue_vote_change(voter, target_votes, target_producers, activation_epoch);
}

void voter_reward::allocate_producer_rewards(voted_producer_map& producers, int64_t weight_old,
                                                                                    int64_t weight_delta, const name& new_payer, asset &allocated_rewards_out,
                                                                                    const std::vector<vote_allocation>* exact_weights)
{

   auto now = eosio::current_time_point();
   for ( auto& voted_prod : producers) {
      const auto& prod_name = voted_prod.first;
      const int64_t producer_weight = exact_weights
                                        ? allocation_weight(*exact_weights, prod_name)
                                        : weight_old;
      auto& last_rewards_per_vote = voted_prod.second.last_rewards_per_vote; // will be updated below
      auto prod_itr = _producer_tbl.find(prod_name.value);
      db::set(_producer_tbl, prod_itr, new_payer, same_payer, [&]( auto& p, bool is_new ) {
         if (is_new) {
            p.owner = prod_name;
            p.total_rewards = asset(0, core_symbol());
            p.allocating_rewards = asset(0, core_symbol());
            p.allocated_rewards = asset(0, core_symbol());
         }

         CHECK(p.rewards_per_vote >= last_rewards_per_vote, "last_rewards_per_vote invalid");
         int128_t rewards_per_vote_delta = p.rewards_per_vote - last_rewards_per_vote;
         if (rewards_per_vote_delta > 0 && producer_weight > 0) {
            ASSERT(producer_weight <= p.votes)
            asset new_rewards = calc_voter_rewards(producer_weight, rewards_per_vote_delta);
            CHECK(p.allocating_rewards >= new_rewards, "producer allocating rewards insufficient");
            p.allocating_rewards -= new_rewards;
            p.allocated_rewards += new_rewards;

            ASSERT(p.total_rewards == p.allocating_rewards + p.allocated_rewards)

            allocated_rewards_out += new_rewards; // update allocated_rewards for voter
         }

         p.votes += weight_delta;
         CHECK(p.votes >= 0, "producer votes can not be negative")
         p.update_at = now;

         last_rewards_per_vote = p.rewards_per_vote; // update for voted_prod
      });
   }
}

void voter_reward::check_init() const {
   CHECK( _gstate.total_rewards.symbol.is_valid(), "reward contract has not been initialized" )
}

const symbol& voter_reward::core_symbol() const {
   return _gstate.total_rewards.symbol;
}

} /// namespace flon
