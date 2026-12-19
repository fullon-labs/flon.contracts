#include <boost/test/unit_test.hpp>
#include <eosio/chain/contract_table_objects.hpp>
#include "flon.system_tester.hpp"
using namespace eosio_system;

struct window_fixture : eosio_system_tester {
   const name sys = config::system_account_name, a = "producer1111"_n,
              b = "producer2222"_n, c = "producer3333"_n;
   auto config_args(unsigned minimum, unsigned length=6) {
      return mvo()("rules", mvo()("min_samples",minimum)("max_epochs",length)
         ("streak_limit",12)("qualified_bp",9900)("warning_bp",9500)("suspend_bp",9000));
   }
   void start() {
      setup_producer_accounts({a,b,c});
      for(auto n:{a,b,c}) BOOST_REQUIRE_EQUAL(success(),regproducer(n));
      BOOST_REQUIRE_EQUAL(success(),setprodcfg());
      produce_block(fc::seconds(3));
   }
   // Seed identical slot summaries on both controllers. Real onblock executes
   // selection, incremental classification, reward factor and cursor updates.
   void put(name table, name scope, name key, const char* type, const variant_object& obj) {
      auto bytes=abi_ser.variant_to_binary(type,obj,abi_serializer::create_yield_function(abi_serializer_max_time));
      if(control->is_building_block()) control->abort_block();
      for(auto* node:{control.get(),validating_node.get()}) {
         auto& db=node->mutable_db();
         auto tid=db.find<table_id_object,by_code_scope_table>(boost::make_tuple(sys,scope,table));
         if(!tid) tid=&db.create<table_id_object>([&](auto& t){
            t.code=sys;t.scope=scope;t.table=table;t.payer=sys;
         });
         auto row=db.find<key_value_object,by_scope_primary>(boost::make_tuple(tid->id,key.to_uint64_t()));
         auto write=[&](auto& r){ r.value.assign(bytes.data(),bytes.size()); };
         if(row) db.modify(*row,write);
         else {
            db.create<key_value_object>([&](auto& r){
               r.t_id=tid->id;r.primary_key=key.to_uint64_t();r.payer=sys;write(r);
            });
            db.modify(*tid,[](auto& t){++t.count;});
         }
      }
   }
   void sample(int e,name n,int produced,int missed=0,bool complete=true) {
      put("epochstats"_n,sys,name(e),"epoch_performance",mvo()
         ("epoch_id",e)("start_slot",0)("end_slot",0)("schedule_hash",std::string(64,'0'))
         ("complete_sample",complete)("active_bp_count",0)("failed_bp_count",0)
         ("network_incident",false)("closed",false));
      put("bpstats"_n,name(e),n,"bp_performance",mvo()("producer",n)("epoch_id",e)
         ("expected_blocks",produced+missed)("produced_blocks",produced)("missed_blocks",missed)
         ("longest_missed_streak",missed)("trailing_missed_streak",missed)
         ("status",0)("warning_count",0)("idle_skipped_blocks",120));
   }
   void seal(int e) {
      produce_block(fc::hours(1));produce_blocks(35);
      auto raw=get_row_by_account(sys,sys,"rewardepoch"_n,"rewardepoch"_n);
      BOOST_REQUIRE(!raw.empty());
      BOOST_REQUIRE_EQUAL(fc::raw::unpack<uint64_t>(raw),e+1);
   }
   auto read(name table,name scope,name k,const char* type) {
      auto raw=get_row_by_account(sys,scope,table,k);
      BOOST_REQUIRE_MESSAGE(!raw.empty(),table.to_string());
      return abi_ser.binary_to_variant(type,raw,abi_serializer::create_yield_function(abi_serializer_max_time));
   }
   auto status(name n){return read("bpstatus"_n,sys,n,"producer_performance_state")["status"].as_uint64();}
   auto factor(int e,name n){return read("bpstats"_n,name(e),n,"bp_performance")["window_reward_bp"].as_uint64();}
   bool empty_window(name n){return get_row_by_account(sys,sys,"bpperfacc"_n,n).empty();}
};
BOOST_FIXTURE_TEST_CASE(bp_window_probation,window_fixture) try {
   start();
   put("bpstatus"_n,sys,a,"producer_performance_state",mvo()("producer",a)("status",7)
      ("warning_count",1)("suspended_until_epoch",0)("suspension_count",1)
      ("probation_started_epoch",0)("probation_missed_streak",0));
   sample(0,a,7);seal(0);
   BOOST_CHECK_EQUAL(status(a),7);BOOST_CHECK(!empty_window(a));
   sample(1,a,7);seal(1);
   BOOST_CHECK_EQUAL(status(a),1);BOOST_CHECK(empty_window(a));
   sample(2,a,3);seal(2);
   BOOST_CHECK_EQUAL(status(a),1);BOOST_CHECK(!empty_window(a));
   BOOST_REQUIRE_EQUAL(success(),push_action(a,"unregprod"_n,mvo()("producer",a)));
   BOOST_CHECK(empty_window(a));
} FC_LOG_AND_RETHROW()
BOOST_FIXTURE_TEST_CASE(bp_window_limits,window_fixture) try {
   auto denied=push_action("alice1111111"_n,"setbppfcfg"_n,config_args(14));
   BOOST_CHECK(denied.find("missing authority")!=std::string::npos);
   BOOST_CHECK_EQUAL(wasm_assert_msg("invalid sample minimum"),push_action(sys,"setbppfcfg"_n,config_args(0)));
   BOOST_CHECK_EQUAL(wasm_assert_msg("invalid window length"),push_action(sys,"setbppfcfg"_n,config_args(14,33)));
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setbppfcfg"_n,config_args(14,2)));
   start();
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setbppfcfg"_n,config_args(20,2)));
   sample(0,a,7);sample(0,b,3);seal(0);
   sample(1,a,7);sample(1,b,3);sample(1,c,14);seal(1);
   BOOST_CHECK_EQUAL(status(a),1);BOOST_CHECK(empty_window(a));
   BOOST_CHECK_EQUAL(status(b),5);BOOST_CHECK(empty_window(b));
   BOOST_CHECK(!empty_window(c));
   sample(2,a,0,0);seal(2);
   BOOST_CHECK(empty_window(a));BOOST_CHECK_EQUAL(status(a),1);
   sample(3,a,4);seal(3);BOOST_CHECK(empty_window(c));
} FC_LOG_AND_RETHROW()
BOOST_FIXTURE_TEST_CASE(bp_window_penalty,window_fixture) try {
   start();
   sample(0,a,6,1);sample(0,b,7);sample(0,c,7);seal(0);
   sample(1,a,5,2);sample(1,b,6,1);sample(1,c,7);seal(1);
   BOOST_CHECK_EQUAL(status(a),4);BOOST_CHECK_EQUAL(status(b),3);BOOST_CHECK_EQUAL(status(c),1);
   BOOST_CHECK_EQUAL(factor(0,a),10000);BOOST_CHECK_EQUAL(factor(1,a),0);
   BOOST_CHECK_EQUAL(factor(1,b),0);BOOST_CHECK_EQUAL(factor(1,c),10000);
   BOOST_CHECK(empty_window(a));
} FC_LOG_AND_RETHROW()
BOOST_FIXTURE_TEST_CASE(bp_window_incident,window_fixture) try {
   start();
   sample(0,a,7);sample(0,b,7);seal(0);
   sample(1,a,0,7);sample(1,b,0,7);seal(1);
   BOOST_CHECK_EQUAL(factor(1,a),10000);
   sample(2,a,0,7,false);seal(2);
   sample(3,a,7);seal(3);
   BOOST_CHECK_EQUAL(status(a),1);BOOST_CHECK(empty_window(a));
} FC_LOG_AND_RETHROW()
