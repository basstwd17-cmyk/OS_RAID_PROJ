"""Check normal completion and both EOL reasons with the same four-SSD geometry."""
import argparse
import csv
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
COMBINED = "OP_RATIO_OR_GC_NO_SPACE"


def simulate(binary, folder, mode, eol, pattern, count, repeat):
    folder.mkdir(parents=True)
    config = ET.parse(ROOT / "ssdconfig.xml")
    # Keep the team OP, retirement, mapping, prefill, reserve and epoch settings.
    # With 20 blocks, one retirement takes the remaining OP from 10% to 5%.
    for tag, value in {
        "Flash_Channel_Count": 1, "Die_No_Per_Chip": 1, "Plane_No_Per_Die": 1,
        "Block_No_Per_Plane": 20, "Page_No_Per_Block": 8, "Stripe_Unit_LBA": 8,
        "SWANS_Zone_Size_LBA": 8, "SWANS_Migration_Mode": mode, "End_of_Life_Mode": eol,
    }.items():
        config.find(".//" + tag).text = str(value)
    config.write(folder / "ssd.xml")
    workload = ET.parse(ROOT / "examples/tec-pwl/workload-trace.xml")
    for tag in ("Channel_IDs", "Die_IDs", "Plane_IDs"):
        workload.find(".//" + tag).text = "0"
    workload.find(".//Relay_Count").text = str(repeat)
    workload.find(".//File_Path").text = "io.trace"
    workload.write(folder / "workload.xml")
    with (folder / "io.trace").open("w", encoding="ascii") as trace:
        if pattern == "hot":
            trace.write("1000000 0 0 8 1\n")
        for i in range(count):
            page = i % 8 if pattern == "hot" else i
            step = 100000000 if pattern == "hot" else 1000000
            trace.write(f"{(i + 1) * step} 0 {page * 8} 8 0\n")
    with (folder / "run.log").open("wb") as log:
        subprocess.run([binary, "-i", "ssd.xml", "-w", "workload.xml"], cwd=folder,
                       stdout=log, stderr=subprocess.STDOUT, input=b"\n", check=True, timeout=30)
    return ET.parse(folder / "workload_scenario_1.xml")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "MQSim.exe")
    parser.add_argument("--output", type=Path, required=True, help="New results directory")
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)
    args.output.mkdir(parents=True)
    # The 545th sequential write needs one more block while GC must retain its reserve.
    cases = [
        ("finite", COMBINED, "seq", 544, 1, ""),
        ("full", COMBINED, "seq", 545, 1, "GC_NO_SPACE"),
        ("full-replay", COMBINED, "seq", 545, 0, "GC_NO_SPACE"),
        ("wear-replay", COMBINED, "hot", 1201, 0, "OP_RATIO"),
        ("gc-only", "GC_NO_SPACE", "seq", 545, 0, "GC_NO_SPACE"),
        ("op-only", "OP_RATIO", "hot", 1201, 0, "OP_RATIO"),
    ]
    with (args.output / "summary.csv").open("w", encoding="utf-8", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["mode", "case", "eol_mode", "reason", "completed_writes", "pending_writes", "op"])
        for mode in ("EAGER", "ON_DEMAND"):
            for name, setting, pattern, count, repeat, expected in cases:
                folder = args.output / mode / name
                xml = simulate(binary, folder, mode, setting, pattern, count, repeat)
                reason = xml.findtext(".//EOL_Reason", "")
                done = int(xml.findtext(".//Serviced_Host_Write_Requests"))
                pending = int(xml.findtext(".//Uncompleted_Host_Write_Requests"))
                op = float(xml.findtext(".//EOL_Remaining_OP_Ratio")) if reason else None
                writer.writerow([mode, name, setting, reason, done, pending, op])
                assert xml.findtext(".//End_of_Life_Mode") == setting, folder
                assert reason == expected, folder
                assert xml.findtext(".//EOL_Triggered") == str(bool(expected)).lower(), folder
                if reason == "GC_NO_SPACE":
                    assert (op, done, pending) == (0.10, 544, 1), folder
                    assert int(xml.findtext(".//GC_No_Space_Pending_SSD_Writes")) == 1, folder
                    assert xml.findtext(".//EOL_Bad_Block_Count") == "0", folder
                elif reason == "OP_RATIO":
                    assert op == 0.05 and xml.findtext(".//EOL_Bad_Block_Count") == "1", folder
                    assert xml.findtext(".//Trace_Initial_Sectors") == "8", folder
                else:
                    assert done == count and pending == 0, folder
                print(mode, name, reason or "completed", done, flush=True)


if __name__ == "__main__":
    main()
