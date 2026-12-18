#include <boost/test/unit_test.hpp>
#include "flon.system_tester.hpp"
using namespace eosio_system;
struct management_fixture : eosio_system_tester {
   const name sys = config::system_account_name, alice = "alice1111111"_n;
   auto row(name t, name id) { return get_row_by_account(sys,sys,t,id); }
   uint64_t cursor() {
      auto r=row("gasautostate"_n,"gasautostate"_n);
      BOOST_REQUIRE(!r.empty());
      return fc::raw::unpack<uint64_t>(r);
   }
   void install(std::string label) {
      signed_transaction tx;
      for(int i=0;i<3;i++){
         action a;
         a.account=sys; a.name=i==1?"setabi"_n:"setcode"_n;
         a.authorization={{i==2?"voter.reward"_n:sys,config::active_name}};
         std::ifstream in("/work/management/"+label+std::to_string(i),std::ios::binary);
         BOOST_REQUIRE(in.good());
         a.data.assign(std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>());
         tx.actions.push_back(a);
      }
      set_transaction_headers(tx);
      for(auto who:{sys,"voter.reward"_n})
         tx.sign(get_private_key(who,"active"),control->get_chain_id());
      auto trace=push_transaction(tx);
      BOOST_REQUIRE_EQUAL(trace->receipt->status,transaction_receipt::executed);
      produce_block();
   }
   int64_t outstanding() {
      const auto bytes=row("gasreserve"_n,"gasreserve"_n);
      BOOST_REQUIRE(!bytes.empty());
      return fc::raw::unpack<asset>(bytes).get_amount();
   }
   auto cfg(bool on) {
      return push_action(sys,"setgasrwcfg"_n,mvo()("enabled",on)("epoch_slots",1200)
         ("active_min_bp",9500)("pool_bp",1000)("active_share_bp",8000));
   }
   auto hold(uint64_t e,bool h) {return mvo()("epoch_id",e)("hold",h);}
   auto restore(uint64_t e, int count=100, char proof='a') {
      variants rows{mvo()("owner","producer1111"_n)("role",1)("produced",count)("missed",0)
         ("longest_missed",0)("idle_skipped",0)};
      return mvo()("epoch_id",e)("gas_value",100000)("append",false)
         ("evidence",std::string(64,proof))("rows",rows);
   }
   void denied(name a, const variant_object& args) {
      auto result=push_action(alice,a,args);
      BOOST_REQUIRE_MESSAGE(result.find("missing authority")!=std::string::npos,result);
   }
};
BOOST_FIXTURE_TEST_CASE(duration_security,management_fixture) try {
   BOOST_REQUIRE_EQUAL(success(),setprodcfg());
   produce_block(fc::seconds(3));
   auto plan=[](int e,int seconds){return mvo()("first_epoch_id",e)("epoch_seconds",seconds);};
   denied("setrwdlen"_n,plan(1,1800));
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("invalid reward epoch duration"),push_action(sys,"setrwdlen"_n,plan(1,0)));
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("duration change must start in the next reward epoch"),push_action(sys,"setrwdlen"_n,plan(2,1800)));
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setrwdlen"_n,plan(1,1800)));
   produce_block();
   auto saved=row("rewardplans"_n,name(1));
   BOOST_REQUIRE(!saved.empty());
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("a reward epoch change is already scheduled"),push_action(sys,"setrwdlen"_n,plan(1,900)));
   BOOST_CHECK(saved==row("rewardplans"_n,name(1)));
   produce_block(fc::seconds(3700));produce_blocks(20);
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setrwdlen"_n,plan(2,3600)));
} FC_LOG_AND_RETHROW()

BOOST_FIXTURE_TEST_CASE(gas_management_lifecycle,management_fixture) try {
   const name bp="producer1111"_n,gas="flon.gas"_n;
   setup_producer_accounts({bp});
   BOOST_REQUIRE_EQUAL(success(),regproducer(bp));
   base_tester::push_action(sys,updateauth::get_name(),sys,mvo()
      ("account",sys)("permission",config::active_name)("parent",config::owner_name)
      ("auth",authority(1,
      {key_weight{get_public_key(sys,"active"),1}},
      {permission_level_weight{{sys,config::eosio_code_name},1}})));
   install("rollback");
   BOOST_REQUIRE_EQUAL(success(),setprodcfg());
   produce_block(fc::seconds(3));
   BOOST_REQUIRE_EQUAL(success(),cfg(true));
   produce_blocks(3);
   auto e=cursor();
   install("upgrade");
   auto reconcile=[&](const char* amount) {
      return mvo()("outstanding",core_sym::from_string(amount))("evidence",std::string(64,'b'));
   };
   denied("initgasdebt"_n,reconcile("0.0000"));
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("insufficient gas backing"),push_action(sys,"initgasdebt"_n,reconcile("1.0000")));
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"initgasdebt"_n,reconcile("0.0000")));
   produce_block();
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("gas reserve already initialized"),push_action(sys,"initgasdebt"_n,reconcile("0.0000")));
   BOOST_REQUIRE_EQUAL(outstanding(),0);
   BOOST_REQUIRE_EQUAL(cursor(),e);
   denied("setgasrwhold"_n,hold(e,true));
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setgasrwhold"_n,hold(e,true)));
   produce_block();
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("a gas reward epoch is already on hold"),push_action(sys,"setgasrwhold"_n,hold(e+1,true)));
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("epoch is not on hold"),push_action(sys,"setgasrwhold"_n,hold(e+1,false)));
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("epoch is still open"),push_action(sys,"skipgasepoch"_n,mvo()("epoch_id",e)));
   produce_block(fc::seconds(1900));produce_blocks(4);
   BOOST_REQUIRE_EQUAL(cursor(),e);
   denied("skipgasepoch"_n,mvo()("epoch_id",e));
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"skipgasepoch"_n,mvo()("epoch_id",e)));
   produce_block();
   BOOST_REQUIRE_EQUAL(cursor(),e+1);
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("epoch is not at settlement cursor"),push_action(sys,"skipgasepoch"_n,mvo()("epoch_id",e)));
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setgasrwhold"_n,hold(e,false)));
   ++e;
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("gas recovery requires a held settlement cursor"),push_action(sys,"restoregas"_n,restore(e)));
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setgasrwhold"_n,hold(e,true)));
   denied("restoregas"_n,restore(e));
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("recovery evidence hash is required"),push_action(sys,"restoregas"_n,restore(e,100,'0')));
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("recovered slot totals exceed epoch"),push_action(sys,"restoregas"_n,restore(e,1201)));
   BOOST_CHECK(row("gasepochcfg"_n,name(e)).empty());
   BOOST_CHECK(row("gasepochmtr"_n,name(e)).empty());
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"restoregas"_n,restore(e)));
   produce_blocks(3);
   auto evidence=row("gasrecovery"_n,name(e));
   BOOST_REQUIRE(!evidence.empty());
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("epoch already restored"),push_action(sys,"restoregas"_n,restore(e)));
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("cannot skip epoch with gas reward records"),push_action(sys,"skipgasepoch"_n,mvo()("epoch_id",e)));
   BOOST_REQUIRE_EQUAL(success(),cfg(false));
   produce_blocks(4);
   BOOST_CHECK_EQUAL(cursor(),e);
   BOOST_CHECK(row("gassettles"_n,name(e)).empty());
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("settle outstanding gas epochs before enabling rewards"),cfg(true));
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setgasrwhold"_n,hold(e,false)));
   produce_blocks(40);
   // No promise may be issued until the whole distributable pool is backed.
   BOOST_REQUIRE_EQUAL(cursor(),e);
   BOOST_REQUIRE_EQUAL(outstanding(),0);
   BOOST_REQUIRE(get_row_by_account(sys,bp,"gasclaims"_n,name(e)).empty());
   transfer(sys,gas,core_sym::from_string("0.7999"));
   produce_blocks(6);
   BOOST_REQUIRE_EQUAL(cursor(),e);
   BOOST_CHECK_EQUAL(outstanding(),0);
   BOOST_CHECK(get_row_by_account(sys,bp,"gasclaims"_n,name(e)).empty());
   transfer(sys,gas,core_sym::from_string("0.0001"));
   produce_blocks(10);
   BOOST_REQUIRE_EQUAL(outstanding(),8000);
   auto claim=get_row_by_account(sys,bp,"gasclaims"_n,name(e));
   BOOST_REQUIRE(!claim.empty());
   auto decoded=abi_ser.binary_to_variant("gas_epoch_claim",claim,abi_serializer::create_yield_function(abi_serializer_max_time));
   std::cout<<"epoch="<<e<<" claim="<<decoded["quantity"].as_string()<<" cursor="<<cursor()<<std::endl;
   BOOST_REQUIRE_EQUAL(decoded["quantity"].as_string(),"0.8000 TST");
   BOOST_REQUIRE_EQUAL(cursor(),e+1);
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("settle outstanding gas epochs before enabling rewards"),cfg(true));
   auto tail=cursor();
   auto cfgdata=row("gasrewcfg"_n,"gasrewcfg"_n);
   auto paused=abi_ser.binary_to_variant("gas_reward_config",cfgdata,abi_serializer::create_yield_function(abi_serializer_max_time));
   BOOST_REQUIRE_EQUAL(paused["settlement_end_epoch"].as_uint64(),tail);
   produce_block(fc::seconds(610));produce_blocks(40);
   BOOST_REQUIRE_EQUAL(cursor(),tail+1);
   for(auto id:{e,tail}){
      auto rec=row("gassettles"_n,name(id));
      BOOST_REQUIRE(!rec.empty());
      auto state=abi_ser.binary_to_variant("gas_settlement",rec,abi_serializer::create_yield_function(abi_serializer_max_time));
      BOOST_REQUIRE(state["finalized"].as_bool());
      std::cout<<"finalized epoch="<<id<<" pool="<<state["pool"].as_string()<<std::endl;
   }
   BOOST_REQUIRE(get_row_by_account(sys,bp,"gasclaims"_n,name(e))==claim);
   BOOST_REQUIRE_EQUAL(success(),cfg(true));
   produce_blocks(10);
   auto restart=cursor();
   BOOST_REQUIRE_GT(restart,tail+1);
   auto active=abi_ser.binary_to_variant("gas_reward_config",row("gasrewcfg"_n,"gasrewcfg"_n),abi_serializer::create_yield_function(abi_serializer_max_time));
   BOOST_CHECK(active["enabled"].as_bool());
   BOOST_CHECK_EQUAL(active["first_reward_epoch"].as_uint64(),restart);
   auto settled=row("gassettles"_n,name(e));
   auto lib=control->last_irreversible_block_num();
   install("rollback");
   produce_blocks(40);
   BOOST_CHECK_EQUAL(cursor(),restart);
   auto before=row("gasrewcfg"_n,"gasrewcfg"_n);
   produce_blocks(6);
   BOOST_REQUIRE(before!=row("gasrewcfg"_n,"gasrewcfg"_n));
   BOOST_CHECK(get_row_by_account(sys,bp,"gasclaims"_n,name(e))==claim);
   BOOST_CHECK(row("gasrecovery"_n,name(e))==evidence);
   BOOST_CHECK(row("gassettles"_n,name(e))==settled);
   BOOST_CHECK_GT(control->last_irreversible_block_num(),lib);
   install("upgrade");
   produce_blocks(20);
   BOOST_CHECK(get_row_by_account(sys,bp,"gasclaims"_n,name(e))==claim);
   BOOST_CHECK(row("gasrecovery"_n,name(e))==evidence);
   BOOST_CHECK(row("gassettles"_n,name(e))==settled);
   for(int i=0;i<8;i++){produce_block(fc::seconds(160));produce_blocks(6);}
   produce_blocks(40);
   BOOST_REQUIRE_GT(cursor(),restart);
   BOOST_CHECK(row("gassettles"_n,name(e))==settled);
   BOOST_CHECK(row("gasrecovery"_n,name(e))==evidence);
   BOOST_CHECK(get_row_by_account(sys,bp,"gasclaims"_n,name(e))==claim);
   auto pay=[&]() {return push_action(alice,"claimrewards"_n,mvo()("caller",alice)("producer",bp)("max_steps",1));};
   auto initial=get_balance(bp).get_amount();
   BOOST_REQUIRE_EQUAL(get_balance(gas).get_amount(),8000);
   BOOST_REQUIRE_EQUAL(outstanding(),8000);
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("all rewards claimed"),push_action(alice,"claimbase"_n,
      mvo()("caller",alice)("producer",bp)("max_steps",1)));
   BOOST_REQUIRE_EQUAL(outstanding(),8000);
   BOOST_REQUIRE_EQUAL(success(),pay());
   produce_block();
   BOOST_CHECK_EQUAL(get_balance(bp).get_amount()-initial,8000);
   BOOST_CHECK_EQUAL(get_balance(gas).get_amount(),0);
   BOOST_CHECK_EQUAL(outstanding(),0);
   BOOST_CHECK(get_row_by_account(sys,bp,"gasclaims"_n,name(e)).empty());
   BOOST_CHECK_EQUAL(wasm_assert_msg("all rewards claimed"),pay());
   BOOST_CHECK_EQUAL(get_balance(bp).get_amount()-initial,8000);
   std::cout<<"paid once: 0.8000 TST; remaining pool: 0.0000 TST"<<std::endl;
   std::cout<<"restart epoch="<<restart<<" next="<<cursor()<<std::endl;
   std::cout<<"LIB "<<lib<<" -> "<<control->last_irreversible_block_num()<<std::endl;
} FC_LOG_AND_RETHROW()

BOOST_FIXTURE_TEST_CASE(rollback_while_paused,management_fixture) try {
   setup_producer_accounts({"producer1111"_n});
   BOOST_REQUIRE_EQUAL(success(),regproducer("producer1111"_n));
   BOOST_REQUIRE_EQUAL(success(),setprodcfg());
   produce_block(fc::seconds(3));
   BOOST_REQUIRE_EQUAL(success(),cfg(true));
   produce_blocks(2);
   auto e=cursor();
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setgasrwhold"_n,hold(e,true)));
   produce_block(fc::seconds(1300));
   produce_blocks(5);
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"restoregas"_n,restore(e)));
   BOOST_REQUIRE_EQUAL(success(),cfg(false));
   produce_blocks(3);
   auto pending=row("gasrewcfg"_n,"gasrewcfg"_n);
   auto evidence=row("gasrecovery"_n,name(e));
   BOOST_REQUIRE(!evidence.empty());
   auto lib=control->last_irreversible_block_num();
   install("rollback");
   produce_blocks(35);
   BOOST_CHECK_GT(control->last_irreversible_block_num(),lib);
   BOOST_REQUIRE(pending==row("gasrewcfg"_n,"gasrewcfg"_n));
   BOOST_REQUIRE(evidence==row("gasrecovery"_n,name(e)));
   BOOST_REQUIRE_EQUAL(cursor(),e);
   BOOST_REQUIRE(row("gassettles"_n,name(e)).empty());
   install("upgrade");
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setgasrwhold"_n,hold(e,false)));
   transfer(sys,"flon.gas"_n,core_sym::from_string("0.8000"));
   produce_block(); // Commit the funding transfer before advancing the synthetic clock.
   produce_block(fc::seconds(620));produce_blocks(50);
   BOOST_REQUIRE_EQUAL(cursor(),e+2);
   BOOST_CHECK(evidence==row("gasrecovery"_n,name(e)));
   BOOST_CHECK(row("gasrwhold"_n,"gasrwhold"_n).empty());
   BOOST_REQUIRE(!get_row_by_account(sys,"producer1111"_n,"gasclaims"_n,name(e)).empty());
   BOOST_REQUIRE_EQUAL(success(),cfg(true));
} FC_LOG_AND_RETHROW()

BOOST_FIXTURE_TEST_CASE(gas_reserve_across_epochs,management_fixture) try {
   const name bp="producer1111"_n,gas="flon.gas"_n;
   setup_producer_accounts({bp});
   BOOST_REQUIRE_EQUAL(success(),regproducer(bp));
   base_tester::push_action(sys,updateauth::get_name(),sys,mvo()
      ("account",sys)("permission",config::active_name)("parent",config::owner_name)
      ("auth",authority(1,{key_weight{get_public_key(sys,"active"),1}},
         {permission_level_weight{{sys,config::eosio_code_name},1}})));
   BOOST_REQUIRE_EQUAL(success(),setprodcfg());
   produce_block(fc::seconds(3));
   BOOST_REQUIRE_EQUAL(success(),cfg(true));
   produce_blocks(2);
   const auto e=cursor();
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setgasrwhold"_n,hold(e,true)));
   produce_block(fc::seconds(1900));produce_blocks(4);
   for(auto id:{e,e+1})
      BOOST_REQUIRE_EQUAL(success(),push_action(sys,"restoregas"_n,restore(id)));
   transfer(sys,gas,core_sym::from_string("0.8000"));
   BOOST_REQUIRE_EQUAL(success(),push_action(sys,"setgasrwhold"_n,hold(e,false)));
   produce_blocks(30);
   BOOST_REQUIRE_EQUAL(cursor(),e+1);
   BOOST_REQUIRE_EQUAL(outstanding(),8000);
   BOOST_CHECK(get_row_by_account(sys,bp,"gasclaims"_n,name(e+1)).empty());
   transfer(sys,gas,core_sym::from_string("0.8000"));
   produce_blocks(15);
   BOOST_REQUIRE_EQUAL(outstanding(),16000);
   auto start=get_balance(bp).get_amount();
   auto claim=[&](){return push_action(alice,"claimgas"_n,mvo()("caller",alice)("producer",bp)("max_steps",1));};
   // A treasury shortfall after allocation must leave every claim intact.
   signed_transaction withdrawal;
   withdrawal.actions.push_back(base_tester::get_action("flon.token"_n,"transfer"_n,{{gas,config::active_name}},
      mvo()("from",gas)("to",sys)("quantity",core_sym::from_string("0.0001"))("memo","fixture")));
   set_transaction_headers(withdrawal);
   withdrawal.sign(get_private_key(sys,"active"),control->get_chain_id());
   BOOST_REQUIRE_EQUAL(push_transaction(withdrawal)->receipt->status,transaction_receipt::executed);
   produce_block();
   BOOST_REQUIRE_EQUAL(wasm_assert_msg("gas rewards not fully backed"),claim());
   BOOST_REQUIRE_EQUAL(outstanding(),16000);
   BOOST_REQUIRE_EQUAL(get_balance(bp).get_amount(),start);
   transfer(sys,gas,core_sym::from_string("0.0001"));
   produce_block();
   for(int i=1;i<=2;++i){
      BOOST_REQUIRE_EQUAL(success(),claim());
      produce_block();
      BOOST_CHECK_EQUAL(get_balance(bp).get_amount()-start,i*8000);
      BOOST_CHECK_EQUAL(outstanding(),16000-i*8000);
      BOOST_CHECK_EQUAL(outstanding(),get_balance(gas).get_amount());
   }
   BOOST_CHECK_EQUAL(wasm_assert_msg("all rewards claimed"),claim());
   BOOST_CHECK_EQUAL(outstanding(),0);
} FC_LOG_AND_RETHROW()
