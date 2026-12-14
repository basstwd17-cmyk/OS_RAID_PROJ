"""Exercise PWL using a small, deterministic two-SSD trace. No external traces needed."""
import argparse
import csv
import math
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
ALPHA = "SWANS_PWL_Alpha"
PERCENT = "SWANS_PWL_Initial_Threshold_Percent"


def prepare(folder, mode):
    folder.mkdir(parents=True)
    config = ET.parse(ROOT / "ssdconfig.xml")
    device = config.find("Device_Parameter_Set")
    for key in (ALPHA, PERCENT):
        for node in device.findall(key):
            device.remove(node)
    for key, value in {
        "SSD_Count": 2, "Flash_Channel_Count": 1, "Die_No_Per_Chip": 1,
        "Plane_No_Per_Die": 1, "Block_No_Per_Plane": 64, "Page_No_Per_Block": 8,
        "Block_PE_Cycles_Limit": 10, "Page_Capacity": 4096, "Stripe_Unit_LBA": 64,
        "SWANS_Zone_Size_LBA": 64, "SWANS_Enabled": "true", "SWANS_Migration_Mode": mode,
        "SWANS_State_Evaluation": "TEC_PWL", "SWANS_TEC_Scope": "FULL_POLICY",
        "SWANS_Epoch_Default": 40000000, "SWANS_Epoch_Placement": 40000000,
        "SWANS_Epoch_Migration": 40000000, "SWANS_Zone_Popularity_Mode": "HALF_EPOCH",
        "SWANS_Zone_Popularity_Period": 40000000, "RAID_Telemetry_Enabled": "false",
        "SWANS_TEC_TH_Precautionary_PctPoint": 5, "SWANS_TEC_TH_Critical_PctPoint": 10,
    }.items():
        node = device.find(".//" + key)
        if node is None:
            node = ET.SubElement(device, key)
        node.text = str(value)
    scenarios = ET.Element("MQSim_IO_Scenarios")
    flow = ET.SubElement(ET.SubElement(scenarios, "IO_Scenario"), "IO_Flow_Parameter_Set_Trace_Based")
    for key, value in {
        "Priority_Class": "HIGH", "Device_Level_Data_Caching_Mode": "TURNED_OFF",
        "Channel_IDs": 0, "Chip_IDs": 0, "Die_IDs": 0, "Plane_IDs": 0,
        "Initial_Occupancy_Percentage": 0, "File_Path": "io.trace",
        "Percentage_To_Be_Executed": 100, "Relay_Count": 1, "Time_Unit": "NANOSECOND",
    }.items():
        ET.SubElement(flow, key).text = str(value)
    ET.ElementTree(scenarios).write(folder / "workload.xml")
    # Repeated page writes across a single hot zone at 1 ms intervals.
    with (folder / "io.trace").open("w", encoding="ascii") as trace:
        for i in range(4096):
            trace.write(f"{(i + 1) * 1000000} 0 {8 * (i % 8)} 8 0\n")
    return config, device


def simulate(binary, folder, mode, settings, overlay=(), invalid=False):
    config, device = prepare(folder, mode)
    for key, value in settings:
        ET.SubElement(device, key).text = str(value)
    config.write(folder / "ssd.xml")
    command = [binary, "-i", "ssd.xml", "-w", "workload.xml"]
    if overlay:
        policy = ET.Element("SWANS_Parameter_Set")
        for key, value in overlay:
            ET.SubElement(policy, key).text = str(value)
        ET.ElementTree(policy).write(folder / "swans.xml")
        command += ["-s", "swans.xml"]
    result = subprocess.run(command, cwd=folder, input=b"\n", stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=30)
    (folder / "run.log").write_bytes(result.stdout)
    if invalid:
        assert result.returncode and b"SWANS_PWL_" in result.stdout, folder
        return
    result.check_returncode()
    xml = ET.parse(folder / "workload_scenario_1.xml")
    assert xml.findtext(".//RAIDDevice.RAIDController/Completed_Requests") == "4096"
    assert xml.findtext(".//EOL_Triggered") == "false"
    assert xml.findtext(".//SWANS_Mapping_Duplicate_Physical_Locations") == "0"
    alpha = float(xml.findtext(".//PWL_Alpha"))
    assert math.isclose(float(xml.findtext(".//PWL_Initial_Threshold_Percent")), 100 * alpha)
    records = [r for r in xml.iter() if r.tag.startswith("SWANS_Migration_Record_")]
    for record in records:
        avg = float(record.findtext("Wear_Average"))
        threshold = float(record.findtext("Wear_Threshold"))
        assert math.isclose(threshold, avg + alpha * (1 - avg), abs_tol=1e-6)
        assert float(record.findtext("Source_Wear")) > threshold
        assert record.findtext("Status") == "COMPLETED"
    first = int(records[0].findtext("Start_Time")) / 1e9 if records else None
    return alpha, len(records), first


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "MQSim.exe")
    parser.add_argument("--output", type=Path, required=True, help="New results directory")
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)
    args.output.mkdir(parents=True)
    with (args.output / "summary.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream)
        writer.writerow(["mode", "case", "alpha", "migrations", "first_migration_s"])
        for mode in ("EAGER", "ON_DEMAND"):
            def check(name, settings=(), overlay=()):
                result = simulate(binary, args.output / mode / name, mode, settings, overlay)
                writer.writerow([mode, name, *result])
                return result

            data = {a: check(str(a), [(ALPHA, a)]) for a in (0, 0.25, 0.5, 0.75, 1)}
            assert all(data[a][0] == a for a in data)
            assert data[0][2] < data[0.25][2] < data[0.5][2]
            assert data[0.75][1] == data[1][1] == 0
            assert check("default") == data[0.5]
            assert check("override", [(ALPHA, 0.75)], [(ALPHA, 0.25)]) == data[0.25]
            assert check("percent", [(PERCENT, 25)]) == data[0.25]
            print(mode, data)
    for i, options in enumerate(([(ALPHA, -0.1)], [(ALPHA, 1.01)], [(ALPHA, "NaN")],
                                 [(ALPHA, "bad")], [(PERCENT, 101)], [(ALPHA, 0.5), (PERCENT, 25)])):
        for layer in ("ssd", "overlay"):
            simulate(binary, args.output / f"invalid-{layer}-{i}", "EAGER",
                     options if layer == "ssd" else [], options if layer == "overlay" else [], invalid=True)
    print("PWL alpha validation passed")


if __name__ == "__main__":
    main()
