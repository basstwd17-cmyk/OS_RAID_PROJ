# TEC/Lazy codebase with mapping, NAND prefill and no-space termination

This checkout starts from the verified TEC/Lazy integration based on
860c1be2ed720527d7a8cb05f91607bb34ac7635. Its dirty source was preserved in the
local baseline commit a8a12308787c72f78a287991da10be733b1e7a15 before integration.
The verified integration is published on `feature/mqsim-tec-lazy-mapping-prefill-gc-eol`.
Raw traces, executables, backups and full local experiment logs are excluded.

The existing TEC, ON_DEMAND/Lazy, Reserve, popularity and migration policy source
files are unchanged. CMT/GMT publication/writeback/barrier logic and the GREEDY
candidate-selection function are unchanged from that verified codebase.

## Initialization options

- Device `Trace_Read_Initialization_Enabled` retains the existing direct initial
  placement behavior, without simulated NAND programs or elapsed time.
- Host `Trace_Read_Before_Write_Initialization` optionally scans the full trace,
  submits real NAND writes for sectors first read before write, drains them,
  validates PPA/bitmap/OOB state, then starts host measurement.
- When the new Host option is enabled, direct placement does not also run.
  Host request counts, bytes and latency exclude initialization. Its occupancy
  and NAND wear are retained and reported separately.

Strict address and format validation remains enabled. No address folding or
capacity compression is introduced. Trace pools/preconditioning and unsupported
flow configurations retain their existing guards.

## EOL compatibility

Existing `EOL_Reason` values, including OP_RATIO, TEC and GC_NO_SPACE, are retained.
The added `EOL_Category` groups wear termination as WEAR_EOL and distinguishes
GC_NO_SPACE and NONE. Partial-completion and unfinished-host counters are emitted.

The new global no-space check requires allocation failure, no eligible GREEDY
victim and no recoverable flash/TSU/mapping/migration/event work. Existing Lazy
activity conservatively vetoes the global decision. Existing GC_NO_SPACE mode
and per-plane retirement thresholds are preserved. No GC, Reserve, TEC or Lazy
algorithm is replaced.

## Validation scope

GCC16.2.0 UCRT64 Debug compiled all74 C++ sources with assertions. Before/After
regressions preserve the existing result fields. The original MDS1,211,034
requests completed with TEC/Lazy/Reserve and the new NAND prefill enabled;
736,534 initialization writes were excluded from host accounting. Small positive
fixtures exercise actual EAGER/Lazy migration and Reserve copying. Mapping,
barrier, Lazy, progress-event and space tests pass. Minimum sequential prefixes
14,848/14,849 separate completion from GC_NO_SPACE.

The former main-based TPCC-small setup relied on a much smaller logical range
than its raw Trace addresses. This codebase rejects that configuration rather
than folding addresses. It is not a passing TPCC regression here. Full MDS has
no TEC-triggered migrations; separate positive fixtures provide that evidence.
Payload bytes, power failures, all policies and the known default multi-stream
stripe boundary issue are not claimed as fully validated.

Use tools/Build-MQSimDebug.ps1 for builds. In the research workspace, the dated
tec-lazy-correct-integration report contains exact diffs, inputs, hashes, raw
logs and Run-Verified.ps1 profiles for the validated local executable.
