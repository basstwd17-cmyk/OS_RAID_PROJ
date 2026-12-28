# MQSim RAID0 + SWANS

This version combines trace initialization, optimized partial writes during on-demand migration and a choice of SSD end-of-life criteria. The [TEC_PWL guide](docs/tec-pwl-alpha.md) covers the adjustable migration threshold and includes a two-SSD validation run.

**A research simulator for studying write distribution, data migration, and SSD wear across a RAID0 array.**

This project extends [MQSim](https://github.com/CMU-SAFARI/MQSim), the FAST 2018 SSD simulator, with a host-side RAID0 controller and an optional SWANS placement/migration policy. Compare ordinary RAID0 with policies that redistribute writes and move logical zones between SSDs, while observing the underlying NAND activity.

This is simulation software, not a RAID driver or firmware for physical SSDs. The extensions are under research evaluation; functional tests do not establish a real-device lifetime improvement.

[Build](#build) · [First run](#first-run-without-an-external-trace) · [Trace workloads](#run-your-own-trace) · [Settings](#key-settings) · [Outputs](#understand-the-results) · [Reference](docs/configuration-reference.md)

## What changes from MQSim?

MQSim supplies NVMe/SATA host interfaces, the flash translation layer (FTL), NAND timing, caching, garbage collection (GC), and device-level wear-leveling models. This project builds an array-level research layer around those components.

| Area | Additions on `main` |
|---|---|
| Multi-SSD array | RAID0 striping, request splitting, completion aggregation, and per-SSD accounting |
| Placement and migration | Logical zone directory, write-imbalance tracking, redirect decisions, and completion-driven inter-SSD migration |
| Migration interaction | Deferred writes, backpressure, source discard, and coordination with FTL GC barriers |
| Endurance | Bad-block retirement, remaining OP or GC exhaustion, and a snapshot at the first EOL event |
| Observability | Host bytes, NAND programs/erases, bad blocks, migration records, and CSV telemetry |
| Correctness fixes | Initial-read allocation/accounting, GC page metadata initialization, and GC retry after outstanding I/O completes |

Previously in this codebase, an unmapped read used a write-allocation path and incremented an outstanding-program counter without an actual NAND program to complete it. The fix separates initial-read allocation from write accounting. This was internal GC bookkeeping, not simply an extra completed host write in the statistics. These fixes describe this project's history, not an audit of the latest upstream MQSim.

```text
Synthetic workload or trace
            |
     RAID0 controller
     + optional SWANS zone placement / migration
            |
     SSD 0   SSD 1   ...   SSD N-1
       |       |              |
     MQSim FTL, GC, scheduling and NAND models
            |
     XML reports + CSV telemetry
```

## Experiment configuration

The [team SSD settings](ssdconfig.xml) use TEC for placement and migration, a progressive threshold with α = 0.5, one reserve zone per SSD and direct initialization of reads before the first write. Start with the [single-flow workload template](examples/tec-pwl/workload-trace.xml). Set its file path to the trace for your experiment. An optional `-s` [policy overlay](examples/tec-pwl/alpha-025.xml) can override individual SWANS parameters.

This implementation incorporates [the TEC and lazy migration work](https://github.com/basstwd17-cmyk/OS_RAID_PROJ/tree/860c1be2ed720527d7a8cb05f91607bb34ac7635) and [the mapping, prefill and GC changes](https://github.com/basstwd17-cmyk/OS_RAID_PROJ/tree/e136e7bbf4dbf6e9b5fe9352c21c092f0e494048). For the earlier RAID0/SWANS baseline, see [bc42b3d](https://github.com/basstwd17-cmyk/OS_RAID_PROJ/tree/bc42b3d6c226b6ac8568108a90ce5ba07ee3c598).

## Build

Requirements: Git (or download a ZIP), GNU Make, and a C++11-capable compiler. Python 3 is only needed for the first-run example below. Raw traces and prebuilt executables are not bundled.

```sh
git clone --branch main --single-branch https://github.com/basstwd17-cmyk/OS_RAID_PROJ.git
cd OS_RAID_PROJ
git rev-parse HEAD
```

Record the commit SHA and effective XML configuration for every run.

### Windows / PowerShell

Install a MinGW-compatible C++ toolchain and put its `bin` directory on `PATH`. Both `g++` and `mingw32-make` must be available in the same terminal.

```powershell
g++ --version
mingw32-make --version
mingw32-make -j4
```

The result is `MQSim.exe`. Keep runtime DLLs required by your toolchain available through `PATH`. This workflow was checked with LLVM-MinGW. The Visual Studio `.sln` files described by upstream are not included here.

### Linux

With GNU Make and `g++` installed:

```sh
make -j4
```

The result is `MQSim`. Linux build rules are present; the validation reported below was performed on Windows.

The Makefile tracks header dependencies through `.d` files. Use the validation scripts below after building.

## First run without an external trace

The root `workload.xml` includes multiple scenarios, one of which references the **unbundled** `traces/src1_1.trace`. Start with a small independent input instead of running that file unchanged.

Save this as `quickstart.py` in the repository root, then run `python quickstart.py` (`python3` where appropriate). It creates `demo/` without modifying the root XML files.

```python
from pathlib import Path
from copy import deepcopy
import xml.etree.ElementTree as ET

out = Path("demo")
out.mkdir(exist_ok=True)
ssd = ET.parse("ssdconfig.xml")
settings = {
    "SSD_Count": 4, "Enabled_Preconditioning": "false",
    "Flash_Channel_Count": 1, "Chip_No_Per_Channel": 1,
    "Die_No_Per_Chip": 1, "Plane_No_Per_Die": 1,
    "Block_No_Per_Plane": 128, "Page_No_Per_Block": 32,
    "Page_Capacity": 4096, "IO_Queue_Depth": 64,
    "Queue_Fetch_Size": 16, "Data_Cache_Capacity": 0,
    "Stripe_Unit_LBA": 128, "SWANS_Zone_Size_LBA": 128,
    "SWANS_Enabled": "true", "RAID_Telemetry_Enabled": "true",
}
for tag, value in settings.items():
    ssd.find(".//" + tag).text = str(value)
ssd.write(out / "ssdconfig.xml", encoding="utf-8", xml_declaration=True)

flow = deepcopy(ET.parse("workload.xml").find(".//IO_Flow_Parameter_Set_Trace_Based"))
fields = {
    "Channel_IDs": "0", "Chip_IDs": "0", "Die_IDs": "0", "Plane_IDs": "0",
    "Initial_Occupancy_Percentage": "0", "Device_Level_Data_Caching_Mode": "TURNED_OFF",
    "File_Path": "demo/io.trace", "Percentage_To_Be_Executed": "100",
    "Relay_Count": "1", "Time_Unit": "NANOSECOND",
}
for tag, value in fields.items():
    flow.find(tag).text = value
workload = ET.Element("MQSim_IO_Scenarios")
ET.SubElement(workload, "IO_Scenario").append(flow)
ET.ElementTree(workload).write(out / "workload.xml", encoding="utf-8", xml_declaration=True)

with (out / "io.trace").open("w", encoding="ascii") as trace:
    for i in range(1000):
        operation = 1 if i % 4 == 0 else 0  # 1 = read; 0 = write
        trace.write(f"{(i + 1) * 1000000} 0 {i * 8} 8 {operation}\n")
print("Created demo/ssdconfig.xml, demo/workload.xml and demo/io.trace")
```

Run from the repository root:

```powershell
# Windows
.\MQSim.exe -i demo/ssdconfig.xml -w demo/workload.xml
```

```sh
# Linux
./MQSim -i demo/ssdconfig.xml -w demo/workload.xml
```

The program waits for Enter after reporting completion. For automated runs, provide a newline or close standard input.

Expected: **1,000 completed host requests, including 750 writes**, in `demo/workload_scenario_1.xml`, plus `demo/workload_scenario_1.telemetry.csv`. This example checks startup and reporting; it is not designed to reach EOL or establish a migration benefit.

## Run your own trace

For the local team settings, use the [single-flow trace template](examples/tec-pwl/workload-trace.xml). Reserve-zone migration requires one flow and the device data cache turned off. The first two scenarios in the root `workload.xml` each use two flows. Keep a personal copy of the template as `workload_trace.xml`, set `File_Path` to your own converted trace and check its time unit. Relative paths resolve from the process working directory. The template repeats the trace until EOL. Use `Relay_Count=1` for a single-pass check.

Match `Channel_IDs`, `Chip_IDs`, `Die_IDs`, and `Plane_IDs` to the SSD configuration. To use all resources in the root `ssdconfig.xml`, these lists are respectively `0,1`, `0`, `0,1,2,3`, and `0,1,2,3`.

Input is five space-separated fields, with no CSV header:

```text
arrival_time device_id start_LBA sector_count operation
```

For example, a 4 KiB write followed by a read of the same address:

```text
1000000 0 0 8 0
2000000 0 0 8 1
```

LBAs and request sizes use **512-byte sectors**; `0` means write and `1` means read. Use nondecreasing timestamps and a matching `Time_Unit` (nanoseconds above). Raw MSRC CSV files must be converted first. A developer's local `analysis/` conversion scripts are not part of a fresh clone.

Use `Relay_Count=1` for a single pass. Use `Relay_Count=0` to replay a write-bearing trace until EOL. OP-based replay requires bad-block retirement. Check the single-pass result before starting an endurance experiment.

```powershell
.\MQSim.exe -i ssdconfig.xml -w workload_trace.xml
```

On Linux, use `./MQSim` with the same arguments. Create `workload_trace.xml` first; it is not bundled. Give each run a separate workload path/directory to avoid overwriting reports.

### Start from the state left by another trace

`Final_Device_State_File` saves the array state at the end of a run, and `Initial_Device_State_File` starts another run from it at simulation time 0. Mapping, wear and SWANS zones are kept; time and I/O statistics start from zero. [examples/proj2-initial-state](examples/proj2-initial-state) does this for proj_2 (OP 10%, GC threshold 5%, out-of-range requests skipped, never folded). Set the workload in its `work.xml`, then on Linux/WSL:

```bash
PROJ2_TRACE=/path/to/proj_2.trace examples/proj2-initial-state/run.sh
```

The proj_2 warm-up runs only the first time. See the [parameter reference](docs/configuration-reference.md) for what is kept and which settings must match.

## Key settings

The root `ssdconfig.xml` is an experiment configuration, not a calibrated commercial SSD model.

| Setting | Root value | Meaning |
|---|---|---|
| `SSD_Count` | `4` | SSD backends |
| `Stripe_Unit_LBA` / `SWANS_Zone_Size_LBA` | `32768` / `32768` | 16 MiB stripe and zone |
| `SWANS_Enabled` | `true` | For ordinary RAID0, set this and `op_zone_migration` to `false` and use `EAGER` |
| `op_zone_migration` | `true` | Reserve one hidden zone per SSD for exchanges |
| `SWANS_Zone_Popularity_Mode` | `HALF_DECAY` | Halve all zone scores after each completed migration |
| `Ideal_Mapping_Table` / `Trace_Read_Initialization_Enabled` | `true` / `true` | Ideal mapping and direct initialization for reads before the first write |
| `SWANS_State_Evaluation` / `SWANS_TEC_Scope` | `TEC_PWL` / `FULL_POLICY` | Use TEC for migration and placement |
| `SWANS_PWL_Alpha` | `0.5` | Fraction of remaining wear headroom, from 0 to 1 |
| `SWANS_Migration_Mode` | `EAGER` | Use `ON_DEMAND` for a single eligible flow |
| `SWANS_Epoch_Placement` / `SWANS_Epoch_Migration` | `80000000000` / `120000000000` | 80 s / 120 s of simulated time |
| `SWANS_Balance_Unit_Bytes` | `1048576` | One write unit = cumulative bytes / 1 MiB |
| `SWANS_Max_Concurrent_Migrations` | `1` | Keep at one for the evaluated path |
| `SWANS_Migration_Working_Queue_Limit` | `64` | Waiting requests per migration task, not a 64-byte buffer |
| `Block_PE_Cycles_Limit` | `25` | Accelerated endurance setting |
| `End_of_Life_Mode` | `OP_RATIO_OR_GC_NO_SPACE` | Stop on the first remaining-OP threshold crossing or confirmed GC space exhaustion |
| `Overprovisioning_Ratio` / `End_of_Life_Threshold` | `0.10` / `0.05` | Initial OP and remaining-OP limit as fractions of total physical blocks |
| `GC_Exec_Threshold` / `GC_Hard_Threshold` | `0.10` / `0.005` | Converted to block counts using initial blocks per plane |
| `RAID_Telemetry_Period` | `40000000000` | 40 s sampling, plus event/final samples |

The root geometry models 32 GiB raw NAND per SSD before OP, with TLC, 4 KiB pages, and no device data cache. GC thresholds are not recalculated to exclude retired blocks. Raising thresholds and changing the denominator have different effects; neither alone proves a GC progress issue is resolved.

For a plain RAID0 control, disable SWANS and reserve-zone migration, select `EAGER`, and keep the same trace, seed, hardware and timing. Record the change in visible capacity when disabling reserve zones. Cross-SSD SWANS policies are distinct from the within-SSD dynamic/static wear-leveling options. See the [configuration reference](docs/configuration-reference.md) for inherited parameters and output fields.

## Understand the results

For `workload_trace.xml`, scenario 1 produces:

| Artifact | Contents |
|---|---|
| `workload_trace_scenario_1.xml` | Host completion/performance, RAID policy and migration records, per-SSD wear, EOL/final snapshots |
| `workload_trace_scenario_1.telemetry.csv` | Periodic and event samples, when RAID telemetry is enabled |

Host writes, migration writes, NAND page programs, and block erases measure different things. RAID-wide completion values repeated on per-SSD CSV rows must not be summed across those rows.

The first EOL event stops the simulation immediately. With the combined mode, check `EOL_Reason` for `OP_RATIO` (remaining OP at or below the limit) or `GC_NO_SPACE` (a blocked write requires space that GC cannot recover). A lack of GC candidates alone does not trigger this stop. Report these outcomes separately and use completed host writes at that boundary. A finite trace can end with `EOL_Triggered=false`. Record the build, trace/version, seed, input XML files, completion status, and termination reason with each result.

## Validation and limitations

Run the following after building. Each check creates synthetic inputs in a new output directory. Use a fresh path for each run.

```powershell
python validation/validate_combined_eol.py --binary .\MQSim.exe --output runs/eol
python validation/validate_pwl_alpha.py --binary .\MQSim.exe --output runs/alpha
python validation/validate_lazy_page_writes.py --binary .\MQSim.exe --output runs/pages
```

The combined EOL tests use Eager and Lazy execution, with finite input, replay until EOL and independent OP and GC stopping cases.

- The merged initial-read/GC retry fixes passed six small regressions: first read, starvation, burst writes, spaced writes, overlapping reads/writes, and partial overwrites. See [PR #2](https://github.com/basstwd17-cmyk/OS_RAID_PROJ/pull/2).
- Experiment snapshot `aba1b9d` was built with its Makefile on Windows/LLVM-MinGW. The same six regressions and four policy smoke suites (wear trigger, advanced SWANS, OP exchange, EOL modes) passed. The policy suites are in [PR #3's snapshot](https://github.com/basstwd17-cmyk/OS_RAID_PROJ/tree/5e9e2fe6d42831c23d6720bd3169735b5fbc628b/tests); they are not bundled in the source-only branch. The earlier six-case harness is local to the project workspace.
- These are bounded functional checks, not a large-trace performance study, byte-level payload-integrity proof, or validation of physical SSD lifetime.
- Use a flash backend with `PAGE_LEVEL` mapping and migration concurrency one for the evaluated SWANS path. Experimental OP-zone exchange additionally requires one I/O flow and device caching off. Its reserved logical zone is separate from NAND OP.
- Upstream NVMe/SATA support does not establish that every combination has been validated with these extensions. Large-trace and Linux validation remain separate work.

## Repository layout

```text
src/main.cpp       Command-line entry point
src/exec/          Configuration, host/device assembly, RAID and telemetry
src/policy/        Zone mapping, placement and migration policy
src/host/          Workload generation and trace replay
src/ssd/           FTL, GC, caches, scheduling and block management
src/nvm_chip/      NAND models
src/sim/           Discrete-event simulation engine
src/utils/         Utilities and bundled XML parser
fast18/            Inherited FAST 2018 examples; use their matching configurations
Makefile           Build definition
ssdconfig.xml      Root SSD/RAID configuration
workload.xml       Example scenarios; external trace must be supplied
```

Generated binaries, build products, large traces, logs, and results are excluded from version control. Report bugs through [Issues](https://github.com/basstwd17-cmyk/OS_RAID_PROJ/issues) with the commit, compiler/platform, configuration, and a small reproducible input where possible.

## Upstream, citation and license

This project derives from [CMU-SAFARI/MQSim](https://github.com/CMU-SAFARI/MQSim). Cite the original simulator when using this work and identify this repository and the exact commit for the RAID0/SWANS extensions. No separate publication is claimed here for these extensions.

Arash Tavakkol, Juan Gomez-Luna, Mohammad Sadrosadati, Saugata Ghose, and Onur Mutlu. **MQSim: A Framework for Enabling Realistic Studies of Modern Multi-Queue SSD Devices.** FAST 2018. [Paper](https://people.inf.ethz.ch/omutlu/pub/MQSim-SSD-simulation-framework_fast18.pdf).

```bibtex
@inproceedings{tavakkol2018mqsim,
  title={MQSim: A Framework for Enabling Realistic Studies of Modern Multi-Queue SSD Devices},
  author={Tavakkol, Arash and Gomez-Luna, Juan and Sadrosadati, Mohammad and Ghose, Saugata and Mutlu, Onur},
  booktitle={Proceedings of the 16th USENIX Conference on File and Storage Technologies (FAST)},
  year={2018}
}
```

Distributed under the [MIT license](LICENSE). Preserve upstream copyright and license notices.
