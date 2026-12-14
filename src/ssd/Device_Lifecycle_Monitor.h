#ifndef DEVICE_LIFECYCLE_MONITOR_H
#define DEVICE_LIFECYCLE_MONITOR_H

#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "../sim/Sim_Defs.h"

namespace SSD_Components
{
    inline bool Uses_op_ratio_threshold(const std::string& mode)
    {
        return mode == "OP_RATIO" || mode == "OP_RATIO_OR_GC_NO_SPACE";
    }

    inline bool Uses_gc_exhaustion_check(const std::string& mode)
    {
        return mode == "GC_NO_SPACE" || mode == "OP_RATIO_OR_GC_NO_SPACE";
    }

    struct GC_No_Space_Diagnostic {
        std::string Device_id;
        unsigned int Channel=0, Chip=0, Die=0, Plane=0, Stream=0;
        uint64_t Free_blocks=0, Needed_blocks=0, Reserved_gc_copy_blocks=0;
        uint64_t GC_candidates=0, Deferred_writes=0, GC_threshold=0;
        uint64_t Free_pages=0, Valid_pages=0, Invalid_pages=0;
        uint64_t Ongoing_programs=0, Ongoing_reads=0, Ongoing_gc=0, Ongoing_erases=0;
        sim_time_type First_failure_time=0;
        double Configured_op_ratio=0.0;
    };
	struct Device_Lifecycle_Status
	{
		bool Triggered;
		std::string Device_id;
		sim_time_type Time;
		uint64_t Bad_block_count;
		uint64_t Total_block_count;
		uint64_t Remaining_usable_blocks;
		double Remaining_op_ratio;
		uint64_t Replay_round;
        std::string Reason;
        std::string Plane;
        uint64_t Plane_free_blocks = 0;
        uint64_t Plane_free_pages = 0;
        uint64_t Plane_bad_blocks = 0;
        uint64_t Required_free_blocks = 0;
        uint64_t Free_blocks = 0;
        uint64_t Erase_count = 0;
        uint64_t Plane_erase_count = 0;
        uint64_t Pending_host_writes = 0, Pending_ssd_writes = 0;
        std::vector<GC_No_Space_Diagnostic> No_space_planes;

		Device_Lifecycle_Status()
			: Triggered(false), Device_id(""), Time(0), Bad_block_count(0), Total_block_count(0),
			  Remaining_usable_blocks(0), Remaining_op_ratio(0.0), Replay_round(0)
		{
		}
	};

	// Stores the first SSD that reaches EOL and stops the simulator immediately.
	class Device_Lifecycle_Monitor
	{
	public:
		static void Reset();
		static bool Report_end_of_life(const std::string& device_id, sim_time_type time,
			uint64_t bad_block_count, uint64_t total_block_count,
			uint64_t remaining_usable_blocks, double remaining_op_ratio, const std::string& reason = "OP_RATIO");
        static bool Report_end_of_life(const Device_Lifecycle_Status& evidence);
        static const char* Reason_name(const std::string& reason);
        static bool Report_gc_no_space(const std::string& device_id, sim_time_type time,
            uint64_t bad, uint64_t total, uint64_t usable, double op,
            uint64_t pending_host_writes, const std::vector<GC_No_Space_Diagnostic>& planes);
		static bool Has_reached_end_of_life();
		static Device_Lifecycle_Status Get_status();
		// A trace flow records the replay round that first observes an EOL signal.
		// Zero means that EOL was not observed from an EOL-repeat trace flow.
		static void Record_eol_replay_round(uint64_t replay_round);
		// Components that own long-running work can schedule a terminal cleanup
		// event when an SSD reports EOL.
		static void Register_end_of_life_handler(const std::function<void()>& handler);

	private:
		static Device_Lifecycle_Status status;
		static std::vector<std::function<void()>> end_of_life_handlers;
	};
}

#endif // !DEVICE_LIFECYCLE_MONITOR_H
