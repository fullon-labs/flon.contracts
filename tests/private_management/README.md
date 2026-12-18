# Private management regression

Run in a disposable copy of the isolated contract test workspace. Keep this directory outside the ordinary CMake test glob. No RPC, wallet, live chain state or network is needed. The test clock, producer accounts and balances are synthetic. The test chain uses TST with four decimals.

1. Verify the trusted offline package manifest and the candidate contract hashes. Prepare a workspace with the matching tests/main.cpp, tests/flon.system_tester.hpp, tests/test_symbol.hpp, generated contracts.hpp with /work/contracts paths, and the compiled fixture WASM and ABI files. Use the same candidate WASMs as the package.
2. Run `python3 prepare.py "$PACKAGE" "$WORK/management"`. Keep these binary payloads private. Copy private_management.cpp into "$WORK/tests/" and run.py into "$WORK/". Start with no stale test objects.
3. Run `docker run --rm --network none --cpus=2 --memory=5g -v "$WORK:/work" -w /work --entrypoint python3 fullon/builder-core:latest run.py` on a3. The tested image ID was sha256:0b2b43bfb267091c8e8d0bcb8ce0e1edafb7c283d27e48eabea9eed2ae483697. The runner compiles the test harness only and uses the existing Core libraries.

The fixture boots with the candidate setup and installs the original three-action batch before creating the legacy GAS configuration. The subsequent upgrade and rollback batches use the package's original action data with fresh local transaction headers and synthetic tester signatures. The paused rollback test leaves the old contract paused and resumes settlement only after returning to the candidate. A rollback does not revert balances, delete new tables, or give the old contract the new recovery logic. This is not a replay of production state.

## Refundable RAM regression

Use a Core test library with REFUNDABLE_RAM_GAS enabled in the synthetic chain. Rebuild the upgrade setcode and setabi inputs from the exact candidate WASM and ABI used by the fixture. The legacy builder library alone cannot exercise this feature.

For an existing configuration, freeze GAS settlement and claims during migration. After installing the candidate, confirm its reserve is absent and reconcile all BP scopes of gasclaims at a single irreversible block, including inactive producers. Record the chain ID, block ID, per-scope totals and independent reconciliation in a private manifest. Supply its checksum and the exact sum to initgasdebt under system authority. The checksum is an audit reference. The contract cannot prove completeness. Exclude amounts not yet allocated in partially settled epochs. They are reserved at the next allocation. Verify available backing independently of any other treasury obligations. Keep other withdrawals disabled. Never run legacy payouts or settlement after importing debt. Legacy code cannot maintain gasreserve.
