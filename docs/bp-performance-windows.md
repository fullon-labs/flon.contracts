# BP performance windows

The system contract seals each epoch in bounded steps. Stage 0 previews the
producer's open window plus the epoch's assigned slots for the network incident
test. Stage 1 commits the window once and stores the reward factor in the
optional trailing `bpstats.window_reward_bp` field. Stage 2 applies this factor
only to the current epoch's base reward. Historical rows without this field
retain the legacy payment formula. No past payment is recalculated.

## Configuration

The system account can call `setbppfcfg` with the following defaults.
An absent `bpperfcfg` singleton means these defaults apply.

```json
{"rules":{"min_samples":12,"max_epochs":6,"streak_limit":12,
          "qualified_bp":9900,"warning_bp":9500,"suspend_bp":9000}}
```

Samples must be between 2 and 100000, window length between 1 and 32 epochs,
and the probation fuse between 1 and 1200 consecutive missed slots.
Thresholds must increase strictly from suspend through warning to qualified,
within 1–10000 basis points. During reward production a change takes effect
for new windows from the next epoch. Existing windows keep their rules.
The previous rules remain available to delayed settlement. A second change
must wait for the seal cursor to reach the prior change's effective epoch.

## Reading the tables

- `bpstats` remains per epoch. Idle slots do not count as misses. The rating on
  a closing row uses the entire window, while its counters cover only that epoch.
- `bpstatus` keeps the last meaningful grade or probation when there is too
  little evidence. Incomplete epochs and network incidents do not contribute
  samples. The separate probation fuse operates while blocks are produced.
- `bpperfacc` holds at most one open row per producer, including the rule
  snapshot. A window starting at E with length N can use E through E+N−1.
  Reaching the minimum completes the assessment. Reaching the time limit
  without enough samples discards the partial totals without granting a pass.
  Suspension, recovery and deregistration clear partial totals. A secondary
  expiry index reclaims at most one stale off-schedule row per sealing step.
  This table can include recently rotated producers, so 21 is not a hard cap.
  Existing historical tables have separate retention behavior.

Deploy between seals. Rollback of contract code alone cannot undo settlement,
remove window rows or reverse payments. Preserve both WASM and ABI and inspect
the seal cursor before any rollback or subsequent reactivation.
