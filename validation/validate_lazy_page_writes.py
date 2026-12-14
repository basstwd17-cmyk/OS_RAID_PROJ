"""Check lazy host-page updates against real MQSim NAND and RAID counters."""
import argparse
import json
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
# (seed write, host update, number of sectors to preserve, destination programs)
CASES = {
    "cross-page": ((0, 16), (6, 4), 12, 2),
    "sparse": ((0, 2), (6, 2), 2, 1),
    "overwrite-valid": ((6, 2), (6, 2), 0, 1),
    "whole-page": ((0, 8), (0, 8), 0, 1),
    "hole-in-preserve-read": ((0, 8), (2, 2), 6, 1),
}


def run(binary, folder, interface, seed, update):
    folder.mkdir(parents=True)
    config = ET.parse(ROOT / "ssdconfig.xml")
    device = config.find(".//Device_Parameter_Set")
    for key, value in {
        "SSD_Count": 2, "HostInterface_Type": interface, "Enabled_Preconditioning": "false",
        "Flash_Channel_Count": 1, "Chip_No_Per_Channel": 1, "Die_No_Per_Chip": 1,
        "Plane_No_Per_Die": 1, "Block_No_Per_Plane": 128, "Page_No_Per_Block": 8,
        "Page_Capacity": 4096, "Stripe_Unit_LBA": 64, "SWANS_Zone_Size_LBA": 64,
        "SWANS_Enabled": "true", "Data_Cache_Capacity": 0, "op_zone_migration": "false",
        "SWANS_Migration_Mode": "ON_DEMAND", "SWANS_State_Evaluation": "WRITE_STDDEV",
        "SWANS_Zone_Selection": "CUMULATIVE", "SWANS_Max_Concurrent_Migrations": 1,
        "SWANS_Balance_Unit_Bytes": 512, "SWANS_TH_Precautionary": 0.1,
        # The merged controller checks the current policy state's epoch in both modes.
        "SWANS_TH_Critical": 0.25, "SWANS_Epoch_Default": 10000000,
        "SWANS_Epoch_Placement": 10000000, "SWANS_Epoch_Migration": 10000000,
        "Unmapped_Read_Policy": "IGNORE", "RAID_Telemetry_Enabled": "false",
    }.items():
        node = device.find(".//" + key)
        if node is None:
            node = ET.SubElement(device, key)
        node.text = str(value)
    config.write(folder / "ssd.xml")
    trace = folder / "io.trace"
    trace.write_text(f"1000000 0 {seed[0]} {seed[1]} 0\n"
                     f"14000000 0 {update[0]} {update[1]} 0\n"
                     f"14001000 0 {update[0]} {update[1]} 1\n", encoding="ascii")
    workload = ET.Element("MQSim_IO_Scenarios")
    flow = ET.SubElement(ET.SubElement(workload, "IO_Scenario"), "IO_Flow_Parameter_Set_Trace_Based")
    for key, value in {"Priority_Class": "HIGH", "Device_Level_Data_Caching_Mode": "TURNED_OFF",
                       "Channel_IDs": 0, "Chip_IDs": 0, "Die_IDs": 0, "Plane_IDs": 0,
                       "Initial_Occupancy_Percentage": 0, "File_Path": trace.as_posix(),
                       "Percentage_To_Be_Executed": 100, "Relay_Count": 1, "Time_Unit": "NANOSECOND"}.items():
        ET.SubElement(flow, key).text = str(value)
    ET.ElementTree(workload).write(folder / "workload.xml")
    with (folder / "run.log").open("w") as log:
        subprocess.run([binary, "-i", "ssd.xml", "-w", "workload.xml"], cwd=folder, input="\n",
                       text=True, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=30)
    xml = ET.parse(folder / "workload_scenario_1.xml")
    raid = xml.find(".//RAIDDevice.RAIDController")
    record = next(e for e in xml.iter() if e.tag.startswith("SWANS_Migration_Record_"))
    assert record.findtext("Status") == "COMPLETED" and record.findtext("Hot_Zone") == "0"
    dest = int(record.findtext("Destination_SSD") or record.findtext("Cold_SSD"))
    chips = xml.findall(".//RAIDDevice.FinalSnapshot.SSD")
    assert int(raid.findtext("Completed_Write_Requests")) == 2
    assert int(raid.findtext("Completed_Read_Sectors")) == update[1]
    assert int(raid.findtext("Completed_Write_Sectors")) == seed[1] + update[1]
    disk = raid.findall("RAIDDevice.RAIDController.SSD")[dest]
    assert int(disk.findtext("Attributed_Host_Write_Sectors")) == update[1]
    assert int(next(xml.iter("Total_Observed_Host_Write_Bytes")).text) == (seed[1] + update[1]) * 512
    assert int(next(xml.iter("SWANS_Valid_User_Sectors")).text) == len(
        set(range(seed[0], sum(seed))) | set(range(update[0], sum(update))))
    return {"programs": int(chips[dest].findtext("Completed_NAND_Page_Programs")),
            "preserved": int(raid.findtext("SWANS_Lazy_Preserved_Sectors", "-1")),
            "dispatched_sectors": int(disk.findtext("Completed_Write_Sectors")),
            "background_writes": int(raid.findtext("SWANS_Background_Write_IOs")),
            "host_update_sectors": update[1]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    for interface in ("NVME", "SATA"):
        for name, (seed, update, preserve, programs) in CASES.items():
            case = args.output.resolve() / interface / name
            result = run(args.binary.resolve(), case / "updated", interface, seed, update)
            assert (result["preserved"], result["programs"], result["background_writes"]) == (preserve, programs, 0), result
            assert result["dispatched_sectors"] == preserve + update[1], result
            if args.baseline:
                old = run(args.baseline.resolve(), case / "baseline", interface, seed, update)
                result["baseline_programs"] = old["programs"]
            print(interface, name, json.dumps(result), flush=True)
