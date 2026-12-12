# Mapping, prefill and GC-no-space integration

Base: bc42b3d6c226b6ac8568108a90ce5ba07ee3c598.

- Publish dirty CMT PPA, written-sector bitmap and mapping update timestamp to GMT
  before making the CMT entry clean. Snapshot mapping versions for writeback and
  advance NAND committed versions without allowing stale completion to regress them.
- Preserve plane-local GREEDY scanning from the successor of the last admitted
  victim, with one full circular scan and the existing safety/admission checks.
- Optionally initialize full-trace read-before-write sectors and begin measurement
  after initialization drains. Host counts, bytes and latency exclude initialization.
- Confirm allocation starvation centrally for SWANS OFF/ON, emit GC_NO_SPACE,
  preserve unfinished requests and terminal statistics, and retain WEAR_EOL.
- Package portable Windows Debug tooling with scoped UCRT64 environment and
  fail-fast DLL/compiler/runtime validation.

No simulator behavior changes were made for publication. The source matches the
validated version; packaging adjusts only build paths, documentation, ignore rules
and the default-off XML option. Local experimental XML bulk changes are excluded.

## Publication regression results

Validated with GCC16.2.0 UCRT64 and assertions. Preserved inputs use OP5%, temporary
wear EOL1%, PE50, seed321, four SSDs and 32 blocks per plane. These are test settings.

| Input | SWANS OFF | SWANS ON |
|---|---|---|
| Prefix14,848 | all writes complete | all writes complete |
| Prefix14,849 | 14,848 complete / 1 pending; GC_NO_SPACE | same |
| Warm overwrite/fill51,564 | 51,072 complete / 492 pending; GC2,248 | 51,040 complete / 524 pending; GC2,578 |
| TPCC-small6,999 | all complete; 2,618 host writes / 23,403,520 bytes | same |
| TPCC-small x50 | WEAR_EOL; 18,928 writes complete | same |
| Mixed30,000 | all complete | all complete; 22 migrations |

The publication checkout was rebuilt and all 12 native regressions above were
rerun; their result XML matched the validated worktree results. Six separate
mapping/physical audit runs matched native XML with zero mapping/physical errors
and zero initialization latency records. GREEDY diagnostics verified 9,438
admissions and 310 circular wraps. Two mapping metadata unit modes passed.

Mapping metadata tests cover
PPA, bitmap, timestamp, version, eviction, writeback and barrier behavior.
GREEDY admission diagnostics check circular order and invalid-page eligibility
against the unchanged validated source.

Finite functional regressions are not general lifetime/performance claims.
NAND payload, power failure, every GC policy, seed and geometry are not exhaustive.
EARLY-ACK SSD-only handling is present but not independently trace-tested.
Raw traces, complete logs, instrumented builds and backups are intentionally omitted.
