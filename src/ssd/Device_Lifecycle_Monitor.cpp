#include "Device_Lifecycle_Monitor.h"
#include "../sim/Engine.h"

namespace SSD_Components
{
	Device_Lifecycle_Status Device_Lifecycle_Monitor::status;
	std::vector<std::function<void()>> Device_Lifecycle_Monitor::end_of_life_handlers;

	void Device_Lifecycle_Monitor::Reset()
	{
		status = Device_Lifecycle_Status();
		end_of_life_handlers.clear();
	}

    bool Device_Lifecycle_Monitor::Report_end_of_life(const std::string& device_id, sim_time_type time,
        uint64_t bad_block_count, uint64_t total_block_count,
        uint64_t remaining_usable_blocks, double remaining_op_ratio, const std::string& reason)
    {
        Device_Lifecycle_Status evidence;
        evidence.Device_id = device_id; evidence.Time = time;
        evidence.Bad_block_count = bad_block_count; evidence.Total_block_count = total_block_count;
        evidence.Remaining_usable_blocks = remaining_usable_blocks; evidence.Remaining_op_ratio = remaining_op_ratio;
        evidence.Reason = reason;
        return Report_end_of_life(evidence);
    }

    bool Device_Lifecycle_Monitor::Report_end_of_life(const Device_Lifecycle_Status& evidence)
    {
        if (status.Triggered) return false;
        status = evidence; status.Triggered = true;
        // Preserve the hard EOL boundary and abort observers; no normal event resumes.
        Simulator->Stop_simulation();
        for (const auto& handler : end_of_life_handlers) if (handler) handler();
        return true;
    }

    const char* Device_Lifecycle_Monitor::Reason_name(const std::string& reason)
    {
        if (reason.empty()) return "NONE";
        if (reason == "GC_NO_SPACE") return "GC_NO_SPACE";
        return "WEAR_EOL";
    }

    bool Device_Lifecycle_Monitor::Report_gc_no_space(const std::string& device_id, sim_time_type time,
        uint64_t bad, uint64_t total, uint64_t usable, double op,
        uint64_t pending_host_writes, const std::vector<GC_No_Space_Diagnostic>& planes)
    {
        if (status.Triggered || planes.empty()) return false;
        status.Triggered = true;
        status.Reason = "GC_NO_SPACE";
        status.Device_id = device_id; status.Time = time;
        status.Bad_block_count = bad; status.Total_block_count = total;
        status.Remaining_usable_blocks = usable; status.Remaining_op_ratio = op;
        status.Pending_host_writes = pending_host_writes;
        status.No_space_planes = planes;
        for (const auto& plane : planes) status.Pending_ssd_writes += plane.Deferred_writes;
        Simulator->Stop_simulation();
        for (const auto& handler : end_of_life_handlers) if (handler) handler();
        return true;
    }

	bool Device_Lifecycle_Monitor::Has_reached_end_of_life()
	{
		return status.Triggered;
	}

	Device_Lifecycle_Status Device_Lifecycle_Monitor::Get_status()
	{
		return status;
	}

	void Device_Lifecycle_Monitor::Record_eol_replay_round(uint64_t replay_round)
	{
		if (status.Triggered && status.Replay_round == 0 && replay_round > 0) {
			status.Replay_round = replay_round;
		}
	}

	void Device_Lifecycle_Monitor::Register_end_of_life_handler(const std::function<void()>& handler)
	{
		end_of_life_handlers.push_back(handler);
	}
}
