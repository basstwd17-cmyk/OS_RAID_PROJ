#ifndef IO_FLOW_TRACE_BASED_H
#define IO_FLOW_TRACE_BASED_H

#include <string>
#include <iostream>
#include <fstream>
#include "IO_Flow_Base.h"
#include "Trace_Pool.h"
#include "Trace_Analysis.h"
#include "ASCII_Trace_Definition.h"

namespace Host_Components
{
class IO_Flow_Trace_Based : public IO_Flow_Base
{
public:
	IO_Flow_Trace_Based(const sim_object_id_type &name, uint16_t flow_id, LHA_type start_lsa_on_device, LHA_type end_lsa_on_device, uint16_t io_queue_id,
						uint16_t nvme_submission_queue_size, uint16_t nvme_completion_queue_size, IO_Flow_Priority_Class::Priority priority_class, double initial_occupancy_ratio,
						std::string trace_file_path, Trace_Time_Unit time_unit, unsigned int total_replay_count, unsigned int percentage_to_be_simulated,
						HostInterface_Types SSD_device_type, PCIe_Root_Complex *pcie_root_complex, SATA_HBA *sata_hba,
						bool enabled_logging, sim_time_type logging_period, std::string logging_file_path,
						const std::string& trace_directory = "", const std::string& extension = ".trace",
						unsigned int seed = 1, uint64_t gap_ns = 1,
						Out_Of_Range_Policy_Type out_of_range_policy = Out_Of_Range_Policy_Type::ERROR_STOP);
	~IO_Flow_Trace_Based();
	TraceAnalysis Analyze_input(unsigned int sectors_per_page, bool initialize) const;
	Host_IO_Request *Generate_next_request();
	void NVMe_consume_io_request(Completion_Queue_Entry *);
	void SATA_consume_io_request(Host_IO_Request *);
	void Start_simulation();
	std::function<void(uint64_t, LHA_type, unsigned int, bool)> Initialization_scan_record;
	std::function<void(uint64_t, uint64_t)> Initialization_scan_finished;
	void Rebase_trace_start(sim_time_type offset);
	void Validate_simulation_config();
	void Execute_simulator_event(MQSimEngine::Sim_Event *);
	void Report_results_in_XML(std::string name_prefix, Utils::XmlWriter& xmlwriter) override;
	void Get_statistics(Utils::Workload_Statistics &stats,
						const std::function<LPA_type(LHA_type lha)>& Convert_host_logical_address_to_device_address,
						const std::function<page_status_type(LHA_type lha)>& Find_NVM_subunit_access_bitmap);

private:
	bool pool_enabled = false;
	unsigned int pool_seed = 1;
	uint64_t pool_gap_ns = 1;
	TracePool pool;
	void Prepare_pool_request();
	Out_Of_Range_Policy_Type out_of_range_policy;
	uint64_t skipped_requests_in_file = 0;
	bool Skips_trace_line(const std::string& line) const;
	// Reads the next replayable record into current_trace_line; false at end of file.
	bool Read_trace_line();
	Trace_Time_Unit time_unit;
	unsigned int percentage_to_be_simulated;
	std::string trace_file_path;
	std::ifstream trace_file;
	unsigned int total_replay_no, replay_counter;
	bool repeat_until_eol;
	unsigned int total_requests_in_file;
	std::vector<std::string> current_trace_line;
	sim_time_type time_offset;
};
} // namespace Host_Components

#endif // !IO_FLOW_TRACE_BASED_H
